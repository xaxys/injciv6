package ui

import (
	"fmt"
	"net/netip"
	"strings"
	"sync/atomic"
	"time"

	"injciv6-gui/core/ipc"
	"injciv6-gui/core/netx"
	"injciv6-gui/core/winx"

	"github.com/lxn/walk"
	. "github.com/lxn/walk/declarative"
)

// HostPage 服务器页（原版紧凑风格）
type HostPage struct {
	app  *App
	root *walk.Composite

	addrCombo *walk.ComboBox
	addrs     []netx.LocalAddr

	netField  StatusField
	gameField StatusField
	injField  StatusField
	fwField   StatusField
	opts      optionBoxes
	info      InfoBar

	refreshBtn *walk.PushButton
	fwBtn      *walk.PushButton
	respBtn    *walk.PushButton
	injectBtn  *walk.PushButton
	unloadBtn  *walk.PushButton

	netBusy   atomic.Bool
	respUntil time.Time
}

func formatAddrChoice(a *netx.LocalAddr) string {
	var tag string
	switch a.Kind {
	case netx.KindIPv6:
		switch {
		case a.Recommended:
			tag = "推荐 IPv6"
		case a.Addr.As16()[0]&0xfe == 0xfc && a.VLANName != "":
			tag = a.VLANName + " IPv6"
		case a.Temporary:
			tag = "临时 IPv6"
		default:
			tag = "IPv6"
		}
	case netx.KindIPv4VLAN:
		if a.Recommended {
			tag = "推荐 " + a.VLANName
		} else {
			tag = a.VLANName
		}
	case netx.KindIPv4Public:
		switch {
		case a.External:
			tag = "公网IPv4·需映射"
		case a.Recommended:
			tag = "推荐 公网IPv4"
		default:
			tag = "公网IPv4"
		}
	default:
		if a.Recommended {
			tag = "推荐 局域网"
		} else {
			tag = "局域网"
		}
	}
	return fmt.Sprintf("[%s] %s", tag, a.Addr.String())
}

func newHostPage(app *App) (*HostPage, Widget, func()) {
	p := &HostPage{app: app}
	p.opts = optionBoxes{app: app, role: "host"}
	decl := Composite{
		AssignTo: &p.root,
		Layout:   VBox{MarginsZero: true, Spacing: 6, Alignment: AlignHNearVNear},
		Children: []Widget{
			Label{Text: "本机地址（仅分享使用，做房主无需指定 IP）:", Font: fontNormal()},
			Composite{
				Layout: HBox{MarginsZero: true, Spacing: 6},
				Children: []Widget{
					ComboBox{
						AssignTo:              &p.addrCombo,
						Font:                  fontNormal(),
						StretchFactor:         1,
						MinSize:               Size{Width: 220},
						Model:                 []string{"检测中…"},
						OnCurrentIndexChanged: p.updateAddrTip,
					},
					PushButton{Text: "复制", MinSize: Size{Width: 48}, MaxSize: Size{Width: 56}, OnClicked: p.copyAddr},
					PushButton{Text: "分享码", MinSize: Size{Width: 56}, MaxSize: Size{Width: 64}, OnClicked: p.copyCode, ToolTipText: "复制短分享码（客机直接粘贴即可）"},
					PushButton{AssignTo: &p.refreshBtn, Text: "刷新", MinSize: Size{Width: 48}, MaxSize: Size{Width: 56}, OnClicked: p.refresh},
				},
			},
			VSeparator{},
			Composite{
				Layout: HBox{MarginsZero: true, Spacing: 12},
				Children: []Widget{
					Composite{
						Layout: VBox{MarginsZero: true, Spacing: 6},
						Children: []Widget{
							p.netField.Widget("网络状态: ", "检测中…"),
							p.gameField.Widget("游戏状态: ", "检测中…"),
							p.injField.Widget("注入状态: ", "未注入"),
							Composite{
								Layout:    HBox{MarginsZero: true, Spacing: 6},
								Alignment: AlignHNearVCenter,
								Children: []Widget{
									p.fwField.Widget("防火墙: ", "检测中…"),
									PushButton{AssignTo: &p.fwBtn, Text: "放行", MinSize: Size{Width: 46}, MaxSize: Size{Width: 54}, OnClicked: p.firewall,
										ToolTipText: "一键放行 Windows 防火墙 UDP 62056、62900-62999"},
									PushButton{AssignTo: &p.respBtn, Text: "测通", MinSize: Size{Width: 46}, MaxSize: Size{Width: 54}, OnClicked: p.toggleResponder,
										ToolTipText: "开房前临时应答客机的「测试连接」（120秒或注入时自动关闭）"},
									HSpacer{},
								},
							},
							p.opts.widget(),
						},
					},
					HSpacer{},
					Composite{
						Layout: VBox{MarginsZero: true, Spacing: 6},
						Children: []Widget{
							PushButton{
								AssignTo:  &p.injectBtn,
								Text:      "以服务器模式注入",
								Font:      fontBig(),
								MinSize:   Size{Width: 168, Height: 62},
								OnClicked: p.inject,
							},
							PushButton{
								AssignTo:    &p.unloadBtn,
								Text:        "移除注入",
								Enabled:     false,
								MinSize:     Size{Width: 168, Height: 26},
								OnClicked:   p.unload,
								ToolTipText: "退回游戏主菜单后移除联机 DLL",
							},
						},
					},
				},
			},
			VSpacer{},
			VSeparator{},
			p.info.Widget(),
			HSpacer{},
		},
	}
	init := func() {}
	return p, decl, init
}

// Root 根容器
func (p *HostPage) Root() *walk.Composite { return p.root }

// OnShow 显示时
func (p *HostPage) OnShow() { syncAllOptions() }

func (p *HostPage) selected() *netx.LocalAddr {
	if len(p.addrs) == 0 {
		return nil
	}
	i := p.addrCombo.CurrentIndex()
	if i < 0 || i >= len(p.addrs) {
		return &p.addrs[0]
	}
	return &p.addrs[i]
}

func (p *HostPage) updateAddrTip() {
	if p.addrCombo == nil {
		return
	}
	if a := p.selected(); a != nil {
		p.addrCombo.SetToolTipText(a.Note)
	} else {
		p.addrCombo.SetToolTipText("")
	}
}

func (p *HostPage) copyAddr() {
	a := p.selected()
	if a == nil {
		p.info.Warn("无可用地址")
		return
	}
	if err := CopyText(a.Addr.String()); err != nil {
		p.info.Error("复制失败: " + err.Error())
		return
	}
	if a.Kind == netx.KindIPv4Public && a.External {
		p.info.OK("已复制公网 IPv4: " + a.Addr.String() + "（需 DMZ 或映射 UDP 62056/62900）")
		return
	}
	p.info.OK("已复制地址: " + a.Addr.String())
}

func (p *HostPage) copyCode() {
	a := p.selected()
	if a == nil {
		p.info.Warn("无可用地址")
		return
	}
	code, err := netx.EncodeShareCode(a.Addr)
	if err != nil {
		p.info.Error(err.Error())
		return
	}
	if err := CopyText(code); err != nil {
		p.info.Error("复制失败: " + err.Error())
		return
	}
	if a.Kind == netx.KindIPv4Public && a.External {
		p.info.OK("已复制分享码: " + code + "（公网 IPv4 需 DMZ 或映射 UDP 62056/62900）")
		return
	}
	p.info.OK("已复制分享码: " + code)
}

func (p *HostPage) refresh() {
	if !p.netBusy.CompareAndSwap(false, true) {
		return
	}
	p.refreshBtn.SetEnabled(false)
	p.netField.Set(LvBusy, "检测中…")
	go func() {
		p.app.refreshNetwork(true)
		p.app.RefreshFirewall()
	}()
}

// OnNetwork 网络检测完成
func (p *HostPage) OnNetwork(rep *netx.DiagReport) {
	p.netBusy.Store(false)
	p.refreshBtn.SetEnabled(true)

	prev := ""
	if a := p.selected(); a != nil {
		prev = a.Addr.String()
	}
	p.addrs = rep.LocalAddrs
	items := make([]string, 0, len(p.addrs))
	sel := 0
	for i := range p.addrs {
		items = append(items, formatAddrChoice(&p.addrs[i]))
		if prev != "" && p.addrs[i].Addr.String() == prev {
			sel = i
		} else if prev == "" && p.addrs[i].Recommended {
			sel = i
		}
	}
	if len(items) == 0 {
		items = []string{"无可用地址"}
		sel = 0
	}
	_ = p.addrCombo.SetModel(items)
	_ = p.addrCombo.SetCurrentIndex(sel)
	p.updateAddrTip()

	lv, txt, tip := netSummaryText(rep)
	p.netField.Set(lv, txt)
	p.netField.SetTip(tip)
}

// OnFirewall 防火墙状态刷新（UI 线程）
func (p *HostPage) OnFirewall(ok bool) {
	if ok {
		p.fwField.Set(LvOK, "已放行")
		p.fwField.SetTip("已存在规则: " + winx.FirewallRuleName)
		p.fwBtn.SetText("恢复")
		p.fwBtn.SetToolTipText("移除 injciv6 添加的 Windows 防火墙放行规则")
	} else {
		p.fwField.Set(LvWarn, "未放行")
		p.fwField.SetTip("建议放行 UDP 62056、62900-62999（IPv6 还需检查光猫防火墙）")
		p.fwBtn.SetText("放行")
		p.fwBtn.SetToolTipText("一键放行 Windows 防火墙 UDP 62056、62900-62999")
	}
}

func (p *HostPage) firewall() {
	p.app.ToggleFirewall(&p.info)
}

func (p *HostPage) toggleResponder() {
	r := &p.app.responder
	if r.Running() {
		r.Stop()
		p.respUntil = time.Time{}
		p.respBtn.SetText("测通")
		p.info.Info("已关闭测通应答")
		return
	}
	st := p.app.State()
	if st.IsInjected() && roleOf(st) == "host" {
		p.info.Info("已注入服务器模式，DLL 会自动应答客机测通")
		return
	}
	r.OnHit = func(from netip.AddrPort) {
		p.app.UI(func() {
			p.info.OK("收到测通请求: " + from.String())
		})
	}
	_, failed, err := r.Start()
	if err != nil {
		p.info.Error("开启失败: " + err.Error())
		return
	}
	p.respUntil = time.Now().Add(120 * time.Second)
	p.respBtn.SetText("停测")
	msg := "测通应答已开启（120秒或注入时自动关闭）"
	if len(failed) > 0 {
		msg += "，部分端口失败: " + strings.Join(failed, "; ")
	}
	p.info.OK(msg)
	go func() {
		for {
			time.Sleep(time.Second)
			done := false
			p.app.UI(func() {
				if !r.Running() {
					done = true
					p.respBtn.SetText("测通")
					return
				}
				if time.Until(p.respUntil) <= 0 {
					r.Stop()
					done = true
					p.respBtn.SetText("测通")
					p.info.Info("测通应答已自动关闭")
				}
			})
			if done {
				return
			}
		}
	}()
}

func (p *HostPage) inject() {
	ok := p.app.RunOp("注入中…", func() (string, error) {
		return p.app.ApplyConfig(func(cfg *ipc.Config) {
			cfg.Role = "host"
			cfg.Mode = "auto"
			cfg.HostAddress = ""
			cfg.VlanBroadcastFanout = false
		}, true)
	}, func(msg string, err error) {
		if err != nil {
			p.info.Error(err.Error())
			return
		}
		p.info.OK(msg)
		if p.app.responder.Running() {
			p.app.responder.Stop()
		}
		p.respBtn.SetText("测通")
	})
	if !ok {
		p.info.Warn("请等待当前操作完成")
		return
	}
	p.injectBtn.SetEnabled(false)
}

// AutoInject 自动注入
func (p *HostPage) AutoInject() {
	p.info.Info("自动以服务器模式注入…")
	p.inject()
}

func (p *HostPage) unload() {
	if !p.app.ConfirmUnload() {
		return
	}
	if !p.app.RunOp("卸载中…", p.app.Unload, func(msg string, err error) {
		if err != nil {
			p.info.Error("卸载失败: " + err.Error())
			return
		}
		p.info.OK(msg)
	}) {
		p.info.Warn("请等待当前操作完成")
	}
}

// OnState 状态刷新
func (p *HostPage) OnState(st *GameState) {
	lv, text, tip := gameStatusText(st)
	p.gameField.Set(lv, text)
	p.gameField.SetTip(tip)
	lv, text, tip = injectStatusText(st)
	p.injField.Set(lv, text)
	p.injField.SetTip(tip)

	role := roleOf(st)
	injected := st.IsInjected()
	switch {
	case st.Busy:
		p.injectBtn.SetText(st.BusyText)
	case injected && role == "client":
		p.injectBtn.SetText("切换为服务器")
	case injected:
		p.injectBtn.SetText("更新配置")
	default:
		p.injectBtn.SetText("以服务器模式注入")
	}
	p.injectBtn.SetEnabled(!st.Busy)
	p.unloadBtn.SetEnabled(!st.Busy && st.Running() && (injected || st.Injected == InjYes))
	p.fwBtn.SetEnabled(!st.Busy)
	p.respBtn.SetEnabled(!(injected && role == "host") || p.app.responder.Running())
}
