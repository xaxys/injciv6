#include "config_ipc.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonArray>
#include <QSaveFile>
#include <QSet>
#include <QStandardPaths>

#include <arpa/inet.h>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>

namespace icv6_linux {

namespace {

QByteArray stripBom(const QByteArray &in) {
    if (in.size() >= 3 && static_cast<unsigned char>(in[0]) == 0xEF &&
        static_cast<unsigned char>(in[1]) == 0xBB && static_cast<unsigned char>(in[2]) == 0xBF) {
        return in.mid(3);
    }
    return in;
}

const QSet<QString> &knownConfigKeys() {
    static const QSet<QString> keys = {
        "version", "role", "mode", "host_address", "host_port", "game_port",
        "discovery_port_base", "enable_p2p", "enable_engine_patch",
        "vlan_broadcast_fanout", "mtu_clamp_1200", "log_level", "config_seq"
    };
    return keys;
}

QString formatVip(const uint8_t b[4]) {
    if (b[0] == 0 && b[1] == 0 && b[2] == 0 && b[3] == 0) return QString();
    return QString("%1.%2.%3.%4").arg(b[0]).arg(b[1]).arg(b[2]).arg(b[3]);
}

QString safeCStr(const char *buf, size_t maxLen) {
    size_t n = strnlen(buf, maxLen);
    return QString::fromUtf8(buf, static_cast<qsizetype>(n));
}

QString formatRealAddr(const ICV6PeerInfo &p) {
    QString s = safeCStr(p.real_addr_str, sizeof(p.real_addr_str));
    if (!s.isEmpty()) return s;
    char ipBuf[INET6_ADDRSTRLEN] = {0};
    if (p.addr_family == 1) {
        if (inet_ntop(AF_INET, p.real_addr, ipBuf, sizeof(ipBuf))) {
            return QString("%1:%2").arg(ipBuf).arg(p.port);
        }
    } else if (p.addr_family == 2) {
        if (inet_ntop(AF_INET6, p.real_addr, ipBuf, sizeof(ipBuf))) {
            return QString("[%1]:%2").arg(ipBuf).arg(p.port);
        }
    }
    return QString();
}

int64_t nowUnixMs() {
    using namespace std::chrono;
    return duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
}

StateSnapshot decodeRawState(const ICV6State &r) {
    StateSnapshot s;
    s.pid = r.pid;
    s.dllState = r.dll_state;
    s.role = r.role;
    s.mode = r.mode;
    s.gameKind = r.game_kind;
    s.flags = r.flags;
    s.localVip = formatVip(r.local_vip);
    s.hostVip = formatVip(r.host_vip);
    s.patchStatus = r.patch_status;
    s.configReloadCount = r.config_reload_count;
    s.configSeq = r.config_seq;
    s.hostEpoch = r.host_epoch;
    s.lastWsaError = r.last_wsa_error;
    s.startTimeUnixMs = r.start_time_unix_ms;
    s.lastUpdateUnixMs = r.last_update_unix_ms;
    s.txPackets = r.tx_packets;
    s.rxPackets = r.rx_packets;
    s.txBytes = r.tx_bytes;
    s.rxBytes = r.rx_bytes;
    s.relayedPackets = r.relayed_packets;
    s.directPackets = r.direct_packets;
    s.fanoutPackets = r.broadcast_fanout_packets;
    s.droppedPackets = r.dropped_packets;
    s.dllVersion = r.dll_version;
    s.hostRttMs = (r.host_rtt_ms == 0xFFFF) ? -1 : static_cast<int>(r.host_rtt_ms);
    s.gamePort = r.game_port;
    s.lobbyPort = r.lobby_port;
    s.hostAddress = safeCStr(r.host_address, sizeof(r.host_address));
    s.logPath = safeCStr(r.log_path, sizeof(r.log_path));
    s.lastError = safeCStr(r.last_error_msg, sizeof(r.last_error_msg));

    if (r.last_update_unix_ms > 0) {
        int64_t diff = nowUnixMs() - static_cast<int64_t>(r.last_update_unix_ms);
        s.alive = (diff < 3500 && diff > -10000);
    }

    uint32_t count = r.peer_count;
    if (count > ICV6_MAX_PEERS) count = ICV6_MAX_PEERS;
    s.peers.reserve(static_cast<qsizetype>(count));
    for (uint32_t i = 0; i < count; ++i) {
        const ICV6PeerInfo &p = r.peers[i];
        if (p.state == ICV6_PEER_EMPTY) continue;
        PeerSnapshot ps;
        ps.vip = formatVip(p.vip);
        ps.linkType = p.link_type;
        ps.state = p.state;
        ps.isHost = p.is_host != 0;
        ps.family = p.addr_family;
        ps.port = p.port;
        ps.rttMs = (p.rtt_ms == 0xFFFF) ? -1 : static_cast<int>(p.rtt_ms);
        ps.lastSeenAgoMs = p.last_seen_ago_ms;
        ps.txPackets = p.tx_packets;
        ps.rxPackets = p.rx_packets;
        ps.txBytes = p.tx_bytes;
        ps.rxBytes = p.rx_bytes;
        ps.realAddr = formatRealAddr(p);
        s.peers.push_back(ps);
    }

    uint32_t head = r.log_head;
    uint32_t cnt = head < ICV6_LOG_LINES ? head : ICV6_LOG_LINES;
    for (uint32_t i = head - cnt; i < head; ++i) {
        QString line = safeCStr(r.log_lines[i % ICV6_LOG_LINES], ICV6_LOG_LINE_LEN);
        if (!line.isEmpty()) s.logLines.push_back(line);
    }
    return s;
}

} // namespace

bool readGameConfig(const QString &gameDir, GameConfig &out, QString *errOut) {
    out = GameConfig{};
    if (gameDir.isEmpty()) {
        if (errOut) *errOut = "Game directory is empty";
        return false;
    }
    const QString jsonPath = QDir(gameDir).filePath(kConfigFileName);
    QFile f(jsonPath);
    if (f.exists()) {
        if (!f.open(QIODevice::ReadOnly)) {
            if (errOut) *errOut = QString("Cannot open %1: %2").arg(jsonPath, f.errorString());
            return false;
        }
        QJsonParseError pe{};
        QJsonDocument doc = QJsonDocument::fromJson(stripBom(f.readAll()), &pe);
        if (pe.error != QJsonParseError::NoError || !doc.isObject()) {
            if (errOut) *errOut = QString("Invalid JSON in %1: %2").arg(jsonPath, pe.errorString());
            return false;
        }
        QJsonObject o = doc.object();
        out.version = o.value("version").toInt(2);
        out.role = o.value("role").toString("client");
        out.mode = o.value("mode").toString("auto");
        out.hostAddress = o.value("host_address").toString();
        out.hostPort = o.value("host_port").toInt(62056);
        out.gamePort = o.value("game_port").toInt(62056);
        out.discoveryPortBase = o.value("discovery_port_base").toInt(62900);
        out.enableP2P = o.value("enable_p2p").toBool(true);
        out.enableEnginePatch = o.value("enable_engine_patch").toBool(true);
        out.vlanBroadcastFanout = o.value("vlan_broadcast_fanout").toBool(false);
        out.mtuClamp1200 = o.value("mtu_clamp_1200").toBool(false);
        out.logLevel = o.value("log_level").toString("info");
        out.configSeq = static_cast<uint32_t>(o.value("config_seq").toDouble(0));
        for (auto it = o.begin(); it != o.end(); ++it) {
            if (!knownConfigKeys().contains(it.key())) {
                out.extraFields.insert(it.key(), it.value());
            }
        }
        return true;
    }

    // Legacy fallback: injciv6-config.txt
    const QString legacyPath = QDir(gameDir).filePath(kLegacyConfigFileName);
    QFile lf(legacyPath);
    if (lf.open(QIODevice::ReadOnly)) {
        QString addr = QString::fromUtf8(stripBom(lf.readAll())).trimmed();
        if (addr == "255.255.255.255") {
            out.role = "client";
            out.mode = "vlan_broadcast";
            out.vlanBroadcastFanout = true;
        } else if (addr.isEmpty() || addr == "::" || addr == "::0" || addr == "0.0.0.0") {
            out.role = "host";
            out.mode = "auto";
        } else {
            out.role = "client";
            out.mode = "auto";
            out.hostAddress = addr;
        }
        return true;
    }

    if (errOut) *errOut = "Config file does not exist yet";
    return false;
}

bool writeGameConfig(const QString &gameDir, GameConfig &cfg, QString *errOut) {
    if (gameDir.isEmpty()) {
        if (errOut) *errOut = "Game directory not set";
        return false;
    }
    GameConfig prev;
    if (readGameConfig(gameDir, prev, nullptr) && prev.configSeq >= cfg.configSeq) {
        cfg.configSeq = prev.configSeq + 1;
    } else if (cfg.configSeq == 0) {
        cfg.configSeq = 1;
    }
    cfg.version = 2;

    QJsonObject o = cfg.extraFields;
    o.insert("version", cfg.version);
    o.insert("role", cfg.role);
    o.insert("mode", cfg.mode);
    o.insert("host_address", cfg.hostAddress);
    o.insert("host_port", cfg.hostPort);
    o.insert("game_port", cfg.gamePort);
    o.insert("discovery_port_base", cfg.discoveryPortBase);
    o.insert("enable_p2p", cfg.enableP2P);
    o.insert("enable_engine_patch", cfg.enableEnginePatch);
    o.insert("vlan_broadcast_fanout", cfg.vlanBroadcastFanout);
    o.insert("mtu_clamp_1200", cfg.mtuClamp1200);
    o.insert("log_level", cfg.logLevel);
    o.insert("config_seq", static_cast<qint64>(cfg.configSeq));

    const QString path = QDir(gameDir).filePath(kConfigFileName);
    QSaveFile sf(path);
    if (!sf.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        if (errOut) *errOut = QString("Failed to write %1: %2").arg(path, sf.errorString());
        return false;
    }
    QByteArray data = QJsonDocument(o).toJson(QJsonDocument::Indented);
    if (sf.write(data) != data.size() || !sf.commit()) {
        if (errOut) *errOut = QString("Failed to commit %1: %2").arg(path, sf.errorString());
        return false;
    }
    return true;
}

QString appSettingsPath() {
    QString base = QStandardPaths::writableLocation(QStandardPaths::ConfigLocation);
    if (base.isEmpty()) base = QDir::homePath() + "/.config";
    return QDir(base).filePath("injciv6/linux-gui-settings.json");
}

AppSettings loadAppSettings() {
    AppSettings s;
    QFile f(appSettingsPath());
    if (!f.open(QIODevice::ReadOnly)) return s;
    QJsonDocument doc = QJsonDocument::fromJson(f.readAll());
    if (!doc.isObject()) return s;
    QJsonObject o = doc.object();
    s.lastPage = o.value("last_page").toInt(0);
    s.clientHostInput = o.value("client_host_input").toString();
    s.clientVlanSearch = o.value("client_vlan_search").toBool(false);
    s.enableP2P = o.value("enable_p2p").toBool(true);
    s.enableEnginePatch = o.value("enable_engine_patch").toBool(true);
    s.autoInject = o.value("auto_inject").toBool(false);
    s.autoInjectRole = o.value("auto_inject_role").toString("host");
    s.mtuClamp1200 = o.value("mtu_clamp_1200").toBool(false);
    s.logLevel = o.value("log_level").toString("info");
    s.gameDirOverride = o.value("game_dir_override").toString();
    s.dllDirOverride = o.value("dll_dir_override").toString();
    s.language = o.value("language").toString("auto");
    for (const auto &v : o.value("custom_processes").toArray()) {
        QString p = v.toString().trimmed();
        if (!p.isEmpty()) s.customProcesses.push_back(p);
    }
    for (const auto &v : o.value("recent_hosts").toArray()) {
        QString h = v.toString().trimmed();
        if (!h.isEmpty()) s.recentHosts.push_back(h);
    }
    return s;
}

bool saveAppSettings(const AppSettings &s) {
    QString p = appSettingsPath();
    QDir().mkpath(QFileInfo(p).absolutePath());
    QJsonObject o;
    o.insert("last_page", s.lastPage);
    o.insert("client_host_input", s.clientHostInput);
    o.insert("client_vlan_search", s.clientVlanSearch);
    o.insert("enable_p2p", s.enableP2P);
    o.insert("enable_engine_patch", s.enableEnginePatch);
    o.insert("auto_inject", s.autoInject);
    o.insert("auto_inject_role", s.autoInjectRole);
    o.insert("mtu_clamp_1200", s.mtuClamp1200);
    o.insert("log_level", s.logLevel);
    o.insert("game_dir_override", s.gameDirOverride);
    o.insert("dll_dir_override", s.dllDirOverride);
    o.insert("language", s.language);

    QJsonArray procs;
    for (const auto &x : s.customProcesses) procs.push_back(x);
    o.insert("custom_processes", procs);

    QJsonArray recents;
    for (const auto &x : s.recentHosts) recents.push_back(x);
    o.insert("recent_hosts", recents);

    QSaveFile sf(p);
    if (!sf.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;
    QByteArray data = QJsonDocument(o).toJson(QJsonDocument::Indented);
    return sf.write(data) == data.size() && sf.commit();
}

void addRecentHost(AppSettings &s, const QString &host) {
    QString h = host.trimmed();
    if (h.isEmpty()) return;
    s.recentHosts.removeAll(h);
    s.recentHosts.prepend(h);
    while (s.recentHosts.size() > 8) s.recentHosts.removeLast();
}

StateFileReader::~StateFileReader() { close(); }

void StateFileReader::close() {
    if (addr_ && addr_ != MAP_FAILED) {
        munmap(addr_, size_);
    }
    addr_ = nullptr;
    size_ = 0;
    if (fd_ >= 0) {
        ::close(fd_);
        fd_ = -1;
    }
    mappedPath_.clear();
    inode_ = 0;
}

bool StateFileReader::ensureMapped(const QString &path, QString *errOut) {
    struct stat st{};
    QByteArray p = QFile::encodeName(path);
    if (::stat(p.constData(), &st) != 0) {
        close();
        if (errOut) *errOut = "State file not present";
        return false;
    }
    if (static_cast<size_t>(st.st_size) < sizeof(ICV6State)) {
        close();
        if (errOut) *errOut = "State file incomplete";
        return false;
    }
    if (addr_ && mappedPath_ == path && inode_ == static_cast<uint64_t>(st.st_ino)) {
        return true;
    }
    close();
    int fd = ::open(p.constData(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        if (errOut) *errOut = QString("Cannot open state file: %1").arg(strerror(errno));
        return false;
    }
    void *m = ::mmap(nullptr, sizeof(ICV6State), PROT_READ, MAP_SHARED, fd, 0);
    if (m == MAP_FAILED) {
        int e = errno;
        ::close(fd);
        if (errOut) *errOut = QString("mmap failed: %1").arg(strerror(e));
        return false;
    }
    fd_ = fd;
    addr_ = m;
    size_ = sizeof(ICV6State);
    mappedPath_ = path;
    inode_ = static_cast<uint64_t>(st.st_ino);
    return true;
}

bool StateFileReader::read(const QString &stateFilePath, StateSnapshot &out, QString *errOut) {
    if (!ensureMapped(stateFilePath, errOut)) return false;

    const auto *src = static_cast<const ICV6State *>(addr_);
    if (src->magic != ICV6_IPC_MAGIC) {
        close();
        if (errOut) *errOut = "Invalid state magic";
        return false;
    }
    if (src->abi_version != ICV6_IPC_ABI_VERSION || src->struct_size < sizeof(ICV6State)) {
        if (errOut) {
            *errOut = QString("DLL ABI mismatch (DLL ABI %1, GUI ABI %2)")
                          .arg(src->abi_version)
                          .arg(ICV6_IPC_ABI_VERSION);
        }
        return false;
    }

    ICV6State copyBuf{};
    const auto *seqPtr = reinterpret_cast<const std::atomic<uint32_t> *>(
        reinterpret_cast<const char *>(src) + offsetof(ICV6State, seq));
    for (int tries = 0; tries < 50; ++tries) {
        uint32_t s1 = seqPtr->load(std::memory_order_acquire);
        if (s1 & 1u) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
            continue;
        }
        std::memcpy(&copyBuf, src, sizeof(ICV6State));
        std::atomic_thread_fence(std::memory_order_acquire);
        uint32_t s2 = seqPtr->load(std::memory_order_acquire);
        if (s1 == s2) {
            out = decodeRawState(copyBuf);
            return true;
        }
    }
    out = decodeRawState(copyBuf);
    return true;
}

QString tailLogFile(const QString &path, int maxLines, QString *errOut) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) {
        if (errOut) *errOut = f.errorString();
        return QString();
    }
    constexpr qint64 kMaxBytes = 256 * 1024;
    if (f.size() > kMaxBytes) {
        f.seek(f.size() - kMaxBytes);
        f.readLine(); // discard partial first line
    }
    QString text = QString::fromUtf8(f.readAll());
    text.replace("\r\n", "\n");
    QStringList lines = text.split('\n');
    if (!lines.isEmpty() && lines.last().isEmpty()) lines.removeLast();
    if (lines.size() > maxLines) {
        lines = lines.mid(lines.size() - maxLines);
    }
    return lines.join('\n');
}

} // namespace icv6_linux
