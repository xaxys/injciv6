/*
 * injbg3 v2 core unit tests + deterministic multi-node BG3 overlay simulation.
 */
#include "enginepatch.h"
#include "icv6_config.h"
#include "icv6_log.h"
#include "icv6_util.h"
#include "injciv6_ipc.h"
#include "overlay_engine.h"
#include "overlay_proto.h"

#include <functional>
#include <map>
#include <set>
#include <stdio.h>
#include <string>
#include <vector>

using namespace icv6;

static int g_checks = 0, g_fail = 0;
#define CHECK(c)                                                                     \
    do {                                                                             \
        g_checks++;                                                                  \
        if (!(c)) {                                                                  \
            g_fail++;                                                                \
            printf("  FAIL %s:%d: %s\n", __FILE__, __LINE__, #c);                    \
        }                                                                            \
    } while (0)
#define CHECK_EQ(a, b)                                                               \
    do {                                                                             \
        g_checks++;                                                                  \
        auto _va = (a);                                                              \
        auto _vb = (b);                                                              \
        if (!(_va == _vb)) {                                                         \
            g_fail++;                                                                \
            printf("  FAIL %s:%d: %s == %s (%lld vs %lld)\n", __FILE__, __LINE__, #a, #b, \
                   (long long)_va, (long long)_vb);                                  \
        }                                                                            \
    } while (0)

static Endpoint ep4(const char *s, uint16_t port) {
    Endpoint e;
    e.family = 1;
    inet_pton(AF_INET, s, e.addr);
    e.port = port;
    return e;
}
static Endpoint ep6(const char *s, uint16_t port) {
    Endpoint e;
    e.family = 2;
    inet_pton(AF_INET6, s, e.addr);
    e.port = port;
    return e;
}
static std::vector<uint8_t> bytes(const std::string &s) { return std::vector<uint8_t>(s.begin(), s.end()); }
static std::vector<uint8_t> bg3_disc_req_64() {
    std::vector<uint8_t> v(64);
    for (int i = 0; i < 64; i++) v[i] = (uint8_t)(0xB0 + (i * 7));
    return v;
}
static std::vector<uint8_t> bg3_disc_resp(const std::string &room) {
    std::vector<uint8_t> v = {0x42, 0x47, 0x33, 0x21};
    v.insert(v.end(), room.begin(), room.end());
    while (v.size() < 96) v.push_back(0x2E);
    return v;
}

/* ============================ unit tests ============================ */

static void test_proto_and_ipc() {
    printf("[proto/ipc]\n");
    CHECK_EQ((int)sizeof(ICV6PeerInfo), 128);
    CHECK_EQ((int)sizeof(ICV6State), 10304);
    CHECK_EQ((int)offsetof(ICV6State, peers), 1088);
    CHECK_EQ((int)offsetof(ICV6State, log_lines), 5184);
    CHECK_EQ(IBG3_DEFAULT_GAME_PORT, 23243);
    CHECK_EQ(IBG3_DEFAULT_HOST_PORT, 23243);
    CHECK_EQ(IBG3_DEFAULT_DISC_BASE, 23253);
    CHECK_EQ(IBG3_DISC_PORT_COUNT, 10);
    CHECK(std::wstring(ICV6_SHM_NAME_FMT).find(L"InjBg3State") != std::wstring::npos);
    CHECK(std::wstring(ICV6_RELOAD_EVENT_FMT).find(L"InjBg3Reload") != std::wstring::npos);
    CHECK(std::wstring(ICV6_CONFIG_FILE) == L"injbg3-config.json");

    uint8_t b[64];
    CHECK_EQ(build_probe_req(b, 77, 123456), kProbeReqLen);
    ProbeResp r = ProbeResp();
    r.probe_seq = 77;
    r.echo_ts_ms = 123456;
    r.responder_kind = RESP_DLL;
    r.lobby_active = 1;
    r.peer_count = 3;
    r.p2p_policy = 1;
    r.host_game_port = 23243;
    r.obs.family = 2;
    r.obs.port = 40000;
    r.obs.addr[0] = 0x20;
    r.obs.addr[15] = 0x01;
    CHECK_EQ(build_probe_resp(b, HF_HOST_ORIGIN, r), kProbeRespLen);
    ProbeResp r2 = ProbeResp();
    CHECK(parse_probe_resp(b, kProbeRespLen, r2));
    CHECK(r2.probe_seq == 77 && r2.host_game_port == 23243 && r2.obs.addr[15] == 1);
}

static void test_config_and_patch() {
    printf("[config/patch]\n");
    Config def;
    CHECK_EQ(def.game_port, 23243);
    CHECK_EQ(def.host_port, 23243);
    CHECK_EQ(def.discovery_port_base, 23253);
    CHECK(!def.enable_engine_patch);

    Config c;
    std::string err;
    const char *js =
        "{\"version\":2,\"role\":\"host\",\"mode\":\"vlan_broadcast\","
        "\"host_address\":\"[2001:db8::1]:23243\",\"enable_p2p\":true,"
        "\"enable_engine_patch\":true,\"config_seq\":9}";
    CHECK(parse_config_json(js, c, err));
    CHECK(err.empty());
    CHECK(c.role == ICV6_ROLE_HOST && c.mode == ICV6_MODE_VLAN_BROADCAST);
    CHECK(!c.enable_engine_patch); /* BG3 never enables Civ6 engine patches */
    CHECK_EQ(c.config_seq, 9u);

    /* engine_patch_set is always a safe no-op returning ICV6_PATCH_DISABLED */
    CHECK_EQ(engine_patch_set(true), (uint32_t)ICV6_PATCH_DISABLED);
    CHECK_EQ(engine_patch_set(false), (uint32_t)ICV6_PATCH_DISABLED);
    CHECK_EQ(detect_game_kind(), (int)ICV6_GAME_OTHER);
}

/* ============================ simulation ============================ */

struct SimNet;

struct Inbox {
    int chan;
    Endpoint from;
    std::vector<uint8_t> data;
};

struct SimNode : public EngineIO {
    SimNet *net;
    std::string name;
    Endpoint a4, a6;
    bool injected = true;
    uint64_t rng;
    OverlayEngine eng;
    std::map<int, uint16_t> chan_port;
    std::map<int, uint16_t> nat;
    std::vector<Inbox> inbox;
    std::function<void(SimNode &, const Endpoint &src, uint16_t dport, const std::vector<uint8_t> &)> native;

    SimNode(SimNet *n, const std::string &nm, const char *v4, const char *v6, uint64_t seed)
        : net(n), name(nm), rng(seed * 0x9E3779B97F4A7C15ULL + 1), eng(this) {
        if (v4) a4 = ep4(v4, 0);
        if (v6) a6 = ep6(v6, 0);
    }
    uint64_t rand64() override {
        rng ^= rng << 13;
        rng ^= rng >> 7;
        rng ^= rng << 17;
        return rng;
    }
    uint16_t src_port(int chan) {
        auto it = nat.find(chan);
        return it != nat.end() ? it->second : chan_port[chan];
    }
    bool send_real(int chan, const Endpoint &to, const uint8_t *data, int len) override;
    void deliver(int chan, const Endpoint &from, const uint8_t *data, int len) override {
        inbox.push_back(Inbox{chan, from, std::vector<uint8_t>(data, data + len)});
    }
    void open(int chan, ChanKind kind, uint16_t port);
    void close(int chan);
    SendResult game_send(int chan, const Endpoint &to, const std::vector<uint8_t> &d);
    std::vector<Inbox> take(int chan) {
        std::vector<Inbox> out, keep;
        for (auto &i : inbox) (i.chan == chan ? out : keep).push_back(i);
        inbox.swap(keep);
        return out;
    }
};

struct Pkt {
    Endpoint src, dst;
    std::vector<uint8_t> data;
    uint64_t at;
};

struct SimNet {
    uint64_t now = 100000;
    uint64_t latency = 10;
    std::vector<SimNode *> nodes;
    std::vector<Pkt> q;
    std::function<bool(const Pkt &)> filter;
    uint64_t sent = 0;

    void send(Pkt p) {
        sent++;
        if (filter && !filter(p)) return;
        p.at = now + latency;
        q.push_back(std::move(p));
    }
    SimNode *node_by_addr(const Endpoint &e) {
        for (auto *n : nodes)
            if ((e.family == 1 && n->a4.valid() && n->a4.same_addr(e)) ||
                (e.family == 2 && n->a6.valid() && n->a6.same_addr(e)))
                return n;
        return nullptr;
    }
    void deliver_to(SimNode *n, const Pkt &p) {
        for (auto &kv : n->chan_port) {
            if (n->src_port(kv.first) != p.dst.port) continue;
            if (n->injected) n->eng.on_real_receive(kv.first, p.src, p.data.data(), (int)p.data.size(), now);
            else if (n->native) n->native(*n, p.src, p.dst.port, p.data);
            return;
        }
    }
    void route(const Pkt &p) {
        bool bcast = p.dst.family == 1 && (p.dst.v4_u32() == 0xFFFFFFFFu || (p.dst.v4_u32() & 0xFF) == 0xFF);
        if (bcast) {
            for (auto *n : nodes) {
                if (!n->a4.valid() || n->a4.same_addr(p.src)) continue;
                if (p.dst.v4_u32() != 0xFFFFFFFFu && (n->a4.v4_u32() & 0xFFFFFF00u) != (p.dst.v4_u32() & 0xFFFFFF00u))
                    continue;
                deliver_to(n, p);
            }
            return;
        }
        SimNode *n = node_by_addr(p.dst);
        if (n) deliver_to(n, p);
    }
    void run(uint64_t ms) {
        uint64_t end = now + ms;
        uint64_t last_tick = 0;
        while (now < end) {
            now += 5;
            std::vector<Pkt> due, rest;
            for (auto &p : q) (p.at <= now ? due : rest).push_back(p);
            q.swap(rest);
            for (auto &p : due) route(p);
            if (now - last_tick >= 20) {
                for (auto *n : nodes)
                    if (n->injected) n->eng.tick(now);
                last_tick = now;
            }
        }
    }
};

bool SimNode::send_real(int chan, const Endpoint &to, const uint8_t *data, int len) {
    Endpoint src = to.family == 1 ? a4 : a6;
    if (!src.valid() || !to.valid()) return false;
    src.port = src_port(chan);
    net->send(Pkt{src, to, std::vector<uint8_t>(data, data + len), 0});
    return true;
}

void SimNode::open(int chan, ChanKind kind, uint16_t port) {
    chan_port[chan] = port;
    eng.open_channel(chan, kind, port, net->now);
}

void SimNode::close(int chan) {
    eng.close_channel(chan, net->now);
    chan_port.erase(chan);
    nat.erase(chan);
}

SendResult SimNode::game_send(int chan, const Endpoint &to, const std::vector<uint8_t> &d) {
    SendResult r = eng.on_game_send(chan, to, d.data(), (int)d.size(), net->now);
    if (r == SR_PASSTHROUGH && a4.valid()) {
        Endpoint src = a4;
        src.port = src_port(chan);
        net->send(Pkt{src, to, d, 0});
    }
    return r;
}

static EngineConfig host_cfg(bool p2p = true) {
    EngineConfig c;
    c.role = ICV6_ROLE_HOST;
    c.enable_p2p = p2p;
    return c;
}

static EngineConfig client_cfg(const Endpoint &host, bool p2p = true) {
    EngineConfig c;
    c.role = ICV6_ROLE_CLIENT;
    c.enable_p2p = p2p;
    if (host.valid()) c.host_eps.push_back(host);
    return c;
}

static Endpoint vip_ep(Vip v, uint16_t port = 23243) { return Endpoint::v4(v, port); }

/* Test BG3 subnet-directed broadcast + 64-byte variable-length discovery payload (23253..23262) */
static void test_bg3_subnet_discovery_and_dedup() {
    printf("[sim] BG3 subnet-directed broadcast, 64B discovery payload, burst dedup\n");
    SimNet net;
    SimNode *h = new SimNode(&net, "host", "10.0.0.1", "2001:db8::1", 1);
    SimNode *c = new SimNode(&net, "c1", "10.0.1.10", nullptr, 2);
    net.nodes = {h, c};
    h->eng.set_config(host_cfg());
    h->open(1, CHAN_LOBBY_HOST, 23253);
    h->open(2, CHAN_GAME, 23243);

    EngineConfig cc = client_cfg(ep4("10.0.0.1", 23243));
    cc.bcast_v4 = {0x0A0001FFu, 0xC0A801FFu, 0xAC1000FFu}; /* 3 NIC subnet broadcasts */
    c->eng.set_config(cc);
    c->open(10, CHAN_LOBBY_CLIENT, 54000);

    std::vector<uint8_t> req64 = bg3_disc_req_64();
    uint64_t before_sent = net.sent;
    /* BG3 sends the same 64B discovery packet to all 3 NIC subnet broadcasts for port 23253 */
    for (uint32_t b : cc.bcast_v4) {
        CHECK_EQ(c->game_send(10, Endpoint::v4(b, 23253), req64), SR_HANDLED);
    }
    /* Port outside 23253..23262 (e.g. 23263) must pass through untouched */
    CHECK_EQ(c->game_send(10, Endpoint::v4(0x0A0001FFu, 23263), req64), SR_PASSTHROUGH);
    /* Burst dedup: only 1 overlay unicast sent to host for port 23253 (not 3!) + 1 passthrough */
    CHECK_EQ(net.sent - before_sent, (uint64_t)2);

    net.run(50);
    auto hgot = h->take(1);
    CHECK_EQ(hgot.size(), (size_t)1);
    if (!hgot.empty()) {
        CHECK(hgot[0].data == req64); /* exact 64B variable payload preserved! */
        CHECK(disc_in_net(hgot[0].from.v4_u32()));
        h->game_send(1, hgot[0].from, bg3_disc_resp("BG3-PARTY-1"));
    }
    net.run(400); /* includes delayed raw copy (must be suppressed) */
    auto hdup = h->take(1);
    CHECK_EQ(hdup.size(), (size_t)0); /* raw copy deduplicated */
    auto cgot = c->take(10);
    CHECK_EQ(cgot.size(), (size_t)1);
    if (!cgot.empty()) {
        CHECK_EQ(cgot[0].from.v4_u32(), kHostVip);
        CHECK_EQ(cgot[0].from.port, 23253);
        CHECK(cgot[0].data == bg3_disc_resp("BG3-PARTY-1"));
    }
    for (auto *n : net.nodes) delete n;
}

/* Test BG3 vlan_broadcast fanout deduplication with 2 injected + 1 native host */
static void test_bg3_vlan_fanout_no_amplification() {
    printf("[sim] BG3 VLAN broadcast fanout (dedup per target, 2 injected + 1 native)\n");
    SimNet net;
    SimNode *h1 = new SimNode(&net, "h1", "10.0.0.1", nullptr, 1);
    SimNode *h2 = new SimNode(&net, "h2", "10.0.0.2", nullptr, 2);
    SimNode *nat = new SimNode(&net, "native", "10.0.0.3", nullptr, 3);
    SimNode *c = new SimNode(&net, "c", "10.0.0.50", nullptr, 4);
    net.nodes = {h1, h2, nat, c};
    h1->eng.set_config(host_cfg());
    h2->eng.set_config(host_cfg());
    h1->open(1, CHAN_LOBBY_HOST, 23253);
    h1->open(2, CHAN_GAME, 23243);
    h2->open(1, CHAN_LOBBY_HOST, 23253);
    h2->open(2, CHAN_GAME, 23243);
    nat->injected = false;
    nat->chan_port[1] = 23253;
    std::vector<uint8_t> req64 = bg3_disc_req_64();
    int native_hits = 0;
    nat->native = [&](SimNode &n, const Endpoint &src, uint16_t dport, const std::vector<uint8_t> &d) {
        if (dport == 23253 && d == req64) {
            native_hits++;
            Endpoint s = n.a4;
            s.port = 23253;
            net.send(Pkt{s, src, bg3_disc_resp("NATIVE-BG3"), 0});
        }
    };

    EngineConfig cc = client_cfg(Endpoint(), true);
    cc.mode = ICV6_MODE_VLAN_BROADCAST;
    cc.bcast_v4 = {0x0A0000FFu, 0xC0A801FFu}; /* 2 adapters */
    c->eng.set_config(cc);
    c->open(10, CHAN_LOBBY_CLIENT, 54100);

    uint64_t before = net.sent;
    /* BG3 sends to BOTH adapter broadcasts + 255.255.255.255 in one burst */
    CHECK_EQ(c->game_send(10, Endpoint::v4(0x0A0000FFu, 23253), req64), SR_HANDLED);
    CHECK_EQ(c->game_send(10, Endpoint::v4(0xC0A801FFu, 23253), req64), SR_HANDLED);
    CHECK_EQ(c->game_send(10, Endpoint::v4(0xFFFFFFFFu, 23253), req64), SR_HANDLED);
    /* Must send only 3 unique broadcast targets total (NOT 3x3=9!) */
    CHECK_EQ(net.sent - before, (uint64_t)3);

    net.run(50);
    for (auto &in : h1->take(1)) h1->game_send(1, in.from, bg3_disc_resp("H1-BG3"));
    for (auto &in : h2->take(1)) h2->game_send(1, in.from, bg3_disc_resp("H2-BG3"));
    net.run(400);
    /* raw copies deduplicated on injected hosts */
    CHECK_EQ(h1->take(1).size(), (size_t)0);
    CHECK_EQ(h2->take(1).size(), (size_t)0);
    CHECK(native_hits >= 1);

    std::set<uint32_t> found_addrs;
    for (auto &in : c->take(10)) found_addrs.insert(in.from.v4_u32());
    CHECK_EQ(found_addrs.size(), (size_t)3);
    CHECK(found_addrs.count(kHostVip));
    CHECK(found_addrs.count(0xA9FEFD02u));
    CHECK(found_addrs.count(ep4("10.0.0.3", 0).v4_u32()));
    for (auto *n : net.nodes) delete n;
}

/* Test 4-player BG3 star relay + P2P upgrade + 4s fallback on port 23243 (with ephemeral client ports!) */
static void test_bg3_4player_relay_and_p2p() {
    printf("[sim] BG3 4-player session on 23243 (ephemeral client ports, relay + P2P + 4s fallback)\n");
    SimNet net;
    SimNode *h = new SimNode(&net, "host", "10.0.0.1", "2001:db8::1", 1);
    SimNode *c1 = new SimNode(&net, "c1", "10.0.1.11", nullptr, 11);
    SimNode *c2 = new SimNode(&net, "c2", "10.0.1.12", nullptr, 12);
    SimNode *c3 = new SimNode(&net, "c3", nullptr, "2001:db8::13", 13);
    net.nodes = {h, c1, c2, c3};
    h->eng.set_config(host_cfg(true));
    h->open(2, CHAN_GAME, 23243);

    c1->eng.set_config(client_cfg(ep4("10.0.0.1", 23243), true));
    c2->eng.set_config(client_cfg(ep4("10.0.0.1", 23243), true));
    c3->eng.set_config(client_cfg(ep6("2001:db8::1", 23243), true));

    /* Clients use ephemeral ports (not 23243!) */
    c1->open(11, CHAN_GAME, 51001);
    c2->open(11, CHAN_GAME, 51002);
    c3->open(11, CHAN_GAME, 51003);

    CHECK_EQ(c1->game_send(11, vip_ep(kHostVip), bytes("JOIN c1")), SR_HANDLED);
    CHECK_EQ(c2->game_send(11, vip_ep(kHostVip), bytes("JOIN c2")), SR_HANDLED);
    CHECK_EQ(c3->game_send(11, vip_ep(kHostVip), bytes("JOIN c3")), SR_HANDLED);
    net.run(200);
    auto hgot = h->take(2);
    CHECK_EQ(hgot.size(), (size_t)3);
    Vip v1 = c1->eng.local_vip(), v2 = c2->eng.local_vip(), v3 = c3->eng.local_vip();
    CHECK(vip_in_net(v1) && vip_in_net(v2) && vip_in_net(v3));
    CHECK(v1 != v2 && v2 != v3 && v1 != v3);

    /* Wait for P2P between c1<->c2 while c3 (IPv6-only) stays relayed */
    net.run(4000);
    CHECK_EQ(c1->eng.peer_link(v2), (int)ICV6_LINK_P2P);
    CHECK_EQ(c2->eng.peer_link(v1), (int)ICV6_LINK_P2P);
    CHECK_EQ(c1->eng.peer_link(v3), (int)ICV6_LINK_RELAY);
    CHECK_EQ(c3->eng.peer_link(v1), (int)ICV6_LINK_RELAY);

    /* c1 <-> c3 via host relay */
    c1->game_send(11, vip_ep(v3, 51003), bytes("C1->C3"));
    c3->game_send(11, vip_ep(v1, 51001), bytes("C3->C1"));
    net.run(100);
    CHECK_EQ(c3->take(11).size(), (size_t)1);
    CHECK_EQ(c1->take(11).size(), (size_t)1);

    /* Break direct path c1<->c2 -> falls back to relay within 4s */
    net.filter = [&](const Pkt &p) {
        bool c12 = (c1->a4.same_addr(p.src) && c2->a4.same_addr(p.dst)) ||
                   (c2->a4.same_addr(p.src) && c1->a4.same_addr(p.dst));
        return !c12;
    };
    net.run(5000);
    CHECK_EQ(c1->eng.peer_link(v2), (int)ICV6_LINK_RELAY);
    CHECK_EQ(c2->eng.peer_link(v1), (int)ICV6_LINK_RELAY);
    c1->game_send(11, vip_ep(v2, 51002), bytes("AFTER-FALLBACK"));
    net.run(100);
    auto c2got = c2->take(11);
    CHECK(c2got.size() == 1 && c2got[0].from.v4_u32() == v1);

    for (auto *n : net.nodes) delete n;
}

int main() {
    log_set_level(LOG_OFF);
    WSADATA w;
    WSAStartup(MAKEWORD(2, 2), &w);
    test_proto_and_ipc();
    test_config_and_patch();
    test_bg3_subnet_discovery_and_dedup();
    test_bg3_vlan_fanout_no_amplification();
    test_bg3_4player_relay_and_p2p();
    printf("\n%d checks, %d failures\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}
