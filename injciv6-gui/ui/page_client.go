package ui

import (
	"context"
	"fmt"
	"strings"
	"sync/atomic"
	"time"

	"injciv6-gui/core/ipc"
	"injciv6-gui/core/netx"
	"injciv6-gui/core/settings"

	"github.com/lxn/walk"
	. "github.com/lxn/walk/declarative"
)

// ClientPage 客户端页（原版紧凑风格）
type ClientPage struct {
	app  *App
	root *walk.Composite

	vlanCB      *walk.CheckBox
	addrEdit    *walk.LineEdit
	pasteBtn    *walk.PushButton
	probeBtn    *walk.PushButton
	resultLabel *walk.Label

	netField  StatusField
	gameField StatusField
	injField  StatusField
	opts      optionBoxes
	injectBtn *walk.PushButton
	unloadBtn *walk.PushButton
	info      InfoBar

	parsed     *netx.HostInput
	parseErr   error
	probing    atomic.Bool
	probedHost string
	probeMsg   string
	probeTip   string
	probeColor walk.Color
	hasVLAN    bool
	hasV6      bool
}

func newClientPage(app *App) (*ClientPage, Widget, func()) {
	p := &ClientPage{app: app}
	p.opts = optionBoxes{app: app, role: "client"}
	s := settings.Get()
	decl := Composite{
		AssignTo: &p.root,
		Layout:   VBox{MarginsZero: true, Spacing: 6, Alignment: AlignHNearVNear},
		Children: []Widget{
			Composite{
				Layout: HBox{MarginsZero: true, Spacing: 8},
				Children: []Widget{
					Label{Text: "服务器地址:", Font: fontNormal()},
					HSpacer{},
					CheckBox{
						AssignTo:         &p.vlanCB,
						Text:             "虚拟局域网自动搜索",
						Checked:          s.ClientVLANSearch,
						OnCheckedChanged: p.modeChanged,
						ToolTipText:      "多网卡广播修复（ZeroTier/皎月连/OpenVPN 等免填地址；Tailscale 不支持广播需直填地址）",
					},
				},
			},
			Composite{
				Layout: HBox{MarginsZero: true, Spacing: 6},
				Children: []Widget{
					LineEdit{
						AssignTo:      &p.addrEdit,
						Font:          fontNormal(),
						StretchFactor: 1,
						Text:          s.ClientHostInput,
						CueBanner:     "IPv6 / IPv4 / 域名 / 分享码",
						OnTextChanged: p.addrChanged,
					},
					PushButton{AssignTo: &p.pasteBtn, Text: "粘贴", MinSize: Size{Width: 48}, MaxSize: Size{Width: 56}, OnClicked: p.paste},
					PushButton{AssignTo: &p.probeBtn, Text: "测试连接", MinSize: Size{Width: 72}, MaxSize: Size{Width: 80}, OnClicked: p.probe,
						ToolTipText: "探测房主 62056/62900 端口是否可达"},
				},
			},
			Label{AssignTo: &p.resultLabel, Text: "　", MinSize: Size{Height: 18}, MaxSize: Size{Height: 20}, EllipsisMode: EllipsisEnd, Font: fontNormal(), TextColor: ColorSubText},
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
							p.opts.widget(),
						},
					},
					HSpacer{},
					Composite{
						Layout: VBox{MarginsZero: true, Spacing: 6},
						Children: []Widget{
							PushButton{
								AssignTo:  &p.injectBtn,
								Text:      "以客户端模式注入",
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
	init := func() {
		p.modeChanged()
		p.addrChanged()
	}
	return p, decl, init
}

// Root 根容器
func (p *ClientPage) Root() *walk.Composite { return p.root }

// OnShow 显示时
func (p *ClientPage) OnShow() { syncAllOptions() }

func (p *ClientPage) vlanMode() bool { return p.vlanCB != nil && p.vlanCB.Checked() }

func (p *ClientPage) modeChanged() {
	if p.addrEdit == nil {
		return
	}
	v := p.vlanMode()
	settings.Update(func(s *settings.Settings) { s.ClientVLANSearch = v })
	p.addrEdit.SetEnabled(!v)
	p.pasteBtn.SetEnabled(!v)
	p.probeBtn.SetEnabled(!v && !p.probing.Load())
	p.updateResult()
}

func (p *ClientPage) paste() {
	t, err := PasteText()
	if err != nil {
		p.info.Error(err.Error())
		return
	}
	if strings.TrimSpace(t) == "" {
		p.info.Warn("剪贴板为空")
		return
	}
	p.addrEdit.SetText(strings.TrimSpace(t))
	p.addrEdit.SetFocus()
}

func (p *ClientPage) addrChanged() {
	text := p.addrEdit.Text()
	p.parsed, p.parseErr = netx.ParseHostInput(text)
	if p.parsed == nil || p.parsed.Host != p.probedHost {
		p.probeMsg = ""
		p.probeTip = ""
	}
	settings.Update(func(s *settings.Settings) { s.ClientHostInput = text })
	p.updateResult()
}

func (p *ClientPage) updateResult() {
	if p.resultLabel == nil {
		return
	}
	setRes := func(c walk.Color, msg, tip string) {
		p.resultLabel.SetTextColor(c)
		p.resultLabel.SetText(singleLine(msg))
		p.resultLabel.SetToolTipText(tip)
		p.resultLabel.Invalidate()
	}
	if p.vlanMode() {
		if p.hasVLAN {
			setRes(ColorGreen, "虚拟局域网广播模式（无需填地址）", "将游戏广播扇出到全部活跃虚网网卡")
		} else {
			setRes(ColorOrange, "虚拟局域网广播模式（未检测到虚网网卡）", "请先连接 ZeroTier / 皎月连 / OpenVPN 等")
		}
		return
	}
	if p.probeMsg != "" {
		setRes(p.probeColor, p.probeMsg, p.probeTip)
		return
	}
	raw := strings.TrimSpace(p.addrEdit.Text())
	switch {
	case raw == "":
		p.addrEdit.SetTextColor(ColorText)
		setRes(ColorSubText, " ", "")
	case p.parseErr != nil:
		p.addrEdit.SetTextColor(ColorRed)
		setRes(ColorRed, "✖ "+p.parseErr.Error(), p.parseErr.Error())
	default:
		p.addrEdit.SetTextColor(ColorText)
		msg := fmt.Sprintf("%s: %s", p.parsed.Kind.String(), p.parsed.Host)
		c := ColorGreen
		if p.parsed.Kind == netx.KindIPv6 && !p.hasV6 && p.app.Diag() != nil {
			msg += "（本机无公网 IPv6）"
			c = ColorOrange
		}
		setRes(c, msg, p.parsed.Desc)
	}
}

// OnNetwork 网络检测完成
func (p *ClientPage) OnNetwork(rep *netx.DiagReport) {
	p.hasV6 = len(rep.LocalV6) > 0
	p.hasVLAN = false
	for _, a := range rep.Adapters {
		if a.Up && a.IsVLAN && len(a.IPv4) > 0 {
			p.hasVLAN = true
		}
	}
	lv, txt, tip := netSummaryText(rep)
	p.netField.Set(lv, txt)
	p.netField.SetTip(tip)
	p.updateResult()
}

func (p *ClientPage) probe() {
	if p.vlanMode() {
		return
	}
	if p.parsed == nil {
		if p.parseErr != nil {
			p.info.Error(p.parseErr.Error())
		}
		p.addrEdit.SetFocus()
		return
	}
	if !p.probing.CompareAndSwap(false, true) {
		return
	}
	in := *p.parsed
	p.probeBtn.SetEnabled(false)
	p.probeBtn.SetText("测试中…")
	p.probeColor = ColorBlue
	p.probeMsg = "正在测试 " + in.Host + " …"
	p.probeTip = ""
	p.updateResult()
	go func() {
		ctx, cancel := context.WithTimeout(context.Background(), 4*time.Second)
		defer cancel()
		rep := netx.ProbeHost(ctx, &in, 2500*time.Millisecond)
		p.app.UI(func() {
			p.probing.Store(false)
			p.probeBtn.SetText("测试连接")
			p.probeBtn.SetEnabled(!p.vlanMode())
			p.probedHost = in.Host
			switch rep.Best {
			case netx.ProbeOK:
				p.probeColor = ColorGreen
				rtt := rep.BestRTT.Milliseconds()
				if rep.BestResp.ResponderKind == netx.ResponderDLL && rep.BestResp.LobbyActive {
					p.probeMsg = fmt.Sprintf("✔ 连接正常 (%d ms · 房主已开房 %d人)", rtt, rep.BestResp.PeerCount)
				} else if rep.BestResp.ResponderKind == netx.ResponderDLL {
					p.probeMsg = fmt.Sprintf("✔ 连接正常 (%d ms · 房主待开房)", rtt)
				} else {
					p.probeMsg = fmt.Sprintf("✔ 连接正常 (%d ms · 房主助手在线)", rtt)
				}
				settings.AddRecentHost(in.Host)
			case netx.ProbeConnReset:
				p.probeColor = ColorOrange
				p.probeMsg = "⚠ 房主在线但端口未监听（未开房/未注入）"
			case netx.ProbeTimeout:
				p.probeColor = ColorRed
				p.probeMsg = "✖ 无回应（防火墙/光猫拦截或地址错误）"
			case netx.ProbeNoRoute:
				p.probeColor = ColorRed
				p.probeMsg = "✖ 本机无路由（本机不支持 IPv6 或未连虚网）"
			case netx.ProbeResolveFail:
				p.probeColor = ColorRed
				p.probeMsg = "✖ 域名解析失败"
			default:
				p.probeColor = ColorRed
				p.probeMsg = "✖ 测试失败"
			}
			p.probeTip = rep.Title + "\r\n" + rep.Detail
			p.updateResult()
		})
	}()
}

func (p *ClientPage) inject() {
	vlan := p.vlanMode()
	var in netx.HostInput
	if !vlan {
		if p.parsed == nil {
			msg := "请先输入服务器地址"
			if p.parseErr != nil && strings.TrimSpace(p.addrEdit.Text()) != "" {
				msg = p.parseErr.Error()
			}
			p.info.Error(msg)
			p.addrEdit.SetFocus()
			return
		}
		in = *p.parsed
	}
	ok := p.app.RunOp("注入中…", func() (string, error) {
		return p.app.ApplyConfig(func(cfg *ipc.Config) {
			cfg.Role = "client"
			if vlan {
				cfg.Mode = "vlan_broadcast"
				cfg.HostAddress = ""
				cfg.VlanBroadcastFanout = true
				return
			}
			cfg.HostAddress = in.Host
			cfg.HostPort = in.Port
			cfg.VlanBroadcastFanout = false
			switch in.Kind {
			case netx.KindIPv6:
				cfg.Mode = "ipv6"
			case netx.KindDomain:
				cfg.Mode = "auto"
			default:
				cfg.Mode = "ipv4"
			}
		}, true)
	}, func(msg string, err error) {
		if err != nil {
			p.info.Error(err.Error())
			return
		}
		p.info.OK(msg)
		if !vlan {
			settings.AddRecentHost(in.Host)
		}
	})
	if !ok {
		p.info.Warn("请等待当前操作完成")
		return
	}
	p.injectBtn.SetEnabled(false)
}

// AutoInject 自动注入
func (p *ClientPage) AutoInject() {
	if !p.vlanMode() && p.parsed == nil {
		p.info.Warn("未填写服务器地址，无法自动注入")
		return
	}
	p.info.Info("自动以客户端模式注入…")
	p.inject()
}

func (p *ClientPage) unload() {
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
func (p *ClientPage) OnState(st *GameState) {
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
	case injected && role == "host":
		p.injectBtn.SetText("切换为客户端")
	case injected:
		p.injectBtn.SetText("更新房主地址")
	default:
		p.injectBtn.SetText("以客户端模式注入")
	}
	p.injectBtn.SetEnabled(!st.Busy)
	p.unloadBtn.SetEnabled(!st.Busy && st.Running() && (injected || st.Injected == InjYes))
}
