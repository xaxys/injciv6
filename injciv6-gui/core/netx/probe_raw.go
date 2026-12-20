package netx

import (
	"context"
	"errors"
	"net/netip"
	"sync/atomic"
	"syscall"
	"time"

	"golang.org/x/sys/windows"
)

const soRcvTimeo = 0x1006

// probeOnePortRaw 使用原生阻塞 Winsock UDP 套接字（保留 SIO_UDP_CONNRESET 默认行为）
func probeOnePortRaw(ctx context.Context, target netip.Addr, port int, timeout time.Duration) PortProbe {
	res := PortProbe{Port: port, Outcome: ProbeTimeout}
	var wsa windows.WSAData
	if err := windows.WSAStartup(uint32(0x0202), &wsa); err == nil {
		defer windows.WSACleanup()
	}

	var sa windows.Sockaddr
	family := windows.AF_INET
	if target.Is6() && !target.Is4In6() {
		family = windows.AF_INET6
		sa = &windows.SockaddrInet6{Port: port, Addr: target.As16()}
	} else {
		sa = &windows.SockaddrInet4{Port: port, Addr: target.Unmap().As4()}
	}
	fd, err := windows.Socket(family, windows.SOCK_DGRAM, windows.IPPROTO_UDP)
	if err != nil {
		res.Outcome, res.Err = classifySendErr(err)
		return res
	}
	defer windows.Closesocket(fd)
	_ = windows.SetsockoptInt(fd, windows.SOL_SOCKET, soRcvTimeo, 150)

	deadline := time.Now().Add(timeout)
	if d, ok := ctx.Deadline(); ok && d.Before(deadline) {
		deadline = d
	}
	seqBase := atomic.AddUint32(&probeSeq, 16)
	sentAt := map[uint32]time.Time{}
	resendAt := []time.Duration{0, 300 * time.Millisecond, 800 * time.Millisecond, 1500 * time.Millisecond}
	start := time.Now()
	nextSend := 0
	sawReset := false
	var lastSendErr error
	buf := make([]byte, 2048)

	for time.Now().Before(deadline) {
		if ctx.Err() != nil {
			break
		}
		for nextSend < len(resendAt) && time.Since(start) >= resendAt[nextSend] {
			seq := seqBase + uint32(nextSend)
			sentAt[seq] = time.Now()
			if err := windows.Sendto(fd, BuildProbeReq(seq, nowMs()), 0, sa); err != nil {
				lastSendErr = err
				if o, _ := classifySendErr(err); o == ProbeNoRoute {
					res.Outcome, res.Err = ProbeNoRoute, err
					return res
				}
			}
			nextSend++
		}
		n, _, err := windows.Recvfrom(fd, buf, 0)
		if err != nil {
			var errno syscall.Errno
			if errors.As(err, &errno) {
				switch errno {
				case 10060, 10035: // 超时：继续等
					continue
				case 10054: // ICMP 端口不可达
					sawReset = true
					continue
				case 10040: // 包过大（不可能是有效应答）
					continue
				}
			}
			res.Outcome, res.Err = classifySendErr(err)
			return res
		}
		r, ok := ParseProbeResp(buf[:n])
		if !ok {
			continue
		}
		t0, known := sentAt[r.Seq]
		if !known {
			continue
		}
		res.Outcome = ProbeOK
		res.RTT = time.Since(t0)
		res.Resp = r
		return res
	}
	if sawReset {
		res.Outcome = ProbeConnReset
		return res
	}
	if lastSendErr != nil && nextSend > 0 {
		res.Outcome, res.Err = classifySendErr(lastSendErr)
		if res.Outcome == ProbeLocalError {
			res.Outcome = ProbeTimeout
		}
	}
	return res
}
