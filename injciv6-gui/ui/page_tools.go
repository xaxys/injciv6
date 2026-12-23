package ui

import (
	"bufio"
	"fmt"
	"os"
	"path/filepath"
	"sort"
	"strconv"
	"strings"
	"sync/atomic"
	"time"

	"injciv6-gui/core/ipc"
	"injciv6-gui/core/netx"
	"injciv6-gui/core/settings"
	"injciv6-gui/core/winx"

	"github.com/lxn/walk"
	. "github.com/lxn/walk/declarative"
)

const shortTips = `联机注意事项：
1. 双方游戏版本、DLC、模组须完全一致；重同步频繁时先关闭冷门模组与动画。
2. IPv6 房主请放行 Windows 防火墙，并在光猫后台关闭/调低 IPv6 防火墙。
3. 有公网 IPv4 的房主在路由器设 DMZ 或映射 UDP 62056、62900 后，可同时兼容无 IPv6 与有 IPv6 的朋友。
4. Tailscale 不支持广播搜房，客机请直接填写房主的 100.x.x.x 地址。
5. 多人网络不稳时可关闭「P2P 直连」改走全员房主中继；热点丢大包可开 MTU 1200。
6. 卸载 DLL 前请先退回游戏主菜单。`

// ToolsPage 紧凑工具页（3 Tab）
type ToolsPage struct {
	app  *App
	root *walk.Composite

	diagBtn    *walk.PushButton
	fwBtn      *walk.PushButton
	fV6, fV4   StatusField
	fDNS, fVL  StatusField
	fFW        StatusField
	diagDetail *walk.TextEdit

	logEdit    *walk.TextEdit
	logErrLbl  *walk.Label
	codeEdit   *walk.LineEdit
	codeResult *walk.Label

	procEdit *walk.LineEdit
	mtuCB    *walk.CheckBox
	logLevel *walk.ComboBox

	info     InfoBar
	diagBusy atomic.Bool
}

func newToolsPage(app *App) (*ToolsPage, Widget, func()) {
	p := &ToolsPage{app: app}
	s := settings.Get()
	logLevels := []string{"off", "error", "info", "debug"}
	lvIdx := 2
	for i, l := range logLevels {
		if l == s.LogLevel {
			lvIdx = i
		}
	}
	decl := Composite{
		AssignTo: &p.root,
		Layout:   VBox{MarginsZero: true, Spacing: 6, Alignment: AlignHNearVNear},
		Children: []Widget{
			TabWidget{
				Font:          fontNormal(),
				StretchFactor: 1,
				MinSize:       Size{Width: 520, Height: 180},
				Pages: []TabPage{
					{
						Title:  "网络与文件",
						Layout: VBox{Margins: Margins{Left: 6, Top: 6, Right: 6, Bottom: 6}, Spacing: 6},
						Children: []Widget{
							Composite{
								Layout: HBox{MarginsZero: true, Spacing: 5},
								Children: []Widget{
									PushButton{AssignTo: &p.diagBtn, Text: "网络检测", MaxSize: Size{Width: 74}, OnClicked: p.runDiag},
									PushButton{AssignTo: &p.fwBtn, Text: "放行防火墙", MinSize: Size{Width: 84}, MaxSize: Size{Width: 88}, OnClicked: func() { p.app.ToggleFirewall(&p.info) }},
									PushButton{Text: "打开配置", MaxSize: Size{Width: 74}, OnClicked: p.openConfig},
									PushButton{Text: "打开日志", MaxSize: Size{Width: 74}, OnClicked: p.openLog},
									PushButton{Text: "游戏目录", MaxSize: Size{Width: 74}, OnClicked: p.openGameDir},
									PushButton{Text: "管理员重启", MaxSize: Size{Width: 84}, OnClicked: func() { p.app.RestartElevated() }},
									HSpacer{},
								},
							},
							Composite{
								Layout: Grid{Columns: 3, Spacing: 6, MarginsZero: true},
								Children: []Widget{
									p.fV6.Widget("IPv6: ", "检测中…"),
									p.fV4.Widget("IPv4: ", "检测中…"),
									p.fDNS.Widget("DNSv6: ", "检测中…"),
									p.fVL.Widget("虚拟网: ", "检测中…"),
									p.fFW.Widget("防火墙: ", "检测中…"),
									HSpacer{},
								},
							},
							TextEdit{
								AssignTo:      &p.diagDetail,
								ReadOnly:      true,
								VScroll:       true,
								StretchFactor: 1,
								Font:          Font{Family: "Consolas", PointSize: 9},
							},
						},
					},
					{
						Title:  "日志",
						Layout: VBox{Margins: Margins{Left: 6, Top: 6, Right: 6, Bottom: 6}, Spacing: 6},
						Children: []Widget{
							Composite{
								Layout: HBox{MarginsZero: true, Spacing: 6},
								Children: []Widget{
									PushButton{Text: "刷新", MinSize: Size{Width: 46}, MaxSize: Size{Width: 52}, OnClicked: p.loadLog},
									PushButton{Text: "复制", MinSize: Size{Width: 46}, MaxSize: Size{Width: 52}, OnClicked: p.copyLog},
									Label{Text: "错误码:"},
									LineEdit{AssignTo: &p.codeEdit, MaxSize: Size{Width: 64}, CueBanner: "10054", OnTextChanged: p.lookupCode},
									Label{AssignTo: &p.codeResult, Text: "输入数字速查 (如 10054/10049/5)", MaxSize: Size{Height: 20}, EllipsisMode: EllipsisEnd, TextColor: ColorSubText},
									HSpacer{},
								},
							},
							TextEdit{
								AssignTo:      &p.logEdit,
								ReadOnly:      true,
								VScroll:       true,
								HScroll:       true,
								StretchFactor: 1,
								Font:          Font{Family: "Consolas", PointSize: 9},
							},
							Label{AssignTo: &p.logErrLbl, Text: "　", MinSize: Size{Height: 18}, MaxSize: Size{Height: 20}, EllipsisMode: EllipsisEnd, Font: fontNormal(), TextColor: ColorSubText},
						},
					},
					{
						Title:  "设置",
						Layout: VBox{Margins: Margins{Left: 6, Top: 6, Right: 6, Bottom: 6}, Spacing: 8},
						Children: []Widget{
							Composite{
								Layout: HBox{MarginsZero: true, Spacing: 6},
								Children: []Widget{
									Label{Text: "自定义进程:"},
									LineEdit{AssignTo: &p.procEdit, Text: strings.Join(s.CustomProcesses, ", "), CueBanner: "留空默认识别 DX12 / DX11"},
									PushButton{Text: "选择", MinSize: Size{Width: 46}, MaxSize: Size{Width: 52}, OnClicked: p.chooseExe},
									PushButton{Text: "保存", MinSize: Size{Width: 46}, MaxSize: Size{Width: 52}, OnClicked: p.saveProc},
								},
							},
							Composite{
								Layout: HBox{MarginsZero: true, Spacing: 14},
								Children: []Widget{
									CheckBox{AssignTo: &p.mtuCB, Text: "MTU 1200（小包模式）", Checked: s.MtuClamp1200, OnCheckedChanged: p.saveAdvanced,
										ToolTipText: "手机热点或隧道丢大包时开启"},
									Label{Text: "日志级别:"},
									ComboBox{AssignTo: &p.logLevel, Model: logLevels, CurrentIndex: lvIdx, OnCurrentIndexChanged: p.saveAdvanced, MaxSize: Size{Width: 88}},
									HSpacer{},
								},
							},
							VSeparator{},
							TextEdit{
								ReadOnly:      true,
								VScroll:       true,
								StretchFactor: 1,
								Font:          fontNormal(),
								Text:          strings.ReplaceAll(shortTips, "\n", "\r\n"),
							},
						},
					},
				},
			},
			VSeparator{},
			p.info.Widget(),
			HSpacer{},
		},
	}
	init := func() {}
	return p, decl, init
}

// Root 根容器
func (p *ToolsPage) Root() *walk.Composite { return p.root }

// OnShow 显示时
func (p *ToolsPage) OnShow() { p.loadLog() }

// OnState 状态刷新
func (p *ToolsPage) OnState(st *GameState) {
	if p.fwBtn != nil {
		p.fwBtn.SetEnabled(!st.Busy)
	}
}

// OnFirewall 防火墙状态刷新（UI 线程）
func (p *ToolsPage) OnFirewall(ok bool) {
	if ok {
		p.fFW.Set(LvOK, "已放行")
		p.fwBtn.SetText("恢复防火墙")
		p.fwBtn.SetToolTipText("移除 injciv6 添加的 Windows 防火墙放行规则")
	} else {
		p.fFW.Set(LvWarn, "未放行")
		p.fwBtn.SetText("放行防火墙")
		p.fwBtn.SetToolTipText("一键放行 Windows 防火墙 UDP 62056、62900-62999")
	}
}

func (p *ToolsPage) runDiag() {
	if !p.diagBusy.CompareAndSwap(false, true) {
		return
	}
	p.diagBtn.SetEnabled(false)
	p.diagBtn.SetText("检测中…")
	p.fV6.Set(LvBusy, "检测中…")
	p.fV4.Set(LvBusy, "检测中…")
	go func() {
		p.app.refreshNetwork(true)
		p.app.RefreshFirewall()
	}()
}

// OnNetwork 网络检测完成
func (p *ToolsPage) OnNetwork(rep *netx.DiagReport) {
	p.diagBusy.Store(false)
	p.diagBtn.SetEnabled(true)
	p.diagBtn.SetText("网络检测")

	hasV6 := len(rep.LocalV6) > 0
	switch {
	case hasV6 && rep.IPv6.OK:
		p.fV6.Set(LvOK, "正常")
	case hasV6:
		p.fV6.Set(LvWarn, "外网未通")
	default:
		p.fV6.Set(LvBad, "无")
	}
	if rep.IPv4.OK {
		if rep.IPv4NAT {
			p.fV4.Set(LvOK, "正常 (NAT)")
		} else {
			p.fV4.Set(LvOK, "正常")
		}
	} else {
		p.fV4.Set(LvWarn, "外网未通")
	}
	if rep.DNSv6 {
		p.fDNS.Set(LvOK, "正常")
	} else {
		p.fDNS.Set(LvWarn, "失败")
	}
	var vlans []string
	for _, a := range rep.Adapters {
		if a.Up && a.IsVLAN && len(a.IPv4) > 0 {
			vlans = append(vlans, a.VLANName+" "+a.IPv4[0])
		}
	}
	if len(vlans) > 0 {
		p.fVL.Set(LvOK, vlans[0])
		p.fVL.SetTip(strings.Join(vlans, "\r\n"))
	} else {
		p.fVL.Set(LvUnknown, "无")
	}

	var sb strings.Builder
	sb.WriteString(fmt.Sprintf("检测完成 (%s · %.1fs)\r\n", time.Now().Format("15:04:05"), rep.Elapsed.Seconds()))
	if hasV6 {
		sb.WriteString("本地公网 IPv6: " + strings.Join(rep.LocalV6, ", ") + "\r\n")
	}
	if rep.IPv4.Public != "" {
		if rep.IPv4NAT {
			sb.WriteString("出口公网 IPv4: " + rep.IPv4.Public + " (NAT 后，有公网宽带可设 DMZ 或映射 UDP 62056/62900)\r\n")
		} else {
			sb.WriteString("公网 IPv4: " + rep.IPv4.Public + " (本机直连)\r\n")
		}
	}
	if !p.app.FirewallOK() {
		sb.WriteString("提示: 房主建议点击「放行防火墙」并检查光猫 IPv6 防火墙\r\n")
	}
	sb.WriteString("\r\n活跃网卡:\r\n")
	for _, a := range rep.Adapters {
		if !a.Up {
			continue
		}
		tag := ""
		if a.IsVLAN {
			tag = " [" + a.VLANName + "]"
		}
		sb.WriteString(fmt.Sprintf("- %s%s\r\n", a.Name, tag))
		for _, ip := range a.IPv4 {
			sb.WriteString("  v4: " + ip + "\r\n")
		}
		for _, ip := range a.IPv6 {
			sb.WriteString("  v6: " + ip + "\r\n")
		}
	}
	p.diagDetail.SetText(sb.String())
}

func (p *ToolsPage) gameDir() string {
	if st := p.app.State(); st != nil && st.Proc != nil {
		return st.Proc.Dir()
	}
	return ""
}

func (p *ToolsPage) logPath() string {
	st := p.app.State()
	if st != nil && st.Snap != nil && st.Snap.LogPath != "" {
		return st.Snap.LogPath
	}
	if d := p.gameDir(); d != "" {
		return ipc.LogPath(d)
	}
	return ""
}

func tailFile(path string, maxLines int) (string, error) {
	f, err := os.Open(path)
	if err != nil {
		return "", err
	}
	defer f.Close()
	st, err := f.Stat()
	if err != nil {
		return "", err
	}
	const maxBytes = 256 * 1024
	if st.Size() > maxBytes {
		_, _ = f.Seek(st.Size()-maxBytes, 0)
	}
	var lines []string
	sc := bufio.NewScanner(f)
	sc.Buffer(make([]byte, 64*1024), 1024*1024)
	for sc.Scan() {
		lines = append(lines, sc.Text())
		if len(lines) > maxLines*2 {
			lines = lines[len(lines)-maxLines:]
		}
	}
	if len(lines) > maxLines {
		lines = lines[len(lines)-maxLines:]
	}
	return strings.Join(lines, "\r\n"), nil
}

func (p *ToolsPage) loadLog() {
	path := p.logPath()
	var text string
	if path != "" {
		if t, err := tailFile(path, 200); err == nil {
			text = t
		}
	}
	if text == "" {
		if st := p.app.State(); st != nil && st.Snap != nil && len(st.Snap.Log) > 0 {
			text = strings.Join(st.Snap.Log, "\r\n")
		}
	}
	p.logEdit.SetText(text)
	if n := len(text); n > 0 {
		p.logEdit.SetTextSelection(n, n)
		p.logEdit.ScrollToCaret()
	}
	found := netx.ScanLogErrors(text)
	if len(found) == 0 {
		if text == "" {
			p.logErrLbl.SetTextColor(ColorSubText)
			p.logErrLbl.SetText("暂无日志（注入后生成）")
		} else {
			p.logErrLbl.SetTextColor(ColorGreen)
			p.logErrLbl.SetText("日志未检出已知错误")
		}
		p.logErrLbl.Invalidate()
		return
	}
	var codes []int
	for c := range found {
		codes = append(codes, c)
	}
	sort.Ints(codes)
	var parts []string
	for _, c := range codes {
		e, _ := netx.LookupError(c)
		parts = append(parts, fmt.Sprintf("%d(%s ×%d)", c, e.Meaning, found[c]))
	}
	p.logErrLbl.SetTextColor(ColorOrange)
	p.logErrLbl.SetText("检出错误: " + strings.Join(parts, "; "))
	p.logErrLbl.Invalidate()
}

func (p *ToolsPage) copyLog() {
	t := p.logEdit.Text()
	if strings.TrimSpace(t) == "" {
		p.info.Warn("无日志可复制")
		return
	}
	if err := CopyText(t); err != nil {
		p.info.Error("复制失败: " + err.Error())
		return
	}
	p.info.OK("已复制日志")
}

func (p *ToolsPage) openLog() {
	path := p.logPath()
	if path == "" {
		p.info.Warn("请先启动游戏")
		return
	}
	if _, err := os.Stat(path); err != nil {
		p.info.Warn("日志文件不存在")
		return
	}
	if err := winx.OpenPath(path); err != nil {
		p.info.Error("打开失败: " + err.Error())
	}
}

func (p *ToolsPage) openConfig() {
	d := p.gameDir()
	if d == "" {
		p.info.Warn("请先启动游戏")
		return
	}
	path := ipc.ConfigPath(d)
	if _, err := os.Stat(path); err != nil {
		p.info.Warn("配置文件不存在")
		return
	}
	if err := winx.OpenPath(path); err != nil {
		_ = winx.SelectInExplorer(path)
	}
}

func (p *ToolsPage) openGameDir() {
	d := p.gameDir()
	if d == "" {
		p.info.Warn("请先启动游戏")
		return
	}
	_ = winx.OpenPath(d)
}

func (p *ToolsPage) lookupCode() {
	t := strings.TrimSpace(p.codeEdit.Text())
	if t == "" {
		p.codeResult.SetText("输入数字速查 (如 10054/10049/5)")
		p.codeResult.SetToolTipText("")
		return
	}
	n, err := strconv.Atoi(t)
	if err != nil {
		p.codeResult.SetText("请输入数字错误码")
		return
	}
	full := netx.TranslateCode(n)
	p.codeResult.SetText(singleLine(full))
	p.codeResult.SetToolTipText(full)
}

func (p *ToolsPage) chooseExe() {
	dlg := walk.FileDialog{Title: "选择游戏程序", Filter: "程序 (*.exe)|*.exe"}
	if ok, _ := dlg.ShowOpen(p.app.mw); !ok {
		return
	}
	name := filepath.Base(dlg.FilePath)
	cur := strings.TrimSpace(p.procEdit.Text())
	if cur == "" {
		p.procEdit.SetText(name)
	} else if !strings.Contains(strings.ToLower(cur), strings.ToLower(name)) {
		p.procEdit.SetText(cur + ", " + name)
	}
	p.saveProc()
}

func (p *ToolsPage) saveProc() {
	var list []string
	for _, s := range strings.FieldsFunc(p.procEdit.Text(), func(r rune) bool { return r == ',' || r == '，' || r == ';' }) {
		s = strings.TrimSpace(s)
		if s != "" {
			list = append(list, s)
		}
	}
	settings.Update(func(s *settings.Settings) { s.CustomProcesses = list })
	p.app.Kick()
	if len(list) == 0 {
		p.info.OK("已恢复默认进程")
	} else {
		p.info.OK("已保存进程: " + strings.Join(list, ", "))
	}
}

func (p *ToolsPage) saveAdvanced() {
	if p.mtuCB == nil || p.logLevel == nil {
		return
	}
	mtu := p.mtuCB.Checked()
	lv := p.logLevel.Text()
	settings.Update(func(s *settings.Settings) {
		s.MtuClamp1200 = mtu
		if lv != "" {
			s.LogLevel = lv
		}
	})
	p.info.OK("已保存设置，点击注入/更新配置生效")
}
