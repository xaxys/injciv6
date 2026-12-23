#pragma once

#include <QJsonObject>
#include <QString>
#include <QStringList>
#include <QVector>
#include <cstdint>

#include "injciv6_ipc.h"

namespace icv6_linux {

inline constexpr const char *kConfigFileName = "injciv6-config.json";
inline constexpr const char *kLegacyConfigFileName = "injciv6-config.txt";
inline constexpr const char *kLogFileName = "injciv6-log.txt";
inline constexpr const char *kStateFileName = "injciv6-state.bin";

struct GameConfig {
    int version = 2;
    QString role = "client";     // "host" | "client"
    QString mode = "auto";       // "auto" | "ipv6" | "ipv4" | "vlan_broadcast"
    QString hostAddress;
    int hostPort = 62056;
    int gamePort = 62056;
    int discoveryPortBase = 62900;
    bool enableP2P = true;
    bool enableEnginePatch = true;
    bool vlanBroadcastFanout = false;
    bool mtuClamp1200 = false;
    QString logLevel = "info";
    uint32_t configSeq = 0;
    QJsonObject extraFields;     // preserved unknown keys (e.g. debug_*)
};

struct AppSettings {
    int lastPage = 0;
    QString clientHostInput;
    bool clientVlanSearch = false;
    bool enableP2P = true;
    bool enableEnginePatch = true;
    bool autoInject = false;
    QString autoInjectRole = "host";
    QStringList customProcesses;
    bool mtuClamp1200 = false;
    QString logLevel = "info";
    QStringList recentHosts;
    QString gameDirOverride;
    QString dllDirOverride;
    QString language = "auto";   // "auto" | "en" | "zh_CN"
};

struct PeerSnapshot {
    QString vip;
    int linkType = ICV6_LINK_NONE;
    int state = ICV6_PEER_EMPTY;
    bool isHost = false;
    int family = 0;
    int port = 0;
    int rttMs = -1; // -1 unknown
    uint32_t lastSeenAgoMs = 0;
    uint64_t txPackets = 0;
    uint64_t rxPackets = 0;
    uint64_t txBytes = 0;
    uint64_t rxBytes = 0;
    QString realAddr;
};

struct StateSnapshot {
    uint32_t pid = 0;
    uint32_t dllState = ICV6_DLL_INIT;
    int role = ICV6_ROLE_CLIENT;
    int mode = ICV6_MODE_AUTO;
    int gameKind = ICV6_GAME_UNKNOWN;
    uint32_t flags = 0;
    QString localVip;
    QString hostVip;
    uint32_t patchStatus = 0;
    uint32_t configReloadCount = 0;
    uint32_t configSeq = 0;
    uint32_t hostEpoch = 0;
    int32_t lastWsaError = 0;
    uint64_t startTimeUnixMs = 0;
    uint64_t lastUpdateUnixMs = 0;
    uint64_t txPackets = 0;
    uint64_t rxPackets = 0;
    uint64_t txBytes = 0;
    uint64_t rxBytes = 0;
    uint64_t relayedPackets = 0;
    uint64_t directPackets = 0;
    uint64_t fanoutPackets = 0;
    uint64_t droppedPackets = 0;
    uint32_t dllVersion = 0;
    int hostRttMs = -1;
    int gamePort = 0;
    int lobbyPort = 0;
    QString hostAddress;
    QString logPath;
    QString lastError;
    QVector<PeerSnapshot> peers;
    QStringList logLines;
    bool alive = false;

    bool hasFlag(uint32_t f) const { return (flags & f) != 0; }
    QString versionString() const {
        return QString("%1.%2.%3")
            .arg((dllVersion >> 16) & 0xFFu)
            .arg((dllVersion >> 8) & 0xFFu)
            .arg(dllVersion & 0xFFu);
    }
};

// Game config R/W (atomic write with config_seq auto-increment)
bool readGameConfig(const QString &gameDir, GameConfig &out, QString *errOut = nullptr);
bool writeGameConfig(const QString &gameDir, GameConfig &cfg, QString *errOut = nullptr);

// GUI settings (~/.config/injciv6/linux-gui-settings.json)
QString appSettingsPath();
AppSettings loadAppSettings();
bool saveAppSettings(const AppSettings &s);
void addRecentHost(AppSettings &s, const QString &host);

// Live state mmap reader for <gameDir>/injciv6-state.bin
class StateFileReader {
public:
    StateFileReader() = default;
    ~StateFileReader();

    StateFileReader(const StateFileReader &) = delete;
    StateFileReader &operator=(const StateFileReader &) = delete;

    // Returns true and fills `out` when a valid ICV6State is mapped and read.
    // Returns false when no state file exists (unmodified DLL or not injected).
    bool read(const QString &stateFilePath, StateSnapshot &out, QString *errOut = nullptr);
    void close();

private:
    bool ensureMapped(const QString &path, QString *errOut);

    QString mappedPath_;
    int fd_ = -1;
    void *addr_ = nullptr;
    size_t size_ = 0;
    uint64_t inode_ = 0;
};

// Tail last `maxLines` lines from a UTF-8 log file (caps read to last 256 KB).
QString tailLogFile(const QString &path, int maxLines = 250, QString *errOut = nullptr);

} // namespace icv6_linux
