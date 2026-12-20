/*
 * Real hookdll64.dll multi-process integration test for BG3 (injbg3 v2).
 * Verifies:
 *   - BG3 ports (23243 / 23253..23262; test uses 46243 / 46253 to avoid conflicts)
 *   - 64-byte variable-length discovery payload (NOT Civ6 4B magic) + subnet/limited broadcast
 *   - Ephemeral-port client lazy registration as CHAN_GAME (c2 & c3 NEVER call bind()!)
 *   - 4-node star relay (c3 IPv6 forced relay) + P2P direct (c1 <-> c2)
 *   - Live UDP probes over IPv4 & IPv6
 *   - Local\InjBg3State_<PID> & Local\InjBg3Reload_<PID> hot reload
 *   - Clean InjBg3Unload + FreeLibrary
 */
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#include "injciv6_ipc.h"
#include "overlay_proto.h"

#include <map>
#include <set>
#include <stdio.h>
#include <string>
#include <vector>

static const uint16_t kTestHostPort = 46243;
static const uint16_t kTestDiscBase = 46253;

static std::string g_name = "?";
static int g_fail = 0;

#define LOG(...)                                   \
    do {                                           \
        printf("[%s] ", g_name.c_str());           \
        printf(__VA_ARGS__);                       \
        printf("\n");                              \
        fflush(stdout);                            \
    } while (0)
#define EXPECT(c)                                                   \
    do {                                                            \
        if (!(c)) {                                                 \
            g_fail++;                                               \
            LOG("FAIL line %d: %s", __LINE__, #c);                  \
        }                                                           \
    } while (0)

static std::wstring exe_dir() {
    wchar_t b[MAX_PATH];
    GetModuleFileNameW(NULL, b, MAX_PATH);
    std::wstring s(b);
    return s.substr(0, s.find_last_of(L'\\'));
}
static std::wstring widen(const std::string &s) { return std::wstring(s.begin(), s.end()); }
static bool file_exists(const std::wstring &p) { return GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES; }
static void write_text(const std::wstring &p, const std::string &s) {
    std::wstring tmp = p + L".tmp";
    FILE *f = _wfopen(tmp.c_str(), L"wb");
    if (!f) return;
    fwrite(s.data(), 1, s.size(), f);
    fclose(f);
    MoveFileExW(tmp.c_str(), p.c_str(), MOVEFILE_REPLACE_EXISTING);
}
static std::string read_text(const std::wstring &p) {
    FILE *f = _wfopen(p.c_str(), L"rb");
    if (!f) return "";
    char b[512];
    size_t n = fread(b, 1, sizeof(b), f);
    fclose(f);
    return std::string(b, n);
}

typedef int (*IsReadyFn)(void);
typedef DWORD(WINAPI *UnloadFn)(LPVOID);
static HMODULE g_dll = NULL;

static bool load_dll(const std::wstring &dir) {
    std::wstring cfg = dir + L"\\injbg3-config.json";
    SetEnvironmentVariableW(L"INJBG3_CONFIG", cfg.c_str());
    std::wstring dll = exe_dir() + L"\\..\\..\\bin\\hookdll64.dll";
    g_dll = LoadLibraryW(dll.c_str());
    if (!g_dll) {
        LOG("LoadLibrary failed %lu", GetLastError());
        return false;
    }
    IsReadyFn ready = (IsReadyFn)(void *)GetProcAddress(g_dll, "InjBg3IsReady");
    if (!ready) return false;
    for (int i = 0; i < 300; i++) {
        if (ready()) return true;
        Sleep(10);
    }
    return false;
}

static ICV6State *open_state() {
    wchar_t name[64];
    swprintf(name, 64, ICV6_SHM_NAME_FMT, (unsigned long)GetCurrentProcessId());
    HANDLE m = OpenFileMappingW(FILE_MAP_READ, FALSE, name);
    if (!m) return NULL;
    return (ICV6State *)MapViewOfFile(m, FILE_MAP_READ, 0, 0, sizeof(ICV6State));
}

static void snapshot(ICV6State *s, ICV6State *out) {
    for (;;) {
        uint32_t a = s->seq;
        if (a & 1) { Sleep(1); continue; }
        MemoryBarrier();
        memcpy(out, s, sizeof(*out));
        MemoryBarrier();
        if (s->seq == a) return;
    }
}

static std::string vip_str(const uint8_t *v) {
    char b[20];
    snprintf(b, sizeof(b), "%u.%u.%u.%u", v[0], v[1], v[2], v[3]);
    return b;
}

static sockaddr_in sa4(const char *ip, uint16_t port) {
    sockaddr_in a;
    memset(&a, 0, sizeof(a));
    a.sin_family = AF_INET;
    a.sin_port = htons(port);
    inet_pton(AF_INET, ip, &a.sin_addr);
    return a;
}

static std::string ip_of(const sockaddr_in &a) {
    char b[32];
    inet_ntop(AF_INET, (void *)&a.sin_addr, b, sizeof(b));
    return b;
}

static std::string bg3_req_64() {
    std::string s(64, 'B');
    s[0] = 'B'; s[1] = 'G'; s[2] = '3'; s[3] = '?';
    s[63] = '!';
    return s;
}

static std::string bg3_resp_96() {
    std::string s = "BG3_LOBBY_INFO:{\"party\":\"Tav\"}";
    s.resize(96, '_');
    return s;
}

static int recv2(SOCKET s, std::string &out, sockaddr_in &from) {
    char a[8], b[1500];
    WSABUF bufs[2] = {{sizeof(a), a}, {sizeof(b), b}};
    DWORD n = 0, flags = 0;
    int fl = sizeof(from);
    if (WSARecvFrom(s, bufs, 2, &n, &flags, (sockaddr *)&from, &fl, NULL, NULL) != 0) return -1;
    out.assign(a, n < 8 ? n : 8);
    if (n > 8) out.append(b, n - 8);
    return (int)n;
}

static int send2(SOCKET s, const std::string &msg, const sockaddr_in &to) {
    size_t cut = msg.size() / 2;
    WSABUF bufs[2] = {{(ULONG)cut, (char *)msg.data()}, {(ULONG)(msg.size() - cut), (char *)msg.data() + cut}};
    DWORD sent = 0;
    if (WSASendTo(s, bufs, 2, &sent, 0, (const sockaddr *)&to, sizeof(to), NULL, NULL) != 0) return -1;
    return (int)sent;
}

/* ============================ host ============================ */

static int run_host(const std::wstring &dir) {
    if (!load_dll(dir)) { LOG("dll not ready"); return 2; }
    ICV6State *st = open_state();
    EXPECT(st != NULL);
    SOCKET lobby = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    sockaddr_in la = sa4("0.0.0.0", kTestDiscBase);
    EXPECT(bind(lobby, (sockaddr *)&la, sizeof(la)) == 0);
    SOCKET game = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    u_long nb = 1;
    ioctlsocket(game, FIONBIO, &nb);
    sockaddr_in ga = sa4("0.0.0.0", kTestHostPort);
    EXPECT(bind(game, (sockaddr *)&ga, sizeof(ga)) == 0);

    /* TCP on same port untouched */
    SOCKET tl = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    sockaddr_in ta = sa4("0.0.0.0", kTestHostPort);
    EXPECT(bind(tl, (sockaddr *)&ta, sizeof(ta)) == 0);
    listen(tl, 1);
    SOCKET tc = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    sockaddr_in tca = sa4("127.0.0.1", kTestHostPort);
    EXPECT(connect(tc, (sockaddr *)&tca, sizeof(tca)) == 0);
    SOCKET ts = accept(tl, NULL, NULL);
    EXPECT(send(tc, "tcp-ok", 6, 0) == 6);
    char tb[16] = {0};
    EXPECT(recv(ts, tb, sizeof(tb), 0) == 6 && memcmp(tb, "tcp-ok", 6) == 0);
    closesocket(tc);
    closesocket(ts);
    closesocket(tl);

    std::string expect_req = bg3_req_64();
    std::string reply_96 = bg3_resp_96();
    std::set<std::string> clients;
    uint32_t peak_peers = 0;
    ICV6State peak_state = ICV6State();
    std::wstring stop = dir + L"\\..\\stop";
    DWORD start = GetTickCount();
    while (!file_exists(stop) && GetTickCount() - start < 60000) {
        fd_set rd;
        FD_ZERO(&rd);
        FD_SET(lobby, &rd);
        TIMEVAL tv = {0, 5000};
        if (select(0, &rd, NULL, NULL, &tv) > 0) {
            char b[1500];
            sockaddr_in from;
            int fl = sizeof(from);
            int n = recvfrom(lobby, b, sizeof(b), 0, (sockaddr *)&from, &fl);
            if (n == (int)expect_req.size() && memcmp(b, expect_req.data(), expect_req.size()) == 0) {
                EXPECT(sendto(lobby, reply_96.data(), (int)reply_96.size(), 0, (sockaddr *)&from, sizeof(from)) ==
                       (int)reply_96.size());
                LOG("64B BG3 discovery from %s:%u answered", ip_of(from).c_str(), ntohs(from.sin_port));
            }
        }
        for (;;) {
            std::string msg;
            sockaddr_in from;
            if (recv2(game, msg, from) < 0) break;
            if (msg.compare(0, 6, "HELLO ") == 0) {
                if (!clients.count(msg))
                    LOG("game packet '%s' from %s:%u", msg.c_str(), ip_of(from).c_str(), ntohs(from.sin_port));
                clients.insert(msg);
                EXPECT(send2(game, "ECHO " + msg, from) > 0);
            }
        }
        ICV6State cur;
        snapshot(st, &cur);
        if (cur.peer_count >= peak_peers && cur.peer_count > 0) {
            peak_peers = cur.peer_count;
            peak_state = cur;
        }
    }
    ICV6State s;
    snapshot(st, &s);
    LOG("state: dll_state=%u role=%u peak_peers=%u final_peers=%u relayed=%llu patch=0x%x flags=0x%x",
        s.dll_state, s.role, peak_peers, s.peer_count, (unsigned long long)s.relayed_packets, s.patch_status, s.flags);
    EXPECT(s.role == ICV6_ROLE_HOST);
    EXPECT(peak_peers == 3);
    EXPECT(s.peer_count == 0);
    EXPECT(s.patch_status == ICV6_PATCH_DISABLED);
    EXPECT(s.flags & ICV6_FLAG_LOBBY_ACTIVE);
    EXPECT(s.flags & ICV6_FLAG_IPV6_READY);
    EXPECT(s.relayed_packets > 0);
    for (uint32_t i = 0; i < peak_state.peer_count; i++)
        LOG("  peer %s link=%u rtt=%u addr=%s", vip_str(peak_state.peers[i].vip).c_str(), peak_state.peers[i].link_type,
            peak_state.peers[i].rtt_ms, peak_state.peers[i].real_addr_str);
    EXPECT(clients.size() == 3);
    closesocket(game);
    closesocket(lobby);
    LOG(g_fail ? "RESULT FAIL" : "RESULT OK");
    return g_fail ? 1 : 0;
}

/* ============================ client ============================ */

/* game_port == 0 means DO NOT bind() — tests BG3 ephemeral-port lazy CHAN_GAME registration! */
static int run_client(const std::wstring &dir, uint16_t game_port, const std::vector<std::string> &peers) {
    if (!load_dll(dir)) { LOG("dll not ready"); return 2; }
    ICV6State *st = open_state();
    EXPECT(st != NULL);

    /* 1. BG3 variable-length (64B) room discovery across 10 ports (base..base+9) */
    SOCKET ds = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    BOOL on = TRUE;
    setsockopt(ds, SOL_SOCKET, SO_BROADCAST, (char *)&on, sizeof(on));
    std::string req64 = bg3_req_64();
    std::string resp96 = bg3_resp_96();
    bool found = false;
    for (int round = 0; round < 10 && !found; round++) {
        for (uint16_t p = kTestDiscBase; p < kTestDiscBase + icv6::kDiscPortCount; p++) {
            sockaddr_in to = sa4("255.255.255.255", p);
            EXPECT(sendto(ds, req64.data(), (int)req64.size(), 0, (sockaddr *)&to, sizeof(to)) == (int)req64.size());
        }
        DWORD t0 = GetTickCount();
        while (GetTickCount() - t0 < 1000) {
            fd_set rd;
            FD_ZERO(&rd);
            FD_SET(ds, &rd);
            TIMEVAL tv = {0, 100000};
            if (select(0, &rd, NULL, NULL, &tv) <= 0) continue;
            char b[1500];
            sockaddr_in from;
            int fl = sizeof(from);
            int n = recvfrom(ds, b, sizeof(b), 0, (sockaddr *)&from, &fl);
            if (n == (int)resp96.size() && memcmp(b, resp96.data(), resp96.size()) == 0) {
                LOG("BG3 room found at %s:%u (%d bytes)", ip_of(from).c_str(), ntohs(from.sin_port), n);
                EXPECT(ip_of(from) == "169.254.254.1");
                found = true;
                break;
            }
        }
    }
    EXPECT(found);
    closesocket(ds);

    /* 2. join: either explicitly bound OR unbound ephemeral socket (game_port == 0)! */
    SOCKET gs = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    u_long nb = 1;
    ioctlsocket(gs, FIONBIO, &nb);
    if (game_port != 0) {
        sockaddr_in ga = sa4("0.0.0.0", game_port);
        EXPECT(bind(gs, (sockaddr *)&ga, sizeof(ga)) == 0);
    }
    sockaddr_in host = sa4("169.254.254.1", kTestHostPort);
    std::string hello = "HELLO " + g_name;
    bool echoed = false;
    for (int i = 0; i < 50 && !echoed; i++) {
        send2(gs, hello, host);
        Sleep(100);
        std::string msg;
        sockaddr_in from;
        while (recv2(gs, msg, from) >= 0)
            if (msg == "ECHO " + hello && ip_of(from) == "169.254.254.1" && ntohs(from.sin_port) == kTestHostPort)
                echoed = true;
    }
    EXPECT(echoed);
    ICV6State s;
    for (int i = 0; i < 50; i++) {
        snapshot(st, &s);
        if ((s.flags & ICV6_FLAG_HOST_CONNECTED) && s.local_vip[3] >= 2) break;
        Sleep(20);
    }
    sockaddr_in actual_local;
    int alen = sizeof(actual_local);
    getsockname(gs, (sockaddr *)&actual_local, &alen);
    uint16_t actual_port = ntohs(actual_local.sin_port);
    EXPECT(actual_port != 0);
    std::string myvip = vip_str(s.local_vip);
    LOG("joined (%s port %u), VIP %s, host rtt %u ms", game_port ? "bound" : "ephemeral-lazy", actual_port,
        myvip.c_str(), s.host_rtt_ms);
    EXPECT(s.flags & ICV6_FLAG_HOST_CONNECTED);
    EXPECT(s.patch_status == ICV6_PATCH_DISABLED);
    EXPECT(s.local_vip[0] == 169 && s.local_vip[1] == 254 && s.local_vip[2] == 254 && s.local_vip[3] >= 2);
    std::wstring vipdir = dir + L"\\..\\vips";
    CreateDirectoryW(vipdir.c_str(), NULL);
    write_text(vipdir + L"\\" + widen(g_name), myvip + ":" + std::to_string(actual_port));

    /* 3. unknown VIP swallowed, WSAGetLastError preserved */
    sockaddr_in unknown = sa4("169.254.254.99", kTestHostPort);
    WSASetLastError(4242);
    EXPECT(sendto(gs, "x", 1, 0, (sockaddr *)&unknown, sizeof(unknown)) == 1);
    EXPECT(WSAGetLastError() == 4242);

    /* 4. client <-> client */
    std::map<std::string, sockaddr_in> peer_addr;
    DWORD t0 = GetTickCount();
    while (peer_addr.size() < peers.size() && GetTickCount() - t0 < 20000) {
        for (auto &p : peers) {
            std::string v = read_text(vipdir + L"\\" + widen(p));
            size_t c = v.find(':');
            if (c != std::string::npos) peer_addr[p] = sa4(v.substr(0, c).c_str(), (uint16_t)atoi(v.c_str() + c + 1));
        }
        Sleep(50);
        std::string msg;
        sockaddr_in from;
        while (recv2(gs, msg, from) >= 0) {
        }
    }
    EXPECT(peer_addr.size() == peers.size());
    std::map<std::string, int> acks;
    t0 = GetTickCount();
    while (GetTickCount() - t0 < 9000) {
        for (auto &kv : peer_addr) send2(gs, "PEER " + g_name, kv.second);
        Sleep(100);
        for (;;) {
            std::string msg;
            sockaddr_in from;
            if (recv2(gs, msg, from) < 0) break;
            if (msg.compare(0, 5, "PEER ") == 0) send2(gs, "PACK " + g_name, from);
            else if (msg.compare(0, 5, "PACK ") == 0) {
                std::string who = msg.substr(5);
                auto it = peer_addr.find(who);
                if (it != peer_addr.end()) {
                    EXPECT(ip_of(from) == ip_of(it->second));
                    acks[who]++;
                }
            }
        }
    }
    snapshot(st, &s);
    for (auto &p : peers) {
        EXPECT(acks[p] > 10);
        int link = -1;
        for (uint32_t i = 0; i < s.peer_count; i++)
            if (vip_str(s.peers[i].vip) == ip_of(peer_addr[p])) link = s.peers[i].link_type;
        LOG("peer %s acks=%d link=%d", p.c_str(), acks[p], link);
        EXPECT(link == ICV6_LINK_P2P || link == ICV6_LINK_RELAY);
    }
    write_text(dir + L"\\links.txt", [&] {
        std::string r;
        for (uint32_t i = 0; i < s.peer_count; i++)
            r += vip_str(s.peers[i].vip) + "=" + std::to_string(s.peers[i].link_type) + "\n";
        return r;
    }());

    /* 5. hot reload via Local\InjBg3Reload_<PID> */
    uint32_t reloads = s.config_reload_count;
    std::string cfg = read_text(dir + L"\\injbg3-config.json");
    size_t brace = cfg.rfind('}');
    cfg = cfg.substr(0, brace) + ", \"config_seq\": 7}";
    write_text(dir + L"\\injbg3-config.json", cfg);
    wchar_t ev[64];
    swprintf(ev, 64, ICV6_RELOAD_EVENT_FMT, (unsigned long)GetCurrentProcessId());
    HANDLE he = OpenEventW(EVENT_MODIFY_STATE, FALSE, ev);
    EXPECT(he != NULL);
    if (he) { SetEvent(he); CloseHandle(he); }
    bool reloaded = false;
    for (int i = 0; i < 40 && !reloaded; i++) {
        Sleep(50);
        snapshot(st, &s);
        reloaded = s.config_seq == 7 && s.config_reload_count > reloads;
    }
    EXPECT(reloaded);
    LOG("hot reload %s (config_seq=%u)", reloaded ? "ok" : "FAILED", s.config_seq);

    /* 6. clean unload via InjBg3Unload + FreeLibrary */
    UnloadFn unload = (UnloadFn)(void *)GetProcAddress(g_dll, "InjBg3Unload");
    EXPECT(unload != NULL);
    write_text(dir + L"\\done", "1");
    t0 = GetTickCount();
    while (GetTickCount() - t0 < 15000) {
        bool all = true;
        for (auto &p : peers)
            if (!file_exists(dir + L"\\..\\" + widen(p) + L"\\done")) all = false;
        std::string msg;
        sockaddr_in from;
        while (recv2(gs, msg, from) >= 0)
            if (msg.compare(0, 5, "PEER ") == 0) send2(gs, "PACK " + g_name, from);
        if (all) break;
        Sleep(50);
    }
    if (unload) unload(NULL);
    FreeLibrary(g_dll);
    EXPECT(GetModuleHandleW(L"hookdll64.dll") == NULL);
    sockaddr_in self = sa4("127.0.0.1", actual_port);
    EXPECT(sendto(gs, "native", 6, 0, (sockaddr *)&self, sizeof(self)) == 6);
    Sleep(50);
    bool got_native = false;
    for (int tries = 0; tries < 32; tries++) {
        char b[2048];
        sockaddr_in from;
        int fl = sizeof(from);
        int n = recvfrom(gs, b, sizeof(b), 0, (sockaddr *)&from, &fl);
        if (n < 0) break;
        if (n == 6 && memcmp(b, "native", 6) == 0) { got_native = true; break; }
    }
    EXPECT(got_native);
    closesocket(gs);
    LOG(g_fail ? "RESULT FAIL" : "RESULT OK");
    return g_fail ? 1 : 0;
}

/* ============================ driver ============================ */

static HANDLE spawn(const std::wstring &args) {
    wchar_t self[MAX_PATH];
    GetModuleFileNameW(NULL, self, MAX_PATH);
    std::wstring cmd = L"\"" + std::wstring(self) + L"\" " + args;
    STARTUPINFOW si;
    memset(&si, 0, sizeof(si));
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi;
    std::vector<wchar_t> buf(cmd.begin(), cmd.end());
    buf.push_back(0);
    if (!CreateProcessW(NULL, buf.data(), NULL, NULL, TRUE, 0, NULL, NULL, &si, &pi)) return NULL;
    CloseHandle(pi.hThread);
    return pi.hProcess;
}

static void rm_tree(const std::wstring &dir) {
    std::wstring cmd = L"cmd /c if exist \"" + dir + L"\" rmdir /s /q \"" + dir + L"\"";
    _wsystem(cmd.c_str());
}

static int run_driver() {
    std::wstring tmp = exe_dir() + L"\\tmp";
    rm_tree(tmp);
    CreateDirectoryW(tmp.c_str(), NULL);
    struct Node {
        std::wstring name;
        std::string cfg;
        std::wstring args;
    };
    /* c1 binds explicit port 46261; c2 (IPv4) & c3 (IPv6 forced relay) use port 0 = unbound ephemeral lazy CHAN_GAME! */
    std::vector<Node> nodes = {
        {L"host", "{\"role\":\"host\",\"game_port\":46243,\"discovery_port_base\":46253,\"enable_p2p\":true,\"log_level\":\"debug\"}", L"host"},
        {L"c1", "{\"role\":\"client\",\"host_address\":\"127.0.0.1\",\"host_port\":46243,\"game_port\":46261,\"discovery_port_base\":46253,\"log_level\":\"debug\"}",
         L"client c1 46261 c2 c3"},
        {L"c2", "{\"role\":\"client\",\"host_address\":\"127.0.0.1\",\"host_port\":46243,\"discovery_port_base\":46253,\"log_level\":\"debug\"}",
         L"client c2 0 c1 c3"},
        {L"c3", "{\"role\":\"client\",\"host_address\":\"[::1]:46243\",\"host_port\":46243,\"discovery_port_base\":46253,\"enable_p2p\":false,\"log_level\":\"debug\"}",
         L"client c3 0 c1 c2"},
    };
    std::vector<HANDLE> procs;
    for (auto &n : nodes) {
        std::wstring d = tmp + L"\\" + n.name;
        CreateDirectoryW(d.c_str(), NULL);
        write_text(d + L"\\injbg3-config.json", n.cfg);
    }
    for (size_t i = 0; i < nodes.size(); i++) {
        std::wstring a = nodes[i].args;
        size_t sp = a.find(L' ');
        std::wstring role = sp == std::wstring::npos ? a : a.substr(0, sp);
        std::wstring rest = sp == std::wstring::npos ? L"" : a.substr(sp + 1);
        std::wstring d = L"\"" + tmp + L"\\" + nodes[i].name + L"\"";
        HANDLE h = spawn(role + L" " + d + (rest.empty() ? L"" : L" " + rest));
        if (!h) { printf("spawn failed\n"); return 2; }
        procs.push_back(h);
        if (i == 0) Sleep(500);
    }
    int probe_fail = 0;
    {
        auto do_probe = [&](int af, const char *addr, uint16_t port, uint32_t seq) -> bool {
            SOCKET ps = socket(af, SOCK_DGRAM, IPPROTO_UDP);
            if (ps == INVALID_SOCKET) return false;
            DWORD rto = 1500;
            setsockopt(ps, SOL_SOCKET, SO_RCVTIMEO, (const char *)&rto, sizeof(rto));
            uint8_t req[icv6::kProbeReqLen];
            icv6::build_probe_req(req, seq, 54321);
            sockaddr_storage ss;
            memset(&ss, 0, sizeof(ss));
            int sl = 0;
            if (af == AF_INET) {
                sockaddr_in *a = (sockaddr_in *)&ss;
                a->sin_family = AF_INET;
                a->sin_port = htons(port);
                inet_pton(AF_INET, addr, &a->sin_addr);
                sl = sizeof(*a);
            } else {
                sockaddr_in6 *a = (sockaddr_in6 *)&ss;
                a->sin6_family = AF_INET6;
                a->sin6_port = htons(port);
                inet_pton(AF_INET6, addr, &a->sin6_addr);
                sl = sizeof(*a);
            }
            bool ok = false;
            for (int tries = 0; tries < 5 && !ok; tries++) {
                sendto(ps, (const char *)req, sizeof(req), 0, (sockaddr *)&ss, sl);
                uint8_t buf[128];
                int n = recvfrom(ps, (char *)buf, sizeof(buf), 0, NULL, NULL);
                icv6::ProbeResp pr = icv6::ProbeResp();
                if (n >= icv6::kProbeRespLen && icv6::parse_probe_resp(buf, n, pr) && pr.probe_seq == seq &&
                    pr.echo_ts_ms == 54321 && pr.responder_kind == icv6::RESP_DLL && pr.lobby_active == 1 &&
                    pr.host_game_port == kTestHostPort) {
                    ok = true;
                }
            }
            closesocket(ps);
            return ok;
        };
        if (!do_probe(AF_INET, "127.0.0.1", kTestHostPort, 201)) { printf("[driver] FAIL: IPv4 probe\n"); probe_fail++; }
        if (!do_probe(AF_INET6, "::1", kTestDiscBase, 202)) { printf("[driver] FAIL: IPv6 probe\n"); probe_fail++; }
        if (probe_fail == 0) printf("[driver] live BG3 UDP probes (IPv4:%u & IPv6:%u) OK\n", kTestHostPort, kTestDiscBase);
    }
    WaitForMultipleObjects((DWORD)procs.size() - 1, procs.data() + 1, TRUE, 90000);
    write_text(tmp + L"\\stop", "1");
    WaitForSingleObject(procs[0], 20000);
    int failed = probe_fail;
    for (size_t i = 0; i < procs.size(); i++) {
        DWORD code = 99;
        GetExitCodeProcess(procs[i], &code);
        if (code != 0) {
            failed++;
            printf("[driver] node %ls exit code %lu\n", nodes[i].name.c_str(), code);
            if (code == STILL_ACTIVE) TerminateProcess(procs[i], 99);
        }
        CloseHandle(procs[i]);
    }
    std::string l1 = read_text(tmp + L"\\c1\\links.txt");
    std::string l3 = read_text(tmp + L"\\c3\\links.txt");
    printf("[driver] c1 links:\n%s[driver] c3 links:\n%s", l1.c_str(), l3.c_str());
    if (l1.find("=1") == std::string::npos) { printf("[driver] FAIL: no P2P link on c1\n"); failed++; }
    if (l3.find("=1") != std::string::npos) { printf("[driver] FAIL: c3 must be relayed\n"); failed++; }
    rm_tree(tmp);
    printf("[driver] %s\n", failed ? "BG3 INTEGRATION FAIL" : "BG3 INTEGRATION OK");
    return failed ? 1 : 0;
}

int main(int argc, char **argv) {
    WSADATA w;
    WSAStartup(MAKEWORD(2, 2), &w);
    int wargc = 0;
    wchar_t **wargv = CommandLineToArgvW(GetCommandLineW(), &wargc);
    if (argc >= 2 && strcmp(argv[1], "driver") == 0) {
        g_name = "driver";
        return run_driver();
    }
    if (argc >= 3 && wargc >= 3 && strcmp(argv[1], "host") == 0) {
        g_name = "host";
        return run_host(wargv[2]);
    }
    if (argc >= 5 && wargc >= 5 && strcmp(argv[1], "client") == 0) {
        g_name = argv[3];
        std::vector<std::string> peers;
        for (int i = 5; i < argc; i++) peers.push_back(argv[i]);
        return run_client(wargv[2], (uint16_t)atoi(argv[4]), peers);
    }
    printf("usage: dll_node driver | host <dir> | client <dir> <name> <port> <peers...>\n");
    return 2;
}
