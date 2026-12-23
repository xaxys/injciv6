package ui

import (
	"fmt"
	"math"
	"strings"

	"injciv6-gui/core/ipc"
	"injciv6-gui/core/netx"

	"github.com/lxn/walk"
	. "github.com/lxn/walk/declarative"
)

// peerModel 紧凑玩家表
type peerModel struct {
	walk.TableModelBase
	items []ipc.Peer
}

func (m *peerModel) RowCount() int { return len(m.items) }

func linkName(t int) string {
	switch t {
	case ipc.LinkP2P:
		return "P2P直连"
	case ipc.LinkRelay:
		return "房主中继"
	case ipc.LinkHostDirect:
		return "直连房主"
	case ipc.LinkNative:
		return "原版"
	}
	return "—"
}

func peerStateName(s int) string {
	switch s {
	case ipc.PeerConnecting:
		return "连中"
	case ipc.PeerConnected:
		return "在线"
	case ipc.PeerTimeout:
		return "超时"
	}
	return "—"
}

func (m *peerModel) Value(row, col int) interface{} {
	if row < 0 || row >= len(m.items) {
		return ""
	}
	p := &m.items[row]
	switch col {
	case 0:
		if p.IsHost {
			return "房主"
		}
		return "客机"
	case 1:
		if p.VIP.IsValid() {
			return p.VIP.String()
		}
		return "—"
	case 2:
		return p.RealAddr
	case 3:
		return linkName(p.LinkType)
	case 4:
		return peerStateName(p.State)
	case 5:
		if p.RTT < 0 {
			return "—"
		}
		return fmt.Sprintf("%dms", p.RTT)
	case 6:
		return fmt.Sprintf("%d/%d", p.TxPackets, p.RxPackets)
	}
	return ""
}

func humanBytes(n uint64) string {
	switch {
	case n >= 1<<30:
		return fmt.Sprintf("%.1fG", float64(n)/(1<<30))
	case n >= 1<<20:
		return fmt.Sprintf("%.1fM", float64(n)/(1<<20))
	case n >= 1<<10:
		return fmt.Sprintf("%.1fK", float64(n)/(1<<10))
	}
	return fmt.Sprintf("%dB", n)
}

// StatusPage 紧凑状态页
type StatusPage struct {
	app  *App
	root *walk.Composite

	fRole, fLocalVIP, fHostVIP, fPatch StatusField
	fMode, fTraffic, fRelay, fErr      StatusField

	peerTable    *walk.TableView
	peerModel    *peerModel
	topo         *walk.CustomWidget
	topoFont     *walk.Font
	topoBoldFont *walk.Font
	summary      *walk.Label

	snap *ipc.Snapshot
	st   *GameState
}

func newStatusPage(app *App) (*StatusPage, Widget, func()) {
	p := &StatusPage{app: app, peerModel: &peerModel{}}
	decl := Composite{
		AssignTo: &p.root,
		Layout:   VBox{MarginsZero: true, Spacing: 6, Alignment: AlignHNearVNear},
		Children: []Widget{
			Composite{
				Layout: Grid{Columns: 4, Spacing: 6, MarginsZero: true},
				Children: []Widget{
					p.fRole.Widget("角色: ", "—"),
					p.fLocalVIP.Widget("本机VIP: ", "—"),
					p.fHostVIP.Widget("房主VIP: ", "—"),
					p.fPatch.Widget("补丁: ", "—"),
					p.fMode.Widget("模式: ", "—"),
					p.fTraffic.Widget("流量: ", "—"),
					p.fRelay.Widget("直连/中继: ", "—"),
					p.fErr.Widget("错误: ", "—"),
				},
			},
			VSeparator{},
			Composite{
				Layout:        HBox{MarginsZero: true, Spacing: 8},
				StretchFactor: 1,
				MinSize:       Size{Height: 140},
				Children: []Widget{
					TableView{
						AssignTo:            &p.peerTable,
						Font:                fontNormal(),
						Model:               p.peerModel,
						StretchFactor:       1,
						LastColumnStretched: true,
						Columns: []TableViewColumn{
							{Title: "身份", Width: 36},
							{Title: "虚拟IP", Width: 78},
							{Title: "地址", Width: 68},
							{Title: "方式", Width: 48},
							{Title: "状态", Width: 36},
							{Title: "延迟", Width: 38},
							{Title: "收发", Width: 46},
						},
						StyleCell: func(style *walk.CellStyle) {
							r := style.Row()
							if r < 0 || r >= len(p.peerModel.items) {
								return
							}
							it := p.peerModel.items[r]
							switch style.Col() {
							case 3:
								switch it.LinkType {
								case ipc.LinkP2P, ipc.LinkHostDirect:
									style.TextColor = ColorGreen
								case ipc.LinkRelay:
									style.TextColor = ColorOrange
								}
							case 4:
								switch it.State {
								case ipc.PeerConnected:
									style.TextColor = ColorGreen
								case ipc.PeerTimeout:
									style.TextColor = ColorRed
								default:
									style.TextColor = ColorBlue
								}
							case 5:
								if it.RTT >= 200 {
									style.TextColor = ColorRed
								} else if it.RTT >= 100 {
									style.TextColor = ColorOrange
								}
							}
						},
					},
					CustomWidget{
						AssignTo:            &p.topo,
						MinSize:             Size{Width: 162, Height: 140},
						MaxSize:             Size{Width: 165},
						InvalidatesOnResize: true,
						PaintMode:           PaintBuffered,
						PaintPixels:         p.paintTopo,
					},
				},
			},
			VSeparator{},
			Label{AssignTo: &p.summary, Text: "未注入", MinSize: Size{Height: 18}, MaxSize: Size{Height: 20}, EllipsisMode: EllipsisEnd, Font: fontNormal(), TextColor: ColorSubText},
			HSpacer{},
		},
	}
	init := func() {
		p.topoFont, _ = walk.NewFont(FontFamily, 8, 0)
		p.topoBoldFont, _ = walk.NewFont(FontFamily, 8, walk.FontBold)
	}
	return p, decl, init
}

// Root 根容器
func (p *StatusPage) Root() *walk.Composite { return p.root }

// OnShow 显示时
func (p *StatusPage) OnShow() { p.app.Kick() }

func patchShort(s *ipc.Snapshot) (Level, string, string) {
	ps := s.PatchStatus
	switch {
	case ps&ipc.PatchDisabled != 0:
		return LvUnknown, "关闭", "引擎防御补丁已在配置中关闭"
	case ps&ipc.PatchNotCiv6 != 0:
		return LvUnknown, "跳过", "当前目标进程不是文明6，引擎补丁自动跳过"
	}
	item := func(applied, nomatch uint32) string {
		if ps&applied != 0 {
			return "已生效"
		}
		if ps&nomatch != 0 {
			return "未匹配"
		}
		return "异常"
	}
	tip := fmt.Sprintf("1. 检索卡死修复 (NetIntroduction): %s\r\n2. 掉线卡死修复 (ENet超时): %s\r\n3. 广播包头污染修复 (ResolveBroadcastTarget): %s",
		item(ipc.PatchNetIntroApplied, ipc.PatchNetIntroNoMatch),
		item(ipc.PatchEnetApplied, ipc.PatchEnetNoMatch),
		item(ipc.PatchRelayBcastApplied, ipc.PatchRelayBcastNoMatch))
	ok := 0
	if ps&ipc.PatchNetIntroApplied != 0 {
		ok++
	}
	if ps&ipc.PatchEnetApplied != 0 {
		ok++
	}
	if ps&ipc.PatchRelayBcastApplied != 0 {
		ok++
	}
	if ps&ipc.PatchError != 0 {
		if ok > 0 {
			return LvWarn, fmt.Sprintf("%d/3 (异常)", ok), tip
		}
		return LvBad, "失败", tip
	}
	if ok == 3 {
		return LvOK, "3/3 生效", tip
	}
	if ok > 0 {
		return LvWarn, fmt.Sprintf("%d/3 生效", ok), tip
	}
	return LvUnknown, "未匹配", tip
}

func modeShort(m int) string {
	switch m {
	case 1:
		return "IPv6"
	case 2:
		return "IPv4"
	case 3:
		return "虚网广播"
	}
	return "自动"
}

// OnState 状态刷新
func (p *StatusPage) OnState(st *GameState) {
	p.st = st
	snap := st.Snap
	p.snap = snap
	if snap == nil {
		for _, f := range []*StatusField{&p.fRole, &p.fLocalVIP, &p.fHostVIP, &p.fPatch, &p.fMode, &p.fTraffic, &p.fRelay, &p.fErr} {
			f.Set(LvUnknown, "—")
			f.SetTip("")
		}
		msg := "游戏未运行"
		if st.Running() {
			msg = "未注入"
			if st.SnapErr != nil && st.SnapErr != ipc.ErrNoState {
				msg = st.SnapErr.Error()
			}
		}
		p.summary.SetTextColor(ColorSubText)
		p.summary.SetText(msg)
		p.peerModel.items = nil
		p.peerModel.PublishRowsReset()
		p.topo.Invalidate()
		return
	}
	if snap.Role == 1 {
		p.fRole.Set(LvOK, "服务器")
	} else {
		p.fRole.Set(LvOK, "客户端")
	}
	p.fLocalVIP.Set(LvUnknown, vipOr(snap.LocalVIP, "—"))
	p.fHostVIP.Set(LvUnknown, vipOr(snap.HostVIP, "—"))
	plv, ptxt, ptip := patchShort(snap)
	p.fPatch.Set(plv, ptxt)
	p.fPatch.SetTip(ptip)

	mode := modeShort(snap.Mode)
	if snap.Has(ipc.FlagP2PEnabled) {
		mode += "/P2P"
	} else {
		mode += "/中继"
	}
	p.fMode.Set(LvUnknown, mode)
	p.fTraffic.Set(LvUnknown, fmt.Sprintf("%s/%s", humanBytes(snap.TxBytes), humanBytes(snap.RxBytes)))
	p.fRelay.Set(LvUnknown, fmt.Sprintf("%d/%d", snap.Direct, snap.Relayed))
	if snap.LastWsaError != 0 {
		p.fErr.Set(LvWarn, fmt.Sprintf("WSA %d", snap.LastWsaError))
		p.fErr.SetTip(netx.TranslateCode(int(snap.LastWsaError)))
	} else if snap.Dropped > 0 {
		p.fErr.Set(LvUnknown, fmt.Sprintf("丢%d", snap.Dropped))
	} else {
		p.fErr.Set(LvOK, "无")
	}

	p.peerModel.items = snap.Peers
	p.peerModel.PublishRowsReset()

	if snap.LastError != "" {
		p.summary.SetTextColor(ColorRed)
		p.summary.SetText(singleLine("错误: " + snap.LastError))
	} else if snap.LastWsaError != 0 {
		p.summary.SetTextColor(ColorOrange)
		p.summary.SetText(singleLine(netx.TranslateCode(int(snap.LastWsaError))))
	} else if len(snap.Peers) == 0 {
		p.summary.SetTextColor(ColorSubText)
		p.summary.SetText(fmt.Sprintf("DLL v%s 运行中，暂无已连玩家", snap.VersionString()))
	} else {
		direct, relay := 0, 0
		for _, pe := range snap.Peers {
			switch pe.LinkType {
			case ipc.LinkP2P, ipc.LinkHostDirect:
				direct++
			case ipc.LinkRelay:
				relay++
			}
		}
		p.summary.SetTextColor(ColorGreen)
		p.summary.SetText(fmt.Sprintf("已连 %d 人（直连 %d / 中继 %d）· 重载 %d 次", len(snap.Peers), direct, relay, snap.ConfigReloadCount))
	}
	p.summary.Invalidate()
	p.topo.Invalidate()
}

// ===== 紧凑拓扑图 =====

type topoNode struct {
	x, y  int
	label string
	sub   string
	color walk.Color
	me    bool
}

func (p *StatusPage) paintTopo(canvas *walk.Canvas, _ walk.Rectangle) error {
	b := p.topo.ClientBoundsPixels()
	dpi := float64(p.topo.DPI()) / 96.0
	sc := func(v float64) int { return int(v * dpi) }

	bg, _ := walk.NewSolidColorBrush(ColorWhite)
	if bg != nil {
		defer bg.Dispose()
		_ = canvas.FillRectanglePixels(bg, b)
	}
	borderPen, _ := walk.NewCosmeticPen(walk.PenSolid, walk.RGB(0xD0, 0xD0, 0xD0))
	if borderPen != nil {
		defer borderPen.Dispose()
		_ = canvas.DrawRectanglePixels(borderPen, walk.Rectangle{X: 0, Y: 0, Width: b.Width - 1, Height: b.Height - 1})
	}
	font := p.topoFont
	boldFont := p.topoBoldFont
	if font == nil {
		font = p.root.Font()
	}
	if boldFont == nil {
		boldFont = font
	}

	snap := p.snap
	if snap == nil || !snap.Alive {
		msg := "暂无拓扑数据"
		if p.st != nil && !p.st.Running() {
			msg = "游戏未运行"
		}
		return canvas.DrawTextPixels(msg, font, ColorGray, b, walk.TextCenter|walk.TextVCenter|walk.TextSingleLine)
	}

	cx := b.Width / 2
	r := sc(16)
	var host topoNode
	var others []topoNode
	type link struct{ a, b, kind int }
	var links []link

	if snap.Role == 1 {
		host = topoNode{x: cx, y: b.Height/2 - sc(6), label: "房主", sub: vipLast(snap.HostVIP, ".1"), color: ColorGreen, me: true}
		n := len(snap.Peers)
		rad := float64(minInt(b.Width, b.Height-sc(24)))/2 - float64(sc(26))
		for i, pe := range snap.Peers {
			ang := -math.Pi/2 + 2*math.Pi*float64(i)/math.Max(1, float64(n))
			others = append(others, topoNode{
				x: cx + int(rad*math.Cos(ang)), y: host.y + int(rad*math.Sin(ang)),
				label: fmt.Sprintf("P%d", i+1), sub: vipLast(pe.VIP, "?"), color: peerColor(pe),
			})
			links = append(links, link{a: -1, b: i, kind: ipc.LinkHostDirect})
		}
	} else {
		host = topoNode{x: cx, y: sc(28), label: "房主", sub: vipLast(snap.HostVIP, ".1"), color: ColorBlue}
		if snap.Has(ipc.FlagHostConnected) {
			host.color = ColorGreen
		}
		var clients []ipc.Peer
		for _, pe := range snap.Peers {
			if !pe.IsHost {
				clients = append(clients, pe)
			}
		}
		total := len(clients) + 1
		y := b.Height - sc(46)
		for i := 0; i < total; i++ {
			x := b.Width * (i + 1) / (total + 1)
			yy := y - int(float64(sc(16))*math.Sin(math.Pi*float64(i+1)/float64(total+1)))
			if i == 0 {
				others = append(others, topoNode{x: x, y: yy, label: "我", sub: vipLast(snap.LocalVIP, "?"), color: ColorBlue, me: true})
				continue
			}
			pe := clients[i-1]
			others = append(others, topoNode{x: x, y: yy, label: fmt.Sprintf("P%d", i), sub: vipLast(pe.VIP, "?"), color: peerColor(pe)})
		}
		links = append(links, link{a: -1, b: 0, kind: ipc.LinkHostDirect})
		for i, pe := range clients {
			if pe.LinkType == ipc.LinkP2P {
				links = append(links, link{a: 0, b: i + 1, kind: ipc.LinkP2P})
			} else {
				links = append(links, link{a: -1, b: i + 1, kind: ipc.LinkRelay})
			}
		}
	}

	pos := func(i int) (int, int) {
		if i == -1 {
			return host.x, host.y
		}
		return others[i].x, others[i].y
	}
	for _, l := range links {
		x1, y1 := pos(l.a)
		x2, y2 := pos(l.b)
		color := ColorGreen
		style := walk.PenSolid
		if l.kind == ipc.LinkRelay {
			color = ColorOrange
			style = walk.PenDash
		}
		br, _ := walk.NewSolidColorBrush(color)
		pen, _ := walk.NewGeometricPen(style|walk.PenCapRound, maxInt(1, sc(2)), br)
		if pen != nil {
			_ = canvas.DrawLinePixels(pen, walk.Point{X: x1, Y: y1}, walk.Point{X: x2, Y: y2})
			pen.Dispose()
		}
		if br != nil {
			br.Dispose()
		}
	}
	drawNode := func(n topoNode) {
		br, _ := walk.NewSolidColorBrush(n.color)
		rect := walk.Rectangle{X: n.x - r, Y: n.y - r, Width: 2 * r, Height: 2 * r}
		if br != nil {
			_ = canvas.FillEllipsePixels(br, rect)
			br.Dispose()
		}
		if n.me {
			pen, _ := walk.NewCosmeticPen(walk.PenSolid, ColorText)
			if pen != nil {
				_ = canvas.DrawEllipsePixels(pen, rect)
				pen.Dispose()
			}
		}
		_ = canvas.DrawTextPixels(n.label, boldFont, ColorWhite, rect, walk.TextCenter|walk.TextVCenter|walk.TextSingleLine)
		sub := walk.Rectangle{X: n.x - sc(32), Y: n.y + r + sc(1), Width: sc(64), Height: sc(14)}
		_ = canvas.DrawTextPixels(n.sub, font, ColorText, sub, walk.TextCenter|walk.TextSingleLine)
	}
	drawNode(host)
	for _, n := range others {
		drawNode(n)
	}
	leg := walk.Rectangle{X: sc(4), Y: b.Height - sc(16), Width: b.Width - sc(8), Height: sc(14)}
	_ = canvas.DrawTextPixels("━ 直连  ┅ 中继", font, ColorSubText, leg, walk.TextCenter|walk.TextSingleLine)
	return nil
}

func vipLast(a interface {
	IsValid() bool
	String() string
}, def string) string {
	if !a.IsValid() {
		return def
	}
	s := a.String()
	if i := strings.LastIndexByte(s, '.'); i >= 0 {
		return s[i:]
	}
	return s
}

func peerColor(pe ipc.Peer) walk.Color {
	switch pe.State {
	case ipc.PeerConnected:
		if pe.LinkType == ipc.LinkRelay {
			return ColorOrange
		}
		return ColorGreen
	case ipc.PeerTimeout:
		return ColorRed
	}
	return ColorBlue
}

func vipOr(a interface {
	IsValid() bool
	String() string
}, def string) string {
	if a.IsValid() {
		return a.String()
	}
	return def
}

func minInt(a, b int) int {
	if a < b {
		return a
	}
	return b
}

func maxInt(a, b int) int {
	if a > b {
		return a
	}
	return b
}
