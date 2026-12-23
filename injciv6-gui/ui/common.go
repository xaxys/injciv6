package ui

import (
	"context"
	"fmt"
	"strings"

	"injciv6-gui/core/ipc"
	"injciv6-gui/core/netx"
	"injciv6-gui/core/settings"

	"github.com/lxn/walk"
	. "github.com/lxn/walk/declarative"
)

func contextBackground() context.Context { return context.Background() }

// optionBoxes 服务器/客户端页共享的 3 个简洁勾选项
type optionBoxes struct {
	app   *App
	role  string
	p2p   *walk.CheckBox
	patch *walk.CheckBox
	auto  *walk.CheckBox
}

var allOptionBoxes []*optionBoxes
var syncingOptions bool

func (o *optionBoxes) widget() Widget {
	s := settings.Get()
	allOptionBoxes = append(allOptionBoxes, o)
	return Composite{
		Layout: HBox{MarginsZero: true, Spacing: 12},
		Children: []Widget{
			CheckBox{
				AssignTo:         &o.p2p,
				Text:             "P2P 直连",
				ToolTipText:      "开启：客机间能直连就直连，不通自动走房主中继；关闭：全员经房主中继",
				Checked:          s.EnableP2P,
				OnCheckedChanged: func() { o.changed() },
			},
			CheckBox{
				AssignTo:         &o.patch,
				Text:             "引擎补丁",
				ToolTipText:      "修复4人卡“正在检索创建人信息”、掉线卡死与换房主/中继广播包头污染（特征码唯一匹配才生效）",
				Checked:          s.EnableEnginePatch,
				OnCheckedChanged: func() { o.changed() },
			},
			CheckBox{
				AssignTo:         &o.auto,
				Text:             "自动注入",
				ToolTipText:      "检测到文明6启动后自动以当前页模式注入",
				Checked:          s.AutoInject && s.AutoInjectRole == o.role,
				OnCheckedChanged: func() { o.changed() },
			},
			HSpacer{},
		},
	}
}

func (o *optionBoxes) changed() {
	if syncingOptions || o.p2p == nil || o.patch == nil || o.auto == nil {
		return
	}
	p2p, patch, auto := o.p2p.Checked(), o.patch.Checked(), o.auto.Checked()
	settings.Update(func(s *settings.Settings) {
		s.EnableP2P = p2p
		s.EnableEnginePatch = patch
		if auto {
			s.AutoInject = true
			s.AutoInjectRole = o.role
		} else if s.AutoInjectRole == o.role {
			s.AutoInject = false
		}
	})
	if auto {
		o.app.autoMu.Lock()
		o.app.autoTried = map[uint32]bool{}
		o.app.autoMu.Unlock()
	}
	syncAllOptions()
}

func syncAllOptions() {
	syncingOptions = true
	defer func() { syncingOptions = false }()
	s := settings.Get()
	for _, b := range allOptionBoxes {
		if b.p2p == nil {
			continue
		}
		b.p2p.SetChecked(s.EnableP2P)
		b.patch.SetChecked(s.EnableEnginePatch)
		b.auto.SetChecked(s.AutoInject && s.AutoInjectRole == b.role)
	}
}

// gameStatusText 简短游戏状态
func gameStatusText(st *GameState) (Level, string, string) {
	if st == nil || st.Proc == nil {
		return LvBad, "未运行", "请先启动文明6（可在 工具 > 设置 添加自定义进程名）"
	}
	tip := fmt.Sprintf("PID %d · %s", st.Proc.PID, st.Proc.Path)
	if st.Proc.Path == "" && st.Proc.PathErr != nil {
		tip = fmt.Sprintf("PID %d · 无法读取路径: %v", st.Proc.PID, st.Proc.PathErr)
	}
	return LvOK, fmt.Sprintf("运行中 (%s)", st.Proc.Kind()), tip
}

// injectStatusText 简短注入状态
func injectStatusText(st *GameState) (Level, string, string) {
	if st == nil || st.Proc == nil {
		return LvUnknown, "未注入", ""
	}
	if st.Busy {
		t := st.BusyText
		if t == "" {
			t = "处理中…"
		}
		return LvBusy, t, ""
	}
	snap := st.Snap
	switch {
	case st.IsInjected() && snap != nil && snap.Alive:
		role := "客户端"
		if snap.Role == 1 {
			role = "服务器"
		}
		if snap.DllState == ipc.DllError {
			return LvBad, "出错", snap.LastError
		}
		if !snap.Has(ipc.FlagHooksActive) {
			return LvWarn, "初始化中…", ""
		}
		tip := fmt.Sprintf("DLL v%s · %s模式", snap.VersionString(), role)
		if snap.Role == 1 && snap.Has(ipc.FlagLobbyActive) {
			return LvOK, fmt.Sprintf("已开房 (%d人)", len(snap.Peers)+1), tip
		}
		if snap.Role == 0 && snap.Has(ipc.FlagHostConnected) {
			if snap.HostRTT >= 0 {
				return LvOK, fmt.Sprintf("已连房主 (%dms)", snap.HostRTT), tip
			}
			return LvOK, "已连房主", tip
		}
		return LvOK, fmt.Sprintf("已注入 (%s)", role), tip
	case st.Injected == InjYes:
		tip := ""
		if st.SnapErr != nil {
			tip = st.SnapErr.Error()
		}
		if snap != nil && !snap.Alive {
			return LvWarn, "已注入 (无心跳)", "DLL 状态超过 3 秒未更新"
		}
		return LvWarn, "已注入", tip
	case st.Injected == InjNoAccess:
		return LvWarn, "需要管理员权限", "游戏以管理员身份运行，请点击注入按提示提权"
	case st.Injected == InjNo:
		return LvBad, "未注入", ""
	}
	return LvUnknown, "未知", ""
}

// netSummaryText 简短网络状态（服务器/客户端页共用）
func netSummaryText(rep *netx.DiagReport) (Level, string, string) {
	if rep == nil {
		return LvBusy, "检测中…", ""
	}
	hasV6 := len(rep.LocalV6) > 0
	var vlans []string
	for _, a := range rep.Adapters {
		if a.Up && a.IsVLAN && len(a.IPv4) > 0 {
			vlans = append(vlans, a.VLANName)
		}
	}
	v4Info := "无"
	if rep.IPv4.Public != "" {
		v4Info = rep.IPv4.Public
		if rep.IPv4NAT {
			v4Info += " (NAT后，需DMZ/映射)"
		}
	}
	tip := fmt.Sprintf("IPv6联网: %v  IPv4联网: %v\r\n本地IPv6: %s\r\n出口IPv4: %s\r\n虚拟网: %s",
		rep.IPv6.OK, rep.IPv4.OK, strings.Join(rep.LocalV6, ", "), v4Info, strings.Join(vlans, ", "))
	switch {
	case hasV6 && rep.IPv6.OK && len(vlans) > 0:
		return LvOK, "IPv6 + 虚拟网", tip
	case hasV6 && rep.IPv6.OK:
		return LvOK, "支持 IPv6", tip
	case hasV6 && len(vlans) > 0:
		return LvOK, "IPv6(待测) + 虚拟网", tip
	case hasV6:
		return LvWarn, "有 IPv6 (外网未通)", tip
	case rep.IPv4.OK && rep.IPv4.Public != "" && !rep.IPv4NAT:
		return LvOK, "公网 IPv4", tip
	case len(vlans) > 0:
		return LvOK, "虚拟网 (" + vlans[0] + ")", tip
	case rep.IPv4.OK && rep.IPv4.Public != "":
		return LvWarn, "IPv4 (NAT/需映射)", tip
	case len(rep.LocalAddrs) > 0:
		return LvWarn, "仅局域网 IPv4", tip
	default:
		return LvBad, "无可用网络", tip
	}
}

// roleOf 当前 DLL 角色：""=未知 / host / client
func roleOf(st *GameState) string {
	if st == nil || st.Snap == nil || !st.Snap.Alive {
		return ""
	}
	if st.Snap.Role == 1 {
		return "host"
	}
	return "client"
}
