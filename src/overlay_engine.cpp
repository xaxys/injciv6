#include "overlay_engine.h"
#include "icv6_log.h"

#include <algorithm>

namespace icv6 {

static const size_t kMaxHostPeers = 39;     /* + host entry = 40 PeerEntry = 980 B table */
static const size_t kMaxPending = 32;
static const size_t kMaxCandidates = 64;
static const int kMaxPayload = 4096;
static const uint64_t kRawDelay = 250;      /* raw (native) discovery copy delay */
static const uint64_t kNativeTtl = 30000;
static const uint64_t kDiscDedupMs = 80;    /* coalesce per-NIC broadcast bursts in BG3 */

static Endpoint addr_key(const Endpoint &e) {
    Endpoint k = e;
    k.port = 0;
    k.scope_id = 0;
    return k;
}

static std::string vip_str(Vip v) {
    char b[20];
    snprintf(b, sizeof(b), "%u.%u.%u.%u", (v >> 24) & 255, (v >> 16) & 255, (v >> 8) & 255, v & 255);
    return b;
}

static uint16_t clamp_rtt(uint64_t now, uint64_t ts) {
    if (ts > now) return 0;
    uint64_t d = now - ts;
    return d >= 0xFFFE ? 0xFFFE : (uint16_t)d;
}

static WireAddr to_wire(const Endpoint &e) {
    WireAddr w;
    memset(&w, 0, sizeof(w));
    w.family = e.family;
    w.port = e.port;
    memcpy(w.addr, e.addr, 16);
    return w;
}

static Endpoint from_wire(uint8_t family, uint16_t port, const uint8_t *addr) {
    Endpoint e;
    if (family != 1 && family != 2) return e;
    e.family = family;
    e.port = port;
    memcpy(e.addr, addr, family == 1 ? 4 : 16);
    return e;
}

OverlayEngine::OverlayEngine(EngineIO *io) : io_(io) {
    nonce_ = io_->rand64();
    if (nonce_ == 0) nonce_ = 0x1C76B63ULL;
}

void OverlayEngine::set_config(const EngineConfig &cfg) {
    CsGuard g(cs_);
    bool hosts_changed = cfg.host_eps.size() != cfg_.host_eps.size();
    for (size_t i = 0; !hosts_changed && i < cfg.host_eps.size(); i++)
        hosts_changed = cfg.host_eps[i] != cfg_.host_eps[i];
    cfg_ = cfg;
    if (hosts_changed) {
        std::vector<HostCandidate> keep;
        for (auto &c : cands_)
            if (host_selected_ && c.game_ep == host_ep_) keep.push_back(c);
        cands_.swap(keep);
        last_unicast_disc_.clear();
    }
}

EngineConfig OverlayEngine::config() {
    CsGuard g(cs_);
    return cfg_;
}

void OverlayEngine::set_timing(const EngineTiming &t) {
    CsGuard g(cs_);
    t_ = t;
}

bool OverlayEngine::has_game_channel() {
    CsGuard g(cs_);
    return game_chan_ >= 0;
}

uint8_t OverlayEngine::hdr_flags_host() const {
    return HF_HOST_ORIGIN | (cfg_.enable_p2p ? HF_P2P_ALLOWED : 0) | (lobby_host_chan_ >= 0 ? HF_LOBBY_ACTIVE : 0);
}

uint8_t OverlayEngine::hdr_flags_client() const { return p2p_allowed() ? HF_P2P_ALLOWED : 0; }

bool OverlayEngine::p2p_allowed() const {
    return cfg_.enable_p2p && !cfg_.block_p2p && c_p2p_policy_ != 0;
}

bool OverlayEngine::send(int chan, const Endpoint &to, const uint8_t *data, int len) {
    if (chan < 0 || !chans_.count(chan) || !to.valid()) return false;
    return io_->send_real(chan, to, data, len);
}

void OverlayEngine::deliver(int chan, Vip from_vip, uint16_t from_port, const uint8_t *data, int len) {
    Endpoint e = Endpoint::v4(from_vip, from_port);
    stats_.rx_packets++;
    stats_.rx_bytes += (uint64_t)len;
    io_->deliver(chan, e, data, len);
}

void OverlayEngine::track_native(const Endpoint &ep, bool rx, int len, uint64_t now) {
    if (ep.family != 1) return;
    uint32_t a = ep.v4_u32();
    if (a == 0xFFFFFFFFu || vip_in_net(a) || disc_in_net(a)) return;
    auto it = natives_.find(ep);
    if (it == natives_.end()) {
        if (!rx || natives_.size() >= 16) return;
        it = natives_.emplace(ep, NativePeer()).first;
    }
    it->second.last = now;
    if (rx) { it->second.rx_p++; it->second.rx_b += (uint64_t)len; }
    else { it->second.tx_p++; it->second.tx_b += (uint64_t)len; }
}

/* ============================ channels ============================ */

void OverlayEngine::open_channel(int chan, ChanKind kind, uint16_t local_port, uint64_t now) {
    CsGuard g(cs_);
    chans_[chan] = Chan{kind, local_port};
    switch (kind) {
    case CHAN_GAME:
        game_chan_ = chan;
        game_port_ = local_port;
        game_role_ = cfg_.role;
        natives_.clear();
        if (game_role_ == ICV6_ROLE_HOST) {
            host_reset_session(now);
            LOGI("overlay: host session opened on port %u, host VIP %s, epoch %08x", local_port,
                 vip_str(kHostVip).c_str(), epoch_);
        } else {
            client_reset_session();
            host_selected_ = false;
            LOGI("overlay: client game socket opened on port %u", local_port);
        }
        break;
    case CHAN_LOBBY_HOST:
        lobby_host_chan_ = chan;
        lobby_port_ = local_port;
        LOGI("overlay: host lobby (room discovery) opened on port %u", local_port);
        break;
    case CHAN_LOBBY_CLIENT:
        break;
    }
}

void OverlayEngine::close_channel(int chan, uint64_t now) {
    (void)now;
    CsGuard g(cs_);
    auto it = chans_.find(chan);
    if (it == chans_.end()) return;
    ChanKind kind = it->second.kind;
    if (kind == CHAN_GAME && chan == game_chan_) {
        if (game_role_ == ICV6_ROLE_HOST) {
            uint8_t b[kLeaveLen];
            write_hdr(b, MSG_LEAVE, hdr_flags_host());
            put_vip(b + 8, kHostVip);
            put64(b + 12, 0);
            for (auto &kv : hpeers_) send(chan, kv.second.ep, b, kLeaveLen);
            LOGI("overlay: host session closed (%u peers notified)", (unsigned)hpeers_.size());
            hpeers_.clear();
        } else {
            if (joined_) {
                uint8_t b[kLeaveLen];
                write_hdr(b, MSG_LEAVE, hdr_flags_client());
                put_vip(b + 8, local_vip_);
                put64(b + 12, nonce_);
                send(chan, host_ep_, b, kLeaveLen);
            }
            LOGI("overlay: client game socket closed");
            client_reset_session();
            host_selected_ = false;
        }
        game_chan_ = -1;
        game_port_ = 0;
        natives_.clear();
    } else if (kind == CHAN_LOBBY_HOST && chan == lobby_host_chan_) {
        lobby_host_chan_ = -1;
        lobby_port_ = 0;
        disc_by_ep_.clear();
        disc_by_vip_.clear();
        LOGI("overlay: host lobby closed");
    }
    chans_.erase(it);
    delayed_.erase(std::remove_if(delayed_.begin(), delayed_.end(),
                                  [chan](const DelayedRaw &d) { return d.chan == chan; }),
                   delayed_.end());
}

/* ============================ dispatch ============================ */

SendResult OverlayEngine::on_game_send(int chan, const Endpoint &to, const uint8_t *data, int len, uint64_t now) {
    if (to.family != 1) return SR_PASSTHROUGH;
    CsGuard g(cs_);
    auto it = chans_.find(chan);
    uint32_t a = to.v4_u32();
    bool overlay_addr = vip_in_net(a) || disc_in_net(a);
    if (it == chans_.end()) {
        if (overlay_addr) { stats_.dropped++; return SR_DROPPED; }
        return SR_PASSTHROUGH;
    }
    if (len < 0 || len > kMaxPayload) return overlay_addr ? SR_DROPPED : SR_PASSTHROUGH;
    SendResult r = SR_PASSTHROUGH;
    switch (it->second.kind) {
    case CHAN_GAME:
        r = is_host_role() ? host_game_send(chan, to, data, len, now) : client_game_send(chan, to, data, len, now);
        break;
    case CHAN_LOBBY_HOST: r = host_lobby_send(chan, to, data, len, now); break;
    case CHAN_LOBBY_CLIENT: r = client_lobby_send(chan, to, data, len, now); break;
    }
    /* hard guarantee: overlay address space never leaks to the system stack */
    if (r == SR_PASSTHROUGH && overlay_addr) {
        stats_.dropped++;
        r = SR_DROPPED;
    }
    if (r == SR_PASSTHROUGH && it->second.kind == CHAN_GAME) track_native(to, false, len, now);
    return r;
}

void OverlayEngine::on_real_receive(int chan, const Endpoint &from, const uint8_t *data, int len, uint64_t now) {
    CsGuard g(cs_);
    auto it = chans_.find(chan);
    if (it == chans_.end() || len < 0) return;
    if (is_overlay_any_version(data, len) && !is_overlay(data, len)) {
        stats_.dropped++;
        LOGD("overlay: dropped packet with foreign protocol version %u from %s", data[5], from.str().c_str());
        return;
    }
    ChanKind kind = it->second.kind;
    if (is_overlay(data, len) && data[6] == MSG_PROBE_REQ) {
        if (kind != CHAN_LOBBY_CLIENT) handle_probe(chan, from, data, len, kind == CHAN_LOBBY_HOST || is_host_role());
        return;
    }
    switch (kind) {
    case CHAN_GAME:
        if (is_host_role()) host_game_receive(chan, from, data, len, now);
        else client_game_receive(chan, from, data, len, now);
        break;
    case CHAN_LOBBY_HOST: host_lobby_receive(chan, from, data, len, now); break;
    case CHAN_LOBBY_CLIENT: client_lobby_receive(chan, from, data, len, now); break;
    }
}

void OverlayEngine::handle_probe(int chan, const Endpoint &from, const uint8_t *p, int len, bool host_side) {
    if (len < kProbeReqLen) return;
    ProbeResp r;
    memset(&r, 0, sizeof(r));
    r.probe_seq = get32(p + 8);
    r.echo_ts_ms = get64(p + 12);
    r.responder_kind = RESP_DLL;
    r.lobby_active = lobby_host_chan_ >= 0 ? 1 : 0;
    r.peer_count = (uint8_t)std::min<size_t>(255, host_side ? hpeers_.size() : cpeers_.size());
    r.p2p_policy = cfg_.enable_p2p ? 1 : 0;
    r.host_game_port = game_port_ ? game_port_ : cfg_.game_port;
    r.obs = to_wire(from);
    uint8_t b[kProbeRespLen];
    build_probe_resp(b, host_side ? hdr_flags_host() : hdr_flags_client(), r);
    send(chan, from, b, kProbeRespLen);
    LOGI("overlay: answered connectivity probe from %s", from.str().c_str());
}

void OverlayEngine::tick(uint64_t now) {
    CsGuard g(cs_);
    fire_delayed(now);
    if (game_chan_ >= 0) {
        if (is_host_role()) host_tick(now);
        else client_tick(now);
    }
    for (auto it = disc_by_vip_.begin(); it != disc_by_vip_.end();) {
        if (now - it->second.last > t_.disc_ttl) {
            disc_by_ep_.erase(it->second.ep);
            it = disc_by_vip_.erase(it);
        } else ++it;
    }
    for (auto it = overlay_aware_.begin(); it != overlay_aware_.end();) {
        if (now - it->second > t_.overlay_aware_ttl) it = overlay_aware_.erase(it);
        else ++it;
    }
    cands_.erase(std::remove_if(cands_.begin(), cands_.end(),
                                [&](const HostCandidate &c) {
                                    bool active = host_selected_ && c.game_ep == host_ep_;
                                    return !active && now - c.last_seen > t_.disc_ttl;
                                }),
                 cands_.end());
    for (auto it = natives_.begin(); it != natives_.end();) {
        if (now - it->second.last > kNativeTtl) it = natives_.erase(it);
        else ++it;
    }
    for (auto it = last_fanout_.begin(); it != last_fanout_.end();) {
        if (now - it->second > 5000) it = last_fanout_.erase(it);
        else ++it;
    }
    for (auto it = last_unicast_disc_.begin(); it != last_unicast_disc_.end();) {
        if (now - it->second > 5000) it = last_unicast_disc_.erase(it);
        else ++it;
    }
}

void OverlayEngine::schedule_raw(int chan, const Endpoint &to, const uint8_t *raw, int len, uint64_t now) {
    if (delayed_.size() >= 256 || len <= 0 || len > kMaxPayload) return;
    DelayedRaw d;
    d.chan = chan;
    d.to = to;
    d.due = now + kRawDelay;
    d.data.assign(raw, raw + len);
    delayed_.push_back(std::move(d));
}

void OverlayEngine::fire_delayed(uint64_t now) {
    for (size_t i = 0; i < delayed_.size();) {
        DelayedRaw &d = delayed_[i];
        if (d.due > now) { i++; continue; }
        bool skip = false;
        if (!is_limited_broadcast(d.to)) {
            for (auto &c : cands_)
                if (c.lobby_ep.same_addr(d.to)) { skip = true; break; }
        }
        if (!skip && send(d.chan, d.to, d.data.data(), (int)d.data.size())) stats_.fanout++;
        delayed_.erase(delayed_.begin() + (long)i);
    }
}

/* ============================ host side ============================ */

void OverlayEngine::host_reset_session(uint64_t now) {
    (void)now;
    hpeers_.clear();
    vip_cooldown_.clear();
    epoch_ = (uint32_t)io_->rand64();
    if (epoch_ == 0) epoch_ = 1;
    table_seq_ = 1;
}

OverlayEngine::HostPeer *OverlayEngine::host_peer_by_vip(Vip v) {
    auto it = hpeers_.find(v);
    return it == hpeers_.end() ? nullptr : &it->second;
}

Vip OverlayEngine::host_alloc_vip(Vip desired, uint64_t nonce, uint64_t now) {
    if (hpeers_.size() >= kMaxHostPeers) return 0;
    auto usable = [&](Vip v) {
        uint8_t b3 = (uint8_t)(v & 0xFF);
        if (!vip_in_net(v) || b3 < 2 || b3 > 254) return false;
        if (hpeers_.count(v)) return false;
        auto c = vip_cooldown_.find(v);
        if (c != vip_cooldown_.end() && c->second.until > now && c->second.nonce != nonce) return false;
        return true;
    };
    if (desired && usable(desired)) return desired;
    for (int b3 = 2; b3 <= 254; b3++) {
        Vip v = vip_make((uint8_t)b3);
        if (usable(v)) return v;
    }
    return 0;
}

int OverlayEngine::build_peer_entries(uint8_t *out, int max_entries) {
    int n = 0;
    PeerEntry e;
    memset(&e, 0, sizeof(e));
    e.vip = kHostVip;
    e.peer_flags = PF_IS_HOST | (cfg_.enable_p2p ? PF_P2P_CAPABLE : 0);
    put_peer_entry(out + n * kPeerEntryLen, e);
    n++;
    for (auto &kv : hpeers_) {
        if (n >= max_entries) break;
        const HostPeer &hp = kv.second;
        memset(&e, 0, sizeof(e));
        e.vip = hp.vip;
        e.addr_family = hp.ep.family;
        e.peer_flags = hp.p2p_capable ? PF_P2P_CAPABLE : 0;
        e.observed_port = hp.ep.port;
        memcpy(e.observed_addr, hp.ep.addr, 16);
        put_peer_entry(out + n * kPeerEntryLen, e);
        n++;
    }
    return n;
}

void OverlayEngine::host_send_join_ack(int chan, const Endpoint &to, uint64_t nonce, Vip vip, uint8_t status) {
    uint8_t b[kJoinAckHdrLen + kMaxPeerEntries * kPeerEntryLen];
    memset(b, 0, kJoinAckHdrLen);
    write_hdr(b, MSG_JOIN_ACK, hdr_flags_host());
    put64(b + 8, nonce);
    put_vip(b + 16, vip);
    put_vip(b + 20, kHostVip);
    put32(b + 24, epoch_);
    b[28] = status;
    b[29] = cfg_.enable_p2p ? 1 : 0;
    int n = status == JOIN_OK ? build_peer_entries(b + kJoinAckHdrLen, kMaxPeerEntries) : 0;
    b[30] = (uint8_t)n;
    send(chan, to, b, kJoinAckHdrLen + n * kPeerEntryLen);
}

void OverlayEngine::host_broadcast_table(uint64_t now) {
    (void)now;
    if (game_chan_ < 0) return;
    uint8_t b[kPeerTableHdrLen + kMaxPeerEntries * kPeerEntryLen];
    memset(b, 0, kPeerTableHdrLen);
    write_hdr(b, MSG_PEER_TABLE, hdr_flags_host());
    put32(b + 8, epoch_);
    put32(b + 12, table_seq_);
    int n = build_peer_entries(b + kPeerTableHdrLen, kMaxPeerEntries);
    b[16] = (uint8_t)n;
    for (auto &kv : hpeers_) send(game_chan_, kv.second.ep, b, kPeerTableHdrLen + n * kPeerEntryLen);
}

void OverlayEngine::host_remove_peer(Vip vip, uint64_t now, const char *why) {
    auto it = hpeers_.find(vip);
    if (it == hpeers_.end()) return;
    LOGI("overlay: peer %s (%s) removed: %s", vip_str(vip).c_str(), it->second.ep.str().c_str(), why);
    vip_cooldown_[vip] = Cooldown{now + t_.vip_cooldown, it->second.nonce};
    hpeers_.erase(it);
    table_seq_++;
    host_broadcast_table(now);
}

void OverlayEngine::host_game_receive(int chan, const Endpoint &from, const uint8_t *p, int len, uint64_t now) {
    if (!is_overlay(p, len)) {
        if (from.family == 1) {
            track_native(from, true, len, now);
            stats_.rx_packets++;
            stats_.rx_bytes += (uint64_t)len;
            io_->deliver(chan, from, p, len);
        } else {
            stats_.dropped++;
        }
        return;
    }
    switch (p[6]) {
    case MSG_JOIN_REQ: {
        if (len < kJoinReqLen) return;
        uint64_t nonce = get64(p + 8);
        Vip desired = get_vip(p + 16);
        uint16_t vport = get16(p + 20);
        bool cap = (p[22] & 1) != 0;
        if (nonce == 0) return;
        HostPeer *hp = nullptr;
        for (auto &kv : hpeers_)
            if (kv.second.nonce == nonce) { hp = &kv.second; break; }
        bool changed = false;
        if (!hp) {
            Vip v = host_alloc_vip(desired, nonce, now);
            if (!v) {
                LOGE("overlay: room full, rejecting %s", from.str().c_str());
                host_send_join_ack(chan, from, nonce, 0, JOIN_FULL);
                return;
            }
            HostPeer np;
            np.nonce = nonce;
            np.vip = v;
            np.ep = from;
            np.game_vport = vport;
            np.p2p_capable = cap;
            hpeers_[v] = np;
            hp = &hpeers_[v];
            changed = true;
            vip_cooldown_.erase(v);
            LOGI("overlay: peer joined %s -> VIP %s (p2p %s)", from.str().c_str(), vip_str(v).c_str(),
                 cap ? "yes" : "no");
        }
        if (hp->ep != from) {
            LOGI("overlay: peer %s endpoint changed %s -> %s", vip_str(hp->vip).c_str(), hp->ep.str().c_str(),
                 from.str().c_str());
            hp->ep = from;
            changed = true;
        }
        if (hp->game_vport != vport || hp->p2p_capable != cap) {
            hp->game_vport = vport;
            hp->p2p_capable = cap;
            changed = true;
        }
        hp->last_seen = now;
        if (changed) table_seq_++;
        host_send_join_ack(chan, from, nonce, hp->vip, JOIN_OK);
        if (changed) host_broadcast_table(now);
        break;
    }
    case MSG_HEARTBEAT: {
        if (len < kHeartbeatLen) return;
        Vip v = get_vip(p + 8);
        uint32_t ep = get32(p + 12);
        uint64_t ts = get64(p + 16);
        HostPeer *hp = host_peer_by_vip(v);
        if (!hp || ep != epoch_) {
            host_send_join_ack(chan, from, 0, 0, JOIN_REJOIN);
            return;
        }
        hp->last_seen = now;
        bool moved = hp->ep != from;
        if (moved) {
            LOGI("overlay: peer %s NAT rebinding %s -> %s", vip_str(v).c_str(), hp->ep.str().c_str(),
                 from.str().c_str());
            hp->ep = from;
            table_seq_++;
        }
        uint8_t b[kHeartbeatAckLen];
        memset(b, 0, sizeof(b));
        write_hdr(b, MSG_HEARTBEAT_ACK, hdr_flags_host());
        put32(b + 8, epoch_);
        put64(b + 12, ts);
        b[20] = from.family;
        b[21] = (uint8_t)std::min<size_t>(255, hpeers_.size());
        put16(b + 22, from.port);
        memcpy(b + 24, from.addr, 16);
        put32(b + 40, table_seq_);
        send(chan, from, b, kHeartbeatAckLen);
        if (moved) host_broadcast_table(now);
        break;
    }
    case MSG_LEAVE: {
        if (len < kLeaveLen) return;
        Vip v = get_vip(p + 8);
        uint64_t nonce = get64(p + 12);
        HostPeer *hp = host_peer_by_vip(v);
        if (hp && hp->nonce == nonce) host_remove_peer(v, now, "left");
        break;
    }
    case MSG_DIRECT_DATA: {
        if (len < kDirectHdrLen) return;
        Vip src = get_vip(p + 8);
        uint16_t sport = get16(p + 12);
        HostPeer *hp = host_peer_by_vip(src);
        if (!hp) {
            stats_.dropped++;
            return;
        }
        if (hp->ep != from) {
            if (!hp->ep.same_addr(from) && hp->ep.family != from.family) { stats_.dropped++; return; }
            hp->ep = from;
            table_seq_++;
            host_broadcast_table(now);
        }
        hp->last_seen = now;
        hp->rx_p++;
        hp->rx_b += (uint64_t)(len - kDirectHdrLen);
        deliver(chan, src, sport, p + kDirectHdrLen, len - kDirectHdrLen);
        break;
    }
    case MSG_RELAY_DATA: {
        if (len < kRelayHdrLen) return;
        Vip src = get_vip(p + 8);
        Vip dst = get_vip(p + 12);
        uint16_t sport = get16(p + 16);
        HostPeer *hp = host_peer_by_vip(src);
        if (!hp) {
            stats_.dropped++;
            return;
        }
        hp->last_seen = now;
        hp->rx_p++;
        hp->rx_b += (uint64_t)(len - kRelayHdrLen);
        if (dst == kHostVip) {
            deliver(chan, src, sport, p + kRelayHdrLen, len - kRelayHdrLen);
            return;
        }
        HostPeer *d = host_peer_by_vip(dst);
        if (!d) {
            stats_.dropped++;
            return;
        }
        if (send(chan, d->ep, p, len)) {
            stats_.relayed++;
            d->tx_p++;
            d->tx_b += (uint64_t)(len - kRelayHdrLen);
        }
        break;
    }
    case MSG_P2P_PING: {
        if (len < kP2PLen) return;
        uint8_t b[kP2PLen];
        write_hdr(b, MSG_P2P_PONG, hdr_flags_host());
        put_vip(b + 8, kHostVip);
        memcpy(b + 12, p + 8, 4);
        memcpy(b + 16, p + 16, 16);
        send(chan, from, b, kP2PLen);
        HostPeer *hp = host_peer_by_vip(get_vip(p + 8));
        if (hp) hp->last_seen = now;
        break;
    }
    case MSG_P2P_PONG: {
        if (len < kP2PLen) return;
        HostPeer *hp = host_peer_by_vip(get_vip(p + 8));
        if (hp && get32(p + 16) == epoch_) {
            hp->rtt = clamp_rtt(now, get64(p + 24));
            hp->last_seen = now;
        }
        break;
    }
    default: break;
    }
}

SendResult OverlayEngine::host_game_send(int chan, const Endpoint &to, const uint8_t *data, int len, uint64_t now) {
    (void)now;
    uint32_t a = to.v4_u32();
    if (!vip_in_net(a)) return disc_in_net(a) ? SR_DROPPED : SR_PASSTHROUGH;
    HostPeer *hp = host_peer_by_vip(a);
    if (!hp) {
        stats_.dropped++;
        return SR_DROPPED;
    }
    uint8_t b[kDirectHdrLen + kMaxPayload];
    write_hdr(b, MSG_DIRECT_DATA, hdr_flags_host());
    put_vip(b + 8, kHostVip);
    put16(b + 12, game_port_);
    put16(b + 14, to.port);
    memcpy(b + kDirectHdrLen, data, (size_t)len);
    if (send(chan, hp->ep, b, kDirectHdrLen + len)) {
        stats_.tx_packets++;
        stats_.tx_bytes += (uint64_t)len;
        hp->tx_p++;
        hp->tx_b += (uint64_t)len;
    }
    return SR_HANDLED;
}

Vip OverlayEngine::disc_map_ep(const Endpoint &ep, uint64_t now) {
    auto it = disc_by_ep_.find(ep);
    if (it != disc_by_ep_.end()) {
        disc_by_vip_[it->second].last = now;
        return it->second;
    }
    Vip chosen = 0;
    for (int b3 = 1; b3 <= 254; b3++) {
        Vip v = 0xA9FEFD00u | (uint32_t)b3;
        if (!disc_by_vip_.count(v)) { chosen = v; break; }
    }
    if (!chosen) {
        uint64_t oldest = UINT64_MAX;
        for (auto &kv : disc_by_vip_)
            if (kv.second.last < oldest) { oldest = kv.second.last; chosen = kv.first; }
        disc_by_ep_.erase(disc_by_vip_[chosen].ep);
    }
    disc_by_vip_[chosen] = DiscMap{ep, now};
    disc_by_ep_[ep] = chosen;
    return chosen;
}

void OverlayEngine::host_lobby_receive(int chan, const Endpoint &from, const uint8_t *p, int len, uint64_t now) {
    if (is_overlay(p, len)) {
        /* BG3: variable-length discovery payload (any len > 16) */
        if (p[6] == MSG_DISCOVER_REQ && len > kDiscoverReqHdr) {
            overlay_aware_[addr_key(from)] = now;
            Vip d = disc_map_ep(from, now);
            LOGD("overlay: discovery request (%d B) from %s (as %s)", len - kDiscoverReqHdr, from.str().c_str(),
                 vip_str(d).c_str());
            deliver(chan, d, from.port, p + kDiscoverReqHdr, len - kDiscoverReqHdr);
        }
        return;
    }
    /* Suppress duplicate raw copy from clients already speaking overlay */
    auto it = overlay_aware_.find(addr_key(from));
    if (it != overlay_aware_.end() && now - it->second <= t_.overlay_aware_ttl) return;
    if (from.family == 1) {
        io_->deliver(chan, from, p, len);
    } else {
        stats_.dropped++;
    }
}

SendResult OverlayEngine::host_lobby_send(int chan, const Endpoint &to, const uint8_t *data, int len, uint64_t now) {
    uint32_t a = to.v4_u32();
    if (disc_in_net(a)) {
        auto it = disc_by_vip_.find(a);
        if (it == disc_by_vip_.end()) {
            stats_.dropped++;
            return SR_DROPPED;
        }
        it->second.last = now;
        uint8_t b[kDiscoverRespHdr + kMaxPayload];
        memset(b, 0, kDiscoverRespHdr);
        write_hdr(b, MSG_DISCOVER_RESP, hdr_flags_host());
        put_vip(b + 8, kHostVip);
        put16(b + 12, game_port_ ? game_port_ : cfg_.game_port);
        memcpy(b + kDiscoverRespHdr, data, (size_t)len);
        send(chan, it->second.ep, b, kDiscoverRespHdr + len);
        return SR_HANDLED;
    }
    if (vip_in_net(a)) {
        stats_.dropped++;
        return SR_DROPPED;
    }
    return SR_PASSTHROUGH;
}

void OverlayEngine::host_tick(uint64_t now) {
    std::vector<Vip> dead;
    for (auto &kv : hpeers_)
        if (now - kv.second.last_seen > t_.peer_timeout) dead.push_back(kv.first);
    for (Vip v : dead) host_remove_peer(v, now, "timeout");
    for (auto &kv : hpeers_) {
        HostPeer &hp = kv.second;
        if (now - hp.last_ping >= t_.host_rtt_ping) {
            hp.last_ping = now;
            uint8_t b[kP2PLen];
            write_hdr(b, MSG_P2P_PING, hdr_flags_host());
            put_vip(b + 8, kHostVip);
            put_vip(b + 12, hp.vip);
            put32(b + 16, epoch_);
            put32(b + 20, ++hp.ping_seq);
            put64(b + 24, now);
            send(game_chan_, hp.ep, b, kP2PLen);
        }
    }
    for (auto it = vip_cooldown_.begin(); it != vip_cooldown_.end();) {
        if (it->second.until <= now) it = vip_cooldown_.erase(it);
        else ++it;
    }
}

/* ============================ client side ============================ */

void OverlayEngine::client_reset_session() {
    joined_ = false;
    local_vip_ = 0;
    c_epoch_ = 0;
    c_table_seq_ = 0;
    c_table_known_ = false;
    c_table_mismatch_ = 0;
    c_p2p_policy_ = 0;
    host_rtt_ = 0xFFFF;
    cpeers_.clear();
    pending_.clear();
    last_join_req_ = 0;
    last_hb_ = 0;
    host_tx_p_ = host_rx_p_ = host_tx_b_ = host_rx_b_ = 0;
}

OverlayEngine::HostCandidate *OverlayEngine::cand_by_present(Vip v) {
    for (auto &c : cands_)
        if (c.present == v) return &c;
    return nullptr;
}

Vip OverlayEngine::client_present_for(const Endpoint &game_ep) {
    for (auto &h : cfg_.host_eps)
        if (h.same_addr(game_ep)) return kHostVip;
    if (host_selected_ && host_ep_.same_addr(game_ep)) return host_present_;
    if (cfg_.host_eps.empty() && !cand_by_present(kHostVip) && !(host_selected_ && host_present_ == kHostVip))
        return kHostVip;
    for (int b3 = 2; b3 <= 254; b3++) {
        Vip v = 0xA9FEFD00u | (uint32_t)b3;
        if (!cand_by_present(v) && !(host_selected_ && host_present_ == v)) return v;
    }
    return 0;
}

void OverlayEngine::client_select_host(const Endpoint &game_ep, Vip present, uint64_t now) {
    (void)now;
    if (host_selected_ && host_ep_ == game_ep) {
        host_present_ = present;
        return;
    }
    if (joined_ && game_chan_ >= 0) {
        uint8_t b[kLeaveLen];
        write_hdr(b, MSG_LEAVE, hdr_flags_client());
        put_vip(b + 8, local_vip_);
        put64(b + 12, nonce_);
        send(game_chan_, host_ep_, b, kLeaveLen);
    }
    client_reset_session();
    host_selected_ = true;
    host_ep_ = game_ep;
    host_present_ = present;
    LOGI("overlay: selected host %s (presented to game as %s)", game_ep.str().c_str(), vip_str(present).c_str());
}

void OverlayEngine::client_send_join(uint64_t now) {
    if (game_chan_ < 0 || !host_selected_) return;
    uint8_t b[kJoinReqLen];
    memset(b, 0, sizeof(b));
    write_hdr(b, MSG_JOIN_REQ, hdr_flags_client());
    put64(b + 8, nonce_);
    put_vip(b + 16, last_vip_);
    put16(b + 20, game_port_);
    b[22] = (cfg_.enable_p2p && !cfg_.block_p2p) ? 1 : 0;
    send(game_chan_, host_ep_, b, kJoinReqLen);
    last_join_req_ = now;
}

void OverlayEngine::client_flush_pending() {
    while (!pending_.empty()) {
        Pending &pd = pending_.front();
        uint8_t b[kDirectHdrLen + kMaxPayload];
        write_hdr(b, MSG_DIRECT_DATA, hdr_flags_client());
        put_vip(b + 8, local_vip_);
        put16(b + 12, pd.src_vport);
        put16(b + 14, pd.dst_vport);
        memcpy(b + kDirectHdrLen, pd.data.data(), pd.data.size());
        if (send(game_chan_, host_ep_, b, kDirectHdrLen + (int)pd.data.size())) {
            stats_.tx_packets++;
            stats_.tx_bytes += pd.data.size();
            host_tx_p_++;
            host_tx_b_ += pd.data.size();
        }
        pending_.pop_front();
    }
}

void OverlayEngine::client_apply_entries(const uint8_t *entries, int count, uint64_t now) {
    std::map<Vip, bool> seen;
    for (int i = 0; i < count; i++) {
        PeerEntry e = get_peer_entry(entries + i * kPeerEntryLen);
        if (!vip_in_net(e.vip) || e.vip == local_vip_ || (e.peer_flags & PF_IS_HOST) || e.vip == kHostVip) continue;
        seen[e.vip] = true;
        Endpoint obs = from_wire(e.addr_family, e.observed_port, e.observed_addr);
        auto it = cpeers_.find(e.vip);
        if (it == cpeers_.end()) {
            ClientPeer cp;
            cp.vip = e.vip;
            cp.obs_ep = obs;
            cp.flags = e.peer_flags;
            cp.link = ICV6_LINK_RELAY;
            cp.next_attempt = now + (io_->rand64() % 300);
            cp.last_rx = now;
            cpeers_[e.vip] = cp;
            LOGI("overlay: peer %s at %s added (relay)", vip_str(e.vip).c_str(), obs.str().c_str());
        } else {
            ClientPeer &cp = it->second;
            if (cp.obs_ep != obs) {
                cp.obs_ep = obs;
                if (cp.link != ICV6_LINK_P2P) {
                    cp.attempts = 0;
                    cp.next_attempt = now;
                }
            }
            cp.flags = e.peer_flags;
        }
    }
    for (auto it = cpeers_.begin(); it != cpeers_.end();) {
        if (!seen.count(it->first)) {
            LOGI("overlay: peer %s left", vip_str(it->first).c_str());
            it = cpeers_.erase(it);
        } else ++it;
    }
}

void OverlayEngine::client_send_ping(ClientPeer &cp, const Endpoint &to, uint64_t now) {
    uint8_t b[kP2PLen];
    write_hdr(b, MSG_P2P_PING, hdr_flags_client());
    put_vip(b + 8, local_vip_);
    put_vip(b + 12, cp.vip);
    put32(b + 16, c_epoch_);
    put32(b + 20, ++cp.ping_seq);
    put64(b + 24, now);
    send(game_chan_, to, b, kP2PLen);
}

void OverlayEngine::client_check_upgrade(ClientPeer &cp, uint64_t now) {
    if (cp.link == ICV6_LINK_P2P) return;
    if (cp.got_pong && cp.rx_pings >= 2 && cp.direct_ep.valid()) {
        cp.link = ICV6_LINK_P2P;
        cp.last_direct_rx = now;
        cp.last_keepalive = now;
        LOGI("overlay: peer %s upgraded to P2P direct via %s (rtt %u ms)", vip_str(cp.vip).c_str(),
             cp.direct_ep.str().c_str(), cp.rtt);
    }
}

void OverlayEngine::client_p2p_tick(ClientPeer &cp, uint64_t now) {
    if (cp.link == ICV6_LINK_P2P) {
        if (now - cp.last_direct_rx > t_.direct_timeout || !p2p_allowed()) {
            LOGI("overlay: peer %s direct path lost, back to host relay", vip_str(cp.vip).c_str());
            cp.link = ICV6_LINK_RELAY;
            cp.got_pong = false;
            cp.rx_pings = 0;
            cp.attempts = 0;
            cp.next_attempt = now + t_.p2p_ping_interval;
            return;
        }
        if (!cfg_.drop_direct && now - cp.last_keepalive >= t_.direct_keepalive) {
            client_send_ping(cp, cp.direct_ep, now);
            cp.last_keepalive = now;
        }
        return;
    }
    if (!p2p_allowed() || cfg_.drop_direct || !(cp.flags & PF_P2P_CAPABLE) || !cp.obs_ep.valid()) return;
    if (now < cp.next_attempt) return;
    if (cp.attempts >= t_.p2p_max_attempts) {
        LOGD("overlay: peer %s hole punching failed, retry in %llu s", vip_str(cp.vip).c_str(),
             (unsigned long long)(t_.p2p_cooldown / 1000));
        cp.attempts = 0;
        cp.got_pong = false;
        cp.rx_pings = 0;
        cp.next_attempt = now + t_.p2p_cooldown;
        return;
    }
    client_send_ping(cp, cp.obs_ep, now);
    if (cp.learned_ep.valid() && cp.learned_ep != cp.obs_ep) client_send_ping(cp, cp.learned_ep, now);
    cp.attempts++;
    cp.next_attempt = now + t_.p2p_ping_interval;
}

void OverlayEngine::client_tick(uint64_t now) {
    if (!host_selected_) return;
    if (!joined_) {
        if (now - last_join_req_ >= t_.join_retry) client_send_join(now);
        return;
    }
    if (now - last_host_rx_ > t_.host_lost) {
        LOGE("overlay: host %s not responding, re-joining", host_ep_.str().c_str());
        joined_ = false;
        cpeers_.clear();
        host_rtt_ = 0xFFFF;
        last_join_req_ = 0;
        return;
    }
    if (now - last_hb_ >= t_.heartbeat) {
        uint8_t b[kHeartbeatLen];
        write_hdr(b, MSG_HEARTBEAT, hdr_flags_client());
        put_vip(b + 8, local_vip_);
        put32(b + 12, c_epoch_);
        put64(b + 16, now);
        send(game_chan_, host_ep_, b, kHeartbeatLen);
        last_hb_ = now;
    }
    for (auto &kv : cpeers_) client_p2p_tick(kv.second, now);
}

void OverlayEngine::client_game_receive(int chan, const Endpoint &from, const uint8_t *p, int len, uint64_t now) {
    if (!is_overlay(p, len)) {
        if (from.family == 1) {
            track_native(from, true, len, now);
            stats_.rx_packets++;
            stats_.rx_bytes += (uint64_t)len;
            io_->deliver(chan, from, p, len);
        } else {
            stats_.dropped++;
        }
        return;
    }
    bool from_host = host_selected_ && from.same_addr(host_ep_);
    switch (p[6]) {
    case MSG_JOIN_ACK: {
        if (len < kJoinAckHdrLen || !from_host) return;
        uint8_t status = p[28];
        if (status == JOIN_REJOIN) {
            if (joined_) LOGI("overlay: host asked us to re-join (host restarted?)");
            joined_ = false;
            cpeers_.clear();
            client_send_join(now);
            return;
        }
        if (get64(p + 8) != nonce_) return;
        if (status != JOIN_OK) {
            LOGE("overlay: host rejected join, status %u (%s)", status, status == JOIN_FULL ? "room full" : "version");
            return;
        }
        Vip assigned = get_vip(p + 16);
        uint32_t epoch = get32(p + 24);
        int count = p[30];
        if (len < kJoinAckHdrLen + count * kPeerEntryLen) count = (len - kJoinAckHdrLen) / kPeerEntryLen;
        if (!vip_in_net(assigned)) return;
        if (!joined_ || local_vip_ != assigned || c_epoch_ != epoch)
            LOGI("overlay: joined host %s, our VIP %s, epoch %08x", host_ep_.str().c_str(), vip_str(assigned).c_str(),
                 epoch);
        if (c_epoch_ != epoch) cpeers_.clear();
        joined_ = true;
        local_vip_ = last_vip_ = assigned;
        c_epoch_ = epoch;
        c_p2p_policy_ = p[29];
        c_table_known_ = false;
        c_table_mismatch_ = 0;
        last_host_rx_ = now;
        last_hb_ = 0;
        client_apply_entries(p + kJoinAckHdrLen, count, now);
        client_flush_pending();
        break;
    }
    case MSG_PEER_TABLE: {
        if (len < kPeerTableHdrLen || !from_host || !joined_) return;
        if (get32(p + 8) != c_epoch_) return;
        int count = p[16];
        if (len < kPeerTableHdrLen + count * kPeerEntryLen) count = (len - kPeerTableHdrLen) / kPeerEntryLen;
        c_table_seq_ = get32(p + 12);
        c_table_known_ = true;
        c_table_mismatch_ = 0;
        last_host_rx_ = now;
        client_apply_entries(p + kPeerTableHdrLen, count, now);
        break;
    }
    case MSG_HEARTBEAT_ACK: {
        if (len < kHeartbeatAckLen || !from_host || !joined_) return;
        if (get32(p + 8) != c_epoch_) return;
        host_rtt_ = clamp_rtt(now, get64(p + 12));
        last_host_rx_ = now;
        uint32_t seq = get32(p + 40);
        if (!c_table_known_) {
            c_table_seq_ = seq;
            c_table_known_ = true;
        } else if (seq != c_table_seq_) {
            if (++c_table_mismatch_ >= 2) {
                c_table_mismatch_ = 0;
                client_send_join(now);
            }
        } else {
            c_table_mismatch_ = 0;
        }
        break;
    }
    case MSG_LEAVE: {
        if (len < kLeaveLen || !from_host) return;
        if (get_vip(p + 8) == kHostVip) {
            LOGI("overlay: host closed the session");
            joined_ = false;
            cpeers_.clear();
            last_join_req_ = now;
        }
        break;
    }
    case MSG_DIRECT_DATA: {
        if (len < kDirectHdrLen) return;
        Vip src = get_vip(p + 8);
        uint16_t sport = get16(p + 12);
        int plen = len - kDirectHdrLen;
        if (src == kHostVip) {
            if (!from_host) { stats_.dropped++; return; }
            last_host_rx_ = now;
            host_rx_p_++;
            host_rx_b_ += (uint64_t)plen;
            deliver(chan, host_present_, sport, p + kDirectHdrLen, plen);
            return;
        }
        auto it = cpeers_.find(src);
        if (it == cpeers_.end() || cfg_.drop_direct) { stats_.dropped++; return; }
        ClientPeer &cp = it->second;
        cp.last_direct_rx = now;
        cp.last_rx = now;
        cp.rx_p++;
        cp.rx_b += (uint64_t)plen;
        deliver(chan, src, sport, p + kDirectHdrLen, plen);
        break;
    }
    case MSG_RELAY_DATA: {
        if (len < kRelayHdrLen) return;
        if (!from_host || !joined_) { stats_.dropped++; return; }
        Vip src = get_vip(p + 8);
        Vip dst = get_vip(p + 12);
        uint16_t sport = get16(p + 16);
        if (dst != local_vip_ || !vip_in_net(src)) { stats_.dropped++; return; }
        last_host_rx_ = now;
        int plen = len - kRelayHdrLen;
        auto it = cpeers_.find(src);
        if (it != cpeers_.end()) {
            it->second.last_rx = now;
            it->second.rx_p++;
            it->second.rx_b += (uint64_t)plen;
        }
        deliver(chan, src == kHostVip ? host_present_ : src, sport, p + kRelayHdrLen, plen);
        break;
    }
    case MSG_P2P_PING: {
        if (len < kP2PLen) return;
        Vip src = get_vip(p + 8);
        Vip dst = get_vip(p + 12);
        uint32_t epoch = get32(p + 16);
        uint8_t b[kP2PLen];
        if (src == kHostVip) {
            if (!from_host) return;
            last_host_rx_ = now;
            write_hdr(b, MSG_P2P_PONG, hdr_flags_client());
            put_vip(b + 8, local_vip_);
            put_vip(b + 12, kHostVip);
            memcpy(b + 16, p + 16, 16);
            send(chan, from, b, kP2PLen);
            return;
        }
        if (!joined_ || dst != local_vip_ || epoch != c_epoch_) return;
        if (cfg_.drop_direct || !p2p_allowed()) return;
        auto it = cpeers_.find(src);
        if (it == cpeers_.end()) return;
        ClientPeer &cp = it->second;
        write_hdr(b, MSG_P2P_PONG, hdr_flags_client());
        put_vip(b + 8, local_vip_);
        put_vip(b + 12, src);
        memcpy(b + 16, p + 16, 16);
        send(chan, from, b, kP2PLen);
        cp.rx_pings++;
        cp.learned_ep = from;
        cp.last_direct_rx = now;
        if (!cp.direct_ep.valid()) cp.direct_ep = from;
        client_check_upgrade(cp, now);
        break;
    }
    case MSG_P2P_PONG: {
        if (len < kP2PLen) return;
        Vip src = get_vip(p + 8);
        Vip dst = get_vip(p + 12);
        if (src == kHostVip || !joined_ || dst != local_vip_ || get32(p + 16) != c_epoch_) return;
        if (cfg_.drop_direct || !p2p_allowed()) return;
        auto it = cpeers_.find(src);
        if (it == cpeers_.end()) return;
        ClientPeer &cp = it->second;
        cp.got_pong = true;
        cp.rtt = clamp_rtt(now, get64(p + 24));
        cp.last_direct_rx = now;
        cp.direct_ep = from;
        client_check_upgrade(cp, now);
        break;
    }
    default: break;
    }
}

SendResult OverlayEngine::client_game_send(int chan, const Endpoint &to, const uint8_t *data, int len, uint64_t now) {
    uint32_t a = to.v4_u32();
    if (a == kHostVip || disc_in_net(a)) {
        if (!(host_selected_ && a == host_present_)) {
            HostCandidate *c = cand_by_present(a);
            if (c) client_select_host(c->game_ep, a, now);
            else if (a == kHostVip && !cfg_.host_eps.empty()) client_select_host(cfg_.host_eps[0], kHostVip, now);
            else {
                stats_.dropped++;
                return SR_DROPPED;
            }
        }
        if (!joined_) {
            Pending pd;
            pd.src_vport = game_port_;
            pd.dst_vport = to.port;
            pd.data.assign(data, data + len);
            pending_.push_back(std::move(pd));
            while (pending_.size() > kMaxPending) pending_.pop_front();
            if (now - last_join_req_ >= 100) client_send_join(now);
            return SR_HANDLED;
        }
        uint8_t b[kDirectHdrLen + kMaxPayload];
        write_hdr(b, MSG_DIRECT_DATA, hdr_flags_client());
        put_vip(b + 8, local_vip_);
        put16(b + 12, game_port_);
        put16(b + 14, to.port);
        memcpy(b + kDirectHdrLen, data, (size_t)len);
        if (send(chan, host_ep_, b, kDirectHdrLen + len)) {
            stats_.tx_packets++;
            stats_.tx_bytes += (uint64_t)len;
            host_tx_p_++;
            host_tx_b_ += (uint64_t)len;
        }
        return SR_HANDLED;
    }
    if (!vip_in_net(a)) return SR_PASSTHROUGH;
    if (!joined_) {
        stats_.dropped++;
        return SR_DROPPED;
    }
    auto it = cpeers_.find(a);
    if (it == cpeers_.end()) {
        stats_.dropped++;
        return SR_DROPPED;
    }
    ClientPeer &cp = it->second;
    uint8_t b[kRelayHdrLen + kMaxPayload];
    bool ok = false;
    bool use_direct = cp.link == ICV6_LINK_P2P && !cfg_.drop_direct;
    if (use_direct) {
        write_hdr(b, MSG_DIRECT_DATA, hdr_flags_client());
        put_vip(b + 8, local_vip_);
        put16(b + 12, game_port_);
        put16(b + 14, to.port);
        memcpy(b + kDirectHdrLen, data, (size_t)len);
        ok = send(chan, cp.direct_ep, b, kDirectHdrLen + len);
        if (ok) stats_.direct++;
    }
    if (!use_direct || now - cp.last_direct_rx > t_.direct_suspect) {
        write_hdr(b, MSG_RELAY_DATA, hdr_flags_client());
        put_vip(b + 8, local_vip_);
        put_vip(b + 12, a);
        put16(b + 16, game_port_);
        put16(b + 18, to.port);
        memcpy(b + kRelayHdrLen, data, (size_t)len);
        bool rok = send(chan, host_ep_, b, kRelayHdrLen + len);
        if (rok) stats_.relayed++;
        ok = ok || rok;
    }
    if (ok) {
        stats_.tx_packets++;
        stats_.tx_bytes += (uint64_t)len;
        cp.tx_p++;
        cp.tx_b += (uint64_t)len;
    }
    return SR_HANDLED;
}

SendResult OverlayEngine::client_lobby_send(int chan, const Endpoint &to, const uint8_t *data, int len, uint64_t now) {
    uint32_t a = to.v4_u32();
    if (vip_in_net(a) || disc_in_net(a)) {
        stats_.dropped++;
        return SR_DROPPED;
    }
    bool bcast = is_limited_broadcast(to);
    if (!bcast)
        for (uint32_t b : cfg_.bcast_v4)
            if (b == a) { bcast = true; break; }
    /* BG3: variable-length discovery payload on 23253..23262 (disc_base .. disc_base+9),
     * sent to 255.255.255.255 or any subnet-directed broadcast address. */
    bool is_disc = len >= 1 && len <= kMaxPayload && bcast && to.port >= cfg_.disc_base &&
                   to.port < cfg_.disc_base + kDiscPortCount;
    if (!is_disc) return SR_PASSTHROUGH;
    last_search_ = now;
    bool handled = false;

    uint8_t req[kDiscoverReqHdr + kMaxPayload];
    write_hdr(req, MSG_DISCOVER_REQ, hdr_flags_client());
    put64(req + 8, nonce_);
    memcpy(req + kDiscoverReqHdr, data, (size_t)len);
    int req_len = kDiscoverReqHdr + len;

    if (!cfg_.host_eps.empty()) {
        /* BG3 may send to multiple local NIC subnet broadcasts for the same port in one burst:
         * coalesce to one unicast per (port, kDiscDedupMs) to avoid multiplying traffic to host. */
        auto it = last_unicast_disc_.find(to.port);
        if (it == last_unicast_disc_.end() || now - it->second >= kDiscDedupMs) {
            last_unicast_disc_[to.port] = now;
            for (const Endpoint &h : cfg_.host_eps) {
                Endpoint t = h;
                t.port = to.port;
                send(chan, t, req, req_len);
                if (h.family == 1) schedule_raw(chan, t, data, len, now);
            }
        }
        handled = true;
    }
    bool fan = cfg_.mode == ICV6_MODE_VLAN_BROADCAST || (cfg_.host_eps.empty() && cfg_.fanout);
    if (fan) {
        /* Merge unique broadcast targets (all active NICs + 255.255.255.255 + original target)
         * and deduplicate per (target_ip, port) within kDiscDedupMs so BG3's per-NIC loop
         * does not amplify broadcasts by N*N. */
        std::vector<uint32_t> targets = cfg_.bcast_v4;
        if (std::find(targets.begin(), targets.end(), 0xFFFFFFFFu) == targets.end())
            targets.push_back(0xFFFFFFFFu);
        if (std::find(targets.begin(), targets.end(), a) == targets.end())
            targets.push_back(a);
        for (uint32_t b : targets) {
            auto key = std::make_pair(b, to.port);
            auto it = last_fanout_.find(key);
            if (it != last_fanout_.end() && now - it->second < kDiscDedupMs) continue;
            last_fanout_[key] = now;
            Endpoint t = Endpoint::v4(b, to.port);
            if (send(chan, t, req, req_len)) stats_.fanout++;
            schedule_raw(chan, t, data, len, now);
        }
        handled = true;
    }
    return handled ? SR_HANDLED : SR_PASSTHROUGH;
}

void OverlayEngine::client_lobby_receive(int chan, const Endpoint &from, const uint8_t *p, int len, uint64_t now) {
    if (is_overlay(p, len)) {
        if (p[6] != MSG_DISCOVER_RESP || len <= kDiscoverRespHdr) return;
        uint16_t gport = get16(p + 12);
        Endpoint game_ep = from;
        game_ep.port = gport ? gport : cfg_.host_port;
        HostCandidate *c = nullptr;
        for (auto &x : cands_)
            if (x.lobby_ep.same_addr(from)) { c = &x; break; }
        if (!c) {
            if (cands_.size() >= kMaxCandidates) return;
            HostCandidate nc;
            nc.present = client_present_for(game_ep);
            if (!nc.present) return;
            cands_.push_back(nc);
            c = &cands_.back();
            LOGI("overlay: found room at %s (shown as %s)", game_ep.str().c_str(), vip_str(nc.present).c_str());
        }
        c->lobby_ep = from;
        c->game_ep = game_ep;
        c->last_seen = now;
        deliver(chan, c->present, from.port, p + kDiscoverRespHdr, len - kDiscoverRespHdr);
        return;
    }
    if (from.family != 1) {
        stats_.dropped++;
        return;
    }
    /* Suppress raw reply from a host that already answered via overlay */
    for (auto &c : cands_)
        if (c.lobby_ep.same_addr(from)) return;
    io_->deliver(chan, from, p, len);
}

/* ============================ introspection ============================ */

void OverlayEngine::snapshot(EngineSnapshot &out, uint64_t now) {
    CsGuard g(cs_);
    out = EngineSnapshot();
    out.role = game_chan_ >= 0 ? game_role_ : cfg_.role;
    out.game_open = game_chan_ >= 0;
    out.lobby_open = lobby_host_chan_ >= 0;
    out.searching = last_search_ && now - last_search_ < t_.search_flag;
    out.game_port = game_port_;
    out.lobby_port = lobby_port_;
    out.stats = stats_;
    out.epoch = out.role == ICV6_ROLE_HOST ? epoch_ : c_epoch_;
    auto ago = [&](uint64_t t) -> uint32_t { return t && now > t ? (uint32_t)std::min<uint64_t>(now - t, 0xFFFFFFFFu) : 0; };
    if (out.role == ICV6_ROLE_HOST) {
        out.local_vip = out.game_open ? kHostVip : 0;
        out.joined = out.game_open;
        for (auto &kv : hpeers_) {
            const HostPeer &hp = kv.second;
            PeerView v;
            v.vip = hp.vip;
            v.link = ICV6_LINK_HOST_DIRECT;
            v.state = ICV6_PEER_CONNECTED;
            v.ep = hp.ep;
            v.rtt = hp.rtt;
            v.last_seen_ago = ago(hp.last_seen);
            v.tx_packets = hp.tx_p; v.rx_packets = hp.rx_p; v.tx_bytes = hp.tx_b; v.rx_bytes = hp.rx_b;
            out.peers.push_back(v);
        }
    } else {
        out.local_vip = joined_ ? local_vip_ : 0;
        out.joined = joined_;
        out.host_alive = joined_;
        out.host_rtt = host_rtt_;
        if (host_selected_ && game_chan_ >= 0) {
            PeerView v;
            v.vip = kHostVip;
            v.is_host = true;
            v.link = ICV6_LINK_HOST_DIRECT;
            v.state = joined_ ? ICV6_PEER_CONNECTED : ICV6_PEER_CONNECTING;
            v.ep = host_ep_;
            v.rtt = host_rtt_;
            v.last_seen_ago = ago(last_host_rx_);
            v.tx_packets = host_tx_p_; v.rx_packets = host_rx_p_; v.tx_bytes = host_tx_b_; v.rx_bytes = host_rx_b_;
            out.peers.push_back(v);
        }
        for (auto &kv : cpeers_) {
            const ClientPeer &cp = kv.second;
            PeerView v;
            v.vip = cp.vip;
            v.link = (uint8_t)cp.link;
            v.state = ICV6_PEER_CONNECTED;
            v.ep = cp.link == ICV6_LINK_P2P ? cp.direct_ep : cp.obs_ep;
            v.rtt = cp.link == ICV6_LINK_P2P ? cp.rtt : 0xFFFF;
            v.last_seen_ago = ago(cp.last_rx);
            v.tx_packets = cp.tx_p; v.rx_packets = cp.rx_p; v.tx_bytes = cp.tx_b; v.rx_bytes = cp.rx_b;
            out.peers.push_back(v);
        }
    }
    for (auto &kv : natives_) {
        PeerView v;
        v.vip = kv.first.v4_u32();
        v.link = ICV6_LINK_NATIVE;
        v.state = ICV6_PEER_CONNECTED;
        v.ep = kv.first;
        v.last_seen_ago = ago(kv.second.last);
        v.tx_packets = kv.second.tx_p; v.rx_packets = kv.second.rx_p;
        v.tx_bytes = kv.second.tx_b; v.rx_bytes = kv.second.rx_b;
        out.peers.push_back(v);
    }
}

Vip OverlayEngine::local_vip() {
    CsGuard g(cs_);
    if (game_chan_ >= 0 && is_host_role()) return kHostVip;
    return joined_ ? local_vip_ : 0;
}

bool OverlayEngine::joined() {
    CsGuard g(cs_);
    return joined_;
}

int OverlayEngine::peer_link(Vip vip) {
    CsGuard g(cs_);
    if (game_chan_ >= 0 && is_host_role()) return hpeers_.count(vip) ? ICV6_LINK_HOST_DIRECT : 0;
    if (vip == kHostVip) return joined_ ? ICV6_LINK_HOST_DIRECT : 0;
    auto it = cpeers_.find(vip);
    return it == cpeers_.end() ? 0 : it->second.link;
}

} // namespace icv6
