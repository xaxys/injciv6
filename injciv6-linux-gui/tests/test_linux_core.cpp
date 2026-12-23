#include "config_ipc.h"
#include "i18n.h"
#include "linux_sys.h"
#include "net_utils.h"

#include <QCoreApplication>
#include <QTemporaryDir>

#include <arpa/inet.h>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <iostream>
#include <sys/mman.h>
#include <sys/socket.h>
#include <unistd.h>

using namespace icv6_linux;

#define CHECK(expr)                                                                                   \
    do {                                                                                              \
        if (!(expr)) {                                                                                \
            std::cerr << "[FAIL] " << __FILE__ << ":" << __LINE__ << ": " << #expr << std::endl;      \
            std::exit(1);                                                                             \
        }                                                                                             \
    } while (0)

static void testShareCodes() {
    QHostAddress v4("203.0.113.42");
    QString code4 = encodeShareCode(v4);
    CHECK(code4.startsWith("ICV6-"));
    QHostAddress dec4;
    QString err;
    CHECK(decodeShareCode(code4, dec4, &err));
    CHECK(dec4 == v4);

    QHostAddress v6("2001:db8:85a3::8a2e:370:7334");
    QString code6 = encodeShareCode(v6);
    CHECK(code6.startsWith("ICV6-"));
    QHostAddress dec6;
    CHECK(decodeShareCode(code6, dec6, &err));
    CHECK(dec6 == v6);

    // Case-insensitive + Crockford confusion chars (o->0, i/l->1)
    QString fuzzy = code6.toLower();
    fuzzy.replace('0', 'o');
    fuzzy.replace('1', 'l');
    QHostAddress decFuzzy;
    CHECK(decodeShareCode(fuzzy, decFuzzy, &err));
    CHECK(decFuzzy == v6);

    // Corrupted checksum must fail (mutate a non-padding character)
    QString bad = code6;
    int idx = bad.size() - 3;
    bad[idx] = (bad[idx] == 'A') ? 'B' : 'A';
    QHostAddress decBad;
    CHECK(!decodeShareCode(bad, decBad, &err));

    std::cout << "[PASS] testShareCodes (" << code4.toStdString() << ", " << code6.toStdString() << ")\n";
}

static void testHostInputParsing() {
    HostInput hi;
    QString err;

    CHECK(parseHostInput("[2001:db8::1]:62056", hi, &err));
    CHECK(hi.kind == AddrKind::IPv6 && hi.host == "2001:db8::1" && hi.port == 62056);

    CHECK(parseHostInput("100.64.12.34", hi, &err));
    CHECK(hi.kind == AddrKind::IPv4VLAN && hi.host == "100.64.12.34");

    CHECK(parseHostInput("civ6.example.com", hi, &err));
    CHECK(hi.kind == AddrKind::Domain && hi.host == "civ6.example.com");

    // Full Chinese invite text with share code
    QString code = encodeShareCode(QHostAddress("240e:3b7:1234::99"));
    QString invite = QString("【文明6联机邀请】\n分享码：%1\n请粘贴").arg(code);
    CHECK(parseHostInput(invite, hi, &err));
    CHECK(hi.fromShare && hi.kind == AddrKind::IPv6 && hi.host == "240e:3b7:1234::99");

    // Reject loopback & link-local
    CHECK(!parseHostInput("127.0.0.1", hi, &err));
    CHECK(!parseHostInput("fe80::1", hi, &err));
    CHECK(!parseHostInput("169.254.254.1", hi, &err));

    std::cout << "[PASS] testHostInputParsing\n";
}

static void testConfigRoundtrip() {
    QTemporaryDir tmp;
    CHECK(tmp.isValid());

    GameConfig cfg;
    cfg.role = "client";
    cfg.mode = "ipv6";
    cfg.hostAddress = "2001:db8::42";
    cfg.enableP2P = false;
    cfg.enableEnginePatch = true;
    cfg.extraFields.insert("debug_drop_direct", true);

    QString err;
    CHECK(writeGameConfig(tmp.path(), cfg, &err));
    CHECK(cfg.configSeq == 1);

    GameConfig loaded;
    CHECK(readGameConfig(tmp.path(), loaded, &err));
    CHECK(loaded.role == "client");
    CHECK(loaded.mode == "ipv6");
    CHECK(loaded.hostAddress == "2001:db8::42");
    CHECK(loaded.enableP2P == false);
    CHECK(loaded.enableEnginePatch == true);
    CHECK(loaded.configSeq == 1);
    CHECK(loaded.extraFields.value("debug_drop_direct").toBool() == true);

    // Second write auto-increments config_seq
    CHECK(writeGameConfig(tmp.path(), loaded, &err));
    CHECK(loaded.configSeq == 2);

    std::cout << "[PASS] testConfigRoundtrip\n";
}

static void testStateFileMmap() {
    QTemporaryDir tmp;
    CHECK(tmp.isValid());
    QString path = tmp.filePath(kStateFileName);

    int fd = ::open(path.toLocal8Bit().constData(), O_CREAT | O_RDWR | O_TRUNC, 0644);
    CHECK(fd >= 0);
    CHECK(::ftruncate(fd, sizeof(ICV6State)) == 0);
    auto *st = static_cast<ICV6State *>(::mmap(nullptr, sizeof(ICV6State), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0));
    CHECK(st != MAP_FAILED);

    std::memset(st, 0, sizeof(ICV6State));
    st->magic = ICV6_IPC_MAGIC;
    st->abi_version = ICV6_IPC_ABI_VERSION;
    st->struct_size = sizeof(ICV6State);
    st->seq = 2; // even = stable
    st->pid = 4242;
    st->dll_state = ICV6_DLL_HOST_ACTIVE;
    st->role = ICV6_ROLE_HOST;
    st->mode = ICV6_MODE_AUTO;
    st->flags = ICV6_FLAG_HOOKS_ACTIVE | ICV6_FLAG_LOBBY_ACTIVE | ICV6_FLAG_P2P_ENABLED;
    st->local_vip[0] = 169; st->local_vip[1] = 254; st->local_vip[2] = 254; st->local_vip[3] = 1;
    st->host_vip[0]  = 169; st->host_vip[1]  = 254; st->host_vip[2]  = 254; st->host_vip[3]  = 1;
    st->patch_status = ICV6_PATCH_NETINTRO_APPLIED | ICV6_PATCH_ENET_APPLIED;
    st->dll_version = (0u << 16) | (4u << 8) | 0u;
    using namespace std::chrono;
    st->last_update_unix_ms = static_cast<uint64_t>(duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count());
    st->peer_count = 1;
    st->peers[0].vip[0] = 169; st->peers[0].vip[1] = 254; st->peers[0].vip[2] = 254; st->peers[0].vip[3] = 2;
    st->peers[0].link_type = ICV6_LINK_P2P;
    st->peers[0].state = ICV6_PEER_CONNECTED;
    st->peers[0].rtt_ms = 24;
    std::strcpy(st->peers[0].real_addr_str, "[2001:db8::2]:62056");
    st->log_head = 1;
    std::strcpy(st->log_lines[0], "12:00:00 [I] test ok");

    StateFileReader reader;
    StateSnapshot snap;
    QString err;
    CHECK(reader.read(path, snap, &err));
    CHECK(snap.alive);
    CHECK(snap.pid == 4242);
    CHECK(snap.role == ICV6_ROLE_HOST);
    CHECK(snap.localVip == "169.254.254.1");
    CHECK(snap.versionString() == "0.4.0");
    CHECK(snap.peers.size() == 1);
    CHECK(snap.peers[0].vip == "169.254.254.2");
    CHECK(snap.peers[0].rttMs == 24);
    CHECK(snap.logLines.size() == 1 && snap.logLines[0] == "12:00:00 [I] test ok");

    reader.close();
    ::munmap(st, sizeof(ICV6State));
    ::close(fd);
    std::cout << "[PASS] testStateFileMmap\n";
}

static void testProbeWireProtocol() {
    uint8_t req[icv6::kProbeReqLen];
    CHECK(icv6::build_probe_req(req, 77, 123456789ULL) == icv6::kProbeReqLen);
    CHECK(icv6::is_overlay(req, sizeof(req)));
    CHECK(req[6] == icv6::MSG_PROBE_REQ);

    icv6::ProbeResp resp{};
    resp.probe_seq = 77;
    resp.echo_ts_ms = 123456789ULL;
    resp.responder_kind = icv6::RESP_GUI;
    resp.lobby_active = 1;
    resp.peer_count = 3;
    resp.host_game_port = 62056;
    resp.obs.family = 1;
    resp.obs.port = 51234;
    resp.obs.addr[0] = 198; resp.obs.addr[1] = 51; resp.obs.addr[2] = 100; resp.obs.addr[3] = 7;

    uint8_t wire[icv6::kProbeRespLen];
    CHECK(icv6::build_probe_resp(wire, icv6::HF_HOST_ORIGIN, resp) == icv6::kProbeRespLen);

    icv6::ProbeResp parsed{};
    CHECK(icv6::parse_probe_resp(wire, sizeof(wire), parsed));
    CHECK(parsed.probe_seq == 77);
    CHECK(parsed.echo_ts_ms == 123456789ULL);
    CHECK(parsed.peer_count == 3);
    CHECK(parsed.obs.port == 51234);
    std::cout << "[PASS] testProbeWireProtocol\n";
}

static void testErrorLookup() {
    ErrorInfo ei;
    CHECK(lookupErrorCode(10054, ei));
    CHECK(ei.name == "WSAECONNRESET");
    auto errs = scanLogErrors("[E] send failed error 10051\n[D] wsa 10054\n[D] wsa 10035\n");
    CHECK(errs.value(10051) == 1);
    CHECK(errs.value(10054) == 1);
    CHECK(!errs.contains(10035));
    std::cout << "[PASS] testErrorLookup\n";
}

static void testProbeLoopback() {
    HostInput in;
    in.host = "127.0.0.1";
    in.kind = AddrKind::IPv4LAN;
    in.port = kGamePort;

    ProbeResponder resp;
    QStringList okList, failList;
    QString err;
    if (!resp.start(okList, failList, &err)) {
        std::cout << "[SKIP] testProbeLoopback (" << err.toStdString() << ")\n";
        return;
    }
    ProbeReport rep = probeHost(in, 1500);
    resp.stop();
    CHECK(rep.best == ProbeOutcome::OK);
    CHECK(rep.hasBestResp && rep.bestResp.responder_kind == icv6::RESP_GUI);

    // After stopping responder, loopback should report ICMP Port Unreachable (ConnReset)
    ProbeReport repClosed = probeHost(in, 800);
    CHECK(repClosed.best == ProbeOutcome::ConnReset);
    std::cout << "[PASS] testProbeLoopback (RTT=" << rep.bestRttMs << "ms, obs=" << rep.bestObsAddr.toStdString() << ")\n";
}

static void testI18n() {
    CHECK(installAppLanguage("en") == "en");
    CHECK(activeAppLanguage() == "en");
    CHECK(trText("Host") == "Host");
    CHECK(trText("P2P Direct") == "P2P Direct");

    CHECK(installAppLanguage("zh_CN") == "zh_CN");
    CHECK(activeAppLanguage() == "zh_CN");
    CHECK(trText("Host") == QString::fromUtf8("服务器"));
    CHECK(trText("Client") == QString::fromUtf8("客户端"));
    CHECK(trText("P2P Direct") == QString::fromUtf8("P2P 直连"));
    CHECK(addrKindName(AddrKind::IPv6) == QString::fromUtf8("公网 IPv6"));

    // Reset back to English for deterministic subsequent tests
    CHECK(installAppLanguage("en") == "en");
    CHECK(trText("Host") == "Host");
    std::cout << "[PASS] testI18n\n";
}

int main(int argc, char *argv[]) {
    QCoreApplication app(argc, argv);
    testI18n();
    testShareCodes();
    testHostInputParsing();
    testConfigRoundtrip();
    testStateFileMmap();
    testProbeWireProtocol();
    testErrorLookup();
    testProbeLoopback();
    std::cout << "All Linux core unit tests passed!\n";
    return 0;
}
