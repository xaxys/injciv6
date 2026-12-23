// Package ui 新版傻瓜式联机助手界面（lxn/walk）
package ui

import (
	"errors"
	"fmt"
	"os"
	"strings"
	"sync"
	"sync/atomic"
	"time"

	"injciv6-gui/core/ipc"
	"injciv6-gui/core/netx"
	"injciv6-gui/core/settings"
	"injciv6-gui/core/winx"

	"github.com/lxn/walk"
	. "github.com/lxn/walk/declarative"
)

// 编译期注入的版本信息
var (
	Version   = "0.4.1"
	BuildTags = "dev"
	BuildTime = "unknown"
	GitCommit = "unknown"
	GoVersion = "unknown"
)

// InjState 注入状态
type InjState int

const (
	InjUnknown  InjState = iota
	InjNo                // 未注入
	InjYes               // 已注入
	InjNoAccess          // 无权限读取（游戏以管理员运行）
)

// GameState 后台监视得到的游戏/注入/DLL 状态快照
type GameState struct {
	Proc     *winx.ProcInfo
	Injected InjState
	Snap     *ipc.Snapshot
	SnapErr  error
	Busy     bool
	BusyText string
}

// Running 游戏是否运行
func (g *GameState) Running() bool { return g != nil && g.Proc != nil }

// IsInjected 是否已注入（含无权限但共享内存可读的情况）
func (g *GameState) IsInjected() bool {
	if g == nil || g.Proc == nil {
		return false
	}
	return g.Injected == InjYes || (g.Snap != nil && g.Snap.Alive)
}

// InGame 是否在房间/对局中（卸载有风险）
func (g *GameState) InGame() bool {
	return g.Snap != nil && g.Snap.Alive && (g.Snap.Has(ipc.FlagGameSocketActive) || g.Snap.Has(ipc.FlagLobbyActive))
}

type page interface {
	Root() *walk.Composite
	OnState(st *GameState)
	OnShow()
}

// App 应用主体
type App struct {
	mw       *walk.MainWindow
	nav      *walk.ToolBar
	pageArea *walk.Composite
	pages    []page
	titles   []string
	actions  []*walk.Action
	cur      int

	host   *HostPage
	client *ClientPage
	status *StatusPage
	tools  *ToolsPage
	about  *AboutPage

	reader    ipc.StateReader
	responder netx.Responder

	busy     atomic.Bool
	busyText atomic.Value
	kick     chan struct{}
	quit     chan struct{}

	stMu  sync.Mutex
	state *GameState

	autoMu    sync.Mutex
	firstSeen map[uint32]time.Time
	autoTried map[uint32]bool

	netMu sync.Mutex
	diag  *netx.DiagReport
	fwOK  atomic.Bool

	icons map[int]*walk.Icon
}

var theApp *App

// Run 创建主窗口并进入消息循环
func Run(startPage int) error {
	settings.Load()
	a := &App{
		kick:      make(chan struct{}, 1),
		quit:      make(chan struct{}),
		firstSeen: map[uint32]time.Time{},
		autoTried: map[uint32]bool{},
		icons:     map[int]*walk.Icon{},
		state:     &GameState{},
	}
	theApp = a
	for _, id := range []int{3, 4, 5, 6, 7, 8, 9} {
		if ic, err := walk.NewIconFromResourceId(id); err == nil {
			a.icons[id] = ic
		}
	}

	var hostW, clientW, statusW, toolsW, aboutW Widget
	var hostInit, clientInit, statusInit, toolsInit, aboutInit func()
	a.host, hostW, hostInit = newHostPage(a)
	a.client, clientW, clientInit = newClientPage(a)
	a.status, statusW, statusInit = newStatusPage(a)
	a.tools, toolsW, toolsInit = newToolsPage(a)
	a.about, aboutW, aboutInit = newAboutPage(a)

	if err := (MainWindow{
		AssignTo: &a.mw,
		Visible:  false,
		Title:    "injciv6",
		Icon:     a.icons[3],
		Size:     Size{Width: 680, Height: 310},
		MinSize:  Size{Width: 640, Height: 295},
		Font:     fontNormal(),
		Layout:   HBox{MarginsZero: true, SpacingZero: true},
		Children: []Widget{
			ScrollView{
				HorizontalFixed: true,
				Layout:          VBox{MarginsZero: true},
				Children: []Widget{
					Composite{
						Layout: VBox{MarginsZero: true},
						Children: []Widget{
							ToolBar{
								AssignTo:    &a.nav,
								Orientation: Vertical,
								ButtonStyle: ToolBarButtonImageAboveText,
								MaxTextRows: 1,
							},
						},
					},
				},
			},
			Composite{
				AssignTo:      &a.pageArea,
				StretchFactor: 1,
				Background:    SolidColorBrush{Color: ColorBg},
				Layout:        VBox{Margins: Margins{Left: 12, Top: 8, Right: 12, Bottom: 6}, Alignment: AlignHNearVNear},
				Children:      []Widget{hostW, clientW, statusW, toolsW, aboutW},
			},
		},
	}).Create(); err != nil {
		return err
	}

	hostInit()
	clientInit()
	statusInit()
	toolsInit()
	aboutInit()
	a.pages = []page{a.host, a.client, a.status, a.tools, a.about}
	a.titles = []string{"服务器", "客户端", "状态", "工具", "关于"}
	iconIDs := []int{4, 5, 8, 6, 7}
	for i, t := range a.titles {
		i := i
		act := walk.NewAction()
		_ = act.SetText(t)
		if ic := a.icons[iconIDs[i]]; ic != nil {
			_ = act.SetImage(ic)
		}
		_ = act.SetCheckable(true)
		_ = act.SetExclusive(true)
		act.Triggered().Attach(func() { a.SetPage(i) })
		_ = a.nav.Actions().Add(act)
		a.actions = append(a.actions, act)
	}

	if startPage < 0 || startPage >= len(a.pages) {
		startPage = settings.Get().LastPage
		if startPage < 0 || startPage > 1 {
			startPage = 0
		}
	}
	a.SetPage(startPage)
	a.mw.Show()
	a.mw.Closing().Attach(func(canceled *bool, reason walk.CloseReason) {
		close(a.quit)
		a.responder.Stop()
		a.reader.Close()
	})

	go a.monitorLoop()
	go a.refreshNetwork(false)
	a.RefreshFirewall()

	a.mw.Run()
	return nil
}

// pageTargetHeight 各页目标窗口高度（96 DPI 逻辑像素）
func pageTargetHeight(i int) int {
	switch i {
	case 2, 3: // 状态 / 工具
		return 420
	default: // 服务器 / 客户端 / 关于
		return 310
	}
}

// resizeForPage 按当前页自动收紧或展开窗口高度，保持左上角坐标与宽度(>=680)不变
func (a *App) resizeForPage(i int) {
	if a.mw == nil {
		return
	}
	targetH := pageTargetHeight(i)
	b := a.mw.Bounds()
	w := b.Width
	if w < 680 {
		w = 680
	}
	if !a.mw.Visible() {
		_ = a.mw.SetSize(walk.Size{Width: w, Height: targetH})
		return
	}
	if b.Height != targetH || b.Width != w {
		_ = a.mw.SetBounds(walk.Rectangle{X: b.X, Y: b.Y, Width: w, Height: targetH})
	}
}

// SetPage 切换页面（页面常驻，显式同步所有 action 选中态并按页自适应窗口高度）
func (a *App) SetPage(i int) {
	if i < 0 || i >= len(a.pages) {
		return
	}
	for j, p := range a.pages {
		p.Root().SetVisible(j == i)
	}
	for j, act := range a.actions {
		_ = act.SetChecked(j == i)
	}
	a.cur = i
	a.resizeForPage(i)
	a.pages[i].OnShow()
	a.updateTitle()
	if i <= 1 {
		settings.Update(func(s *settings.Settings) { s.LastPage = i })
	}
}

func (a *App) updateTitle() {
	t := a.titles[a.cur] + " - injciv6"
	if winx.IsAdmin() {
		t += "（管理员）"
	}
	a.mw.SetTitle(t)
}

// UI 在主线程执行
func (a *App) UI(fn func()) {
	if a.mw == nil {
		return
	}
	a.mw.Synchronize(fn)
}

// Kick 立即刷新一次状态
func (a *App) Kick() {
	select {
	case a.kick <- struct{}{}:
	default:
	}
}

// State 当前状态（只读）
func (a *App) State() *GameState {
	a.stMu.Lock()
	defer a.stMu.Unlock()
	return a.state
}

// GameNames 要识别的进程名
func (a *App) GameNames() []string {
	s := settings.Get()
	var names []string
	for _, c := range s.CustomProcesses {
		c = strings.TrimSpace(c)
		if c != "" {
			if !strings.HasSuffix(strings.ToLower(c), ".exe") {
				c += ".exe"
			}
			names = append(names, c)
		}
	}
	return append(names, winx.DefaultGameExes...)
}

func (a *App) monitorLoop() {
	t := time.NewTicker(time.Second)
	defer t.Stop()
	for {
		a.pollOnce()
		select {
		case <-a.quit:
			return
		case <-t.C:
		case <-a.kick:
		}
	}
}

func (a *App) pollOnce() {
	defer func() {
		if r := recover(); r != nil {
			fmt.Fprintln(os.Stderr, "monitor panic:", r)
		}
	}()
	st := &GameState{Busy: a.busy.Load()}
	if v, ok := a.busyText.Load().(string); ok {
		st.BusyText = v
	}
	proc, _ := winx.FindProcess(a.GameNames())
	st.Proc = proc
	if proc != nil {
		mod, err := winx.FindModule(proc.PID, winx.HookDLLName)
		switch {
		case err != nil && winx.NeedAdmin(err):
			st.Injected = InjNoAccess
		case err != nil:
			st.Injected = InjUnknown
		case mod != nil:
			st.Injected = InjYes
		default:
			st.Injected = InjNo
		}
		if st.Injected != InjNo {
			st.Snap, st.SnapErr = a.reader.Read(proc.PID)
		} else {
			a.reader.Close()
		}
	} else {
		a.reader.Close()
	}
	a.stMu.Lock()
	a.state = st
	a.stMu.Unlock()

	a.maybeAutoInject(st)

	a.UI(func() {
		for _, p := range a.pages {
			p.OnState(st)
		}
	})
}

// ===== 后台操作（防重入）=====

// RunOp 在后台执行耗时操作；同一时刻只允许一个操作。返回 false 表示已有操作进行中。
func (a *App) RunOp(text string, fn func() (string, error), done func(msg string, err error)) bool {
	if !a.busy.CompareAndSwap(false, true) {
		return false
	}
	a.busyText.Store(text)
	a.Kick()
	go func() {
		var msg string
		var err error
		func() {
			defer func() {
				if r := recover(); r != nil {
					err = fmt.Errorf("内部错误：%v", r)
				}
			}()
			msg, err = fn()
		}()
		a.busy.Store(false)
		a.busyText.Store("")
		a.UI(func() {
			if done != nil {
				done(msg, err)
			}
			a.handleAdminError(err)
		})
		a.Kick()
	}()
	return true
}

// errNeedAdmin 需要管理员权限
type errNeedAdmin struct{ err error }

func (e *errNeedAdmin) Error() string {
	return "权限不足：游戏可能以管理员身份运行，需要以管理员身份运行本助手"
}
func (e *errNeedAdmin) Unwrap() error { return e.err }

func (a *App) handleAdminError(err error) {
	var na *errNeedAdmin
	if err == nil || !errors.As(err, &na) {
		return
	}
	if winx.IsAdmin() {
		walk.MsgBox(a.mw, "注入被拦截",
			"已经是管理员权限仍然被拒绝访问。\n\n这通常是杀毒软件（360、火绒、Windows Defender 等）拦截了注入。\n请把本程序所在文件夹加入杀软信任区，或暂时关闭杀软后重试。",
			walk.MsgBoxIconError)
		return
	}
	if walk.MsgBox(a.mw, "需要管理员权限",
		"游戏是以管理员身份运行的，助手需要同样的权限才能注入。\n\n是否以管理员身份重新打开助手？（会弹出系统确认窗口）",
		walk.MsgBoxIconQuestion|walk.MsgBoxYesNo) == walk.DlgCmdYes {
		a.RestartElevated()
	}
}

// RestartElevated 以管理员身份重启
func (a *App) RestartElevated() {
	if err := winx.RestartAsAdmin(fmt.Sprintf("--page=%d --restarted", a.cur)); err != nil {
		if winx.ErrCancelled(err) {
			walk.MsgBox(a.mw, "已取消", "你在系统弹窗中点了“否”，助手继续以普通权限运行。", walk.MsgBoxIconInformation)
			return
		}
		walk.MsgBox(a.mw, "重启失败", "以管理员身份重启失败："+err.Error(), walk.MsgBoxIconError)
		return
	}
	a.mw.Close()
}

// ConfigPatch 修改配置的回调
type ConfigPatch func(cfg *ipc.Config)

// ApplyConfig 写入配置并注入（未注入时）或热重载（已注入时）。在后台 goroutine 调用。
func (a *App) ApplyConfig(patch ConfigPatch, allowInject bool) (string, error) {
	proc, err := winx.FindProcess(a.GameNames())
	if err != nil {
		return "", fmt.Errorf("枚举进程失败：%v", err)
	}
	if proc == nil {
		return "", errors.New("请先启动文明6")
	}
	if proc.Path == "" {
		if proc.PathErr != nil && winx.NeedAdmin(proc.PathErr) {
			return "", &errNeedAdmin{proc.PathErr}
		}
		return "", fmt.Errorf("无法获取游戏目录：%v", proc.PathErr)
	}
	// 注入/建房前必须释放测通应答占用的端口
	a.responder.Stop()

	dir := proc.Dir()
	cfg, rerr := ipc.ReadConfig(dir)
	if rerr != nil && cfg == nil {
		cfg = ipc.DefaultConfig()
	}
	s := settings.Get()
	cfg.EnableP2P = s.EnableP2P
	cfg.EnableEnginePatch = s.EnableEnginePatch
	cfg.MtuClamp1200 = s.MtuClamp1200
	if s.LogLevel != "" {
		cfg.LogLevel = s.LogLevel
	}
	if cfg.HostPort == 0 {
		cfg.HostPort = netx.GamePort
	}
	if cfg.GamePort == 0 {
		cfg.GamePort = netx.GamePort
	}
	if cfg.DiscoveryPortBase == 0 {
		cfg.DiscoveryPortBase = netx.LobbyPortFirst
	}
	patch(cfg)
	if err := ipc.WriteConfig(dir, cfg); err != nil {
		if errors.Is(err, os.ErrPermission) {
			return "", &errNeedAdmin{err}
		}
		return "", err
	}

	mod, merr := winx.FindModule(proc.PID, winx.HookDLLName)
	if merr != nil && winx.NeedAdmin(merr) {
		// 无权限枚举模块：若共享内存可读且存活，视为已注入
		if snap, e := a.reader.Read(proc.PID); e == nil && snap.Alive {
			mod = &winx.ModuleInfo{}
		} else {
			return "", &errNeedAdmin{merr}
		}
	}

	if mod != nil {
		// 已注入 → 热重载
		sigErr := ipc.SignalReload(proc.PID)
		for i := 0; i < 25; i++ {
			time.Sleep(100 * time.Millisecond)
			if snap, e := a.reader.Read(proc.PID); e == nil && snap.Alive && snap.ConfigSeq == cfg.ConfigSeq {
				if snap.Has(ipc.FlagConfigError) {
					return "", errors.New("DLL 报告配置文件有误，已沿用上一份有效配置：" + snap.LastError)
				}
				return fmt.Sprintf("已热更新配置（第 %d 次），无需重启游戏", snap.ConfigReloadCount), nil
			}
		}
		if sigErr != nil {
			return "", errors.New("配置已写入，但游戏里的 DLL 是旧版本，无法热更新：请先「安全卸载」再重新注入")
		}
		return "配置已写入，DLL 将在 1 秒内自动应用", nil
	}

	if !allowInject {
		return "配置已保存（尚未注入）", nil
	}
	dll := winx.HookDLLPath()
	if _, err := os.Stat(dll); err != nil {
		return "", fmt.Errorf("找不到 %s：请确认它和本程序在同一个文件夹（可能被杀毒软件删除了）", winx.HookDLLName)
	}
	if err := winx.Inject(proc.PID, dll); err != nil {
		if winx.NeedAdmin(err) {
			return "", &errNeedAdmin{err}
		}
		return "", fmt.Errorf("%s", netx.TranslateError(err))
	}
	for i := 0; i < 30; i++ {
		time.Sleep(100 * time.Millisecond)
		if snap, e := a.reader.Read(proc.PID); e == nil && snap.Alive && snap.Has(ipc.FlagHooksActive) {
			return "注入成功，联机功能已生效！", nil
		}
	}
	return "注入成功（暂未读到 DLL 状态，若一直如此请检查 hookdll64.dll 版本）", nil
}

// Unload 安全卸载（后台 goroutine 调用）
func (a *App) Unload() (string, error) {
	proc, _ := winx.FindProcess(a.GameNames())
	if proc == nil {
		return "", errors.New("游戏没有在运行")
	}
	if err := winx.Unload(proc.PID, winx.HookDLLName); err != nil {
		if winx.NeedAdmin(err) {
			return "", &errNeedAdmin{err}
		}
		return "", err
	}
	a.reader.Close()
	return "已安全卸载 DLL，游戏恢复原版联机行为", nil
}

// ConfirmUnload UI 线程：卸载前确认
func (a *App) ConfirmUnload() bool {
	st := a.State()
	if st.InGame() {
		return walk.MsgBox(a.mw, "确认卸载",
			"检测到游戏仍在房间或对局中！\n\n此时卸载可能导致游戏卡死或掉线，强烈建议先退回游戏主菜单再卸载。\n\n仍然要卸载吗？",
			walk.MsgBoxIconWarning|walk.MsgBoxYesNo|walk.MsgBoxDefButton2) == walk.DlgCmdYes
	}
	return true
}

// FirewallOK 最近检测到的防火墙规则状态
func (a *App) FirewallOK() bool { return a.fwOK.Load() }

// RefreshFirewall 后台刷新防火墙状态并同步更新服务器页与工具页
func (a *App) RefreshFirewall() {
	go func() {
		ok := winx.FirewallRuleExists()
		a.fwOK.Store(ok)
		a.UI(func() {
			a.host.OnFirewall(ok)
			a.tools.OnFirewall(ok)
		})
	}()
}

// ToggleFirewall 一键放行或恢复防火墙规则（UI 线程调用）
func (a *App) ToggleFirewall(info *InfoBar) {
	if a.fwOK.Load() {
		ok := a.RunOp("恢复防火墙…", func() (string, error) {
			if err := winx.RemoveFirewallRules(); err != nil {
				return "", err
			}
			return "已恢复防火墙（移除放行规则）", nil
		}, func(msg string, err error) {
			if err != nil {
				info.Error("恢复防火墙失败: " + err.Error())
			} else {
				info.OK(msg)
			}
			a.RefreshFirewall()
		})
		if !ok {
			info.Warn("请等待当前操作完成")
		}
		return
	}

	gameExe := ""
	if st := a.State(); st.Proc != nil {
		gameExe = st.Proc.Path
	}
	ok := a.RunOp("放行防火墙…", func() (string, error) {
		if err := winx.AddFirewallRules(gameExe); err != nil {
			return "", err
		}
		msg := "已放行防火墙 UDP 62056、62900-62999"
		if gameExe != "" {
			msg += " 及游戏程序"
		}
		return msg, nil
	}, func(msg string, err error) {
		if err != nil {
			info.Error("放行防火墙失败: " + err.Error())
		} else {
			info.OK(msg)
		}
		a.RefreshFirewall()
	})
	if !ok {
		info.Warn("请等待当前操作完成")
	}
}

func (a *App) maybeAutoInject(st *GameState) {
	s := settings.Get()
	a.autoMu.Lock()
	defer a.autoMu.Unlock()
	if st.Proc == nil {
		return
	}
	pid := st.Proc.PID
	if _, ok := a.firstSeen[pid]; !ok {
		a.firstSeen[pid] = time.Now()
	}
	if !s.AutoInject || st.Injected != InjNo || st.Busy || a.autoTried[pid] {
		return
	}
	if time.Since(a.firstSeen[pid]) < 8*time.Second {
		return
	}
	if m, _ := winx.FindModule(pid, "ws2_32.dll"); m == nil {
		return // 网络模块尚未加载
	}
	a.autoTried[pid] = true
	role := s.AutoInjectRole
	a.UI(func() {
		if role == "client" {
			a.client.AutoInject()
		} else {
			a.host.AutoInject()
		}
	})
}

// ===== 网络信息缓存 =====

// Diag 最近一次网络诊断
func (a *App) Diag() *netx.DiagReport {
	a.netMu.Lock()
	defer a.netMu.Unlock()
	return a.diag
}

// refreshNetwork 后台刷新网络诊断并通知各页
func (a *App) refreshNetwork(force bool) {
	rep := netx.RunDiagnosis(contextBackground(), 3*time.Second)
	a.netMu.Lock()
	a.diag = rep
	a.netMu.Unlock()
	a.UI(func() {
		a.host.OnNetwork(rep)
		a.client.OnNetwork(rep)
		a.tools.OnNetwork(rep)
	})
}

// CopyText 复制到剪贴板（带短重试；绝不透传 walk 原始堆栈）
func CopyText(s string) error {
	for i := 0; i < 6; i++ {
		if err := walk.Clipboard().SetText(s); err == nil {
			return nil
		}
		time.Sleep(20 * time.Millisecond)
	}
	return errors.New("剪贴板被其他程序占用，请稍后重试")
}

// PasteText 从剪贴板读取文本（带短重试；绝不透传 walk 原始堆栈）
func PasteText() (string, error) {
	for i := 0; i < 6; i++ {
		if t, err := walk.Clipboard().Text(); err == nil {
			return t, nil
		}
		time.Sleep(20 * time.Millisecond)
	}
	return "", errors.New("剪贴板不可用或被其他程序占用，请稍后重试")
}
