package netx

import (
	"context"
	"crypto/tls"
	"io"
	"net"
	"net/http"
	"net/netip"
	"regexp"
	"strings"
	"sync"
	"time"
)

// OnlineResult 某个地址族的联网检测结果
type OnlineResult struct {
	OK     bool
	Public string // 出口公网地址
	Source string // 检测服务
	Err    string
}

// DiagReport 网络诊断报告
type DiagReport struct {
	IPv6       OnlineResult
	IPv4       OnlineResult
	DNSv6      bool // DNS 能解析 AAAA
	IPv4NAT    bool // 出口公网 IPv4 不在本机网卡上（处于 NAT / 光猫路由之后）
	LocalV6    []string
	LocalAddrs []LocalAddr
	Adapters   []AdapterInfo
	Elapsed    time.Duration
}

var traceIPRe = regexp.MustCompile(`ip=([0-9a-fA-F:.]+)`)

// extractEchoIP 从各种 IP 回显服务响应中提取指定地址族的公网 IP，自动过滤私网/环回/错误地址族。
func extractEchoIP(body string, wantV6 bool) (netip.Addr, bool) {
	accept := func(raw string) (netip.Addr, bool) {
		ap, err := netip.ParseAddr(strings.TrimSpace(raw))
		if err != nil {
			return netip.Addr{}, false
		}
		if ap.Is4In6() {
			ap = ap.Unmap()
		}
		ap = ap.WithZone("")
		if wantV6 {
			if !ap.Is6() {
				return netip.Addr{}, false
			}
			b := ap.As16()
			if b[0]&0xfe == 0xfc || (b[0] == 0x20 && b[1] == 0x01 && b[2] == 0 && b[3] == 0) {
				return netip.Addr{}, false // 排除 ULA / Teredo
			}
			kind, _, cerr := ClassifyIP(ap)
			return ap, cerr == nil && kind == KindIPv6
		}
		if !ap.Is4() {
			return netip.Addr{}, false
		}
		kind, _, cerr := ClassifyIP(ap)
		return ap, cerr == nil && kind == KindIPv4Public
	}

	text := strings.TrimSpace(body)
	if text == "" {
		return netip.Addr{}, false
	}
	if m := traceIPRe.FindStringSubmatch(text); m != nil {
		if ap, ok := accept(m[1]); ok {
			return ap, true
		}
	}
	if ap, ok := accept(text); ok {
		return ap, true
	}
	if wantV6 {
		for _, tok := range v6TokenRe.FindAllString(text, -1) {
			if strings.HasPrefix(tok, ":") && !strings.HasPrefix(tok, "::") {
				tok = tok[1:]
			}
			if strings.HasSuffix(tok, ":") && !strings.HasSuffix(tok, "::") {
				tok = tok[:len(tok)-1]
			}
			if ap, ok := accept(tok); ok {
				return ap, true
			}
		}
	} else {
		for _, m := range v4PortRe.FindAllStringSubmatch(text, -1) {
			if ap, ok := accept(m[1]); ok {
				return ap, true
			}
		}
	}
	return netip.Addr{}, false
}

func fetchIP(ctx context.Context, network, url string) (string, error) {
	dialer := &net.Dialer{Timeout: 3 * time.Second}
	tr := &http.Transport{
		DialContext: func(ctx context.Context, _, addr string) (net.Conn, error) {
			return dialer.DialContext(ctx, network, addr)
		},
		TLSHandshakeTimeout:   3 * time.Second,
		ResponseHeaderTimeout: 3 * time.Second,
		DisableKeepAlives:     true,
		TLSClientConfig:       &tls.Config{MinVersion: tls.VersionTLS12},
		Proxy:                 nil, // 绕过系统代理，测真实出口
	}
	defer tr.CloseIdleConnections()
	client := &http.Client{Transport: tr}
	req, err := http.NewRequestWithContext(ctx, http.MethodGet, url, nil)
	if err != nil {
		return "", err
	}
	req.Header.Set("User-Agent", "injciv6-gui")
	resp, err := client.Do(req)
	if err != nil {
		return "", err
	}
	defer resp.Body.Close()
	if resp.StatusCode < 200 || resp.StatusCode >= 300 {
		return "", errNotFamily
	}
	body, err := io.ReadAll(io.LimitReader(resp.Body, 4096))
	if err != nil {
		return "", err
	}
	ap, ok := extractEchoIP(string(body), network == "tcp6")
	if !ok {
		return "", errNotFamily
	}
	return ap.String(), nil
}

type simpleErr string

func (e simpleErr) Error() string { return string(e) }

const errNotFamily = simpleErr("返回的地址类型不符")

// CheckOnline 并发检测指定地址族能否上网（timeout 内必返回）。
// 连通性：直接 TCP 连接国内外知名公共 DNS 的 443 端口（不依赖 DNS 和单一服务）；
// 公网地址：尽力通过 IP 回显服务获取（失败不影响连通性结论）。
func CheckOnline(ctx context.Context, v6 bool, timeout time.Duration) OnlineResult {
	ctx, cancel := context.WithTimeout(ctx, timeout)
	defer cancel()
	type target struct{ addr, name string }
	var dials []target
	network := "tcp4"
	if v6 {
		network = "tcp6"
		dials = []target{
			{"[2400:3200::1]:443", "阿里 DNS"},
			{"[2402:4e00::]:443", "腾讯 DNSPod"},
			{"[2606:4700:4700::1111]:443", "Cloudflare"},
			{"[2001:4860:4860::8888]:443", "Google"},
		}
	} else {
		dials = []target{
			{"223.5.5.5:443", "阿里 DNS"},
			{"119.29.29.29:443", "腾讯 DNSPod"},
			{"1.1.1.1:443", "Cloudflare"},
		}
	}
	okCh := make(chan string, len(dials))
	errCh := make(chan string, len(dials))
	for _, d := range dials {
		go func(d target) {
			var dl net.Dialer
			c, err := dl.DialContext(ctx, network, d.addr)
			if err != nil {
				errCh <- err.Error()
				return
			}
			c.Close()
			okCh <- d.name
		}(d)
	}
	ipCh := make(chan string, 1)
	go func() {
		ipCtx, ipCancel := context.WithCancel(ctx)
		defer ipCancel()
		var srcs []string
		if v6 {
			srcs = []string{
				"https://ifconfig.me/ip",
				"https://ipv6.icanhazip.com",
				"https://v6.ident.me",
				"https://[2606:4700:4700::1111]/cdn-cgi/trace",
			}
		} else {
			srcs = []string{
				"https://ip.3322.net",
				"https://ddns.oray.com/checkip",
				"https://ifconfig.me/ip",
				"https://v4.ident.me",
				"https://ipv4.icanhazip.com",
			}
		}
		res := make(chan string, len(srcs))
		for _, u := range srcs {
			go func(u string) {
				ip, err := fetchIP(ipCtx, network, u)
				if err != nil {
					ip = ""
				}
				res <- ip
			}(u)
		}
		for range srcs {
			if ip := <-res; ip != "" {
				ipCh <- ip
				return
			}
		}
		ipCh <- ""
	}()

	var r OnlineResult
	fails := 0
	gotIP := false
loop:
	for {
		select {
		case name := <-okCh:
			if !r.OK {
				r.OK, r.Source = true, name
			}
			if gotIP {
				break loop
			}
		case e := <-errCh:
			fails++
			r.Err = e
			if fails == len(dials) && !r.OK {
				break loop
			}
		case ip := <-ipCh:
			gotIP = true
			if ip != "" {
				r.Public = ip
				if !r.OK {
					r.OK, r.Source = true, "IP 回显服务"
				}
			}
			if r.OK {
				break loop
			}
		case <-ctx.Done():
			break loop
		}
	}
	if r.OK {
		r.Err = ""
	} else if r.Err == "" || ctx.Err() != nil {
		r.Err = "连接外网超时"
	}
	return r
}

// RunDiagnosis 完整网络诊断，所有子项并发执行，总时长约 ≤ timeout
func RunDiagnosis(ctx context.Context, timeout time.Duration) *DiagReport {
	start := time.Now()
	rep := &DiagReport{}
	var wg sync.WaitGroup
	wg.Add(3)
	go func() { defer wg.Done(); rep.IPv6 = CheckOnline(ctx, true, timeout) }()
	go func() { defer wg.Done(); rep.IPv4 = CheckOnline(ctx, false, timeout) }()
	go func() {
		defer wg.Done()
		dctx, cancel := context.WithTimeout(ctx, timeout)
		defer cancel()
		ips, err := net.DefaultResolver.LookupIP(dctx, "ip6", "www.qq.com")
		if err == nil && len(ips) > 0 {
			rep.DNSv6 = true
			return
		}
		ips, err = net.DefaultResolver.LookupIP(dctx, "ip6", "cloudflare.com")
		rep.DNSv6 = err == nil && len(ips) > 0
	}()
	rep.Adapters, _ = ListAdapters()
	wg.Wait()

	rep.LocalAddrs, _ = ListLocalAddrs(rep.IPv6.Public, rep.IPv6.OK, rep.IPv4.Public)
	for _, l := range rep.LocalAddrs {
		if l.Kind == KindIPv6 && l.Addr.As16()[0]&0xfe != 0xfc {
			rep.LocalV6 = append(rep.LocalV6, l.Addr.String())
		}
	}
	if rep.IPv4.OK {
		rep.IPv4NAT = true
		for _, a := range rep.Adapters {
			for _, ip := range a.IPv4 {
				if ip == rep.IPv4.Public {
					rep.IPv4NAT = false
				}
			}
		}
	}
	rep.Elapsed = time.Since(start)
	return rep
}
