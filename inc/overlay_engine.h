/*
 * injbg3 v2 - Host-Master virtual overlay engine (BG3 edition).
 *
 * Pure protocol/state machine. Knows nothing about hooks or real sockets:
 *  - the hook layer feeds it game sends (on_game_send) and real datagrams
 *    (on_real_receive) and calls tick() periodically;
 *  - it emits real datagrams through EngineIO::send_real() and hands
 *    datagrams to the game through EngineIO::deliver().
 * All public methods are thread safe (single internal lock). EngineIO
 * callbacks are invoked with the engine lock held and must not call back
 * into the engine.
 */
#pragma once

#include "icv6_util.h"
#include "injciv6_ipc.h"
#include "overlay_proto.h"

#include <deque>
#include <map>
#include <utility>
#include <vector>

namespace icv6 {

enum ChanKind { CHAN_GAME = 1, CHAN_LOBBY_HOST = 2, CHAN_LOBBY_CLIENT = 3 };

enum SendResult {
    SR_PASSTHROUGH = 0, /* not overlay traffic: caller sends it unchanged */
    SR_HANDLED = 1,     /* consumed and (re)sent by the overlay */
    SR_DROPPED = 2      /* overlay address but undeliverable: report success, send nothing */
};

struct EngineConfig {
    int role = ICV6_ROLE_CLIENT;
    int mode = ICV6_MODE_AUTO;
    bool enable_p2p = true;
    bool fanout = true;
    uint16_t host_port = IBG3_DEFAULT_HOST_PORT; /* 23243 */
    uint16_t game_port = IBG3_DEFAULT_GAME_PORT; /* 23243 */
    uint16_t disc_base = IBG3_DEFAULT_DISC_BASE; /* 23253..23262 */
    std::vector<Endpoint> host_eps;  /* resolved host session endpoints (port set) */
    std::vector<uint32_t> bcast_v4;  /* directed broadcast addresses, BE u32 */
    bool drop_direct = false;
    bool block_p2p = false;
};

class EngineIO {
public:
    virtual ~EngineIO() {}
    virtual bool send_real(int chan, const Endpoint &to, const uint8_t *data, int len) = 0;
    virtual void deliver(int chan, const Endpoint &from, const uint8_t *data, int len) = 0;
    virtual uint64_t rand64() = 0;
};

struct EngineStats {
    uint64_t tx_packets = 0, rx_packets = 0, tx_bytes = 0, rx_bytes = 0;
    uint64_t relayed = 0, direct = 0, fanout = 0, dropped = 0;
};

struct PeerView {
    Vip vip = 0;
    uint8_t link = ICV6_LINK_NONE;
    uint8_t state = ICV6_PEER_EMPTY;
    bool is_host = false;
    Endpoint ep;
    uint16_t rtt = 0xFFFF;
    uint32_t last_seen_ago = 0;
    uint64_t tx_packets = 0, rx_packets = 0, tx_bytes = 0, rx_bytes = 0;
};

struct EngineSnapshot {
    int role = 0;
    bool game_open = false, lobby_open = false, joined = false, searching = false, host_alive = false;
    Vip local_vip = 0;
    uint32_t epoch = 0;
    uint16_t host_rtt = 0xFFFF;
    uint16_t game_port = 0, lobby_port = 0;
    EngineStats stats;
    std::vector<PeerView> peers;
};

/* Timing constants (ms) */
struct EngineTiming {
    uint64_t join_retry = 500;
    uint64_t heartbeat = 3000;
    uint64_t host_lost = 15000;
    uint64_t peer_timeout = 30000;
    uint64_t vip_cooldown = 60000;
    uint64_t p2p_ping_interval = 1000;
    int p2p_max_attempts = 8;
    uint64_t p2p_cooldown = 60000;
    uint64_t direct_keepalive = 1000;
    uint64_t direct_suspect = 1200;  /* no direct rx for this long: duplicate data via relay */
    uint64_t direct_timeout = 4000;
    uint64_t host_rtt_ping = 2000;
    uint64_t disc_ttl = 120000;
    uint64_t overlay_aware_ttl = 10000;
    uint64_t search_flag = 5000;
};

class OverlayEngine {
public:
    explicit OverlayEngine(EngineIO *io);

    void set_config(const EngineConfig &cfg);
    EngineConfig config();
    void set_timing(const EngineTiming &t);

    void open_channel(int chan, ChanKind kind, uint16_t local_port, uint64_t now);
    void close_channel(int chan, uint64_t now);
    bool has_game_channel();

    SendResult on_game_send(int chan, const Endpoint &to, const uint8_t *data, int len, uint64_t now);
    void on_real_receive(int chan, const Endpoint &from, const uint8_t *data, int len, uint64_t now);
    void tick(uint64_t now);

    void snapshot(EngineSnapshot &out, uint64_t now);

    /* test helpers */
    Vip local_vip();
    bool joined();
    int peer_link(Vip vip);
    uint64_t nonce() const { return nonce_; }

private:
    struct Chan {
        ChanKind kind;
        uint16_t port;
    };

    /* ---- host side ---- */
    struct HostPeer {
        uint64_t nonce = 0;
        Vip vip = 0;
        Endpoint ep;
        uint16_t game_vport = 0;
        bool p2p_capable = false;
        uint64_t last_seen = 0;
        uint16_t rtt = 0xFFFF;
        uint32_t ping_seq = 0;
        uint64_t last_ping = 0;
        uint64_t tx_p = 0, rx_p = 0, tx_b = 0, rx_b = 0;
    };
    struct DiscMap {
        Endpoint ep;
        uint64_t last = 0;
    };

    /* ---- client side ---- */
    struct HostCandidate {
        Endpoint lobby_ep;
        Endpoint game_ep;
        Vip present = 0;
        uint64_t last_seen = 0;
    };
    struct ClientPeer {
        Vip vip = 0;
        Endpoint obs_ep;
        uint8_t flags = 0;
        int link = ICV6_LINK_RELAY;
        Endpoint direct_ep;
        Endpoint learned_ep;
        bool got_pong = false;
        int rx_pings = 0;
        int attempts = 0;
        uint64_t next_attempt = 0;
        uint64_t last_direct_rx = 0;
        uint64_t last_keepalive = 0;
        uint64_t last_rx = 0;
        uint32_t ping_seq = 0;
        uint16_t rtt = 0xFFFF;
        uint64_t tx_p = 0, rx_p = 0, tx_b = 0, rx_b = 0;
    };
    struct Pending {
        uint16_t src_vport, dst_vport;
        std::vector<uint8_t> data;
    };
    struct NativePeer {
        uint64_t last = 0;
        uint64_t tx_p = 0, rx_p = 0, tx_b = 0, rx_b = 0;
    };
    struct DelayedRaw {
        int chan;
        Endpoint to;
        uint64_t due;
        std::vector<uint8_t> data; /* BG3: variable-length discovery payload */
    };
    struct Cooldown {
        uint64_t until;
        uint64_t nonce;
    };

    /* helpers (lock held) */
    bool is_host_role() const { return game_role_ == ICV6_ROLE_HOST; }
    uint8_t hdr_flags_host() const;
    uint8_t hdr_flags_client() const;
    bool send(int chan, const Endpoint &to, const uint8_t *data, int len);
    void deliver(int chan, Vip from_vip, uint16_t from_port, const uint8_t *data, int len);
    void handle_probe(int chan, const Endpoint &from, const uint8_t *p, int len, bool host_side);
    void track_native(const Endpoint &ep, bool rx, int len, uint64_t now);

    /* host */
    void host_game_receive(int chan, const Endpoint &from, const uint8_t *p, int len, uint64_t now);
    void host_lobby_receive(int chan, const Endpoint &from, const uint8_t *p, int len, uint64_t now);
    SendResult host_game_send(int chan, const Endpoint &to, const uint8_t *data, int len, uint64_t now);
    SendResult host_lobby_send(int chan, const Endpoint &to, const uint8_t *data, int len, uint64_t now);
    void host_tick(uint64_t now);
    Vip host_alloc_vip(Vip desired, uint64_t nonce, uint64_t now);
    int build_peer_entries(uint8_t *out, int max_entries);
    void host_broadcast_table(uint64_t now);
    void host_send_join_ack(int chan, const Endpoint &to, uint64_t nonce, Vip vip, uint8_t status);
    void host_remove_peer(Vip vip, uint64_t now, const char *why);
    HostPeer *host_peer_by_vip(Vip v);
    Vip disc_map_ep(const Endpoint &ep, uint64_t now);
    void host_reset_session(uint64_t now);

    /* client */
    void client_game_receive(int chan, const Endpoint &from, const uint8_t *p, int len, uint64_t now);
    void client_lobby_receive(int chan, const Endpoint &from, const uint8_t *p, int len, uint64_t now);
    SendResult client_game_send(int chan, const Endpoint &to, const uint8_t *data, int len, uint64_t now);
    SendResult client_lobby_send(int chan, const Endpoint &to, const uint8_t *data, int len, uint64_t now);
    void client_tick(uint64_t now);
    void client_send_join(uint64_t now);
    void client_select_host(const Endpoint &game_ep, Vip present, uint64_t now);
    void client_reset_session();
    void client_apply_entries(const uint8_t *entries, int count, uint64_t now);
    void client_flush_pending();
    void client_p2p_tick(ClientPeer &cp, uint64_t now);
    void client_send_ping(ClientPeer &cp, const Endpoint &to, uint64_t now);
    void client_check_upgrade(ClientPeer &cp, uint64_t now);
    void schedule_raw(int chan, const Endpoint &to, const uint8_t *raw, int len, uint64_t now);
    void fire_delayed(uint64_t now);
    Vip client_present_for(const Endpoint &game_ep);
    HostCandidate *cand_by_present(Vip v);
    bool p2p_allowed() const;

    EngineIO *io_;
    CritSec cs_;
    EngineConfig cfg_;
    EngineTiming t_;
    std::map<int, Chan> chans_;
    int game_chan_ = -1;
    int lobby_host_chan_ = -1;
    uint16_t game_port_ = 0, lobby_port_ = 0;
    EngineStats stats_;
    uint64_t nonce_;

    /* host */
    std::map<Vip, HostPeer> hpeers_;
    std::map<Vip, Cooldown> vip_cooldown_;
    int game_role_ = ICV6_ROLE_CLIENT;
    std::vector<DelayedRaw> delayed_;
    uint32_t epoch_ = 0;
    uint32_t table_seq_ = 0;
    std::map<Vip, DiscMap> disc_by_vip_;
    std::map<Endpoint, Vip> disc_by_ep_;
    std::map<Endpoint, uint64_t> overlay_aware_; /* key: address only (port 0) */

    /* client */
    std::vector<HostCandidate> cands_;
    bool host_selected_ = false;
    Endpoint host_ep_;
    Vip host_present_ = kHostVip;
    bool joined_ = false;
    Vip local_vip_ = 0;
    Vip last_vip_ = 0;
    uint32_t c_epoch_ = 0;
    uint32_t c_table_seq_ = 0;
    bool c_table_known_ = false;
    int c_table_mismatch_ = 0;
    uint8_t c_p2p_policy_ = 0;
    uint64_t last_join_req_ = 0, last_hb_ = 0, last_host_rx_ = 0, last_search_ = 0;
    uint16_t host_rtt_ = 0xFFFF;
    uint64_t host_tx_p_ = 0, host_rx_p_ = 0, host_tx_b_ = 0, host_rx_b_ = 0;
    std::deque<Pending> pending_;
    std::map<Vip, ClientPeer> cpeers_;
    std::map<Endpoint, NativePeer> natives_;
    std::map<uint16_t, uint64_t> last_unicast_disc_;                  /* port -> last unicast ms */
    std::map<std::pair<uint32_t, uint16_t>, uint64_t> last_fanout_;   /* (bcast_v4, port) -> last fanout ms */
};

} // namespace icv6
