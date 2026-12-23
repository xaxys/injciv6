package ui

import (
	"net/netip"
	"strings"
	"testing"

	"injciv6-gui/core/ipc"
	"injciv6-gui/core/netx"
)

func TestFormatAddrChoice(t *testing.T) {
	cases := []struct {
		a    netx.LocalAddr
		want string
	}{
		{netx.LocalAddr{Addr: netip.MustParseAddr("114.242.10.5"), Kind: netx.KindIPv4Public, External: true, Recommended: true}, "[公网IPv4·需映射] 114.242.10.5"},
		{netx.LocalAddr{Addr: netip.MustParseAddr("114.242.10.5"), Kind: netx.KindIPv4Public, External: false, Recommended: true}, "[推荐 公网IPv4] 114.242.10.5"},
		{netx.LocalAddr{Addr: netip.MustParseAddr("114.242.10.5"), Kind: netx.KindIPv4Public, External: false, Recommended: false}, "[公网IPv4] 114.242.10.5"},
	}
	for _, c := range cases {
		if got := formatAddrChoice(&c.a); got != c.want {
			t.Errorf("got %q, want %q", got, c.want)
		}
	}
}

func TestPatchShort(t *testing.T) {
	cases := []struct {
		name    string
		ps      uint32
		wantLv  Level
		wantTxt string
		tipHas  string
	}{
		{"disabled", ipc.PatchDisabled, LvUnknown, "关闭", "关闭"},
		{"not_civ6", ipc.PatchNotCiv6, LvUnknown, "跳过", "不是文明6"},
		{"all_3", ipc.PatchNetIntroApplied | ipc.PatchEnetApplied | ipc.PatchRelayBcastApplied, LvOK, "3/3 生效", "ResolveBroadcastTarget): 已生效"},
		{"two_of_3", ipc.PatchNetIntroApplied | ipc.PatchEnetApplied | ipc.PatchRelayBcastNoMatch, LvWarn, "2/3 生效", "ResolveBroadcastTarget): 未匹配"},
		{"one_of_3", ipc.PatchRelayBcastApplied | ipc.PatchNetIntroNoMatch | ipc.PatchEnetNoMatch, LvWarn, "1/3 生效", "ResolveBroadcastTarget): 已生效"},
		{"none_matched", ipc.PatchNetIntroNoMatch | ipc.PatchEnetNoMatch | ipc.PatchRelayBcastNoMatch, LvUnknown, "未匹配", "未匹配"},
		{"partial_err", ipc.PatchNetIntroApplied | ipc.PatchEnetApplied | ipc.PatchError, LvWarn, "2/3 (异常)", "异常"},
		{"all_err", ipc.PatchError, LvBad, "失败", "异常"},
	}
	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			lv, txt, tip := patchShort(&ipc.Snapshot{PatchStatus: tc.ps})
			if lv != tc.wantLv || txt != tc.wantTxt {
				t.Fatalf("got (%v, %q), want (%v, %q)", lv, txt, tc.wantLv, tc.wantTxt)
			}
			if tc.tipHas != "" && !strings.Contains(tip, tc.tipHas) {
				t.Fatalf("tip %q missing %q", tip, tc.tipHas)
			}
		})
	}
}
