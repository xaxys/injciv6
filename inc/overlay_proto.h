/*
 * injciv6 v2 - Overlay wire protocol.
 *
 * All multi-byte integers on the wire are BIG-ENDIAN.
 * VIPs are raw 4-byte IPv4 addresses ({169,254,254,x}).
 * addr[16]: family 1 (IPv4) -> bytes [0..3], rest zero; family 2 (IPv6) -> 16 bytes.
 *
 * Common header (8 bytes):
 *   [0..3] magic "ICV6" (49 43 56 36)
 *   [4]    proto_tag 0x5A   (impossible as byte 4 of a Civ6 ENet 1.2 packet)
 *   [5]    version   0x02
 *   [6]    msg_type
 *   [7]    flags (bit0 HOST_ORIGIN, bit1 P2P_ALLOWED, bit2 LOBBY_ACTIVE)
 */
#pragma once

#include <stdint.h>
#include <string.h>

namespace icv6 {

static const uint8_t kMagic[4] = {0x49, 0x43, 0x56, 0x36};
static const uint8_t kProtoTag = 0x5A;
static const uint8_t kProtoVersion = 0x02;

enum MsgType : uint8_t {
    MSG_DIRECT_DATA    = 0x01,
    MSG_RELAY_DATA     = 0x02,
    MSG_DISCOVER_REQ   = 0x03,
    MSG_DISCOVER_RESP  = 0x04,
    MSG_JOIN_REQ       = 0x10,
    MSG_JOIN_ACK       = 0x11,
    MSG_PEER_TABLE     = 0x12,
    MSG_HEARTBEAT      = 0x13,
    MSG_HEARTBEAT_ACK  = 0x14,
    MSG_LEAVE          = 0x15,
    MSG_P2P_PING       = 0x16,
    MSG_P2P_PONG       = 0x17,
    MSG_PROBE_REQ      = 0x20,
    MSG_PROBE_RESP     = 0x21,
};

enum HdrFlags : uint8_t {
    HF_HOST_ORIGIN  = 0x01,
    HF_P2P_ALLOWED  = 0x02,
    HF_LOBBY_ACTIVE = 0x04,
};

enum JoinStatus : uint8_t { JOIN_OK = 0, JOIN_FULL = 1, JOIN_REJOIN = 2, JOIN_VERSION = 3 };

enum PeerFlags : uint8_t { PF_IS_HOST = 0x01, PF_P2P_CAPABLE = 0x02 };

enum ResponderKind : uint8_t { RESP_DLL = 1, RESP_GUI = 2 };

/* Header / fixed message sizes (bytes) */
static const int kHdrLen            = 8;
static const int kDirectHdrLen      = 16; /* + payload */
static const int kRelayHdrLen       = 20; /* + payload */
static const int kDiscoverReqLen    = 20; /* 16 + raw 4 bytes 8D E8 FC 70 */
static const int kDiscoverRespHdr   = 16; /* + raw reply (59 60 69 9B ...) */
static const int kJoinReqLen        = 24;
static const int kJoinAckHdrLen     = 32; /* + N * 24 */
static const int kPeerTableHdrLen   = 20; /* + N * 24 */
static const int kHeartbeatLen      = 24;
static const int kHeartbeatAckLen   = 44;
static const int kLeaveLen          = 20;
static const int kP2PLen            = 32;
static const int kProbeReqLen       = 20;
static const int kProbeRespLen      = 48;
static const int kPeerEntryLen      = 24;
static const int kMaxPeerEntries    = 40; /* 32 + head-room; 32*24+32 = 800 bytes */

/* Civ6 lobby (FLANLobby) magic numbers (first 4 bytes, little-endian u32 in game) */
static const uint8_t kLobbyReq[4]  = {0x8D, 0xE8, 0xFC, 0x70};
static const uint8_t kLobbyResp[4] = {0x59, 0x60, 0x69, 0x9B};

/* ---- big-endian helpers ---- */
inline void put16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v; }
inline void put32(uint8_t *p, uint32_t v) { put16(p, (uint16_t)(v >> 16)); put16(p + 2, (uint16_t)v); }
inline void put64(uint8_t *p, uint64_t v) { put32(p, (uint32_t)(v >> 32)); put32(p + 4, (uint32_t)v); }
inline uint16_t get16(const uint8_t *p) { return (uint16_t)((p[0] << 8) | p[1]); }
inline uint32_t get32(const uint8_t *p) { return ((uint32_t)get16(p) << 16) | get16(p + 2); }
inline uint64_t get64(const uint8_t *p) { return ((uint64_t)get32(p) << 32) | get32(p + 4); }

/* VIP is kept as a host-independent uint32 holding the 4 raw bytes in big-endian order
 * (i.e. 169.254.254.1 == 0xA9FEFE01). */
typedef uint32_t Vip;
inline Vip vip_make(uint8_t b3) { return 0xA9FEFE00u | b3; }
inline bool vip_in_net(Vip v) { return (v & 0xFFFFFF00u) == 0xA9FEFE00u; }
inline bool disc_in_net(Vip v) { return (v & 0xFFFFFF00u) == 0xA9FEFD00u; }
static const Vip kHostVip = 0xA9FEFE01u;
inline void put_vip(uint8_t *p, Vip v) { put32(p, v); }
inline Vip get_vip(const uint8_t *p) { return get32(p); }

/* Returns true when buf starts with a valid v2 overlay header. */
inline bool is_overlay(const uint8_t *buf, int len) {
    return len >= kHdrLen && memcmp(buf, kMagic, 4) == 0 && buf[4] == kProtoTag && buf[5] == kProtoVersion;
}

/* Returns true when it looks like an overlay header of ANY version (used to drop
 * foreign-version packets instead of handing them to the game). */
inline bool is_overlay_any_version(const uint8_t *buf, int len) {
    return len >= 6 && memcmp(buf, kMagic, 4) == 0 && buf[4] == kProtoTag;
}

inline void write_hdr(uint8_t *p, uint8_t type, uint8_t flags) {
    memcpy(p, kMagic, 4);
    p[4] = kProtoTag;
    p[5] = kProtoVersion;
    p[6] = type;
    p[7] = flags;
}

/* Wire endpoint representation */
struct WireAddr {
    uint8_t family; /* 0 none, 1 IPv4, 2 IPv6 */
    uint16_t port;  /* host order */
    uint8_t addr[16];
};

struct PeerEntry {
    Vip vip;
    uint8_t addr_family;
    uint8_t peer_flags;
    uint16_t observed_port;
    uint8_t observed_addr[16];
};

inline void put_peer_entry(uint8_t *p, const PeerEntry &e) {
    put_vip(p, e.vip);
    p[4] = e.addr_family;
    p[5] = e.peer_flags;
    put16(p + 6, e.observed_port);
    memcpy(p + 8, e.observed_addr, 16);
}

inline PeerEntry get_peer_entry(const uint8_t *p) {
    PeerEntry e;
    e.vip = get_vip(p);
    e.addr_family = p[4];
    e.peer_flags = p[5];
    e.observed_port = get16(p + 6);
    memcpy(e.observed_addr, p + 8, 16);
    return e;
}

/* ---- PROBE (used by GUI too) ----
 * PROBE_REQ  (20): Hdr | probe_seq(4) | client_ts_ms(8)
 * PROBE_RESP (48): Hdr | probe_seq(4) | echo_ts_ms(8) | responder_kind(1) | lobby_active(1)
 *                  | peer_count(1) | p2p_policy(1) | host_game_port(2) | obs_family(1) | rsv(1)
 *                  | obs_port(2) | rsv2(2) | obs_addr(16)
 */
struct ProbeResp {
    uint32_t probe_seq;
    uint64_t echo_ts_ms;
    uint8_t responder_kind;
    uint8_t lobby_active;
    uint8_t peer_count;
    uint8_t p2p_policy;
    uint16_t host_game_port;
    WireAddr obs;
};

inline int build_probe_req(uint8_t *p, uint32_t seq, uint64_t ts) {
    write_hdr(p, MSG_PROBE_REQ, 0);
    put32(p + 8, seq);
    put64(p + 12, ts);
    return kProbeReqLen;
}

inline int build_probe_resp(uint8_t *p, uint8_t hdr_flags, const ProbeResp &r) {
    memset(p, 0, kProbeRespLen);
    write_hdr(p, MSG_PROBE_RESP, hdr_flags);
    put32(p + 8, r.probe_seq);
    put64(p + 12, r.echo_ts_ms);
    p[20] = r.responder_kind;
    p[21] = r.lobby_active;
    p[22] = r.peer_count;
    p[23] = r.p2p_policy;
    put16(p + 24, r.host_game_port);
    p[26] = r.obs.family;
    p[27] = 0;
    put16(p + 28, r.obs.port);
    put16(p + 30, 0);
    memcpy(p + 32, r.obs.addr, 16);
    return kProbeRespLen;
}

inline bool parse_probe_resp(const uint8_t *p, int len, ProbeResp &r) {
    if (!is_overlay(p, len) || p[6] != MSG_PROBE_RESP || len < kProbeRespLen) return false;
    r.probe_seq = get32(p + 8);
    r.echo_ts_ms = get64(p + 12);
    r.responder_kind = p[20];
    r.lobby_active = p[21];
    r.peer_count = p[22];
    r.p2p_policy = p[23];
    r.host_game_port = get16(p + 24);
    r.obs.family = p[26];
    r.obs.port = get16(p + 28);
    memcpy(r.obs.addr, p + 32, 16);
    return true;
}

} // namespace icv6
