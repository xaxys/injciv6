#include "net_utils.h"
#include "i18n.h"

#include <QElapsedTimer>
#include <QFile>
#include <QHostInfo>
#include <QRegularExpression>
#include <QSet>
#include <QTextStream>

#include <algorithm>
#include <arpa/inet.h>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <fcntl.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>

namespace icv6_linux {

namespace {

constexpr const char kCrockford[] = "0123456789ABCDEFGHJKMNPQRSTVWXYZ";
constexpr uint8_t kShareCodeVersion = 1;

uint8_t crc8(const std::vector<uint8_t> &data, size_t len) {
    uint8_t crc = 0;
    for (size_t i = 0; i < len; ++i) {
        crc ^= data[i];
        for (int b = 0; b < 8; ++b) {
            if (crc & 0x80u) crc = static_cast<uint8_t>((crc << 1) ^ 0x07u);
            else crc = static_cast<uint8_t>(crc << 1);
        }
    }
    return crc;
}

QString base32Encode(const std::vector<uint8_t> &data) {
    QString out;
    uint32_t buf = 0;
    int bits = 0;
    for (uint8_t b : data) {
        buf = (buf << 8) | b;
        bits += 8;
        while (bits >= 5) {
            bits -= 5;
            out.append(QLatin1Char(kCrockford[(buf >> bits) & 0x1Fu]));
        }
    }
    if (bits > 0) {
        out.append(QLatin1Char(kCrockford[(buf << (5 - bits)) & 0x1Fu]));
    }
    return out;
}

bool base32Decode(const QString &s, std::vector<uint8_t> &out, QString *errOut) {
    out.clear();
    uint32_t buf = 0;
    int bits = 0;
    for (QChar ch : s) {
        char c = ch.toLatin1();
        const char *p = std::strchr(kCrockford, c);
        if (!p || c == '\0') {
            if (errOut) *errOut = QString("Invalid character '%1' in share code").arg(ch);
            return false;
        }
        uint32_t idx = static_cast<uint32_t>(p - kCrockford);
        buf = (buf << 5) | idx;
        bits += 5;
        if (bits >= 8) {
            bits -= 8;
            out.push_back(static_cast<uint8_t>((buf >> bits) & 0xFFu));
        }
    }
    return true;
}

uint64_t nowUnixMsU64() {
    using namespace std::chrono;
    return static_cast<uint64_t>(duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count());
}

bool isIPv4Mapped(const QHostAddress &a) {
    if (a.protocol() != QAbstractSocket::IPv6Protocol) return false;
    Q_IPV6ADDR b = a.toIPv6Address();
    for (int i = 0; i < 10; ++i) if (b[i] != 0) return false;
    return b[10] == 0xFF && b[11] == 0xFF;
}

QHostAddress unmapAddr(const QHostAddress &a) {
    if (isIPv4Mapped(a)) {
        bool ok = false;
        quint32 v4 = a.toIPv4Address(&ok);
        if (ok) return QHostAddress(v4);
    }
    QHostAddress copy = a;
    copy.setScopeId(QString());
    return copy;
}

bool isIPv6ULA(const QHostAddress &a) {
    if (a.protocol() != QAbstractSocket::IPv6Protocol) return false;
    Q_IPV6ADDR b = a.toIPv6Address();
    return (b[0] & 0xFEu) == 0xFCu;
}

bool isIPv6Teredo(const QHostAddress &a) {
    if (a.protocol() != QAbstractSocket::IPv6Protocol) return false;
    Q_IPV6ADDR b = a.toIPv6Address();
    return b[0] == 0x20 && b[1] == 0x01 && b[2] == 0x00 && b[3] == 0x00;
}

bool isPrivateIPv4(quint32 v4) {
    uint8_t b0 = (v4 >> 24) & 0xFFu;
    uint8_t b1 = (v4 >> 16) & 0xFFu;
    if (b0 == 10) return true;
    if (b0 == 172 && b1 >= 16 && b1 <= 31) return true;
    if (b0 == 192 && b1 == 168) return true;
    return false;
}

bool isLinkLocalIPv4(quint32 v4) {
    return ((v4 >> 16) & 0xFFFFu) == 0xA9FEu; // 169.254.0.0/16
}

struct VlanMatch {
    const char *prefix;
    const char *name;
};

bool detectLinuxVlanIface(const QString &name, QString &vlanName) {
    QString lo = name.toLower();
    static const VlanMatch kPatterns[] = {
        {"tailscale", "Tailscale"},
        {"ts0", "Tailscale"},
        {"zt", "ZeroTier"},
        {"zerotier", "ZeroTier"},
        {"wg", "WireGuard"},
        {"wireguard", "WireGuard"},
        {"tun", "OpenVPN/TUN"},
        {"tap", "OpenVPN/TAP"},
        {"ham", "Hamachi"},
        {"n2n", "n2n"},
        {"edge", "n2n"},
        {"easytier", "EasyTier"},
        {"vpn", "VPN"},
        {"softether", "SoftEther"},
    };
    for (const auto &p : kPatterns) {
        if (lo.startsWith(p.prefix) || lo.contains(p.prefix)) {
            vlanName = QString::fromLatin1(p.name);
            return true;
        }
    }
    return false;
}

bool isIgnoredLinuxIface(const QString &name) {
    QString lo = name.toLower();
    static const char *kIgnored[] = {
        "lo", "docker", "br-", "veth", "virbr", "podman", "cni", "flannel",
        "kube", "vmnet", "vboxnet", "lxc", "incus", "lxd", "waydroid", "anbox"
    };
    for (const char *ig : kIgnored) {
        if (lo == ig || lo.startsWith(ig)) return true;
    }
    return false;
}

// Parse /proc/net/if_inet6 to read kernel IPv6 flags (IFA_F_TEMPORARY=0x01, IFA_F_DEPRECATED=0x20)
QMap<QString, uint32_t> readKernelIPv6Flags() {
    QMap<QString, uint32_t> map;
    QFile f("/proc/net/if_inet6");
    if (!f.open(QIODevice::ReadOnly)) return map;
    QTextStream ts(&f);
    while (!ts.atEnd()) {
        QString line = ts.readLine().trimmed();
        QStringList parts = line.split(QRegularExpression("\\s+"));
        if (parts.size() < 6 || parts[0].size() != 32) continue;
        QByteArray raw = QByteArray::fromHex(parts[0].toLatin1());
        if (raw.size() != 16) continue;
        Q_IPV6ADDR a6{};
        std::memcpy(a6.c, raw.constData(), 16);
        QHostAddress ha(a6);
        bool ok = false;
        uint32_t flags = parts[4].toUInt(&ok, 16);
        if (ok) map.insert(ha.toString(), flags);
    }
    return map;
}

bool tcpConnectProbe(const char *ip, uint16_t port, bool v6, int timeoutMs) {
    int fam = v6 ? AF_INET6 : AF_INET;
    int fd = ::socket(fam, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, IPPROTO_TCP);
    if (fd < 0) return false;

    sockaddr_storage ss{};
    socklen_t sl = 0;
    if (v6) {
        auto *a6 = reinterpret_cast<sockaddr_in6 *>(&ss);
        a6->sin6_family = AF_INET6;
        a6->sin6_port = htons(port);
        if (inet_pton(AF_INET6, ip, &a6->sin6_addr) != 1) { ::close(fd); return false; }
        sl = sizeof(sockaddr_in6);
    } else {
        auto *a4 = reinterpret_cast<sockaddr_in *>(&ss);
        a4->sin_family = AF_INET;
        a4->sin_port = htons(port);
        if (inet_pton(AF_INET, ip, &a4->sin_addr) != 1) { ::close(fd); return false; }
        sl = sizeof(sockaddr_in);
    }

    int r = ::connect(fd, reinterpret_cast<sockaddr *>(&ss), sl);
    bool ok = false;
    if (r == 0) {
        ok = true;
    } else if (errno == EINPROGRESS) {
        pollfd pfd{};
        pfd.fd = fd;
        pfd.events = POLLOUT;
        if (::poll(&pfd, 1, timeoutMs) > 0 && (pfd.revents & POLLOUT)) {
            int soErr = 0;
            socklen_t len = sizeof(soErr);
            if (::getsockopt(fd, SOL_SOCKET, SO_ERROR, &soErr, &len) == 0 && soErr == 0) {
                ok = true;
            }
        }
    }
    ::close(fd);
    return ok;
}

QString detectOutboundIP(bool v6) {
    int fam = v6 ? AF_INET6 : AF_INET;
    int fd = ::socket(fam, SOCK_DGRAM | SOCK_CLOEXEC, IPPROTO_UDP);
    if (fd < 0) return QString();
    sockaddr_storage ss{};
    socklen_t sl = 0;
    if (v6) {
        auto *a6 = reinterpret_cast<sockaddr_in6 *>(&ss);
        a6->sin6_family = AF_INET6;
        a6->sin6_port = htons(443);
        inet_pton(AF_INET6, "2606:4700:4700::1111", &a6->sin6_addr);
        sl = sizeof(sockaddr_in6);
    } else {
        auto *a4 = reinterpret_cast<sockaddr_in *>(&ss);
        a4->sin_family = AF_INET;
        a4->sin_port = htons(443);
        inet_pton(AF_INET, "1.1.1.1", &a4->sin_addr);
        sl = sizeof(sockaddr_in);
    }
    QString out;
    if (::connect(fd, reinterpret_cast<sockaddr *>(&ss), sl) == 0) {
        sockaddr_storage loc{};
        socklen_t ll = sizeof(loc);
        if (::getsockname(fd, reinterpret_cast<sockaddr *>(&loc), &ll) == 0) {
            char buf[INET6_ADDRSTRLEN] = {0};
            if (loc.ss_family == AF_INET6) {
                auto *a6 = reinterpret_cast<sockaddr_in6 *>(&loc);
                if (inet_ntop(AF_INET6, &a6->sin6_addr, buf, sizeof(buf))) out = QString::fromLatin1(buf);
            } else if (loc.ss_family == AF_INET) {
                auto *a4 = reinterpret_cast<sockaddr_in *>(&loc);
                if (inet_ntop(AF_INET, &a4->sin_addr, buf, sizeof(buf))) out = QString::fromLatin1(buf);
            }
        }
    }
    ::close(fd);
    return out;
}

QString formatObsAddr(const icv6::WireAddr &obs) {
    char buf[INET6_ADDRSTRLEN] = {0};
    if (obs.family == 1) {
        if (inet_ntop(AF_INET, obs.addr, buf, sizeof(buf))) {
            return QString("%1:%2").arg(buf).arg(obs.port);
        }
    } else if (obs.family == 2) {
        if (inet_ntop(AF_INET6, obs.addr, buf, sizeof(buf))) {
            return QString("[%1]:%2").arg(buf).arg(obs.port);
        }
    }
    return QString();
}

ProbeOutcome classifyErrno(int err) {
    switch (err) {
    case ENETUNREACH:
    case EHOSTUNREACH:
    case EADDRNOTAVAIL:
    case EAFNOSUPPORT:
        return ProbeOutcome::NoRoute;
    case ECONNREFUSED:
        return ProbeOutcome::ConnReset;
    case EAGAIN:
    case ETIMEDOUT:
        return ProbeOutcome::Timeout;
    default:
        return ProbeOutcome::LocalError;
    }
}

std::atomic<uint32_t> g_probeSeq{1};

PortProbe probeOnePort(const QHostAddress &target, int port, int timeoutMs) {
    PortProbe res;
    res.port = port;
    res.outcome = ProbeOutcome::Timeout;

    const bool isV6 = (target.protocol() == QAbstractSocket::IPv6Protocol && !isIPv4Mapped(target));
    int fd = ::socket(isV6 ? AF_INET6 : AF_INET, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, IPPROTO_UDP);
    if (fd < 0) {
        res.outcome = classifyErrno(errno);
        res.errMsg = QString::fromLocal8Bit(strerror(errno));
        return res;
    }

    sockaddr_storage ss{};
    socklen_t sl = 0;
    if (isV6) {
        auto *a6 = reinterpret_cast<sockaddr_in6 *>(&ss);
        a6->sin6_family = AF_INET6;
        a6->sin6_port = htons(static_cast<uint16_t>(port));
        Q_IPV6ADDR b = target.toIPv6Address();
        std::memcpy(&a6->sin6_addr, b.c, 16);
        sl = sizeof(sockaddr_in6);
    } else {
        auto *a4 = reinterpret_cast<sockaddr_in *>(&ss);
        a4->sin_family = AF_INET;
        a4->sin_port = htons(static_cast<uint16_t>(port));
        uint32_t v4 = htonl(unmapAddr(target).toIPv4Address());
        std::memcpy(&a4->sin_addr, &v4, 4);
        sl = sizeof(sockaddr_in);
    }

    // Connecting UDP socket on Linux lets the kernel deliver ICMP Port Unreachable as ECONNREFUSED
    if (::connect(fd, reinterpret_cast<sockaddr *>(&ss), sl) != 0) {
        int e = errno;
        ::close(fd);
        res.outcome = classifyErrno(e);
        res.errMsg = QString::fromLocal8Bit(strerror(e));
        return res;
    }

    uint32_t seqBase = g_probeSeq.fetch_add(16);
    const int resendAtMs[] = {0, 300, 800, 1500};
    constexpr int kResendCount = 4;
    int nextSend = 0;
    bool sawRefused = false;
    int lastSendErr = 0;
    QMap<uint32_t, qint64> sentAt;

    QElapsedTimer timer;
    timer.start();
    uint8_t buf[2048];

    while (timer.elapsed() < timeoutMs) {
        qint64 el = timer.elapsed();
        while (nextSend < kResendCount && el >= resendAtMs[nextSend]) {
            uint32_t seq = seqBase + static_cast<uint32_t>(nextSend);
            uint8_t pkt[icv6::kProbeReqLen];
            icv6::build_probe_req(pkt, seq, nowUnixMsU64());
            sentAt.insert(seq, timer.elapsed());
            if (::send(fd, pkt, sizeof(pkt), 0) < 0) {
                int e = errno;
                lastSendErr = e;
                if (e == ECONNREFUSED) {
                    sawRefused = true;
                } else if (classifyErrno(e) == ProbeOutcome::NoRoute) {
                    ::close(fd);
                    res.outcome = ProbeOutcome::NoRoute;
                    res.errMsg = QString::fromLocal8Bit(strerror(e));
                    return res;
                }
            }
            nextSend++;
        }

        int waitMs = static_cast<int>(timeoutMs - timer.elapsed());
        if (nextSend < kResendCount) {
            int untilNext = resendAtMs[nextSend] - static_cast<int>(timer.elapsed());
            if (untilNext < waitMs) waitMs = untilNext;
        }
        if (waitMs < 1) waitMs = 1;
        if (waitMs > 150) waitMs = 150;

        pollfd pfd{};
        pfd.fd = fd;
        pfd.events = POLLIN;
        int pr = ::poll(&pfd, 1, waitMs);
        if (pr <= 0) continue;

        ssize_t n = ::recv(fd, buf, sizeof(buf), 0);
        if (n < 0) {
            int e = errno;
            if (e == ECONNREFUSED) {
                sawRefused = true;
                continue;
            }
            if (e == EAGAIN || e == EWOULDBLOCK || e == EINTR) continue;
            res.outcome = classifyErrno(e);
            res.errMsg = QString::fromLocal8Bit(strerror(e));
            ::close(fd);
            return res;
        }
        icv6::ProbeResp parsed{};
        if (!icv6::parse_probe_resp(buf, static_cast<int>(n), parsed)) continue;
        if (!sentAt.contains(parsed.probe_seq)) continue;

        res.outcome = ProbeOutcome::OK;
        res.rttMs = static_cast<int>(timer.elapsed() - sentAt.value(parsed.probe_seq));
        res.hasResp = true;
        res.resp = parsed;
        res.obsAddr = formatObsAddr(parsed.obs);
        ::close(fd);
        return res;
    }

    ::close(fd);
    if (sawRefused) {
        res.outcome = ProbeOutcome::ConnReset;
        return res;
    }
    if (lastSendErr != 0) {
        res.outcome = classifyErrno(lastSendErr);
        res.errMsg = QString::fromLocal8Bit(strerror(lastSendErr));
        if (res.outcome == ProbeOutcome::LocalError) res.outcome = ProbeOutcome::Timeout;
    }
    return res;
}

void describeProbeReport(ProbeReport &rep) {
    const bool is6 = (rep.target.protocol() == QAbstractSocket::IPv6Protocol && !isIPv4Mapped(rep.target));
    switch (rep.best) {
    case ProbeOutcome::OK: {
        rep.level = 0;
        if (rep.bestResp.responder_kind == icv6::RESP_DLL) {
            if (rep.bestResp.lobby_active) {
                rep.title = trText("Reachable! Host lobby open (%1 ms, %2 peer(s))")
                                .arg(rep.bestRttMs)
                                .arg(rep.bestResp.peer_count);
                rep.detail = "Network path is clear. Apply/Inject in Client mode, then open Civ6 -> Multiplayer -> LAN -> Refresh.";
            } else {
                rep.title = trText("Reachable! Host DLL ready (%1 ms)").arg(rep.bestRttMs);
                rep.detail = "Host has injciv6 loaded, waiting for host to create a LAN room.";
            }
        } else {
            rep.title = trText("Reachable! Host helper online (%1 ms)").arg(rep.bestRttMs);
            rep.detail = "Network and firewall are clear. Host should disable Probe Responder, inject, and create a LAN lobby.";
        }
        if (!rep.bestObsAddr.isEmpty()) {
            rep.detail += QString("\n(Host sees your address as: %1)").arg(rep.bestObsAddr);
        }
        break;
    }
    case ProbeOutcome::ConnReset:
        rep.level = 1;
        rep.title = trText("Host is online, but ports 62056/62900 are not listening");
        rep.detail = "Your packets reached the host (not blocked by firewall), but Civ6 lobby / Probe Responder is not active yet.";
        break;
    case ProbeOutcome::Timeout:
        rep.level = 2;
        rep.title = trText("No response from host (timed out)");
        rep.detail = is6
            ? "Common causes:\n1. Host firewall blocking UDP 62056 / 62900-62999\n2. Host ISP/router IPv6 firewall blocking inbound UDP\n3. Host IPv6 address changed or mistyped"
            : "Common causes:\n1. Host firewall blocking UDP 62056 / 62900-62999\n2. Wrong IP or not on the same VLAN/LAN\n3. Public IPv4 host needs UDP port forwarding for 62056 & 62900";
        break;
    case ProbeOutcome::NoRoute:
        rep.level = 2;
        rep.title = is6 ? trText("No IPv6 route on this machine") : trText("No route to target address");
        rep.detail = is6
            ? "Target is IPv6, but your system does not have working IPv6 connectivity. Check Network Diagnostics or use a VLAN (Tailscale/ZeroTier)."
            : "Verify your LAN or virtual LAN (Tailscale/ZeroTier/WireGuard) interface is connected.";
        break;
    case ProbeOutcome::ResolveFail:
        rep.level = 2;
        rep.title = trText("Domain name resolution failed");
        break;
    default:
        rep.level = 2;
        rep.title = trText("Probe failed (local network error)");
        for (const auto &p : rep.ports) {
            if (!p.errMsg.isEmpty()) {
                rep.detail = p.errMsg;
                break;
            }
        }
        break;
    }
}

const QMap<int, ErrorInfo> &errorTable() {
    static const QMap<int, ErrorInfo> t = {
        {2,     {2, "ERROR_FILE_NOT_FOUND", "File not found", "Ensure hookdll64.dll and injector64.exe are in the configured directory."}},
        {5,     {5, "ERROR_ACCESS_DENIED", "Access denied", "Permission mismatch inside Wine/Proton prefix."}},
        {87,    {87, "ERROR_INVALID_PARAMETER", "Invalid parameter / process exited", "Wait until Civ6 reaches the main menu and retry."}},
        {126,   {126, "ERROR_MOD_NOT_FOUND", "DLL dependency missing", "Verify hookdll64.dll is intact and 64-bit."}},
        {193,   {193, "ERROR_BAD_EXE_FORMAT", "Architecture mismatch", "Use 64-bit hookdll64.dll with 64-bit Civ6."}},
        {10013, {10013, "WSAEACCES", "Socket permission denied", "Port reserved or blocked by local security policy."}},
        {10035, {10035, "WSAEWOULDBLOCK", "Non-blocking would block (normal)", "Normal non-blocking socket status; can be ignored."}},
        {10040, {10040, "WSAEMSGSIZE", "Datagram too large", "Low network MTU; try enabling MTU 1200 in Settings."}},
        {10047, {10047, "WSAEAFNOSUPPORT", "Address family not supported", "IPv6 may be disabled in Linux/Wine network stack."}},
        {10048, {10048, "WSAEADDRINUSE", "Port already in use", "Port 62056 or 62900 is occupied (stop Probe Responder or another Civ6 instance)."}},
        {10049, {10049, "WSAEADDRNOTAVAIL", "Address not available", "Invalid target/local IP (do not put ::0 or 0.0.0.0 as client target)."}},
        {10050, {10050, "WSAENETDOWN", "Network down", "Check your network connection."}},
        {10051, {10051, "WSAENETUNREACH", "Network unreachable", "No route to peer (missing IPv6 or disconnected VLAN)."}},
        {10054, {10054, "WSAECONNRESET", "ICMP Port Unreachable", "Peer host is reachable, but peer port is not listening yet."}},
        {10060, {10060, "WSAETIMEDOUT", "Connection timed out", "Peer did not reply (firewall/router block or wrong IP)."}},
        {10061, {10061, "WSAECONNREFUSED", "Connection refused", "Peer port is closed."}},
        {10065, {10065, "WSAEHOSTUNREACH", "Host unreachable", "No route to host; verify IPv6 or VLAN connection."}},
        {10093, {10093, "WSANOTINITIALISED", "Winsock not initialized", "Wait until Civ6 finishes loading the main menu."}},
        {11001, {11001, "WSAHOST_NOT_FOUND", "Host not found", "Check hostname spelling or use direct IP / Share Code."}},
        {11002, {11002, "WSATRY_AGAIN", "Temporary DNS failure", "Retry or use a direct IP / Share Code."}},
        {11004, {11004, "WSANO_DATA", "No A/AAAA DNS record", "Domain has no matching IPv4/IPv6 record."}},
    };
    return t;
}

} // namespace

QString addrKindName(AddrKind k) {
    switch (k) {
    case AddrKind::IPv6:       return trText("Public IPv6");
    case AddrKind::IPv4Public: return trText("Public IPv4");
    case AddrKind::IPv4LAN:    return trText("LAN IPv4");
    case AddrKind::IPv4VLAN:   return trText("VLAN IPv4");
    case AddrKind::Domain:     return trText("Domain");
    default:                   return trText("Invalid");
    }
}

QString encodeShareCode(const QHostAddress &addr, QString *errOut) {
    if (addr.isNull()) {
        if (errOut) *errOut = "Invalid address";
        return QString();
    }
    QHostAddress a = unmapAddr(addr);
    std::vector<uint8_t> payload;
    if (a.protocol() == QAbstractSocket::IPv4Protocol) {
        quint32 v4 = a.toIPv4Address();
        payload.push_back(kShareCodeVersion);
        payload.push_back(4);
        payload.push_back(static_cast<uint8_t>((v4 >> 24) & 0xFFu));
        payload.push_back(static_cast<uint8_t>((v4 >> 16) & 0xFFu));
        payload.push_back(static_cast<uint8_t>((v4 >> 8) & 0xFFu));
        payload.push_back(static_cast<uint8_t>(v4 & 0xFFu));
    } else if (a.protocol() == QAbstractSocket::IPv6Protocol) {
        Q_IPV6ADDR b = a.toIPv6Address();
        payload.push_back(kShareCodeVersion);
        payload.push_back(6);
        for (int i = 0; i < 16; ++i) payload.push_back(b[i]);
    } else {
        if (errOut) *errOut = "Unsupported address family";
        return QString();
    }
    payload.push_back(crc8(payload, payload.size()));
    QString enc = base32Encode(payload);
    QString out = "ICV6";
    for (int i = 0; i < enc.size(); i += 4) {
        out.append('-');
        out.append(enc.mid(i, 4));
    }
    return out;
}

bool decodeShareCode(const QString &code, QHostAddress &addrOut, QString *errOut) {
    QString s = code.trimmed().toUpper();
    if (!s.startsWith("ICV6-")) {
        if (errOut) *errOut = "Share code must start with ICV6-";
        return false;
    }
    s = s.mid(5);
    s.remove('-');
    s.replace('O', '0');
    s.replace('I', '1');
    s.replace('L', '1');
    s.replace('U', 'V');

    std::vector<uint8_t> data;
    if (!base32Decode(s, data, errOut)) return false;
    if (data.size() < 3) {
        if (errOut) *errOut = "Share code is too short / incomplete";
        return false;
    }
    if (data[0] != kShareCodeVersion) {
        if (errOut) *errOut = "Incompatible share code version";
        return false;
    }
    size_t need = 0;
    if (data[1] == 4) need = 2 + 4 + 1;
    else if (data[1] == 6) need = 2 + 16 + 1;
    else {
        if (errOut) *errOut = "Corrupted share code payload";
        return false;
    }
    if (data.size() < need) {
        if (errOut) *errOut = "Share code is incomplete";
        return false;
    }
    if (crc8(data, need - 1) != data[need - 1]) {
        if (errOut) *errOut = "Share code checksum failed (typo or truncated)";
        return false;
    }
    if (data[1] == 4) {
        quint32 v4 = (static_cast<quint32>(data[2]) << 24) |
                     (static_cast<quint32>(data[3]) << 16) |
                     (static_cast<quint32>(data[4]) << 8) |
                     static_cast<quint32>(data[5]);
        addrOut = QHostAddress(v4);
    } else {
        Q_IPV6ADDR a6{};
        for (int i = 0; i < 16; ++i) a6[i] = data[2 + i];
        addrOut = QHostAddress(a6);
    }
    return true;
}

QString buildInviteText(const QString &addr, const QString &shareCode) {
    QString s = "[Civ6 Multiplayer Invite]\n";
    s += "Host Address: " + addr + "\n";
    if (!shareCode.isEmpty()) s += "Share Code: " + shareCode + "\n";
    s += "Paste into injciv6 (Windows or Linux GUI) -> Client -> Test Connection -> Inject/Apply, then refresh LAN games in Civ6.";
    return s;
}

bool isVirtualLanIPv4(const QHostAddress &addr, QString *nameOut) {
    QHostAddress a = unmapAddr(addr);
    if (a.protocol() != QAbstractSocket::IPv4Protocol) return false;
    quint32 v4 = a.toIPv4Address();
    uint8_t b0 = (v4 >> 24) & 0xFFu;
    uint8_t b1 = (v4 >> 16) & 0xFFu;
    if (b0 == 100 && (b1 & 0xC0u) == 64) {
        if (nameOut) *nameOut = "Tailscale / CGNAT 100.64/10";
        return true;
    }
    if (b0 == 26) {
        if (nameOut) *nameOut = "Radmin VPN 26.x";
        return true;
    }
    if (b0 == 25) {
        if (nameOut) *nameOut = "Hamachi 25.x";
        return true;
    }
    return false;
}

bool classifyIP(const QHostAddress &addrIn, AddrKind &kindOut, QString &descOut, QString *errOut) {
    QHostAddress addr = unmapAddr(addrIn);
    if (addr.isNull()) {
        kindOut = AddrKind::Invalid;
        if (errOut) *errOut = "Invalid IP address";
        return false;
    }
    if (addr == QHostAddress::AnyIPv4 || addr == QHostAddress::AnyIPv6 || addr == QHostAddress::Any) {
        kindOut = AddrKind::Invalid;
        if (errOut) *errOut = "Unspecified address (0.0.0.0 / ::) cannot be used as target";
        return false;
    }
    if (addr.isLoopback()) {
        kindOut = AddrKind::Invalid;
        if (errOut) *errOut = "Loopback address (127.x / ::1) cannot be used for remote host";
        return false;
    }
    if (addr.isMulticast()) {
        kindOut = AddrKind::Invalid;
        if (errOut) *errOut = "Multicast address cannot be used";
        return false;
    }
    if (addr.protocol() == QAbstractSocket::IPv6Protocol) {
        if (addr.isLinkLocal()) {
            kindOut = AddrKind::Invalid;
            if (errOut) *errOut = "fe80:: link-local address only works on the same link; use a global IPv6 address";
            return false;
        }
        if (isIPv6ULA(addr)) {
            kindOut = AddrKind::IPv6;
            descOut = "IPv6 ULA (fc/fd, internal/VLAN only)";
            return true;
        }
        if (isIPv6Teredo(addr)) {
            kindOut = AddrKind::IPv6;
            descOut = "IPv6 Teredo tunnel (unstable, prefer native IPv6)";
            return true;
        }
        kindOut = AddrKind::IPv6;
        descOut = "Global IPv6 address";
        return true;
    }
    quint32 v4 = addr.toIPv4Address();
    uint8_t b0 = (v4 >> 24) & 0xFFu;
    if (isLinkLocalIPv4(v4)) {
        kindOut = AddrKind::Invalid;
        if (errOut) *errOut = "169.254.x.x link-local/overlay address cannot be used as host";
        return false;
    }
    QString vlName;
    if (isVirtualLanIPv4(addr, &vlName)) {
        kindOut = AddrKind::IPv4VLAN;
        descOut = "VLAN IPv4 (" + vlName + ")";
        return true;
    }
    if (isPrivateIPv4(v4)) {
        kindOut = AddrKind::IPv4LAN;
        descOut = "LAN / Private IPv4";
        return true;
    }
    if (b0 == 0 || b0 >= 240) {
        kindOut = AddrKind::Invalid;
        if (errOut) *errOut = "Reserved IPv4 address cannot be used";
        return false;
    }
    kindOut = AddrKind::IPv4Public;
    descOut = "Public IPv4 (host must forward UDP 62056 & 62900)";
    return true;
}

static bool finishIP(HostInput &res, const QHostAddress &rawAddr, QString *errOut) {
    QString zone = rawAddr.scopeId();
    QHostAddress a = unmapAddr(rawAddr);
    res.host = a.toString();
    AddrKind k = AddrKind::Invalid;
    QString desc;
    if (!classifyIP(a, k, desc, errOut)) return false;
    if (!zone.isEmpty()) res.warn = "Stripped zone suffix %" + zone;
    res.kind = k;
    res.desc = res.fromShare ? ("Share code -> " + desc) : desc;
    return true;
}

static int parsePortNote(const QString &pStr, HostInput &res) {
    bool ok = false;
    int p = pStr.toInt(&ok);
    if (!ok || p <= 0 || p > 65535) {
        res.warn = "Invalid port, using default 62056";
        return kGamePort;
    }
    if (p != kGamePort) {
        res.warn = QString("Civ6 uses fixed port 62056 (ignored :%1)").arg(p);
        return kGamePort;
    }
    return p;
}

bool parseHostInput(const QString &raw, HostInput &out, QString *errOut) {
    out = HostInput{};
    out.raw = raw;
    QString s = raw.trimmed();
    while (!s.isEmpty() && QString("\"'`“”‘’").contains(s.front())) s.remove(0, 1);
    while (!s.isEmpty() && QString("\"'`“”‘’").contains(s.back())) s.chop(1);
    s.replace(QChar(0xFF1A), ':'); // full-width colon
    s.replace(QChar(0x3002), '.'); // full-width period
    s = s.trimmed();
    if (s.isEmpty()) {
        if (errOut) *errOut = "Please enter a host address or share code";
        return false;
    }

    static const QRegularExpression shareRe(R"(ICV6-[0-9A-Z]{4}(?:-[0-9A-Z]{1,4})+)", QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression bracketV6Re(R"(\[([0-9A-Fa-f:.%]+)\](?::(\d{1,5}))?)");
    static const QRegularExpression v6TokenRe(R"([0-9A-Fa-f]{0,4}(?::[0-9A-Fa-f]{0,4}){2,7}(?:%\w+)?)");
    static const QRegularExpression v4PortRe(R"(\b(\d{1,3}(?:\.\d{1,3}){3})(?::(\d{1,5}))?\b)");
    static const QRegularExpression domainRe(R"(^(?:[a-zA-Z0-9](?:[a-zA-Z0-9-]{0,61}[a-zA-Z0-9])?\.)+[a-zA-Z]{2,}$)");
    static const QRegularExpression hostPortRe(R"(^([^:\s]+):(\d{1,5})$)");

    // 1. Share code anywhere in text
    if (auto m = shareRe.match(s); m.hasMatch()) {
        QHostAddress a;
        if (!decodeShareCode(m.captured(0), a, errOut)) return false;
        out.fromShare = true;
        return finishIP(out, a, errOut);
    }

    // 2. Direct IP
    {
        QHostAddress a;
        if (a.setAddress(s)) return finishIP(out, a, errOut);
    }

    // 3. [IPv6] or [IPv6]:port
    if (auto m = bracketV6Re.match(s); m.hasMatch()) {
        QHostAddress a;
        if (a.setAddress(m.captured(1))) {
            if (!m.captured(2).isEmpty()) out.port = parsePortNote(m.captured(2), out);
            return finishIP(out, a, errOut);
        }
    }

    // 4. host:port (IPv4 or domain)
    if (auto m = hostPortRe.match(s); m.hasMatch()) {
        QString h = m.captured(1);
        QString p = m.captured(2);
        QHostAddress a;
        if (a.setAddress(h)) {
            out.port = parsePortNote(p, out);
            return finishIP(out, a, errOut);
        }
        if (domainRe.match(h).hasMatch()) {
            out.port = parsePortNote(p, out);
            out.host = h.toLower();
            out.kind = AddrKind::Domain;
            out.desc = "Domain (auto-resolved, prefers IPv6)";
            return true;
        }
    }

    // 5. Bare domain
    if (domainRe.match(s).hasMatch()) {
        out.host = s.toLower();
        out.kind = AddrKind::Domain;
        out.desc = "Domain (auto-resolved, prefers IPv6)";
        return true;
    }

    // 6. Extract from multi-line invite text
    auto it = v6TokenRe.globalMatch(s);
    while (it.hasNext()) {
        QString tok = it.next().captured(0);
        if (tok.startsWith(':') && !tok.startsWith("::")) tok = tok.mid(1);
        if (tok.endsWith(':') && !tok.endsWith("::")) tok.chop(1);
        QHostAddress a;
        if (a.setAddress(tok) && a.protocol() == QAbstractSocket::IPv6Protocol && !isIPv4Mapped(a)) {
            return finishIP(out, a, errOut);
        }
    }
    if (auto m = v4PortRe.match(s); m.hasMatch()) {
        QHostAddress a;
        if (a.setAddress(m.captured(1))) {
            if (!m.captured(2).isEmpty()) out.port = parsePortNote(m.captured(2), out);
            return finishIP(out, a, errOut);
        }
    }

    if (errOut) {
        QString shortS = s.size() > 40 ? s.left(40) + "..." : s;
        *errOut = QString("Cannot parse '%1': enter an IPv6/IPv4 address, domain, or ICV6- share code").arg(shortS);
    }
    return false;
}

QString LocalAddr::displayChoice() const {
    QString tag;
    switch (kind) {
    case AddrKind::IPv6:
        if (recommended) tag = trText("Recommended IPv6");
        else if (isIPv6ULA(addr) && !vlanName.isEmpty()) tag = vlanName + " IPv6";
        else if (temporary) tag = trText("Temp IPv6");
        else tag = "IPv6";
        break;
    case AddrKind::IPv4VLAN:
        tag = (recommended ? (trText("Recommended LAN").section(' ', 0, 0) + " ") : "") +
              (vlanName.isEmpty() ? "VLAN" : vlanName);
        break;
    case AddrKind::IPv4Public:
        tag = recommended ? trText("Recommended Public IPv4") : trText("Public IPv4");
        break;
    default:
        tag = recommended ? trText("Recommended LAN") : trText("LAN");
        break;
    }
    return QString("[%1] %2 (%3)").arg(tag, addr.toString(), iface);
}

QVector<AdapterInfo> listLinuxAdapters() {
    QMap<QString, AdapterInfo> byName;
    ifaddrs *ifa = nullptr;
    if (::getifaddrs(&ifa) != 0 || !ifa) return {};

    for (ifaddrs *cur = ifa; cur; cur = cur->ifa_next) {
        if (!cur->ifa_name) continue;
        QString name = QString::fromLocal8Bit(cur->ifa_name);
        if (cur->ifa_flags & IFF_LOOPBACK) continue;

        auto &info = byName[name];
        if (info.name.isEmpty()) {
            info.name = name;
            info.up = (cur->ifa_flags & IFF_UP) && (cur->ifa_flags & IFF_RUNNING);
            info.isVlan = detectLinuxVlanIface(name, info.vlanName);
        }
        if (!cur->ifa_addr) continue;

        char buf[INET6_ADDRSTRLEN] = {0};
        if (cur->ifa_addr->sa_family == AF_INET) {
            auto *a4 = reinterpret_cast<sockaddr_in *>(cur->ifa_addr);
            if (inet_ntop(AF_INET, &a4->sin_addr, buf, sizeof(buf))) {
                QString ip = QString::fromLatin1(buf);
                if (!info.ipv4.contains(ip)) info.ipv4.push_back(ip);
                QHostAddress ha(ip);
                QString vl;
                if (!info.isVlan && isVirtualLanIPv4(ha, &vl)) {
                    info.isVlan = true;
                    info.vlanName = vl.section(' ', 0, 0);
                }
            }
        } else if (cur->ifa_addr->sa_family == AF_INET6) {
            auto *a6 = reinterpret_cast<sockaddr_in6 *>(cur->ifa_addr);
            if (inet_ntop(AF_INET6, &a6->sin6_addr, buf, sizeof(buf))) {
                QString ip = QString::fromLatin1(buf);
                if (!info.ipv6.contains(ip)) info.ipv6.push_back(ip);
            }
        }
    }
    ::freeifaddrs(ifa);

    QVector<AdapterInfo> out;
    for (auto it = byName.begin(); it != byName.end(); ++it) out.push_back(it.value());
    return out;
}

QVector<LocalAddr> listLocalAddrs(const QString &preferredV6, bool ipv6Online) {
    auto adapters = listLinuxAdapters();
    auto v6Flags = readKernelIPv6Flags();

    QVector<LocalAddr> out;
    QSet<QString> seen;

    for (const auto &a : adapters) {
        if (!a.up) continue;
        if (!a.isVlan && isIgnoredLinuxIface(a.name)) continue;

        auto processIP = [&](const QString &ipStr) {
            QHostAddress ha;
            if (!ha.setAddress(ipStr)) return;
            ha = unmapAddr(ha);
            QString canon = ha.toString();
            if (seen.contains(canon)) return;

            if (ha.protocol() == QAbstractSocket::IPv6Protocol) {
                uint32_t fl = v6Flags.value(canon, 0);
                if (fl & 0x20u) return; // IFA_F_DEPRECATED
            }

            AddrKind k = AddrKind::Invalid;
            QString desc;
            if (!classifyIP(ha, k, desc, nullptr)) return;

            LocalAddr la;
            la.addr = ha;
            la.kind = k;
            la.iface = a.name;

            if (ha.protocol() == QAbstractSocket::IPv6Protocol) {
                if ((isIPv6ULA(ha) || isIPv6Teredo(ha)) && !a.isVlan) return;
                uint32_t fl = v6Flags.value(canon, 0);
                la.temporary = (fl & 0x01u) != 0; // IFA_F_TEMPORARY
                if (a.isVlan) la.vlanName = a.vlanName;
            } else {
                if (a.isVlan && k != AddrKind::IPv4VLAN) la.kind = AddrKind::IPv4VLAN;
                if (la.kind == AddrKind::IPv4VLAN) {
                    if (a.isVlan) la.vlanName = a.vlanName;
                    else {
                        QString vl;
                        isVirtualLanIPv4(ha, &vl);
                        la.vlanName = vl.section(' ', 0, 0);
                    }
                }
            }
            seen.insert(canon);
            out.push_back(la);
        };

        for (const auto &ip : a.ipv6) processIP(ip);
        for (const auto &ip : a.ipv4) processIP(ip);
    }

    auto rank = [&](const LocalAddr &l) {
        switch (l.kind) {
        case AddrKind::IPv6:
            if (isIPv6ULA(l.addr)) return 6;
            if (l.addr.toString() == preferredV6 && !l.temporary) return 0;
            if (!l.temporary) return 1;
            return 2;
        case AddrKind::IPv4Public: return 3;
        case AddrKind::IPv4VLAN:   return 4;
        case AddrKind::IPv4LAN:    return 5;
        default:                   return 9;
        }
    };
    std::stable_sort(out.begin(), out.end(), [&](const LocalAddr &x, const LocalAddr &y) {
        return rank(x) < rank(y);
    });

    int recIdx = -1;
    for (int i = 0; i < out.size(); ++i) {
        if (out[i].kind == AddrKind::IPv6 && ipv6Online && !isIPv6ULA(out[i].addr)) {
            recIdx = i;
            break;
        }
    }
    if (recIdx < 0) {
        for (AddrKind want : {AddrKind::IPv4VLAN, AddrKind::IPv4Public, AddrKind::IPv4LAN, AddrKind::IPv6}) {
            for (int i = 0; i < out.size(); ++i) {
                if (out[i].kind == want) { recIdx = i; break; }
            }
            if (recIdx >= 0) break;
        }
    }
    for (int i = 0; i < out.size(); ++i) {
        if (out[i].kind == AddrKind::IPv6) {
            if (isIPv6ULA(out[i].addr)) out[i].note = "VLAN IPv6 (friends must join same VLAN)";
            else if (out[i].temporary) out[i].note = "Temporary IPv6 privacy address";
            else out[i].note = "Stable global IPv6 (direct connect for IPv6 peers)";
        } else if (out[i].kind == AddrKind::IPv4VLAN) {
            out[i].note = out[i].vlanName.startsWith("Tailscale")
                              ? "Same Tailnet required (enter IP directly, no broadcast)"
                              : "Same virtual LAN required";
        } else if (out[i].kind == AddrKind::IPv4LAN) {
            out[i].note = "Same local network / router only";
        } else if (out[i].kind == AddrKind::IPv4Public) {
            out[i].note = "Requires router UDP forwarding for 62056 & 62900";
        }
    }
    if (recIdx >= 0) out[recIdx].recommended = true;
    return out;
}

OnlineResult checkOnline(bool v6, int timeoutMs) {
    OnlineResult r;
    struct Target { const char *ip; const char *name; };
    const Target v6Targets[] = {
        {"2606:4700:4700::1111", "Cloudflare"},
        {"2001:4860:4860::8888", "Google"},
        {"2400:3200::1", "AliDNS"},
    };
    const Target v4Targets[] = {
        {"1.1.1.1", "Cloudflare"},
        {"8.8.8.8", "Google"},
        {"223.5.5.5", "AliDNS"},
    };
    const Target *list = v6 ? v6Targets : v4Targets;
    constexpr int kCount = 3;
    int perTarget = std::max(800, timeoutMs / 2);

    std::atomic<bool> done{false};
    std::mutex mu;
    std::vector<std::thread> workers;
    for (int i = 0; i < kCount; ++i) {
        workers.emplace_back([&, i]() {
            if (tcpConnectProbe(list[i].ip, 443, v6, perTarget)) {
                if (!done.exchange(true)) {
                    std::lock_guard<std::mutex> lk(mu);
                    r.ok = true;
                    r.source = QString::fromLatin1(list[i].name);
                }
            }
        });
    }
    for (auto &t : workers) t.join();

    if (r.ok) {
        r.publicIP = detectOutboundIP(v6);
    } else {
        r.err = v6 ? "IPv6 internet unreachable" : "IPv4 internet unreachable";
    }
    return r;
}

DiagReport runNetworkDiagnosis(int timeoutMs) {
    QElapsedTimer timer;
    timer.start();
    DiagReport rep;

    std::thread t6([&]() { rep.ipv6 = checkOnline(true, timeoutMs); });
    std::thread t4([&]() { rep.ipv4 = checkOnline(false, timeoutMs); });
    std::thread td([&]() {
        addrinfo hints{};
        hints.ai_family = AF_INET6;
        hints.ai_socktype = SOCK_STREAM;
        addrinfo *res = nullptr;
        if (::getaddrinfo("cloudflare.com", nullptr, &hints, &res) == 0 && res) {
            rep.dnsV6 = true;
            ::freeaddrinfo(res);
        }
    });
    rep.adapters = listLinuxAdapters();
    t6.join();
    t4.join();
    td.join();

    rep.localAddrs = listLocalAddrs(rep.ipv6.publicIP, rep.ipv6.ok);
    for (const auto &l : rep.localAddrs) {
        if (l.kind == AddrKind::IPv6 && !isIPv6ULA(l.addr)) {
            rep.localV6.push_back(l.addr.toString());
        }
    }
    if (rep.ipv4.ok && !rep.ipv4.publicIP.isEmpty()) {
        QHostAddress ha(rep.ipv4.publicIP);
        rep.ipv4Nat = ha.protocol() == QAbstractSocket::IPv4Protocol && isPrivateIPv4(ha.toIPv4Address());
    }
    rep.elapsedMs = static_cast<int>(timer.elapsed());
    return rep;
}

ProbeReport probeHost(const HostInput &in, int timeoutMs) {
    QElapsedTimer timer;
    timer.start();
    ProbeReport rep;
    rep.input = in;
    if (timeoutMs <= 0) timeoutMs = 2500;

    QHostAddress target;
    if (in.kind == AddrKind::Domain) {
        QHostInfo hi = QHostInfo::fromName(in.host);
        if (hi.error() != QHostInfo::NoError || hi.addresses().isEmpty()) {
            rep.best = ProbeOutcome::ResolveFail;
            rep.elapsedMs = static_cast<int>(timer.elapsed());
            rep.level = 2;
            rep.title = "Domain name resolution failed";
            rep.detail = QString("Could not resolve '%1': %2").arg(in.host, hi.errorString());
            return rep;
        }
        // Prefer global IPv6 if present
        target = hi.addresses().first();
        for (const auto &a : hi.addresses()) {
            if (a.protocol() == QAbstractSocket::IPv6Protocol && !isIPv4Mapped(a)) {
                target = a;
                break;
            }
        }
    } else {
        if (!target.setAddress(in.host)) {
            rep.best = ProbeOutcome::LocalError;
            rep.level = 2;
            rep.title = "Invalid target IP";
            return rep;
        }
    }
    rep.target = unmapAddr(target);

    PortProbe pGame, pLobby;
    std::thread tg([&]() { pGame = probeOnePort(rep.target, kGamePort, timeoutMs); });
    std::thread tl([&]() { pLobby = probeOnePort(rep.target, kLobbyPortFirst, timeoutMs); });
    tg.join();
    tl.join();
    rep.ports = {pGame, pLobby};
    rep.elapsedMs = static_cast<int>(timer.elapsed());

    auto rank = [](ProbeOutcome o) { return static_cast<int>(o); };
    rep.best = ProbeOutcome::LocalError;
    for (const auto &p : rep.ports) {
        if (rank(p.outcome) < rank(rep.best) || (p.outcome == ProbeOutcome::OK && !rep.hasBestResp)) {
            rep.best = p.outcome;
            if (p.outcome == ProbeOutcome::OK && p.hasResp) {
                rep.hasBestResp = true;
                rep.bestResp = p.resp;
                rep.bestRttMs = p.rttMs;
                rep.bestObsAddr = p.obsAddr;
            }
        }
    }
    describeProbeReport(rep);
    return rep;
}

ProbeResponder::~ProbeResponder() { stop(); }

void ProbeResponder::setOnHit(std::function<void(const QString &)> cb) {
    std::lock_guard<std::mutex> lk(mu_);
    onHit_ = std::move(cb);
}

bool ProbeResponder::start(QStringList &listeningOut, QStringList &failedOut, QString *errOut) {
    std::lock_guard<std::mutex> lk(mu_);
    if (running_.load()) {
        if (errOut) *errOut = "Probe responder is already running";
        return false;
    }

    struct BindSpec { bool v6; int port; const char *label; };
    const BindSpec specs[] = {
        {false, kGamePort, "0.0.0.0:62056"},
        {true,  kGamePort, "[::]:62056"},
        {false, kLobbyPortFirst, "0.0.0.0:62900"},
        {true,  kLobbyPortFirst, "[::]:62900"},
    };

    for (const auto &sp : specs) {
        int fd = ::socket(sp.v6 ? AF_INET6 : AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, IPPROTO_UDP);
        if (fd < 0) {
            failedOut.push_back(QString("%1 (%2)").arg(sp.label, strerror(errno)));
            continue;
        }
        int on = 1;
        if (sp.v6) ::setsockopt(fd, IPPROTO_IPV6, IPV6_V6ONLY, &on, sizeof(on));
        timeval tv{};
        tv.tv_sec = 0;
        tv.tv_usec = 200000; // 200 ms receive timeout so stop() exits promptly
        ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

        sockaddr_storage ss{};
        socklen_t sl = 0;
        if (sp.v6) {
            auto *a6 = reinterpret_cast<sockaddr_in6 *>(&ss);
            a6->sin6_family = AF_INET6;
            a6->sin6_addr = in6addr_any;
            a6->sin6_port = htons(static_cast<uint16_t>(sp.port));
            sl = sizeof(sockaddr_in6);
        } else {
            auto *a4 = reinterpret_cast<sockaddr_in *>(&ss);
            a4->sin_family = AF_INET;
            a4->sin_addr.s_addr = htonl(INADDR_ANY);
            a4->sin_port = htons(static_cast<uint16_t>(sp.port));
            sl = sizeof(sockaddr_in);
        }
        if (::bind(fd, reinterpret_cast<sockaddr *>(&ss), sl) != 0) {
            failedOut.push_back(QString("%1 (%2)").arg(sp.label, strerror(errno)));
            ::close(fd);
            continue;
        }
        fds_.push_back(fd);
        listeningOut.push_back(QString::fromLatin1(sp.label));
    }

    if (fds_.empty()) {
        if (errOut) *errOut = "All probe ports are in use (Civ6 lobby may already be open)";
        return false;
    }

    running_.store(true);
    for (int fd : fds_) {
        threads_.emplace_back([this, fd]() { serveLoop(fd); });
    }
    return true;
}

void ProbeResponder::serveLoop(int fd) {
    uint8_t buf[2048];
    while (running_.load()) {
        sockaddr_storage from{};
        socklen_t fl = sizeof(from);
        ssize_t n = ::recvfrom(fd, buf, sizeof(buf), 0, reinterpret_cast<sockaddr *>(&from), &fl);
        if (n <= 0) continue;
        if (!icv6::is_overlay(buf, static_cast<int>(n)) || buf[6] != icv6::MSG_PROBE_REQ || n < icv6::kProbeReqLen) {
            continue;
        }
        icv6::ProbeResp resp{};
        resp.probe_seq = icv6::get32(buf + 8);
        resp.echo_ts_ms = icv6::get64(buf + 12);
        resp.responder_kind = icv6::RESP_GUI;
        resp.host_game_port = kGamePort;

        QString fromStr;
        if (from.ss_family == AF_INET) {
            auto *a4 = reinterpret_cast<sockaddr_in *>(&from);
            resp.obs.family = 1;
            resp.obs.port = ntohs(a4->sin_port);
            std::memcpy(resp.obs.addr, &a4->sin_addr, 4);
            fromStr = formatObsAddr(resp.obs);
        } else if (from.ss_family == AF_INET6) {
            auto *a6 = reinterpret_cast<sockaddr_in6 *>(&from);
            resp.obs.family = 2;
            resp.obs.port = ntohs(a6->sin6_port);
            std::memcpy(resp.obs.addr, &a6->sin6_addr, 16);
            fromStr = formatObsAddr(resp.obs);
        }

        uint8_t out[icv6::kProbeRespLen];
        icv6::build_probe_resp(out, icv6::HF_HOST_ORIGIN, resp);
        ::sendto(fd, out, sizeof(out), 0, reinterpret_cast<sockaddr *>(&from), fl);
        hits_.fetch_add(1);

        std::function<void(const QString &)> cb;
        {
            std::lock_guard<std::mutex> lk(mu_);
            cb = onHit_;
        }
        if (cb && !fromStr.isEmpty()) cb(fromStr);
    }
}

void ProbeResponder::stop() {
    running_.store(false);
    std::vector<int> fdsCopy;
    std::vector<std::thread> ths;
    {
        std::lock_guard<std::mutex> lk(mu_);
        fdsCopy.swap(fds_);
        ths.swap(threads_);
    }
    for (int fd : fdsCopy) ::shutdown(fd, SHUT_RDWR);
    for (auto &t : ths) if (t.joinable()) t.join();
    for (int fd : fdsCopy) ::close(fd);
}

bool lookupErrorCode(int code, ErrorInfo &out) {
    const auto &t = errorTable();
    auto it = t.find(code);
    if (it == t.end()) return false;
    out = it.value();
    return true;
}

QString translateErrorCode(int code) {
    ErrorInfo e;
    if (lookupErrorCode(code, e)) {
        return QString("%1 %2: %3 -- %4").arg(e.code).arg(e.name, e.meaning, e.advice);
    }
    return QString("%1: Unknown error code").arg(code);
}

QMap<int, int> scanLogErrors(const QString &logText) {
    static const QRegularExpression re(R"((?:err(?:or)?|wsa|code)\D{0,12}(1[01]\d{3}|\b5\b|\b87\b|\b126\b|\b193\b))",
                                       QRegularExpression::CaseInsensitiveOption);
    QMap<int, int> out;
    auto it = re.globalMatch(logText);
    while (it.hasNext()) {
        int code = it.next().captured(1).toInt();
        if (code != 10035 && errorTable().contains(code)) {
            out[code] = out.value(code, 0) + 1;
        }
    }
    return out;
}

} // namespace icv6_linux
