package netx

import (
	"net/netip"
	"sort"
	"strings"
	"unsafe"

	"golang.org/x/sys/windows"
)

// iphlpapi 常量（x/sys v0.13 未导出）
const (
	gaaFlagSkipAnycast     = 0x0002
	gaaFlagSkipMulticast   = 0x0004
	gaaFlagSkipDNSServer   = 0x0008
	gaaFlagIncludeGateways = 0x0080
	ipDadStateDeprecated   = 3
	ipSuffixOriginRandom   = 5 // IP_SUFFIX_ORIGIN: Other0 Manual1 WellKnown2 Dhcp3 LinkLayer4 Random5
)

// LocalAddr 本机一个可用于联机的地址
type LocalAddr struct {
	Addr        netip.Addr
	Kind        AddrKind
	Adapter     string // 网卡友好名
	AdapterDesc string // 网卡描述
	VLANName    string // 识别出的虚拟局域网软件名
	Temporary   bool   // IPv6 临时地址
	External    bool   // 通过公网出口检测到的地址（位于路由器 NAT/DMZ 之后，不在本机网卡上）
	Recommended bool
	Note        string
}

// TypeLabel 表格"类型"列
func (l *LocalAddr) TypeLabel() string {
	switch l.Kind {
	case KindIPv6:
		if l.Addr.Is6() && l.Addr.As16()[0]&0xfe == 0xfc {
			if l.VLANName != "" {
				return "虚拟网 IPv6 · " + l.VLANName
			}
			return "内网 IPv6"
		}
		if l.Temporary {
			return "公网 IPv6（临时）"
		}
		return "公网 IPv6"
	case KindIPv4VLAN:
		return "虚拟局域网 · " + l.VLANName
	case KindIPv4LAN:
		return "局域网 IPv4"
	case KindIPv4Public:
		if l.External {
			return "公网 IPv4 (NAT)"
		}
		return "公网 IPv4"
	}
	return l.Kind.String()
}

// AdapterInfo 网卡概况（诊断页使用）
type AdapterInfo struct {
	Name     string
	Desc     string
	Up       bool
	IsVLAN   bool
	VLANName string
	IPv4     []string
	IPv6     []string
	HasGWv4  bool
	HasGWv6  bool
	Metric4  uint32
}

var vlanKeywords = []struct{ kw, name string }{
	{"tailscale", "Tailscale"},
	{"zerotier", "ZeroTier"},
	{"openvpn", "OpenVPN"},
	{"tap-windows", "OpenVPN/TAP"},
	{"tap-win32", "OpenVPN/TAP"},
	{"wintun", "WireGuard/Wintun"},
	{"wireguard", "WireGuard"},
	{"radmin", "Radmin VPN"},
	{"hamachi", "Hamachi"},
	{"logmein", "Hamachi"},
	{"n2n", "n2n"},
	{"皎月", "皎月连"},
	{"jiaoyue", "皎月连"},
	{"sakura", "SakuraFrp"},
	{"easytier", "EasyTier"},
	{"softether", "SoftEther"},
	{"vpn", "VPN"},
	{"npcap loopback", "Npcap"},
}

func detectVLAN(name, desc string) (bool, string) {
	s := strings.ToLower(name + " " + desc)
	for _, k := range vlanKeywords {
		if strings.Contains(s, k.kw) {
			return true, k.name
		}
	}
	return false, ""
}

func isIgnoredAdapter(name, desc string) bool {
	s := strings.ToLower(name + " " + desc)
	for _, kw := range []string{"vmware", "virtualbox", "hyper-v", "vethernet", "wsl", "loopback", "bluetooth", "isatap", "teredo", "6to4"} {
		if strings.Contains(s, kw) {
			return true
		}
	}
	return false
}

func getAdapters() ([]*windows.IpAdapterAddresses, []byte, error) {
	size := uint32(16 * 1024)
	for i := 0; i < 4; i++ {
		buf := make([]byte, size)
		aa := (*windows.IpAdapterAddresses)(unsafe.Pointer(&buf[0]))
		err := windows.GetAdaptersAddresses(windows.AF_UNSPEC,
			gaaFlagSkipAnycast|gaaFlagSkipMulticast|gaaFlagSkipDNSServer|gaaFlagIncludeGateways,
			0, aa, &size)
		if err == windows.ERROR_BUFFER_OVERFLOW {
			continue
		}
		if err != nil {
			return nil, nil, err
		}
		var out []*windows.IpAdapterAddresses
		for a := aa; a != nil; a = a.Next {
			out = append(out, a)
		}
		return out, buf, nil
	}
	return nil, nil, windows.ERROR_BUFFER_OVERFLOW
}

func sockaddrToAddr(sa *windows.SocketAddress) (netip.Addr, bool) {
	if sa == nil || sa.Sockaddr == nil {
		return netip.Addr{}, false
	}
	switch sa.Sockaddr.Addr.Family {
	case windows.AF_INET:
		p := (*windows.RawSockaddrInet4)(unsafe.Pointer(sa.Sockaddr))
		return netip.AddrFrom4(p.Addr), true
	case windows.AF_INET6:
		p := (*windows.RawSockaddrInet6)(unsafe.Pointer(sa.Sockaddr))
		return netip.AddrFrom16(p.Addr), true
	}
	return netip.Addr{}, false
}

// ListAdapters 返回所有网卡概况
func ListAdapters() ([]AdapterInfo, error) {
	list, buf, err := getAdapters()
	if err != nil {
		return nil, err
	}
	defer func() { _ = buf }()
	var out []AdapterInfo
	for _, a := range list {
		if a.IfType == windows.IF_TYPE_SOFTWARE_LOOPBACK {
			continue
		}
		name := windows.UTF16PtrToString(a.FriendlyName)
		desc := windows.UTF16PtrToString(a.Description)
		info := AdapterInfo{Name: name, Desc: desc, Up: a.OperStatus == windows.IfOperStatusUp, Metric4: a.Ipv4Metric}
		info.IsVLAN, info.VLANName = detectVLAN(name, desc)
		for u := a.FirstUnicastAddress; u != nil; u = u.Next {
			ap, ok := sockaddrToAddr(&u.Address)
			if !ok {
				continue
			}
			if ap.Is4() {
				info.IPv4 = append(info.IPv4, ap.String())
				if vl, n := IsVirtualLANIPv4(ap); vl && !info.IsVLAN {
					info.IsVLAN, info.VLANName = true, n
				}
			} else {
				info.IPv6 = append(info.IPv6, ap.String())
			}
		}
		for g := a.FirstGatewayAddress; g != nil; g = g.Next {
			ap, ok := sockaddrToAddr(&g.Address)
			if !ok {
				continue
			}
			if ap.Is4() {
				info.HasGWv4 = true
			} else {
				info.HasGWv6 = true
			}
		}
		out = append(out, info)
	}
	return out, nil
}

// ListLocalAddrs 枚举本机可用于联机的地址并分类、排序、标注推荐项。
// preferredV6 为联网检测得到的出口 IPv6（可为空），若与本机地址一致则优先推荐；
// publicV4 为联网检测得到的出口公网 IPv4（可为空），若不在本机网卡上（路由器 DMZ/端口映射场景）则作为 External 项列出。
func ListLocalAddrs(preferredV6 string, ipv6Online bool, publicV4 string) ([]LocalAddr, error) {
	list, buf, err := getAdapters()
	if err != nil {
		return nil, err
	}
	defer func() { _ = buf }()
	var out []LocalAddr
	seen := map[netip.Addr]bool{}
	for _, a := range list {
		if a.OperStatus != windows.IfOperStatusUp || a.IfType == windows.IF_TYPE_SOFTWARE_LOOPBACK {
			continue
		}
		name := windows.UTF16PtrToString(a.FriendlyName)
		desc := windows.UTF16PtrToString(a.Description)
		isVLAN, vlanName := detectVLAN(name, desc)
		if !isVLAN && isIgnoredAdapter(name, desc) {
			continue
		}
		for u := a.FirstUnicastAddress; u != nil; u = u.Next {
			ap, ok := sockaddrToAddr(&u.Address)
			if !ok || seen[ap] {
				continue
			}
			if u.DadState == ipDadStateDeprecated {
				continue // 已弃用地址不列出
			}
			kind, _, cerr := ClassifyIP(ap)
			if cerr != nil {
				continue
			}
			la := LocalAddr{Addr: ap, Kind: kind, Adapter: name, AdapterDesc: desc}
			if ap.Is6() {
				b := ap.As16()
				if b[0]&0xfe == 0xfc || (b[0] == 0x20 && b[1] == 0x01 && b[2] == 0 && b[3] == 0) {
					// ULA / Teredo：只有在虚拟网卡上才列出
					if !isVLAN {
						continue
					}
				}
				// Windows：临时(隐私)地址 SuffixOrigin=Random；稳定公用地址为 Link（即使随机化接口标识）或 DHCP
				la.Temporary = u.SuffixOrigin == ipSuffixOriginRandom
				if isVLAN {
					la.VLANName = vlanName
				}
			} else {
				if isVLAN && kind != KindIPv4VLAN {
					la.Kind = KindIPv4VLAN
				}
				if la.Kind == KindIPv4VLAN {
					if isVLAN {
						la.VLANName = vlanName
					} else {
						_, la.VLANName = IsVirtualLANIPv4(ap)
						if i := strings.Index(la.VLANName, " "); i > 0 {
							la.VLANName = la.VLANName[:i]
						}
					}
				}
			}
			seen[ap] = true
			out = append(out, la)
		}
	}
	if publicV4 != "" {
		if ap, err := netip.ParseAddr(strings.TrimSpace(publicV4)); err == nil {
			ap = ap.Unmap().WithZone("")
			if !seen[ap] {
				if kind, _, cerr := ClassifyIP(ap); cerr == nil && kind == KindIPv4Public {
					seen[ap] = true
					out = append(out, LocalAddr{
						Addr:     ap,
						Kind:     KindIPv4Public,
						External: true,
						Adapter:  "公网出口 (NAT)",
					})
				}
			}
		}
	}
	rank := func(l *LocalAddr) int {
		switch l.Kind {
		case KindIPv6:
			b := l.Addr.As16()
			if b[0]&0xfe == 0xfc {
				return 7 // ULA（虚拟网内）
			}
			if l.Temporary {
				return 2
			}
			if preferredV6 != "" && l.Addr.String() == preferredV6 {
				return 0
			}
			return 1
		case KindIPv4Public:
			if l.External {
				return 4 // 路由器 NAT/DMZ 出口公网 IPv4，紧随公网 IPv6 方便选择
			}
			return 3
		case KindIPv4VLAN:
			return 5
		case KindIPv4LAN:
			return 6
		}
		return 9
	}
	sort.SliceStable(out, func(i, j int) bool { return rank(&out[i]) < rank(&out[j]) })

	// 推荐：可上网的公网 IPv6 → 本机直连公网 IPv4 → 虚拟局域网 → 出口公网 IPv4 (需DMZ/映射) → 局域网 → 其它 IPv6
	recIdx := -1
	for i := range out {
		if out[i].Kind == KindIPv6 && ipv6Online && out[i].Addr.As16()[0]&0xfe != 0xfc {
			recIdx = i
			break
		}
	}
	if recIdx < 0 {
		for i := range out {
			if out[i].Kind == KindIPv4Public && !out[i].External {
				recIdx = i
				break
			}
		}
	}
	if recIdx < 0 {
		for _, k := range []AddrKind{KindIPv4VLAN, KindIPv4Public, KindIPv4LAN, KindIPv6} {
			for i := range out {
				if out[i].Kind == k {
					recIdx = i
					break
				}
			}
			if recIdx >= 0 {
				break
			}
		}
	}
	for i := range out {
		switch out[i].Kind {
		case KindIPv6:
			if out[i].Addr.As16()[0]&0xfe == 0xfc {
				out[i].Kind = KindIPv6
				out[i].Note = "虚拟网内 IPv6，朋友需加入同一虚拟网"
			} else if out[i].Temporary {
				out[i].Note = "临时地址，一两天后会变化"
			} else {
				out[i].Note = "稳定地址，朋友有 IPv6 即可直连"
			}
		case KindIPv4VLAN:
			out[i].Note = "朋友需加入同一个虚拟网"
			if strings.HasPrefix(out[i].VLANName, "Tailscale") {
				out[i].Note = "需加入同一 Tailnet（不支持广播，需填地址）"
			}
		case KindIPv4LAN:
			out[i].Note = "仅同一路由器下的朋友可用"
		case KindIPv4Public:
			if out[i].External {
				out[i].Note = "出口公网 IPv4（需公网宽带 + 路由器 DMZ 或映射 UDP 62056、62900，可点「测通」验证）"
			} else {
				out[i].Note = "本机直连公网 IPv4（放行防火墙即可，无 IPv6 的朋友也能直连）"
			}
		}
	}
	if recIdx >= 0 {
		out[recIdx].Recommended = true
	}
	return out, nil
}

