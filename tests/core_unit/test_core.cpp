/*
 * injciv6 v2 core unit tests + deterministic multi-node overlay simulation.
 * Build: mingw32-make -C tests/core_unit   Run: tests/core_unit/test_core.exe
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
static std::vector<uint8_t> lobby_req() { return std::vector<uint8_t>(kLobbyReq, kLobbyReq + 4); }
static std::vector<uint8_t> lobby_resp(const std::string &room) {
    std::vector<uint8_t> v(kLobbyResp, kLobbyResp + 4);
    v.insert(v.end(), room.begin(), room.end());
    return v;
}
static std::string vs(Vip v) { return Endpoint::v4(v, 0).addr_str(); }

/* ============================ unit tests ============================ */

static void test_proto() {
    printf("[proto]\n");
    uint8_t b[64];
    put16(b, 0x1234);
    CHECK(b[0] == 0x12 && b[1] == 0x34);
    put32(b, 0xA9FEFE01);
    CHECK(b[0] == 169 && b[1] == 254 && b[2] == 254 && b[3] == 1);
    CHECK_EQ(get32(b), 0xA9FEFE01u);
    put64(b, 0x0102030405060708ULL);
    CHECK_EQ(get64(b), 0x0102030405060708ULL);
    CHECK(vip_in_net(kHostVip));
    CHECK(!vip_in_net(0xA9FEFD01));
    CHECK(disc_in_net(0xA9FEFD01));
    write_hdr(b, MSG_PROBE_REQ, 0);
    CHECK(memcmp(b, "ICV6\x5A\x02", 6) == 0);
    CHECK(is_overlay(b, 8));
    CHECK(!is_overlay(b, 7));
    /* Civ6 ENet byte 4 is in {00,7F,80,FF}: never the proto tag */
    uint8_t enet[8] = {0xDE, 0xAD, 0xBE, 0xEF, 0x80, 0x01, 0, 0};
    for (uint8_t b4 : {0x00, 0x7F, 0x80, 0xFF}) {
        enet[0] = 'I'; enet[1] = 'C'; enet[2] = 'V'; enet[3] = '6'; /* even with a colliding session id */
        enet[4] = b4;
        CHECK(!is_overlay(enet, 8));
    }
    CHECK_EQ(build_probe_req(b, 77, 123456), kProbeReqLen);
    ProbeResp r;
    memset(&r, 0, sizeof(r));
    r.probe_seq = 77;
    r.echo_ts_ms = 123456;
    r.responder_kind = RESP_DLL;
    r.lobby_active = 1;
    r.peer_count = 3;
    r.p2p_policy = 1;
    r.host_game_port = 62056;
    r.obs.family = 2;
    r.obs.port = 40000;
    r.obs.addr[0] = 0x20;
    r.obs.addr[15] = 0x01;
    CHECK_EQ(build_probe_resp(b, HF_HOST_ORIGIN, r), kProbeRespLen);
    CHECK(b[20] == 1 && b[21] == 1 && b[22] == 3 && get16(b + 24) == 62056 && b[26] == 2 && get16(b + 28) == 40000);
    ProbeResp r2 = ProbeResp();
    CHECK(parse_probe_resp(b, kProbeRespLen, r2));
    CHECK(r2.probe_seq == 77 && r2.echo_ts_ms == 123456 && r2.obs.addr[15] == 1);
    CHECK_EQ((int)sizeof(ICV6State), 10304);
    CHECK_EQ((int)offsetof(ICV6State, peers), 1088);
    CHECK_EQ((int)offsetof(ICV6State, log_lines), 5184);
    CHECK_EQ((int)offsetof(ICV6State, host_address), 160);
    CHECK_EQ((int)offsetof(ICV6State, log_path), 288);
    CHECK_EQ((int)offsetof(ICV6State, last_error_msg), 808);
    CHECK_EQ((int)offsetof(ICV6PeerInfo, real_addr_str), 64);
}

static void test_config() {
    printf("[config]\n");
    Config c;
    std::string err;
    const char *full =
        "\xEF\xBB\xBF{\n"
        "  // comment\n"
        "  \"version\": 2, \"role\": \"host\", \"mode\": \"vlan_broadcast\",\n"
        "  \"host_address\": \"[2001:db8::1]:62056\", \"host_port\": 62057, \"game_port\": 62058,\n"
        "  \"discovery_port_base\": 63000, \"enable_p2p\": false, \"enable_engine_patch\": false,\n"
        "  \"vlan_broadcast_fanout\": false, \"mtu_clamp_1200\": true, \"log_level\": \"debug\",\n"
        "  \"config_seq\": 42, \"debug_drop_direct\": true, \"debug_block_p2p\": true,\n"
        "  \"unknown\": {\"nested\": [1, 2, {\"x\": \"}\"}]}, /* block */ \"name\": \"\\u6587\\u660e\",\n"
        "}";
    CHECK(parse_config_json(full, c, err));
    CHECK(err.empty());
    CHECK(c.role == ICV6_ROLE_HOST && c.mode == ICV6_MODE_VLAN_BROADCAST);
    CHECK(c.host_address == "[2001:db8::1]:62056");
    CHECK(c.host_port == 62057 && c.game_port == 62058 && c.discovery_port_base == 63000);
    CHECK(!c.enable_p2p && !c.enable_engine_patch && !c.vlan_broadcast_fanout && c.mtu_clamp_1200);
    CHECK(c.log_level == 3 && c.config_seq == 42 && c.debug_drop_direct && c.debug_block_p2p);

    Config d;
    d.host_address = "keep";
    CHECK(!parse_config_json("{\"role\": \"boss\"}", d, err));
    CHECK(!err.empty());
    CHECK(d.host_address == "keep" && d.role == ICV6_ROLE_CLIENT);
    err.clear();
    CHECK(!parse_config_json("{\"game_port\": 70000}", d, err));
    err.clear();
    CHECK(!parse_config_json("{\"role\": \"host\" \"mode\": \"auto\"}", d, err));
    err.clear();
    CHECK(!parse_config_json("[1,2]", d, err));
    err.clear();
    CHECK(parse_config_json("{\"host_address\":\"\\u4e2d\\u6587.example\"}", d, err));
    CHECK(d.host_address == "\xE4\xB8\xAD\xE6\x96\x87.example");

    Config l;
    CHECK(parse_legacy_config("255.255.255.255\r\n", l));
    CHECK(l.role == ICV6_ROLE_CLIENT && l.mode == ICV6_MODE_VLAN_BROADCAST && l.host_address.empty());
    CHECK(parse_legacy_config("::0", l));
    CHECK(l.role == ICV6_ROLE_HOST);
    CHECK(parse_legacy_config("  2001:db8::5  ", l));
    CHECK(l.role == ICV6_ROLE_CLIENT && l.host_address == "2001:db8::5");
    CHECK(!parse_legacy_config("   ", l));

    std::string h;
    uint16_t p;
    CHECK(split_host_port("1.2.3.4", h, p) && h == "1.2.3.4" && p == 0);
    CHECK(split_host_port("1.2.3.4:5000", h, p) && h == "1.2.3.4" && p == 5000);
    CHECK(split_host_port("2001:db8::1", h, p) && h == "2001:db8::1" && p == 0);
    CHECK(split_host_port("[2001:db8::1]", h, p) && h == "2001:db8::1" && p == 0);
    CHECK(split_host_port(" [2001:db8::1]:62056 ", h, p) && h == "2001:db8::1" && p == 62056);
    CHECK(split_host_port("host.example:7", h, p) && h == "host.example" && p == 7);
    CHECK(!split_host_port("[::1", h, p));
    CHECK(!split_host_port("1.2.3.4:99999", h, p));
    CHECK(split_host_port("", h, p) && h.empty());
}

static void test_aob() {
    printf("[aob]\n");
    AobPattern p;
    CHECK(aob_parse("48 8B ?? 90", p));
    CHECK(p.bytes.size() == 4 && p.mask[2] == 0);
    CHECK(!aob_parse("?? 48", p)); /* must start with a concrete byte */
    uint8_t buf[] = {0x00, 0x48, 0x8B, 0x11, 0x90, 0x48, 0x8B, 0x22, 0x90, 0x48, 0x8B};
    AobPattern q;
    aob_parse("48 8B ?? 90", q);
    size_t off = 0;
    CHECK_EQ(aob_count(buf, sizeof(buf), q, &off), (size_t)2);
    CHECK_EQ(off, (size_t)1);

    size_t n = 0;
    const PatchDef *defs = engine_patch_defs(&n);
    CHECK_EQ(n, (size_t)2);
    const HookPatchDef *relay = engine_relay_bcast_def();
    CHECK(relay != nullptr);
    AobPattern relay_pat;
    CHECK(aob_parse(relay->pattern, relay_pat));
    struct GameFile {
        const wchar_t *path;
        uint64_t rva[2];
        uint64_t relay_rva;
        uint64_t patch_hdr_rva;
    } files[] = {
        {L"D:\\Game\\Sid Meiers Civilization VI\\Base\\Binaries\\Win64Steam\\CivilizationVI_DX12.exe",
         {0x80FD10, 0xC74A11},
         0x84F340,
         0x7FCD10},
        {L"D:\\Game\\Sid Meiers Civilization VI\\Base\\Binaries\\Win64Steam\\CivilizationVI.exe",
         {0x80EC90, 0xC66551},
         0x84CF70,
         0x7FBC10},
    };
    for (auto &f : files) {
        if (GetFileAttributesW(f.path) == INVALID_FILE_ATTRIBUTES) {
            printf("  (skip: %ls not found)\n", f.path);
            continue;
        }
        for (size_t i = 0; i < n; i++) {
            AobPattern pat;
            CHECK(aob_parse(defs[i].pattern, pat));
            uint64_t rva = 0;
            size_t c = aob_scan_pe_file(f.path, pat, &rva);
            printf("  %ls: '%s' matches=%u rva=0x%llx\n", wcsrchr(f.path, L'\\') + 1, defs[i].name, (unsigned)c,
                   (unsigned long long)rva);
            CHECK_EQ(c, (size_t)1);
            CHECK_EQ(rva, f.rva[i]);
        }
        uint64_t rva = 0, call_rva = 0;
        size_t rc = aob_scan_pe_file_call_rva(f.path, relay_pat, relay->call_offset, &rva, &call_rva);
        printf("  %ls: '%s' matches=%u rva=0x%llx patch_hdr=0x%llx\n", wcsrchr(f.path, L'\\') + 1, relay->name,
               (unsigned)rc, (unsigned long long)rva, (unsigned long long)call_rva);
        CHECK_EQ(rc, (size_t)1);
        CHECK_EQ(rva, f.relay_rva);
        CHECK_EQ(call_rva, f.patch_hdr_rva);
    }
    /* a non-Civ6 binary must not match */
    wchar_t self[MAX_PATH];
    GetModuleFileNameW(NULL, self, MAX_PATH);
    for (size_t i = 0; i < n; i++) {
        AobPattern pat;
        aob_parse(defs[i].pattern, pat);
        CHECK_EQ(aob_scan_pe_file(self, pat, NULL), (size_t)0);
        CHECK_EQ(aob_scan_pe_file(L"C:\\Windows\\System32\\kernel32.dll", pat, NULL), (size_t)0);
    }
    CHECK_EQ(aob_scan_pe_file(self, relay_pat, NULL), (size_t)0);
    CHECK_EQ(aob_scan_pe_file(L"C:\\Windows\\System32\\kernel32.dll", relay_pat, NULL), (size_t)0);
    CHECK(detect_game_kind() == ICV6_GAME_OTHER);
    CHECK((engine_patch_set(true) & ICV6_PATCH_NOT_CIV6) != 0); /* never patches other processes */
}

struct MockBcastStream {
    int32_t fields[7]; /* fields[3] == m_iRelayedDestPlayerID */
    int patch_calls;
};

struct MockRelayMgr {
    int32_t host_id;
    bool relayed[8];
};

static volatile int g_mock_barrier = 0;

static __attribute__((noinline)) void mock_patch_message_header(void *stream, const void *f0, const void *f1,
                                                                const void *f2, const int32_t *relayed_dest,
                                                                const void *f4, const void *f5, const void *f6) {
    g_mock_barrier++;
    if (!stream || !relayed_dest) return;
    if (f0 || f1 || f2 || f4 || f5 || f6) return;
    MockBcastStream *s = (MockBcastStream *)stream;
    s->fields[3] = *relayed_dest;
    s->patch_calls++;
}

static __attribute__((noinline)) int32_t mock_resolve_broadcast_target(void *self, void *stream,
                                                                       int32_t target_player_id) {
    g_mock_barrier += target_player_id + 1;
    MockRelayMgr *mgr = (MockRelayMgr *)self;
    if (!mgr || target_player_id < 0 || target_player_id >= 8) return target_player_id;
    if (mgr->relayed[target_player_id]) {
        if (stream) mock_patch_message_header(stream, nullptr, nullptr, nullptr, &target_player_id, nullptr, nullptr,
                                              nullptr);
        return mgr->host_id;
    }
    /* Deliberate original Civ6 bug: direct branch returns target_player_id without resetting fields[3] to -1. */
    return target_player_id;
}

static void test_relay_bcast_patch() {
    printf("[relay_bcast_patch]\n");
    MockRelayMgr mgr = {};
    mgr.host_id = 1; /* Host migrated / swapped to playerID=1 (> 0) */
    mgr.relayed[0] = true;
    mgr.relayed[1] = false; /* Direct connection to Host (playerID=1) */
    mgr.relayed[2] = true;
    mgr.relayed[3] = false; /* Direct connection to peer 3 */

    /* 1. Unpatched: reproduces shared-buffer header pollution on playerID=1 (Host). */
    MockBcastStream s = {{-1, 0, 0, -1, 0, 0, 0}, 0};
    CHECK_EQ(mock_resolve_broadcast_target(&mgr, &s, 0), 1);
    CHECK_EQ(s.fields[3], 0);
    CHECK_EQ(mock_resolve_broadcast_target(&mgr, &s, 1), 1);
    CHECK_EQ(s.fields[3], 0); /* polluted! */

    /* 2. Patched via MinHook detour: direct recipients always see m_iRelayedDestPlayerID == -1. */
    CHECK(engine_relay_bcast_test_install((void *)&mock_resolve_broadcast_target, (void *)&mock_patch_message_header));
    s = {{-1, 0, 0, -1, 0, 0, 0}, 0};
    CHECK_EQ(mock_resolve_broadcast_target(&mgr, &s, 0), 1);
    CHECK_EQ(s.fields[3], 0); /* relayed peer still gets its target ID */
    CHECK_EQ(mock_resolve_broadcast_target(&mgr, &s, 1), 1);
    CHECK_EQ(s.fields[3], -1); /* direct Host is clean! */
    CHECK_EQ(mock_resolve_broadcast_target(&mgr, &s, 2), 1);
    CHECK_EQ(s.fields[3], 2); /* next relayed peer gets 2 */
    CHECK_EQ(mock_resolve_broadcast_target(&mgr, &s, 3), 3);
    CHECK_EQ(s.fields[3], -1); /* next direct peer is clean! */
    CHECK_EQ(mock_resolve_broadcast_target(&mgr, nullptr, 3), 3); /* null stream is safe */

    /* 3. Hot disable restores original behavior; hot re-enable fixes it again. */
    CHECK(engine_relay_bcast_test_set_active(false));
    s = {{-1, 0, 0, -1, 0, 0, 0}, 0};
    CHECK_EQ(mock_resolve_broadcast_target(&mgr, &s, 0), 1);
    CHECK_EQ(mock_resolve_broadcast_target(&mgr, &s, 1), 1);
    CHECK_EQ(s.fields[3], 0);

    CHECK(engine_relay_bcast_test_set_active(true));
    s = {{-1, 0, 0, -1, 0, 0, 0}, 0};
    CHECK_EQ(mock_resolve_broadcast_target(&mgr, &s, 0), 1);
    CHECK_EQ(mock_resolve_broadcast_target(&mgr, &s, 1), 1);
    CHECK_EQ(s.fields[3], -1);

    /* 4. Clean removal restores original code and uninitializes MinHook cleanly. */
    engine_relay_bcast_test_remove();
    s = {{-1, 0, 0, -1, 0, 0, 0}, 0};
    CHECK_EQ(mock_resolve_broadcast_target(&mgr, &s, 0), 1);
    CHECK_EQ(mock_resolve_broadcast_target(&mgr, &s, 1), 1);
    CHECK_EQ(s.fields[3], 0);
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
    Endpoint a4, a6; /* port 0 */
    bool injected = true;
    uint64_t rng; /* must be initialised before eng (its constructor draws the nonce) */
    OverlayEngine eng;
    std::map<int, uint16_t> chan_port;
    std::map<int, uint16_t> nat; /* chan -> external source port */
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
        if (!n->injected && n->native && n->chan_port.empty()) n->native(*n, p.src, p.dst.port, p.data);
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

static const Endpoint kBcast = Endpoint::v4(0xFFFFFFFFu, 62900);
static Endpoint vip_ep(Vip v, uint16_t port = 62056) { return Endpoint::v4(v, port); }

/* Host lobby helper: answer all pending discovery requests like Civ6 would */
static int host_answer_discovery(SimNode &h, int lobby_chan, const std::string &room) {
    int n = 0;
    for (auto &in : h.take(lobby_chan)) {
        if (in.data.size() >= 4 && memcmp(in.data.data(), kLobbyReq, 4) == 0) {
            h.game_send(lobby_chan, in.from, lobby_resp(room));
            n++;
        }
    }
    return n;
}

/* Brings up host + n clients joined through the overlay. Returns VIPs per client. */
struct Lan {
    SimNet net;
    SimNode *host = nullptr;
    std::vector<SimNode *> clients;
    std::vector<Vip> vips;
    ~Lan() {
        for (auto *n : net.nodes) delete n;
    }
};

static void lan_setup(Lan &L, int n, bool p2p, int v6_clients = 0) {
    L.host = new SimNode(&L.net, "host", "10.0.0.1", "2001:db8::1", 1);
    L.net.nodes.push_back(L.host);
    L.host->eng.set_config(host_cfg(p2p));
    L.host->open(1, CHAN_LOBBY_HOST, 62900);
    L.host->open(2, CHAN_GAME, 62056);
    for (int i = 0; i < n; i++) {
        char a4[32], a6[48];
        snprintf(a4, sizeof(a4), "10.0.1.%d", 10 + i);
        snprintf(a6, sizeof(a6), "2001:db8::%x", 0x10 + i);
        bool v6only = i >= n - v6_clients;
        SimNode *c = new SimNode(&L.net, "c" + std::to_string(i), v6only ? nullptr : a4, v6only ? a6 : nullptr,
                                 100 + (uint64_t)i);
        L.net.nodes.push_back(c);
        c->eng.set_config(client_cfg(v6only ? ep6("2001:db8::1", 62056) : ep4("10.0.0.1", 62056), p2p));
        L.clients.push_back(c);
    }
}

static bool lan_discover(Lan &L, SimNode *c) {
    c->open(10, CHAN_LOBBY_CLIENT, 50000);
    int handled = 0, passed = 0;
    for (uint16_t port = 62900; port <= 62999; port++) {
        Endpoint to = kBcast;
        to.port = port;
        SendResult r = c->game_send(10, to, lobby_req());
        if (r == SR_HANDLED) handled++;
        else if (r == SR_PASSTHROUGH) passed++;
    }
    CHECK_EQ(handled, 100); /* manual host: everything handled, only 62900..62903 sent */
    CHECK_EQ(passed, 0);
    L.net.run(40);
    host_answer_discovery(*L.host, 1, "ROOM-" + c->name);
    L.net.run(400); /* includes the delayed raw copy (must be suppressed) */
    auto got = c->take(10);
    c->close(10);
    bool ok = got.size() == 1 && got[0].from.v4_u32() == kHostVip && got[0].from.port == 62900 &&
              got[0].data.size() > 4 && memcmp(got[0].data.data(), kLobbyResp, 4) == 0;
    if (!ok) printf("  discovery for %s got %u replies\n", c->name.c_str(), (unsigned)got.size());
    return ok;
}

static void lan_join_all(Lan &L) {
    for (size_t i = 0; i < L.clients.size(); i++) {
        SimNode *c = L.clients[i];
        c->open(11, CHAN_GAME, 62056);
        CHECK(c->game_send(11, vip_ep(kHostVip), bytes("CONNECT " + c->name)) == SR_HANDLED);
    }
    L.net.run(200);
    auto got = L.host->take(2);
    std::set<Vip> uniq;
    L.vips.assign(L.clients.size(), 0);
    for (auto &in : got) {
        std::string s(in.data.begin(), in.data.end());
        for (size_t i = 0; i < L.clients.size(); i++)
            if (s == "CONNECT " + L.clients[i]->name) {
                L.vips[i] = in.from.v4_u32();
                uniq.insert(in.from.v4_u32());
                CHECK_EQ(in.from.port, 62056);
            }
    }
    CHECK_EQ(uniq.size(), L.clients.size());
    for (size_t i = 0; i < L.clients.size(); i++) {
        CHECK(vip_in_net(L.vips[i]) && L.vips[i] != kHostVip);
        CHECK_EQ(L.clients[i]->eng.local_vip(), L.vips[i]);
        CHECK(L.clients[i]->eng.joined());
    }
}

/* counts packets of a given text received by node on chan from vip */
static int count_from(SimNode *n, int chan, Vip from, const std::string &prefix) {
    int c = 0;
    for (auto &in : n->take(chan)) {
        std::string s(in.data.begin(), in.data.end());
        if (in.from.v4_u32() == from && s.compare(0, prefix.size(), prefix) == 0) c++;
    }
    return c;
}

static void test_star_relay_firewalled() {
    printf("[sim] 6 players, clients firewalled from each other -> host relay star\n");
    Lan L;
    lan_setup(L, 5, true, 1); /* one IPv6-only client */
    for (auto *c : L.clients) CHECK(lan_discover(L, c));
    /* firewall: clients can only talk to the host */
    L.net.filter = [&](const Pkt &p) {
        bool src_client = !L.host->a4.same_addr(p.src) && !L.host->a6.same_addr(p.src);
        bool dst_client = !L.host->a4.same_addr(p.dst) && !L.host->a6.same_addr(p.dst);
        return !(src_client && dst_client);
    };
    lan_join_all(L);
    printf("  VIPs:");
    for (Vip v : L.vips) printf(" %s", vs(v).c_str());
    printf("\n");
    /* host -> each client */
    for (size_t i = 0; i < L.clients.size(); i++) L.host->game_send(2, vip_ep(L.vips[i]), bytes("WELCOME"));
    L.net.run(100);
    for (auto *c : L.clients) CHECK_EQ(count_from(c, 11, kHostVip, "WELCOME"), 1);
    L.net.run(12000); /* p2p attempts happen and fail */
    for (size_t i = 0; i < L.clients.size(); i++)
        for (size_t j = 0; j < L.clients.size(); j++)
            if (i != j) CHECK_EQ(L.clients[i]->eng.peer_link(L.vips[j]), (int)ICV6_LINK_RELAY);
    /* full mesh of data through the relay */
    for (size_t i = 0; i < L.clients.size(); i++)
        for (size_t j = 0; j < L.clients.size(); j++)
            if (i != j) CHECK(L.clients[i]->game_send(11, vip_ep(L.vips[j]), bytes("MESH " + std::to_string(i))) == SR_HANDLED);
    L.net.run(200);
    for (size_t j = 0; j < L.clients.size(); j++) {
        auto got = L.clients[j]->take(11);
        std::set<Vip> froms;
        for (auto &in : got)
            if (std::string(in.data.begin(), in.data.end()).compare(0, 5, "MESH ") == 0) froms.insert(in.from.v4_u32());
        CHECK_EQ(froms.size(), L.clients.size() - 1);
        CHECK(!froms.count(L.vips[j]));
    }
    EngineSnapshot hs;
    L.host->eng.snapshot(hs, L.net.now);
    CHECK(hs.stats.relayed >= 20);
    CHECK_EQ(hs.peers.size(), L.clients.size());
    /* unknown VIP is dropped, nothing hits the wire */
    uint64_t before = L.net.sent;
    CHECK(L.clients[0]->game_send(11, vip_ep(vip_make(99)), bytes("X")) == SR_DROPPED);
    CHECK(L.clients[0]->game_send(11, Endpoint::v4(0xA9FEFD63u, 62056), bytes("X")) == SR_DROPPED);
    CHECK_EQ(L.net.sent, before);
}

static void test_p2p_upgrade_and_fallback() {
    printf("[sim] P2P upgrade, direct path loss -> relay within 4 s, recovery\n");
    Lan L;
    lan_setup(L, 3, true);
    for (auto *c : L.clients) CHECK(lan_discover(L, c));
    lan_join_all(L);
    L.net.run(4000);
    SimNode *a = L.clients[0], *b = L.clients[1];
    Vip va = L.vips[0], vb = L.vips[1];
    CHECK_EQ(a->eng.peer_link(vb), (int)ICV6_LINK_P2P);
    CHECK_EQ(b->eng.peer_link(va), (int)ICV6_LINK_P2P);
    EngineSnapshot hs0, hs1;
    L.host->eng.snapshot(hs0, L.net.now);
    for (int i = 0; i < 20; i++) a->game_send(11, vip_ep(vb), bytes("D" + std::to_string(i)));
    L.net.run(100);
    CHECK_EQ(count_from(b, 11, va, "D"), 20);
    L.host->eng.snapshot(hs1, L.net.now);
    CHECK_EQ(hs1.stats.relayed, hs0.stats.relayed); /* went direct */

    /* break the direct path between a and b (both directions, like a NAT mapping loss) */
    L.net.filter = [&](const Pkt &p) {
        bool ab = (a->a4.same_addr(p.src) && b->a4.same_addr(p.dst)) || (b->a4.same_addr(p.src) && a->a4.same_addr(p.dst));
        return !ab;
    };
    int sent_ab = 0, sent_ba = 0, got_ab = 0, got_ba = 0, late_ab = 0, late_sent_ab = 0;
    uint64_t t0 = L.net.now;
    for (int i = 0; i < 60; i++) {
        a->game_send(11, vip_ep(vb), bytes("A" + std::to_string(i)));
        b->game_send(11, vip_ep(va), bytes("B" + std::to_string(i)));
        sent_ab++;
        sent_ba++;
        L.net.run(100);
        int g = count_from(b, 11, va, "A");
        got_ab += g;
        got_ba += count_from(a, 11, vb, "B");
        if (L.net.now - t0 > 2000) { late_sent_ab++; late_ab += g; }
    }
    printf("  during failure: a->b %d/%d, b->a %d/%d delivered (after 2 s: %d/%d)\n", got_ab, sent_ab, got_ba, sent_ba,
           late_ab, late_sent_ab);
    CHECK(late_ab >= late_sent_ab - 1);
    CHECK(got_ab >= sent_ab * 2 / 3);
    CHECK(got_ba >= sent_ba * 2 / 3);
    CHECK_EQ(a->eng.peer_link(vb), (int)ICV6_LINK_RELAY);
    CHECK_EQ(b->eng.peer_link(va), (int)ICV6_LINK_RELAY);
    /* third client keeps its direct links */
    CHECK_EQ(L.clients[2]->eng.peer_link(va), (int)ICV6_LINK_P2P);

    /* path comes back: re-upgrade after the punching cool-down */
    L.net.filter = nullptr;
    L.net.run(70000);
    CHECK_EQ(a->eng.peer_link(vb), (int)ICV6_LINK_P2P);
    CHECK_EQ(b->eng.peer_link(va), (int)ICV6_LINK_P2P);

    /* debug_drop_direct (config) forces relay */
    EngineConfig cb = b->eng.config();
    cb.drop_direct = true;
    b->eng.set_config(cb);
    L.net.run(6000);
    CHECK_EQ(a->eng.peer_link(vb), (int)ICV6_LINK_RELAY);
    CHECK_EQ(b->eng.peer_link(va), (int)ICV6_LINK_RELAY);
    a->game_send(11, vip_ep(vb), bytes("R1"));
    b->game_send(11, vip_ep(va), bytes("R2"));
    L.net.run(100);
    CHECK_EQ(count_from(b, 11, va, "R1"), 1);
    CHECK_EQ(count_from(a, 11, vb, "R2"), 1);
}

static void test_rejoin_leave_nat() {
    printf("[sim] rejoin keeps VIP, NAT rebinding, host leave\n");
    Lan L;
    lan_setup(L, 3, false);
    lan_join_all(L);
    SimNode *c = L.clients[1];
    Vip old = L.vips[1];
    c->close(11); /* sends LEAVE */
    L.net.run(100);
    EngineSnapshot hs;
    L.host->eng.snapshot(hs, L.net.now);
    CHECK_EQ(hs.peers.size(), (size_t)2);
    CHECK_EQ(L.clients[0]->eng.peer_link(old), 0); /* peer table pushed */
    c->open(11, CHAN_GAME, 62056);
    c->game_send(11, vip_ep(kHostVip), bytes("AGAIN"));
    L.net.run(200);
    CHECK_EQ(c->eng.local_vip(), old);
    CHECK_EQ(count_from(L.host, 2, old, "AGAIN"), 1);

    /* a new client during the cool-down must not steal the VIP of a timed-out peer */
    SimNode *c0 = L.clients[0];
    Vip v0 = L.vips[0];
    /* NAT rebinding: external port changes */
    c0->nat[11] = 41000;
    L.net.run(3500); /* heartbeat carries the new mapping */
    L.host->game_send(2, vip_ep(v0), bytes("AFTER-NAT"));
    L.net.run(100);
    CHECK_EQ(count_from(c0, 11, kHostVip, "AFTER-NAT"), 1);

    /* host closes the room */
    L.host->close(2);
    L.net.run(100);
    for (auto *x : L.clients) CHECK(!x->eng.joined());
}

static void test_vlan_fanout_multi_host_native() {
    printf("[sim] VLAN broadcast fan-out: 2 injected hosts + 1 native host\n");
    SimNet net;
    SimNode *h1 = new SimNode(&net, "h1", "10.0.0.1", nullptr, 1);
    SimNode *h2 = new SimNode(&net, "h2", "10.0.0.2", nullptr, 2);
    SimNode *nat = new SimNode(&net, "native", "10.0.0.3", nullptr, 3);
    SimNode *c = new SimNode(&net, "c", "10.0.0.50", nullptr, 4);
    net.nodes = {h1, h2, nat, c};
    h1->eng.set_config(host_cfg());
    h2->eng.set_config(host_cfg());
    h1->open(1, CHAN_LOBBY_HOST, 62900);
    h1->open(2, CHAN_GAME, 62056);
    h2->open(1, CHAN_LOBBY_HOST, 62900);
    h2->open(2, CHAN_GAME, 62056);
    nat->injected = false;
    nat->chan_port[1] = 62900;
    int native_req = 0;
    nat->native = [&](SimNode &n, const Endpoint &src, uint16_t dport, const std::vector<uint8_t> &d) {
        if (dport == 62900 && d.size() == 4 && memcmp(d.data(), kLobbyReq, 4) == 0) {
            native_req++;
            Endpoint s = n.a4;
            s.port = 62900;
            net.send(Pkt{s, src, lobby_resp("NATIVE"), 0});
        }
    };
    EngineConfig cc = client_cfg(Endpoint(), true);
    cc.mode = ICV6_MODE_VLAN_BROADCAST;
    cc.bcast_v4 = {0x0A0000FFu};
    c->eng.set_config(cc);
    c->open(10, CHAN_LOBBY_CLIENT, 50000);
    int handled = 0, passed = 0;
    for (uint16_t port = 62900; port <= 62999; port++) {
        Endpoint to = kBcast;
        to.port = port;
        SendResult r = c->game_send(10, to, lobby_req());
        (r == SR_HANDLED ? handled : passed)++;
    }
    CHECK_EQ(handled, 10);
    CHECK_EQ(passed, 90);
    net.run(50);
    host_answer_discovery(*h1, 1, "ROOM-H1");
    host_answer_discovery(*h2, 1, "ROOM-H2");
    net.run(400);
    host_answer_discovery(*h1, 1, "ROOM-H1"); /* raw copies must have been deduplicated */
    host_answer_discovery(*h2, 1, "ROOM-H2");
    net.run(100);
    std::map<uint32_t, std::string> rooms;
    for (auto &in : c->take(10)) rooms[in.from.v4_u32()] = std::string(in.data.begin() + 4, in.data.end());
    CHECK(native_req >= 1);
    CHECK_EQ(rooms.size(), (size_t)3);
    CHECK(rooms.count(kHostVip));
    CHECK(rooms.count(0xA9FEFD02u));
    CHECK(rooms.count(ep4("10.0.0.3", 0).v4_u32()) && rooms[ep4("10.0.0.3", 0).v4_u32()] == "NATIVE");
    std::string second = rooms[0xA9FEFD02u];
    SimNode *second_host = second == "ROOM-H1" ? h1 : h2;
    c->close(10);
    /* join the room shown as 169.254.253.2 */
    c->open(11, CHAN_GAME, 62056);
    c->game_send(11, Endpoint::v4(0xA9FEFD02u, 62056), bytes("HELLO"));
    net.run(200);
    auto got = second_host->take(2);
    CHECK(got.size() == 1 && std::string(got[0].data.begin(), got[0].data.end()) == "HELLO");
    if (!got.empty()) {
        second_host->game_send(2, got[0].from, bytes("BACK"));
        net.run(100);
        CHECK_EQ(count_from(c, 11, 0xA9FEFD02u, "BACK"), 1); /* host shown with the address the game used */
    }
    for (auto *n : net.nodes) delete n;
}

static void test_probe_full_foreign_native() {
    printf("[sim] probe, room full, foreign version, native game traffic\n");
    Lan L;
    lan_setup(L, 39, false);
    lan_join_all(L);
    /* probe from an outside tool */
    SimNode *gui = new SimNode(&L.net, "gui", "10.0.9.9", nullptr, 9);
    gui->injected = false;
    gui->chan_port[1] = 45000;
    std::vector<std::vector<uint8_t>> resp;
    gui->native = [&](SimNode &, const Endpoint &, uint16_t, const std::vector<uint8_t> &d) { resp.push_back(d); };
    L.net.nodes.push_back(gui);
    uint8_t req[kProbeReqLen];
    build_probe_req(req, 5, 777);
    Endpoint src = ep4("10.0.9.9", 45000);
    L.net.send(Pkt{src, ep4("10.0.0.1", 62900), std::vector<uint8_t>(req, req + kProbeReqLen), 0});
    L.net.send(Pkt{src, ep4("10.0.0.1", 62056), std::vector<uint8_t>(req, req + kProbeReqLen), 0});
    L.net.run(100);
    CHECK_EQ(resp.size(), (size_t)2);
    for (auto &r : resp) {
        ProbeResp pr = ProbeResp();
        CHECK(parse_probe_resp(r.data(), (int)r.size(), pr));
        CHECK(pr.probe_seq == 5 && pr.echo_ts_ms == 777 && pr.responder_kind == RESP_DLL && pr.lobby_active == 1);
        CHECK(pr.peer_count == 39 && pr.host_game_port == 62056 && pr.obs.family == 1 && pr.obs.port == 45000);
    }
    /* 40th client: room full */
    SimNode *x = new SimNode(&L.net, "x", "10.0.2.1", nullptr, 77);
    L.net.nodes.push_back(x);
    x->eng.set_config(client_cfg(ep4("10.0.0.1", 62056)));
    x->open(11, CHAN_GAME, 62056);
    x->game_send(11, vip_ep(kHostVip), bytes("CONNECT"));
    L.net.run(300);
    CHECK(!x->eng.joined());
    /* foreign protocol version is dropped, not handed to the game */
    uint8_t fv[24];
    write_hdr(fv, MSG_DIRECT_DATA, 0);
    fv[5] = 0x03;
    L.host->take(2);
    L.net.send(Pkt{ep4("10.0.1.10", 62056), ep4("10.0.0.1", 62056), std::vector<uint8_t>(fv, fv + 24), 0});
    /* native (un-injected) IPv4 peer traffic passes through unchanged */
    L.net.send(Pkt{ep4("192.168.1.7", 62056), ep4("10.0.0.1", 62056), bytes("RAWENET"), 0});
    L.net.run(50);
    auto got = L.host->take(2);
    CHECK_EQ(got.size(), (size_t)1);
    if (!got.empty()) CHECK(got[0].from == ep4("192.168.1.7", 62056));
    CHECK(L.host->game_send(2, ep4("192.168.1.7", 62056), bytes("RAWBACK")) == SR_PASSTHROUGH);
    EngineSnapshot hs;
    L.host->eng.snapshot(hs, L.net.now);
    bool native_seen = false;
    for (auto &p : hs.peers)
        if (p.link == ICV6_LINK_NATIVE) native_seen = true;
    CHECK(native_seen);
}

static void test_ipv6_host_mixed() {
    printf("[sim] IPv6-only clients + IPv4 clients behind one dual-stack host\n");
    Lan L;
    lan_setup(L, 4, true, 2);
    for (auto *c : L.clients) CHECK(lan_discover(L, c));
    lan_join_all(L);
    L.net.run(4000);
    /* v4<->v6 cannot go direct, v4<->v4 and v6<->v6 can */
    CHECK_EQ(L.clients[0]->eng.peer_link(L.vips[1]), (int)ICV6_LINK_P2P);
    CHECK_EQ(L.clients[2]->eng.peer_link(L.vips[3]), (int)ICV6_LINK_P2P);
    CHECK_EQ(L.clients[0]->eng.peer_link(L.vips[2]), (int)ICV6_LINK_RELAY);
    L.clients[0]->game_send(11, vip_ep(L.vips[3]), bytes("V4TOV6"));
    L.clients[3]->game_send(11, vip_ep(L.vips[0]), bytes("V6TOV4"));
    L.net.run(100);
    CHECK_EQ(count_from(L.clients[3], 11, L.vips[0], "V4TOV6"), 1);
    CHECK_EQ(count_from(L.clients[0], 11, L.vips[3], "V6TOV4"), 1);
}

int main() {
    log_set_level(LOG_OFF);
    WSADATA w;
    WSAStartup(MAKEWORD(2, 2), &w);
    test_proto();
    test_config();
    test_aob();
    test_relay_bcast_patch();
    test_star_relay_firewalled();
    test_p2p_upgrade_and_fallback();
    test_rejoin_leave_nat();
    test_vlan_fanout_multi_host_native();
    test_probe_full_foreign_native();
    test_ipv6_host_mixed();
    printf("\n%d checks, %d failures\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}
