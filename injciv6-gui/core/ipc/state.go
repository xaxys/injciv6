package ipc

import (
	"bytes"
	"errors"
	"fmt"
	"net/netip"
	"sync"
	"sync/atomic"
	"time"
	"unsafe"

	"injciv6-gui/core/winx"

	"golang.org/x/sys/windows"
)

// ===== 与 inc/injciv6_ipc.h 严格一致的二进制布局（小端，pack(8)）=====

const (
	IPCMagic      = 0x36564349
	IPCABIVersion = 2
	MaxPeers      = 32
	LogLines      = 32
	LogLineLen    = 160
	StateSize     = 10304
	PeerSize      = 128
)

// DLL 状态
const (
	DllInit         = 0
	DllReady        = 1
	DllHostActive   = 2
	DllClientActive = 3
	DllError        = 4
	DllUnloading    = 5
)

// flags
const (
	FlagP2PEnabled        = 1 << 0
	FlagVlanFanout        = 1 << 1
	FlagHostConnected     = 1 << 2
	FlagIPv6Ready         = 1 << 3
	FlagIPv4Ready         = 1 << 4
	FlagGameSocketActive  = 1 << 5
	FlagLobbyActive       = 1 << 6
	FlagEnginePatchCfg    = 1 << 7
	FlagHooksActive       = 1 << 8
	FlagConfigError       = 1 << 9
	FlagResolveFailed     = 1 << 10
	FlagSearching         = 1 << 11
)

// patch_status
const (
	PatchNetIntroApplied   = 1 << 0
	PatchEnetApplied       = 1 << 1
	PatchNetIntroNoMatch   = 1 << 2
	PatchEnetNoMatch       = 1 << 3
	PatchDisabled          = 1 << 4
	PatchNotCiv6           = 1 << 5
	PatchError             = 1 << 6
	PatchRelayBcastApplied = 1 << 7
	PatchRelayBcastNoMatch = 1 << 8
)

// link_type
const (
	LinkNone       = 0
	LinkP2P        = 1
	LinkRelay      = 2
	LinkHostDirect = 3
	LinkNative     = 4
)

// peer state
const (
	PeerEmpty      = 0
	PeerConnecting = 1
	PeerConnected  = 2
	PeerTimeout    = 3
)

type rawPeer struct {
	Vip           [4]byte  // 0
	LinkType      uint8    // 4
	State         uint8    // 5
	IsHost        uint8    // 6
	AddrFamily    uint8    // 7
	Port          uint16   // 8
	RttMs         uint16   // 10
	LastSeenAgoMs uint32   // 12
	TxPackets     uint64   // 16
	RxPackets     uint64   // 24
	TxBytes       uint64   // 32
	RxBytes       uint64   // 40
	RealAddr      [16]byte // 48
	RealAddrStr   [64]byte // 64
}

type rawState struct {
	Magic             uint32   // 0
	AbiVersion        uint32   // 4
	StructSize        uint32   // 8
	Seq               uint32   // 12
	Pid               uint32   // 16
	DllState          uint32   // 20
	Role              uint8    // 24
	Mode              uint8    // 25
	GameKind          uint8    // 26
	Reserved0         uint8    // 27
	Flags             uint32   // 28
	LocalVip          [4]byte  // 32
	HostVip           [4]byte  // 36
	PatchStatus       uint32   // 40
	ConfigReloadCount uint32   // 44
	ConfigSeq         uint32   // 48
	HostEpoch         uint32   // 52
	LastWsaError      int32    // 56
	PeerCount         uint32   // 60
	StartTimeUnixMs   uint64   // 64
	LastUpdateUnixMs  uint64   // 72
	TxPackets         uint64   // 80
	RxPackets         uint64   // 88
	TxBytes           uint64   // 96
	RxBytes           uint64   // 104
	RelayedPackets    uint64   // 112
	DirectPackets     uint64   // 120
	FanoutPackets     uint64   // 128
	DroppedPackets    uint64   // 136
	DllVersion        uint32   // 144
	LogHead           uint32   // 148
	HostRttMs         uint16   // 152
	GamePort          uint16   // 154
	LobbyPort         uint16   // 156
	Reserved1         uint16   // 158
	HostAddress       [128]byte
	LogPath           [520]byte
	LastErrorMsg      [256]byte
	Reserved2         [24]byte
	Peers             [MaxPeers]rawPeer
	LogLinesBuf       [LogLines][LogLineLen]byte
}

// 编译期布局校验（任一不等都会编译失败）
var (
	_ [StateSize - unsafe.Sizeof(rawState{})]byte
	_ [unsafe.Sizeof(rawState{}) - StateSize]byte
	_ [PeerSize - unsafe.Sizeof(rawPeer{})]byte
	_ [unsafe.Sizeof(rawPeer{}) - PeerSize]byte
	_ [1088 - unsafe.Offsetof(rawState{}.Peers)]byte
	_ [unsafe.Offsetof(rawState{}.Peers) - 1088]byte
	_ [5184 - unsafe.Offsetof(rawState{}.LogLinesBuf)]byte
	_ [unsafe.Offsetof(rawState{}.LogLinesBuf) - 5184]byte
	_ [160 - unsafe.Offsetof(rawState{}.HostAddress)]byte
	_ [unsafe.Offsetof(rawState{}.HostAddress) - 160]byte
	_ [64 - unsafe.Offsetof(rawPeer{}.RealAddrStr)]byte
	_ [unsafe.Offsetof(rawPeer{}.RealAddrStr) - 64]byte
)

// Peer 解码后的玩家信息
type Peer struct {
	VIP        netip.Addr
	LinkType   int
	State      int
	IsHost     bool
	Family     int
	Port       int
	RTT        int // ms，-1 未知
	LastSeen   time.Duration
	TxPackets  uint64
	RxPackets  uint64
	TxBytes    uint64
	RxBytes    uint64
	RealAddr   string
}

// Snapshot 一次一致性快照
type Snapshot struct {
	PID               uint32
	DllState          int
	Role              int // 0 客机 1 房主
	Mode              int
	GameKind          int
	Flags             uint32
	LocalVIP          netip.Addr
	HostVIP           netip.Addr
	PatchStatus       uint32
	ConfigReloadCount uint32
	ConfigSeq         uint32
	HostEpoch         uint32
	LastWsaError      int32
	StartTime         time.Time
	LastUpdate        time.Time
	TxPackets         uint64
	RxPackets         uint64
	TxBytes           uint64
	RxBytes           uint64
	Relayed           uint64
	Direct            uint64
	Fanout            uint64
	Dropped           uint64
	DllVersion        uint32
	HostRTT           int
	GamePort          int
	LobbyPort         int
	HostAddress       string
	LogPath           string
	LastError         string
	Peers             []Peer
	Log               []string // 旧→新
	Alive             bool     // DLL 心跳在 3 秒内
}

// Has 判断 flag
func (s *Snapshot) Has(flag uint32) bool { return s.Flags&flag != 0 }

// VersionString DLL 版本
func (s *Snapshot) VersionString() string {
	return fmt.Sprintf("%d.%d.%d", s.DllVersion>>16, (s.DllVersion>>8)&0xFF, s.DllVersion&0xFF)
}

func cstr(b []byte) string {
	if i := bytes.IndexByte(b, 0); i >= 0 {
		b = b[:i]
	}
	return string(bytes.ToValidUTF8(b, []byte("?")))
}

func vip(b [4]byte) netip.Addr {
	a := netip.AddrFrom4(b)
	if a.IsUnspecified() {
		return netip.Addr{}
	}
	return a
}

func decode(r *rawState) *Snapshot {
	s := &Snapshot{
		PID: r.Pid, DllState: int(r.DllState), Role: int(r.Role), Mode: int(r.Mode), GameKind: int(r.GameKind),
		Flags: r.Flags, LocalVIP: vip(r.LocalVip), HostVIP: vip(r.HostVip), PatchStatus: r.PatchStatus,
		ConfigReloadCount: r.ConfigReloadCount, ConfigSeq: r.ConfigSeq, HostEpoch: r.HostEpoch,
		LastWsaError: r.LastWsaError,
		TxPackets: r.TxPackets, RxPackets: r.RxPackets, TxBytes: r.TxBytes, RxBytes: r.RxBytes,
		Relayed: r.RelayedPackets, Direct: r.DirectPackets, Fanout: r.FanoutPackets, Dropped: r.DroppedPackets,
		DllVersion: r.DllVersion, HostRTT: -1, GamePort: int(r.GamePort), LobbyPort: int(r.LobbyPort),
		HostAddress: cstr(r.HostAddress[:]), LogPath: cstr(r.LogPath[:]), LastError: cstr(r.LastErrorMsg[:]),
	}
	if r.StartTimeUnixMs > 0 {
		s.StartTime = time.UnixMilli(int64(r.StartTimeUnixMs))
	}
	if r.LastUpdateUnixMs > 0 {
		s.LastUpdate = time.UnixMilli(int64(r.LastUpdateUnixMs))
		d := time.Since(s.LastUpdate)
		s.Alive = d < 3*time.Second && d > -10*time.Second
	}
	if r.HostRttMs != 0xFFFF {
		s.HostRTT = int(r.HostRttMs)
	}
	n := int(r.PeerCount)
	if n > MaxPeers {
		n = MaxPeers
	}
	for i := 0; i < n; i++ {
		p := &r.Peers[i]
		if p.State == PeerEmpty {
			continue
		}
		peer := Peer{
			VIP: vip(p.Vip), LinkType: int(p.LinkType), State: int(p.State), IsHost: p.IsHost != 0,
			Family: int(p.AddrFamily), Port: int(p.Port), RTT: -1, LastSeen: time.Duration(p.LastSeenAgoMs) * time.Millisecond,
			TxPackets: p.TxPackets, RxPackets: p.RxPackets, TxBytes: p.TxBytes, RxBytes: p.RxBytes,
			RealAddr: cstr(p.RealAddrStr[:]),
		}
		if p.RttMs != 0xFFFF {
			peer.RTT = int(p.RttMs)
		}
		if peer.RealAddr == "" {
			switch p.AddrFamily {
			case 1:
				var a [4]byte
				copy(a[:], p.RealAddr[:4])
				peer.RealAddr = netip.AddrPortFrom(netip.AddrFrom4(a), p.Port).String()
			case 2:
				peer.RealAddr = netip.AddrPortFrom(netip.AddrFrom16(p.RealAddr), p.Port).String()
			}
		}
		s.Peers = append(s.Peers, peer)
	}
	// 日志环：最新行 = (log_head-1)%32
	head := int(r.LogHead)
	cnt := head
	if cnt > LogLines {
		cnt = LogLines
	}
	for i := head - cnt; i < head; i++ {
		line := cstr(r.LogLinesBuf[i%LogLines][:])
		if line != "" {
			s.Log = append(s.Log, line)
		}
	}
	return s
}

// ptrFromAddr 将 MapViewOfFile 返回的地址转换为指针（非 Go 堆内存，GC 不会移动）
func ptrFromAddr(addr uintptr) unsafe.Pointer {
	return *(*unsafe.Pointer)(unsafe.Pointer(&addr))
}

// ErrNoState 共享内存不存在（DLL 未注入或旧版 DLL）
var ErrNoState = errors.New("未找到 DLL 状态（未注入或 DLL 版本过旧）")

// StateReader 共享内存读取器（线程安全）
type StateReader struct {
	mu     sync.Mutex
	pid    uint32
	handle windows.Handle
	addr   uintptr
}

func (sr *StateReader) closeLocked() {
	if sr.addr != 0 {
		_ = windows.UnmapViewOfFile(sr.addr)
		sr.addr = 0
	}
	if sr.handle != 0 {
		_ = windows.CloseHandle(sr.handle)
		sr.handle = 0
	}
	sr.pid = 0
}

// Close 释放映射
func (sr *StateReader) Close() {
	sr.mu.Lock()
	defer sr.mu.Unlock()
	sr.closeLocked()
}

// Read 读取 pid 对应 DLL 的一致性快照
func (sr *StateReader) Read(pid uint32) (*Snapshot, error) {
	sr.mu.Lock()
	defer sr.mu.Unlock()
	if pid == 0 {
		sr.closeLocked()
		return nil, ErrNoState
	}
	if sr.pid != pid || sr.addr == 0 {
		sr.closeLocked()
		h, err := winx.OpenFileMapping(fmt.Sprintf(`Local\InjCiv6State_%d`, pid), windows.FILE_MAP_READ)
		if err != nil {
			if errors.Is(err, windows.ERROR_FILE_NOT_FOUND) {
				return nil, ErrNoState
			}
			return nil, fmt.Errorf("打开 DLL 状态失败：%w", err)
		}
		addr, err := windows.MapViewOfFile(h, windows.FILE_MAP_READ, 0, 0, StateSize)
		if err != nil {
			windows.CloseHandle(h)
			return nil, fmt.Errorf("映射 DLL 状态失败：%w", err)
		}
		sr.pid, sr.handle, sr.addr = pid, h, addr
	}
	src := (*rawState)(ptrFromAddr(sr.addr))
	if src.Magic != IPCMagic {
		sr.closeLocked()
		return nil, errors.New("DLL 状态数据无效")
	}
	if src.AbiVersion != IPCABIVersion || src.StructSize < StateSize {
		return nil, fmt.Errorf("DLL 版本(ABI %d)与助手(ABI %d)不匹配，请使用同一发布包中的文件", src.AbiVersion, IPCABIVersion)
	}
	seqp := &src.Seq
	var copyBuf rawState
	for tries := 0; tries < 50; tries++ {
		s1 := atomic.LoadUint32(seqp)
		if s1&1 != 0 {
			time.Sleep(time.Millisecond)
			continue
		}
		copyBuf = *src
		if atomic.LoadUint32(seqp) == s1 {
			return decode(&copyBuf), nil
		}
	}
	return decode(&copyBuf), nil // 写入极其频繁时退化为尽力而为的快照
}
