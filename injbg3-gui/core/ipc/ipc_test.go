package ipc

import (
	"os"
	"path/filepath"
	"testing"
	"unsafe"
)

func TestStateLayoutMatchesHeader(t *testing.T) {
	if got := unsafe.Sizeof(rawPeer{}); got != PeerSize {
		t.Fatalf("rawPeer size = %d, want %d", got, PeerSize)
	}
	if got := unsafe.Sizeof(rawState{}); got != StateSize {
		t.Fatalf("rawState size = %d, want %d", got, StateSize)
	}
	checks := []struct {
		name string
		got  uintptr
		want uintptr
	}{
		{"magic", unsafe.Offsetof(rawState{}.Magic), 0},
		{"abi_version", unsafe.Offsetof(rawState{}.AbiVersion), 4},
		{"struct_size", unsafe.Offsetof(rawState{}.StructSize), 8},
		{"seq", unsafe.Offsetof(rawState{}.Seq), 12},
		{"pid", unsafe.Offsetof(rawState{}.Pid), 16},
		{"dll_state", unsafe.Offsetof(rawState{}.DllState), 20},
		{"role", unsafe.Offsetof(rawState{}.Role), 24},
		{"mode", unsafe.Offsetof(rawState{}.Mode), 25},
		{"game_kind", unsafe.Offsetof(rawState{}.GameKind), 26},
		{"flags", unsafe.Offsetof(rawState{}.Flags), 28},
		{"local_vip", unsafe.Offsetof(rawState{}.LocalVip), 32},
		{"host_vip", unsafe.Offsetof(rawState{}.HostVip), 36},
		{"patch_status", unsafe.Offsetof(rawState{}.PatchStatus), 40},
		{"config_reload_count", unsafe.Offsetof(rawState{}.ConfigReloadCount), 44},
		{"config_seq", unsafe.Offsetof(rawState{}.ConfigSeq), 48},
		{"host_epoch", unsafe.Offsetof(rawState{}.HostEpoch), 52},
		{"last_wsa_error", unsafe.Offsetof(rawState{}.LastWsaError), 56},
		{"peer_count", unsafe.Offsetof(rawState{}.PeerCount), 60},
		{"start_time_unix_ms", unsafe.Offsetof(rawState{}.StartTimeUnixMs), 64},
		{"last_update_unix_ms", unsafe.Offsetof(rawState{}.LastUpdateUnixMs), 72},
		{"tx_packets", unsafe.Offsetof(rawState{}.TxPackets), 80},
		{"rx_packets", unsafe.Offsetof(rawState{}.RxPackets), 88},
		{"dll_version", unsafe.Offsetof(rawState{}.DllVersion), 144},
		{"log_head", unsafe.Offsetof(rawState{}.LogHead), 148},
		{"host_rtt_ms", unsafe.Offsetof(rawState{}.HostRttMs), 152},
		{"host_address", unsafe.Offsetof(rawState{}.HostAddress), 160},
		{"log_path", unsafe.Offsetof(rawState{}.LogPath), 288},
		{"last_error_msg", unsafe.Offsetof(rawState{}.LastErrorMsg), 808},
		{"peers", unsafe.Offsetof(rawState{}.Peers), 1088},
		{"log_lines", unsafe.Offsetof(rawState{}.LogLinesBuf), 5184},
		{"peer.vip", unsafe.Offsetof(rawPeer{}.Vip), 0},
		{"peer.link_type", unsafe.Offsetof(rawPeer{}.LinkType), 4},
		{"peer.state", unsafe.Offsetof(rawPeer{}.State), 5},
		{"peer.is_host", unsafe.Offsetof(rawPeer{}.IsHost), 6},
		{"peer.addr_family", unsafe.Offsetof(rawPeer{}.AddrFamily), 7},
		{"peer.port", unsafe.Offsetof(rawPeer{}.Port), 8},
		{"peer.rtt_ms", unsafe.Offsetof(rawPeer{}.RttMs), 10},
		{"peer.last_seen_ago_ms", unsafe.Offsetof(rawPeer{}.LastSeenAgoMs), 12},
		{"peer.tx_packets", unsafe.Offsetof(rawPeer{}.TxPackets), 16},
		{"peer.real_addr", unsafe.Offsetof(rawPeer{}.RealAddr), 48},
		{"peer.real_addr_str", unsafe.Offsetof(rawPeer{}.RealAddrStr), 64},
	}
	for _, c := range checks {
		if c.got != c.want {
			t.Errorf("offset %s = %d, want %d", c.name, c.got, c.want)
		}
	}
}

func TestConfigRoundTripAndLegacy(t *testing.T) {
	dir := t.TempDir()
	// 1. Legacy fallback
	if err := os.WriteFile(filepath.Join(dir, LegacyConfigFileName), []byte("255.255.255.255\r\n"), 0644); err != nil {
		t.Fatal(err)
	}
	cfg, err := ReadConfig(dir)
	if err != nil || cfg.Role != "client" || cfg.Mode != "vlan_broadcast" || !cfg.VlanBroadcastFanout {
		t.Fatalf("legacy broadcast parse failed: %+v err=%v", cfg, err)
	}
	// 2. Atomic JSON write + seq increment + unknown key preservation
	cfg.Role = "client"
	cfg.Mode = "ipv6"
	cfg.HostAddress = "2001:db8::1"
	if err := WriteConfig(dir, cfg); err != nil {
		t.Fatal(err)
	}
	if cfg.ConfigSeq != 1 {
		t.Fatalf("want seq=1 got %d", cfg.ConfigSeq)
	}
	cfg2, err := ReadConfig(dir)
	if err != nil || cfg2.HostAddress != cfg.HostAddress || cfg2.ConfigSeq != 1 {
		t.Fatalf("read back mismatch: %+v err=%v", cfg2, err)
	}
	if err := WriteConfig(dir, cfg2); err != nil {
		t.Fatal(err)
	}
	if cfg2.ConfigSeq != 2 {
		t.Fatalf("want seq=2 got %d", cfg2.ConfigSeq)
	}
}
