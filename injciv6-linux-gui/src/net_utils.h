#pragma once

#include <QHostAddress>
#include <QMap>
#include <QString>
#include <QStringList>
#include <QVector>
#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <thread>
#include <vector>

#include "overlay_proto.h"

namespace icv6_linux {

inline constexpr int kGamePort = 62056;
inline constexpr int kLobbyPortFirst = 62900;
inline constexpr int kLobbyPortLast = 62999;

enum class AddrKind {
    Invalid = 0,
    IPv6,
    IPv4Public,
    IPv4LAN,
    IPv4VLAN,
    Domain,
};

QString addrKindName(AddrKind k);

struct HostInput {
    QString raw;
    QString host;
    int port = kGamePort;
    AddrKind kind = AddrKind::Invalid;
    bool fromShare = false;
    QString desc;
    QString warn;

    bool isIPv6() const { return kind == AddrKind::IPv6; }
};

// Share codes (byte-compatible with injciv6-gui/core/netx/sharecode.go)
QString encodeShareCode(const QHostAddress &addr, QString *errOut = nullptr);
bool decodeShareCode(const QString &code, QHostAddress &addrOut, QString *errOut = nullptr);
QString buildInviteText(const QString &addr, const QString &shareCode);

// Smart host/sharecode/invite parser
bool parseHostInput(const QString &raw, HostInput &out, QString *errOut = nullptr);
bool classifyIP(const QHostAddress &addr, AddrKind &kindOut, QString &descOut, QString *errOut = nullptr);
bool isVirtualLanIPv4(const QHostAddress &addr, QString *nameOut = nullptr);

// Local interfaces & diagnostics
struct LocalAddr {
    QHostAddress addr;
    AddrKind kind = AddrKind::Invalid;
    QString iface;
    QString vlanName;
    bool temporary = false;
    bool recommended = false;
    QString note;
    QString displayChoice() const;
};

struct AdapterInfo {
    QString name;
    bool up = false;
    bool isVlan = false;
    QString vlanName;
    QStringList ipv4;
    QStringList ipv6;
};

struct OnlineResult {
    bool ok = false;
    QString publicIP;
    QString source;
    QString err;
};

struct DiagReport {
    OnlineResult ipv6;
    OnlineResult ipv4;
    bool dnsV6 = false;
    bool ipv4Nat = false;
    QStringList localV6;
    QVector<LocalAddr> localAddrs;
    QVector<AdapterInfo> adapters;
    int elapsedMs = 0;
};

QVector<AdapterInfo> listLinuxAdapters();
QVector<LocalAddr> listLocalAddrs(const QString &preferredV6, bool ipv6Online);
OnlineResult checkOnline(bool v6, int timeoutMs = 3000);
DiagReport runNetworkDiagnosis(int timeoutMs = 3000);

// UDP connectivity probe (client side) & temporary responder (host side)
enum class ProbeOutcome {
    OK = 0,
    ConnReset,   // ICMP port unreachable (host reachable, port not listening)
    Timeout,     // No response (firewall/router drop or wrong IP)
    NoRoute,     // No route / no IPv6 on local machine
    ResolveFail, // DNS resolution failed
    LocalError,
};

struct PortProbe {
    int port = 0;
    ProbeOutcome outcome = ProbeOutcome::Timeout;
    int rttMs = -1;
    bool hasResp = false;
    icv6::ProbeResp resp{};
    QString obsAddr;
    QString errMsg;
};

struct ProbeReport {
    QHostAddress target;
    HostInput input;
    QVector<PortProbe> ports;
    ProbeOutcome best = ProbeOutcome::LocalError;
    bool hasBestResp = false;
    icv6::ProbeResp bestResp{};
    QString bestObsAddr;
    int bestRttMs = -1;
    int elapsedMs = 0;
    QString title;
    QString detail;
    int level = 2; // 0=ok, 1=warn, 2=fail
};

ProbeReport probeHost(const HostInput &in, int timeoutMs = 2500);

// Temporary UDP responder on 62056/62900 (IPv4+IPv6) for pre-lobby testing
class ProbeResponder {
public:
    ProbeResponder() = default;
    ~ProbeResponder();

    ProbeResponder(const ProbeResponder &) = delete;
    ProbeResponder &operator=(const ProbeResponder &) = delete;

    bool start(QStringList &listeningOut, QStringList &failedOut, QString *errOut = nullptr);
    void stop();
    bool running() const { return running_.load(); }
    int64_t hits() const { return hits_.load(); }

    void setOnHit(std::function<void(const QString &from)> cb);

private:
    void serveLoop(int fd);

    mutable std::mutex mu_;
    std::vector<int> fds_;
    std::vector<std::thread> threads_;
    std::atomic<bool> running_{false};
    std::atomic<int64_t> hits_{0};
    std::function<void(const QString &)> onHit_;
};

// Error code lookup & log error scanner (WSA + common Windows/POSIX codes)
struct ErrorInfo {
    int code = 0;
    QString name;
    QString meaning;
    QString advice;
};

bool lookupErrorCode(int code, ErrorInfo &out);
QString translateErrorCode(int code);
QMap<int, int> scanLogErrors(const QString &logText);

} // namespace icv6_linux
