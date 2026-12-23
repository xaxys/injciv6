package netx

import (
	"context"
	"encoding/binary"
	"errors"
	"fmt"
	"net"
	"net/netip"
	"sync"
	"sync/atomic"
	"syscall"
	"time"
)

// ===== Wire Protocol v2（与 inc/overlay_proto.h 字节级一致，线上大端）=====

var overlayMagic = [4]byte{0x49, 0x43, 0x56, 0x36} // "ICV6"

const (
	protoTag     = 0x5A
	protoVersion = 0x02

	MsgProbeReq  = 0x20
	MsgProbeResp = 0x21

	ProbeReqLen  = 20
	ProbeRespLen = 48

	HdrFlagHostOrigin  = 0x01
	HdrFlagP2PAllowed  = 0x02
	HdrFlagLobbyActive = 0x04

	ResponderDLL = 1
	ResponderGUI = 2
)

// ProbeResp 测通应答
type ProbeResp struct {
	HdrFlags      byte
	Seq           uint32
	EchoTsMs      uint64
	ResponderKind byte
	LobbyActive   bool
	PeerCount     int
	P2PPolicy     byte
	HostGamePort  uint16
	ObsAddr       netip.AddrPort // 房主看到的我的公网地址/端口
}

func writeHdr(b []byte, msgType, flags byte) {
	copy(b[0:4], overlayMagic[:])
	b[4] = protoTag
	b[5] = protoVersion
	b[6] = msgType
	b[7] = flags
}

func isOverlay(b []byte) bool {
	return len(b) >= 8 && b[0] == overlayMagic[0] && b[1] == overlayMagic[1] &&
		b[2] == overlayMagic[2] && b[3] == overlayMagic[3] && b[4] == protoTag && b[5] == protoVersion
}

// BuildProbeReq 构造 20 字节 PROBE_REQ
func BuildProbeReq(seq uint32, tsMs uint64) []byte {
	b := make([]byte, ProbeReqLen)
	writeHdr(b, MsgProbeReq, 0)
	binary.BigEndian.PutUint32(b[8:], seq)
	binary.BigEndian.PutUint64(b[12:], tsMs)
	return b
}

// ParseProbeReq 解析 PROBE_REQ
func ParseProbeReq(b []byte) (seq uint32, ts uint64, ok bool) {
	if !isOverlay(b) || b[6] != MsgProbeReq || len(b) < ProbeReqLen {
		return 0, 0, false
	}
	return binary.BigEndian.Uint32(b[8:]), binary.BigEndian.Uint64(b[12:]), true
}

// BuildProbeResp 构造 48 字节 PROBE_RESP
func BuildProbeResp(r *ProbeResp) []byte {
	b := make([]byte, ProbeRespLen)
	writeHdr(b, MsgProbeResp, r.HdrFlags)
	binary.BigEndian.PutUint32(b[8:], r.Seq)
	binary.BigEndian.PutUint64(b[12:], r.EchoTsMs)
	b[20] = r.ResponderKind
	if r.LobbyActive {
		b[21] = 1
	}
	b[22] = byte(r.PeerCount)
	b[23] = r.P2PPolicy
	binary.BigEndian.PutUint16(b[24:], r.HostGamePort)
	if r.ObsAddr.IsValid() {
		a := r.ObsAddr.Addr().Unmap()
		if a.Is4() {
			b[26] = 1
			v := a.As4()
			copy(b[32:], v[:])
		} else {
			b[26] = 2
			v := a.As16()
			copy(b[32:], v[:])
		}
		binary.BigEndian.PutUint16(b[28:], r.ObsAddr.Port())
	}
	return b
}

// ParseProbeResp 解析 PROBE_RESP
func ParseProbeResp(b []byte) (*ProbeResp, bool) {
	if !isOverlay(b) || b[6] != MsgProbeResp || len(b) < ProbeRespLen {
		return nil, false
	}
	r := &ProbeResp{
		HdrFlags:      b[7],
		Seq:           binary.BigEndian.Uint32(b[8:]),
		EchoTsMs:      binary.BigEndian.Uint64(b[12:]),
		ResponderKind: b[20],
		LobbyActive:   b[21] != 0,
		PeerCount:     int(b[22]),
		P2PPolicy:     b[23],
		HostGamePort:  binary.BigEndian.Uint16(b[24:]),
	}
	port := binary.BigEndian.Uint16(b[28:])
	switch b[26] {
	case 1:
		var a [4]byte
		copy(a[:], b[32:36])
		r.ObsAddr = netip.AddrPortFrom(netip.AddrFrom4(a), port)
	case 2:
		var a [16]byte
		copy(a[:], b[32:48])
		r.ObsAddr = netip.AddrPortFrom(netip.AddrFrom16(a), port)
	}
	return r, true
}

func nowMs() uint64 { return uint64(time.Now().UnixMilli()) }

// ===== 客机：一键测通 =====

// ProbeOutcome 测通结果分类
type ProbeOutcome int

const (
	ProbeOK        ProbeOutcome = iota // 收到应答
	ProbeConnReset                     // 收到 ICMP 端口不可达（10054）：网络通，但对方端口没人监听
	ProbeTimeout                       // 无任何回应：防火墙/光猫拦截或地址错误
	ProbeNoRoute                       // 本机没有到该地址族的路由（如无 IPv6）
	ProbeResolveFail                   // 域名解析失败
	ProbeLocalError                    // 本机其它错误
)

// PortProbe 单个端口的探测结果
type PortProbe struct {
	Port    int
	Outcome ProbeOutcome
	RTT     time.Duration
	Resp    *ProbeResp
	Err     error
}

// ProbeReport 一次测通的完整结果
type ProbeReport struct {
	Target   netip.Addr
	Input    *HostInput
	Ports    []PortProbe
	Best     ProbeOutcome
	BestResp *ProbeResp
	BestRTT  time.Duration
	Elapsed  time.Duration
	Title    string // 一句话结论
	Detail   string // 大白话解释与下一步建议
	Level    int    // 0=成功 1=警告 2=失败
}

var probeSeq uint32

// ProbeHost 向房主的 62056（游戏会话口）和 62900（房间发现口）发送 PROBE_REQ，
// 在 timeout（建议 2.5s）内给出明确结论。
func ProbeHost(ctx context.Context, in *HostInput, timeout time.Duration) *ProbeReport {
	start := time.Now()
	rep := &ProbeReport{Input: in}
	if timeout <= 0 {
		timeout = 2500 * time.Millisecond
	}

	// 1. 解析目标
	var target netip.Addr
	if in.Kind == KindDomain {
		rctx, cancel := context.WithTimeout(ctx, 2*time.Second)
		ips, err := net.DefaultResolver.LookupNetIP(rctx, "ip", in.Host)
		cancel()
		if err != nil || len(ips) == 0 {
			rep.Best = ProbeResolveFail
			rep.Elapsed = time.Since(start)
			rep.Level = 2
			rep.Title = "✖ 域名解析失败"
			rep.Detail = fmt.Sprintf("无法解析域名 %s。请检查域名是否填对，或直接让房主发 IP 地址/分享码。", in.Host)
			return rep
		}
		target = pickPreferred(ips)
	} else {
		a, err := netip.ParseAddr(in.Host)
		if err != nil {
			rep.Best = ProbeLocalError
			rep.Level = 2
			rep.Title = "✖ 地址无效"
			rep.Detail = err.Error()
			return rep
		}
		target = a
	}
	rep.Target = target

	// 2. 并发探测两个端口
	ports := []int{GamePort, LobbyPortFirst}
	results := make([]PortProbe, len(ports))
	var wg sync.WaitGroup
	for i, p := range ports {
		wg.Add(1)
		go func(i, p int) {
			defer wg.Done()
			results[i] = probeOnePort(ctx, target, p, timeout)
		}(i, p)
	}
	wg.Wait()
	rep.Ports = results
	rep.Elapsed = time.Since(start)

	// 3. 汇总
	rep.Best = ProbeLocalError
	rank := map[ProbeOutcome]int{ProbeOK: 0, ProbeConnReset: 1, ProbeTimeout: 2, ProbeNoRoute: 3, ProbeResolveFail: 4, ProbeLocalError: 5}
	for _, r := range results {
		if rank[r.Outcome] < rank[rep.Best] || (r.Outcome == ProbeOK && rep.BestResp == nil) {
			rep.Best = r.Outcome
			if r.Outcome == ProbeOK {
				rep.BestResp = r.Resp
				rep.BestRTT = r.RTT
			}
		}
	}
	describeProbe(rep)
	return rep
}

func pickPreferred(ips []netip.Addr) netip.Addr {
	for _, ip := range ips {
		if ip.Is6() && !ip.Is4In6() {
			return ip
		}
	}
	return ips[0].Unmap()
}

func probeOnePort(ctx context.Context, target netip.Addr, port int, timeout time.Duration) PortProbe {
	// 注意：Go 标准库会对 UDP 套接字关闭 SIO_UDP_CONNRESET，导致无法感知 ICMP 端口不可达（10054）。
	// 这里直接使用原生 Winsock 套接字，以便区分“房主电脑在线但没开房”与“被防火墙拦截”。
	return probeOnePortRaw(ctx, target, port, timeout)
}

func probeOnePortGo(ctx context.Context, target netip.Addr, port int, timeout time.Duration) PortProbe {
	res := PortProbe{Port: port, Outcome: ProbeTimeout}
	raddr := net.UDPAddrFromAddrPort(netip.AddrPortFrom(target, uint16(port)))
	network := "udp4"
	if target.Is6() && !target.Is4In6() {
		network = "udp6"
	}
	conn, err := net.DialUDP(network, nil, raddr)
	if err != nil {
		res.Outcome, res.Err = classifySendErr(err)
		return res
	}
	defer conn.Close()

	deadline := time.Now().Add(timeout)
	if d, ok := ctx.Deadline(); ok && d.Before(deadline) {
		deadline = d
	}
	_ = conn.SetReadDeadline(deadline)

	seqBase := atomic.AddUint32(&probeSeq, 16)
	sent := map[uint32]time.Time{}
	var sendMu sync.Mutex
	send := func(i uint32) error {
		seq := seqBase + i
		sendMu.Lock()
		sent[seq] = time.Now()
		sendMu.Unlock()
		_, err := conn.Write(BuildProbeReq(seq, nowMs()))
		return err
	}
	if err := send(0); err != nil {
		res.Outcome, res.Err = classifySendErr(err)
		return res
	}
	// 后台重发（UDP 可能丢包）：300ms、800ms、1500ms
	stop := make(chan struct{})
	defer close(stop)
	go func() {
		for i, d := range []time.Duration{300, 800, 1500} {
			select {
			case <-stop:
				return
			case <-ctx.Done():
				return
			case <-time.After(d * time.Millisecond):
				_ = send(uint32(i + 1))
			}
		}
	}()

	buf := make([]byte, 2048)
	sawReset := false
	for {
		n, err := conn.Read(buf)
		if err != nil {
			if isConnReset(err) {
				// 对方回了 ICMP 端口不可达；继续等其它重发，可能 DLL 稍后开始监听
				sawReset = true
				if time.Until(deadline) > 0 {
					continue
				}
			}
			if sawReset {
				res.Outcome = ProbeConnReset
				res.Err = err
				return res
			}
			if ne, ok := err.(net.Error); ok && ne.Timeout() {
				res.Outcome = ProbeTimeout
				return res
			}
			res.Outcome, res.Err = classifySendErr(err)
			return res
		}
		r, ok := ParseProbeResp(buf[:n])
		if !ok {
			continue
		}
		sendMu.Lock()
		t0, known := sent[r.Seq]
		sendMu.Unlock()
		if !known {
			continue
		}
		res.Outcome = ProbeOK
		res.RTT = time.Since(t0)
		res.Resp = r
		return res
	}
}

func isConnReset(err error) bool {
	var errno syscall.Errno
	if errors.As(err, &errno) {
		return errno == 10054 // WSAECONNRESET
	}
	return false
}

func classifySendErr(err error) (ProbeOutcome, error) {
	var errno syscall.Errno
	if errors.As(err, &errno) {
		switch errno {
		case 10051, 10065, 10049, 10047: // 网络不可达 / 主机不可达 / 地址不可用 / 地址族不支持
			return ProbeNoRoute, err
		case 10054:
			return ProbeConnReset, err
		}
	}
	return ProbeLocalError, err
}

func describeProbe(rep *ProbeReport) {
	is6 := rep.Target.Is6() && !rep.Target.Is4In6()
	switch rep.Best {
	case ProbeOK:
		r := rep.BestResp
		rtt := rep.BestRTT.Milliseconds()
		rep.Level = 0
		if r.ResponderKind == ResponderDLL {
			if r.LobbyActive {
				rep.Title = fmt.Sprintf("✔ 通畅！房主已开房（延迟 %d ms，房间内 %d 人）", rtt, r.PeerCount)
				rep.Detail = "网络完全没问题。点击「一键加入」注入后，进游戏 → 多人游戏 → 局域网 → 刷新即可看到房间。"
			} else {
				rep.Title = fmt.Sprintf("✔ 通畅！房主已准备好（延迟 %d ms）", rtt)
				rep.Detail = "房主已注入联机助手，但还没在游戏里创建房间。你可以先注入，等房主建好房后在局域网列表刷新。"
			}
		} else {
			rep.Title = fmt.Sprintf("✔ 网络通畅！房主助手在线（延迟 %d ms）", rtt)
			rep.Detail = "你和房主之间的网络/防火墙都没问题。房主还没开房：请让房主关闭「测通应答」后注入并在游戏里创建局域网房间。"
		}
		if r.ObsAddr.IsValid() {
			rep.Detail += fmt.Sprintf("\r\n（房主看到你的地址：%s）", r.ObsAddr.String())
		}
	case ProbeConnReset:
		rep.Level = 1
		rep.Title = "⚠ 能连到房主电脑，但房主还没开房"
		rep.Detail = "房主电脑在线且没被防火墙拦，但 62056/62900 端口没有程序在监听。\r\n请让房主：①在「我要当房主」点「一键开房注入」；②进游戏创建局域网房间（或点「测通应答」再测一次）。"
	case ProbeTimeout:
		rep.Level = 2
		rep.Title = "✖ 收不到房主任何回应"
		rep.Detail = "可能原因（按常见程度）：\r\n① 房主 Windows 防火墙拦截 → 让房主点「一键放行防火墙」；\r\n② 房主还没打开助手的「测通应答」或没注入 → 请房主先开启再测；\r\n"
		if is6 {
			rep.Detail += "③ 房主光猫/路由器的 IPv6 防火墙拦截入站 → 登录光猫把「IPv6 防火墙/安全级别」调低或关闭；\r\n④ 房主地址填错或已变化（IPv6 地址可能每天变化）→ 让房主重新复制最新地址。"
		} else {
			rep.Detail += "③ 地址填错/不在同一个虚拟局域网 → 确认双方虚拟网都已连接；公网 IPv4 需房主拥有公网宽带并在路由器设 DMZ 或映射 UDP 62056、62900。"
		}
	case ProbeNoRoute:
		rep.Level = 2
		if is6 {
			rep.Title = "✖ 你的电脑没有可用的 IPv6 网络"
			rep.Detail = "房主是 IPv6 地址，但你这边没有 IPv6，无法直接连接。\r\n解决：到「工具与诊断」检查 IPv6；或在光猫/路由器开启 IPv6；或双方改用虚拟局域网（ZeroTier/Tailscale 等）。"
		} else {
			rep.Title = "✖ 本机到该地址没有可用路由"
			rep.Detail = "请检查虚拟局域网是否已连接、地址是否属于同一个虚拟网。"
		}
	case ProbeResolveFail:
		rep.Level = 2
		rep.Title = "✖ 域名解析失败"
	default:
		rep.Level = 2
		rep.Title = "✖ 测试失败（本机网络错误）"
		for _, p := range rep.Ports {
			if p.Err != nil {
				rep.Detail = TranslateError(p.Err)
				break
			}
		}
	}
}

// ===== 房主：GUI 临时测通应答 =====

// Responder 在 62056 / 62900（IPv4 + IPv6）上应答 PROBE_REQ（responder_kind=2）。
// 仅用于开房前测通，必须在注入/建房前关闭以免占用游戏端口。
type Responder struct {
	mu      sync.Mutex
	conns   []*net.UDPConn
	running bool
	Hits    atomic.Int64
	OnHit   func(from netip.AddrPort)
}

// Start 启动；返回成功监听的地址列表与失败信息
func (r *Responder) Start() (listening []string, failed []string, err error) {
	r.mu.Lock()
	defer r.mu.Unlock()
	if r.running {
		return nil, nil, errors.New("测通应答已在运行")
	}
	type ep struct {
		network string
		addr    string
	}
	eps := []ep{
		{"udp4", fmt.Sprintf("0.0.0.0:%d", GamePort)},
		{"udp6", fmt.Sprintf("[::]:%d", GamePort)},
		{"udp4", fmt.Sprintf("0.0.0.0:%d", LobbyPortFirst)},
		{"udp6", fmt.Sprintf("[::]:%d", LobbyPortFirst)},
	}
	for _, e := range eps {
		ua, _ := net.ResolveUDPAddr(e.network, e.addr)
		c, lerr := net.ListenUDP(e.network, ua)
		if lerr != nil {
			failed = append(failed, e.addr+"（"+TranslateError(lerr)+"）")
			continue
		}
		r.conns = append(r.conns, c)
		listening = append(listening, e.addr)
		go r.serve(c)
	}
	if len(r.conns) == 0 {
		return nil, failed, errors.New("所有端口都被占用（游戏可能已经建房），无需测通应答")
	}
	r.running = true
	return listening, failed, nil
}

func (r *Responder) serve(c *net.UDPConn) {
	buf := make([]byte, 2048)
	for {
		n, from, err := c.ReadFromUDPAddrPort(buf)
		if err != nil {
			if isConnReset(err) {
				continue
			}
			return // closed
		}
		seq, ts, ok := ParseProbeReq(buf[:n])
		if !ok {
			continue
		}
		resp := BuildProbeResp(&ProbeResp{
			HdrFlags:      HdrFlagHostOrigin,
			Seq:           seq,
			EchoTsMs:      ts,
			ResponderKind: ResponderGUI,
			HostGamePort:  GamePort,
			ObsAddr:       netip.AddrPortFrom(from.Addr().Unmap(), from.Port()),
		})
		_, _ = c.WriteToUDPAddrPort(resp, from)
		r.Hits.Add(1)
		if cb := r.OnHit; cb != nil {
			cb(from)
		}
	}
}

// Stop 停止并释放端口
func (r *Responder) Stop() {
	r.mu.Lock()
	defer r.mu.Unlock()
	for _, c := range r.conns {
		_ = c.Close()
	}
	r.conns = nil
	r.running = false
}

// Running 是否运行中
func (r *Responder) Running() bool {
	r.mu.Lock()
	defer r.mu.Unlock()
	return r.running
}
