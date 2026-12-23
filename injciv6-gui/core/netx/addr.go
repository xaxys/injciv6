// Package netx 提供与网络相关的纯逻辑工具：房主地址解析/识别、分享码、
// 本机网卡地址枚举分类、联网诊断以及 UDP 一键测通探针。
package netx

import (
	"errors"
	"fmt"
	"net"
	"net/netip"
	"regexp"
	"strconv"
	"strings"
)

// 文明6固定端口
const (
	GamePort          = 62056
	LobbyPortFirst    = 62900
	LobbyPortLast     = 62999
	FirewallPortsSpec = "62056,62900-62999"
)

// AddrKind 地址类别
type AddrKind int

const (
	KindInvalid   AddrKind = iota
	KindIPv6                // 公网 IPv6
	KindIPv4Public          // 公网 IPv4
	KindIPv4LAN             // 局域网 / 私网 IPv4（10/8、172.16/12、192.168/16）
	KindIPv4VLAN            // 虚拟局域网 IPv4（Tailscale 100.64/10、Radmin 26/8、Hamachi 25/8 等）
	KindDomain              // 域名
)

// HostInput 用户粘贴内容的识别结果
type HostInput struct {
	Raw       string   // 原始输入
	Host      string   // 规范化后的地址（不带方括号、不带端口）
	Port      int      // 端口（未指定为 GamePort）
	Kind      AddrKind // 类别
	FromShare bool     // 是否来自分享码
	Desc      string   // 给用户看的识别描述
	Warn      string   // 警告（可连接但需注意）
}

// IsIPv6 是否 IPv6 目标
func (h *HostInput) IsIPv6() bool { return h.Kind == KindIPv6 }

var (
	shareCodeRe = regexp.MustCompile(`(?i)ICV6-[0-9A-Z]{4}(?:-[0-9A-Z]{1,4})+`)
	bracketV6Re = regexp.MustCompile(`\[([0-9A-Fa-f:.%]+)\](?::(\d{1,5}))?`)
	v6TokenRe   = regexp.MustCompile(`[0-9A-Fa-f]{0,4}(?::[0-9A-Fa-f]{0,4}){2,7}(?:%\w+)?`)
	v4PortRe    = regexp.MustCompile(`\b(\d{1,3}(?:\.\d{1,3}){3})(?::(\d{1,5}))?\b`)
	domainRe    = regexp.MustCompile(`^(?:[a-zA-Z0-9](?:[a-zA-Z0-9-]{0,61}[a-zA-Z0-9])?\.)+[a-zA-Z]{2,}$`)
)

// ErrEmpty 输入为空
var ErrEmpty = errors.New("请填写房主地址")

// ParseHostInput 智能识别用户粘贴的房主地址：支持 IPv6、[IPv6]、[IPv6]:端口、IPv4、IPv4:端口、
// 域名、ICV6- 分享码，以及包含以上任意内容的整段邀请文本。
func ParseHostInput(raw string) (*HostInput, error) {
	s := strings.TrimSpace(raw)
	s = strings.Trim(s, "\"'“”‘’`")
	s = strings.ReplaceAll(s, "：", ":") // 全角冒号
	s = strings.ReplaceAll(s, "。", ".")
	s = strings.TrimSpace(s)
	if s == "" {
		return nil, ErrEmpty
	}
	res := &HostInput{Raw: raw, Port: GamePort}

	// 1. 分享码
	if m := shareCodeRe.FindString(s); m != "" {
		addr, err := DecodeShareCode(m)
		if err != nil {
			return nil, err
		}
		res.FromShare = true
		return finishIP(res, addr)
	}

	// 2. 纯 IP（含 zone）
	if ap, err := netip.ParseAddr(s); err == nil {
		return finishIP(res, ap)
	}

	// 3. [IPv6] 或 [IPv6]:port
	if m := bracketV6Re.FindStringSubmatch(s); m != nil {
		ap, err := netip.ParseAddr(m[1])
		if err == nil {
			if m[2] != "" {
				res.Port = parsePort(m[2], res)
			}
			return finishIP(res, ap)
		}
	}

	// 4. host:port（IPv4 或域名）
	if h, p, err := net.SplitHostPort(s); err == nil && !strings.Contains(h, ":") {
		if ap, err := netip.ParseAddr(h); err == nil {
			res.Port = parsePort(p, res)
			return finishIP(res, ap)
		}
		if domainRe.MatchString(h) {
			res.Port = parsePort(p, res)
			return finishDomain(res, h)
		}
	}

	// 5. 纯域名
	if domainRe.MatchString(s) {
		return finishDomain(res, s)
	}

	// 6. 从一整段文字中提取（例如朋友发来的邀请文本）
	for _, tok := range v6TokenRe.FindAllString(s, -1) {
		if strings.HasPrefix(tok, ":") && !strings.HasPrefix(tok, "::") {
			tok = tok[1:]
		}
		if strings.HasSuffix(tok, ":") && !strings.HasSuffix(tok, "::") {
			tok = tok[:len(tok)-1]
		}
		if ap, err := netip.ParseAddr(tok); err == nil && ap.Is6() && !ap.Is4In6() {
			return finishIP(res, ap)
		}
	}
	if m := v4PortRe.FindStringSubmatch(s); m != nil {
		if ap, err := netip.ParseAddr(m[1]); err == nil {
			if m[2] != "" {
				res.Port = parsePort(m[2], res)
			}
			return finishIP(res, ap)
		}
	}
	return nil, fmt.Errorf("无法识别「%s」：请粘贴房主的 IPv6 / IPv4 地址或分享码", ellipsis(s, 40))
}

func parsePort(p string, res *HostInput) int {
	n, err := strconv.Atoi(p)
	if err != nil || n <= 0 || n > 65535 {
		res.Warn = "端口无效，已改用默认端口 62056"
		return GamePort
	}
	if n != GamePort {
		res.Warn = fmt.Sprintf("文明6固定使用 62056 端口，已忽略你填写的端口 %d", n)
		return GamePort
	}
	return n
}

func finishDomain(res *HostInput, host string) (*HostInput, error) {
	res.Host = strings.ToLower(host)
	res.Kind = KindDomain
	res.Desc = "域名（连接时自动解析，优先 IPv6）"
	return res, nil
}

func finishIP(res *HostInput, ap netip.Addr) (*HostInput, error) {
	if ap.Is4In6() {
		ap = ap.Unmap()
	}
	zone := ap.Zone()
	ap = ap.WithZone("")
	res.Host = ap.String()
	kind, desc, err := ClassifyIP(ap)
	if err != nil {
		return nil, err
	}
	if zone != "" {
		res.Warn = "已去掉地址里的 %" + zone + " 后缀"
	}
	res.Kind = kind
	res.Desc = desc
	if res.FromShare {
		res.Desc = "分享码 → " + desc
	}
	return res, nil
}

// ClassifyIP 对一个 IP 做大白话分类；对不可能用于联机的地址返回错误
func ClassifyIP(ap netip.Addr) (AddrKind, string, error) {
	switch {
	case !ap.IsValid():
		return KindInvalid, "", errors.New("地址无效")
	case ap.IsUnspecified():
		return KindInvalid, "", errors.New("这是“任意地址”，不能用来连接，请向房主要他的真实地址")
	case ap.IsLoopback():
		return KindInvalid, "", errors.New("这是本机环回地址（127.x / ::1），只能连自己，请向房主要他的真实地址")
	case ap.IsMulticast():
		return KindInvalid, "", errors.New("这是组播地址，不能用来联机")
	case ap.IsLinkLocalUnicast():
		if ap.Is6() {
			return KindInvalid, "", errors.New("这是 fe80 开头的链路本地地址，只在同一个路由器下有效；请让房主在「我要当房主」页复制推荐的公网 IPv6 地址")
		}
		return KindInvalid, "", errors.New("这是 169.254 开头的无效地址（网卡没拿到 IP），请让房主检查网络")
	}
	if ap.Is6() {
		b := ap.As16()
		if b[0]&0xfe == 0xfc {
			return KindIPv6, "IPv6 内网地址（fc/fd 开头，仅同一内网/虚拟网可用）", nil
		}
		if b[0] == 0x20 && b[1] == 0x01 && b[2] == 0x00 && b[3] == 0x00 {
			return KindIPv6, "IPv6 Teredo 隧道地址（不稳定，建议换用真实 IPv6）", nil
		}
		return KindIPv6, "IPv6 公网地址", nil
	}
	b := ap.As4()
	if vl, name := IsVirtualLANIPv4(ap); vl {
		return KindIPv4VLAN, "虚拟局域网 IPv4（" + name + "）", nil
	}
	if ap.IsPrivate() {
		return KindIPv4LAN, "局域网 IPv4（同一个路由器/虚拟局域网下可用）", nil
	}
	if b[0] == 0 || b[0] >= 240 || (b[0] == 255) {
		return KindInvalid, "", errors.New("这是保留地址，不能用来联机")
	}
	return KindIPv4Public, "公网 IPv4（房主需有公网宽带并在路由器设 DMZ 或映射 UDP 62056、62900）", nil
}

// IsVirtualLANIPv4 根据常见虚拟局域网软件的默认网段判断
func IsVirtualLANIPv4(ap netip.Addr) (bool, string) {
	if !ap.Is4() {
		return false, ""
	}
	b := ap.As4()
	switch {
	case b[0] == 100 && b[1]&0xC0 == 64:
		return true, "Tailscale / CGNAT 100.64 网段"
	case b[0] == 26:
		return true, "Radmin VPN 26.x 网段"
	case b[0] == 25:
		return true, "Hamachi 25.x 网段"
	}
	return false, ""
}

// KindName 类别的简短中文名
func (k AddrKind) String() string {
	switch k {
	case KindIPv6:
		return "公网 IPv6"
	case KindIPv4Public:
		return "公网 IPv4"
	case KindIPv4LAN:
		return "局域网 IPv4"
	case KindIPv4VLAN:
		return "虚拟局域网 IPv4"
	case KindDomain:
		return "域名"
	}
	return "无效"
}

func ellipsis(s string, n int) string {
	r := []rune(s)
	if len(r) <= n {
		return s
	}
	return string(r[:n]) + "…"
}
