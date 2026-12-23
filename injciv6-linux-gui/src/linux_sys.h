#pragma once

#include <QMap>
#include <QString>
#include <QStringList>
#include <cstdint>

namespace icv6_linux {

struct Civ6Process {
    uint32_t linuxPid = 0;
    QString exeName;        // e.g. CivilizationVI_DX12.exe
    QString exeLinuxPath;   // full Linux path to .exe
    QString gameDir;        // directory containing the .exe
    bool dllLoaded = false; // detected via /proc/<pid>/maps
    QString winePrefix;
    QString compatDataPath;
    QString steamClientPath;
    QString protonDir;
    QString sniperEntry;    // SteamLinuxRuntime_sniper/_v2-entry-point (for pressure-vessel)
    QString wineLoader;
    QString steamAppId;
    QMap<QString, QString> wineEnv;

    bool valid() const { return linuxPid != 0; }
    QString kindLabel() const;
    QString protonName() const;
};

enum class FirewallBackend {
    None = 0,
    Firewalld,
    Ufw,
};

struct FirewallStatus {
    FirewallBackend backend = FirewallBackend::None;
    bool active = false;
    bool portsOpen = false;
    QString summary;
};

// Default Civ6 Windows executable names (DX12 preferred over DX11)
QStringList defaultGameExes();

// Scan /proc for a running Civ6 Proton/Wine process
Civ6Process findCiv6Process(const QStringList &exeNames);

// Auto-discover installed Civ6 Windows binary directories from Steam libraries
QStringList discoverSteamCiv6Dirs();

// Locate hookdll64.dll and injector64.exe (checks override dir, exe dir, ../bin)
QString locateBinAsset(const QString &filename, const QString &overrideDir = QString());

// Inject or unload hookdll64.dll into running Civ6 via injector64.exe inside its Proton/Wine prefix
bool runProtonInjector(const Civ6Process &proc, const QString &dllDirOverride, bool unload, QString *outLog = nullptr,
                       QString *errOut = nullptr);

// Linux firewall detection & one-click pkexec allow/remove for UDP 62056 & 62900-62999
FirewallStatus checkLinuxFirewall();
bool setLinuxFirewallPorts(bool allow, QString *errOut = nullptr);

// Open path/file with desktop default app (xdg-open)
bool openDesktopPath(const QString &path);

} // namespace icv6_linux
