package netx

import (
	"context"
	"net/netip"
	"strings"
	"testing"
	"time"
)

func TestParseHostInput(t *testing.T) {
	code, err := EncodeShareCode(netip.MustParseAddr("2001:db8::1"))
	if err != nil {
		t.Fatal(err)
	}
	cases := []struct {
		in   string
		host string
		kind AddrKind
	}{
		{"2001:db8::1", "2001:db8::1", KindIPv6},
		{" [2001:db8::1] ", "2001:db8::1", KindIPv6},
		{"[2001:db8::1]:62056", "2001:db8::1", KindIPv6},
		{"192.168.1.5", "192.168.1.5", KindIPv4LAN},
		{"192.168.1.5:62056", "192.168.1.5", KindIPv4LAN},
		{"100.101.102.103", "100.101.102.103", KindIPv4VLAN},
		{"26.1.2.3", "26.1.2.3", KindIPv4VLAN},
		{"8.8.8.8", "8.8.8.8", KindIPv4Public},
		{"example.com", "example.com", KindDomain},
		{code, "2001:db8::1", KindIPv6},
		{strings.ToLower(code), "2001:db8::1", KindIPv6},
		{InviteText("2001:db8::1", code), "2001:db8::1", KindIPv6},
		{"房主地址：240e:3a1:4c5::1 快来", "240e:3a1:4c5::1", KindIPv6},
		{"房主 IP 是 10.147.17.5 快来", "10.147.17.5", KindIPv4LAN},
		{"::ffff:192.168.1.5", "192.168.1.5", KindIPv4LAN},
	}
	for _, c := range cases {
		r, err := ParseHostInput(c.in)
		if err != nil {
			t.Errorf("%q: unexpected error %v", c.in, err)
			continue
		}
		if r.Host != c.host || r.Kind != c.kind {
			t.Errorf("%q: got %s/%v want %s/%v", c.in, r.Host, r.Kind, c.host, c.kind)
		}
	}
	bad := []string{"", "::", "0.0.0.0", "127.0.0.1", "::1", "fe80::1", "169.254.1.1", "hello", "ICV6-ZZZZ-ZZZZ"}
	for _, b := range bad {
		if r, err := ParseHostInput(b); err == nil {
			t.Errorf("%q: expected error, got %+v", b, r)
		}
	}
}

func TestShareCodeRoundTrip(t *testing.T) {
	for _, s := range []string{"1.2.3.4", "100.64.0.1", "2001:db8::1", "240e:ffff:ffff:ffff:ffff:ffff:ffff:ffff"} {
		a := netip.MustParseAddr(s)
		code, err := EncodeShareCode(a)
		if err != nil {
			t.Fatal(err)
		}
		b, err := DecodeShareCode(code)
		if err != nil || b != a {
			t.Fatalf("%s -> %s -> %v %v", s, code, b, err)
		}
		// 单字符错误必须被校验发现
		bs := []byte(code)
		i := len(bs) - 3
		if bs[i] == 'A' {
			bs[i] = 'B'
		} else {
			bs[i] = 'A'
		}
		if c, err := DecodeShareCode(string(bs)); err == nil && c == a {
			t.Fatalf("corrupted code accepted: %s", bs)
		}
	}
}

func TestProbeWire(t *testing.T) {
	req := BuildProbeReq(0x01020304, 0x1122334455667788)
	want := []byte{0x49, 0x43, 0x56, 0x36, 0x5A, 0x02, 0x20, 0x00, 1, 2, 3, 4, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88}
	if string(req) != string(want) {
		t.Fatalf("req bytes mismatch: % x", req)
	}
	obs := netip.MustParseAddrPort("[2001:db8::5]:40000")
	b := BuildProbeResp(&ProbeResp{HdrFlags: HdrFlagHostOrigin | HdrFlagLobbyActive, Seq: 7, EchoTsMs: 99, ResponderKind: ResponderDLL, LobbyActive: true, PeerCount: 3, P2PPolicy: 1, HostGamePort: 62056, ObsAddr: obs})
	if len(b) != ProbeRespLen || b[6] != MsgProbeResp || b[20] != 1 || b[21] != 1 || b[22] != 3 || b[26] != 2 {
		t.Fatalf("resp bytes mismatch: % x", b)
	}
	r, ok := ParseProbeResp(b)
	if !ok || r.Seq != 7 || r.EchoTsMs != 99 || r.ObsAddr != obs || r.HostGamePort != 62056 || !r.LobbyActive || r.PeerCount != 3 {
		t.Fatalf("parse mismatch %+v", r)
	}
}

func TestProbeLoopback(t *testing.T) {
	// 无人监听 → 10054（ConnReset）
	in, _ := ParseHostInput("8.8.8.8")
	in.Host = "127.0.0.1"
	rep := ProbeHost(context.Background(), in, 1500*time.Millisecond)
	t.Logf("no listener: %v %s (%v)", rep.Best, rep.Title, rep.Elapsed)
	if rep.Best != ProbeConnReset {
		t.Errorf("expected connreset, got %v", rep.Best)
	}

	var r Responder
	l, f, err := r.Start()
	if err != nil {
		t.Skipf("ports busy: %v %v", err, f)
	}
	defer r.Stop()
	t.Logf("listening %v failed %v", l, f)
	rep = ProbeHost(context.Background(), in, 1500*time.Millisecond)
	if rep.Best != ProbeOK || rep.BestResp.ResponderKind != ResponderGUI {
		t.Fatalf("expected OK via GUI responder, got %v %s", rep.Best, rep.Title)
	}
	t.Logf("v4 ok: %s %s", rep.Title, rep.BestResp.ObsAddr)
	in.Host = "::1"
	rep = ProbeHost(context.Background(), in, 1500*time.Millisecond)
	if rep.Best != ProbeOK {
		t.Fatalf("expected OK over ::1, got %v %s", rep.Best, rep.Title)
	}
	t.Logf("v6 ok: %s", rep.Title)
}

func TestLocalAddrs(t *testing.T) {
	l, err := ListLocalAddrs("", true)
	if err != nil {
		t.Fatal(err)
	}
	for _, a := range l {
		t.Logf("%-28s %-40s rec=%v %s | %s", a.TypeLabel(), a.Addr, a.Recommended, a.Adapter, a.Note)
	}
}

func TestDiagnosisFast(t *testing.T) {
	start := time.Now()
	rep := RunDiagnosis(context.Background(), 3*time.Second)
	el := time.Since(start)
	t.Logf("v6=%+v v4=%+v dns6=%v nat=%v elapsed=%v", rep.IPv6, rep.IPv4, rep.DNSv6, rep.IPv4NAT, el)
	if el > 4*time.Second {
		t.Errorf("diagnosis too slow: %v", el)
	}
}
