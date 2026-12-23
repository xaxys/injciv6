#pragma once

#include <QMainWindow>
#include <QCheckBox>
#include <QComboBox>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QStackedWidget>
#include <QTabWidget>
#include <QTableWidget>
#include <QTimer>

#include <atomic>
#include <chrono>
#include <functional>
#include <set>

#include "config_ipc.h"
#include "linux_sys.h"
#include "net_utils.h"
#include "topo_widget.h"

namespace icv6_linux {

class MainWindow : public QMainWindow {
    Q_OBJECT
public:
    explicit MainWindow(int initialPage = -1, int initialToolsTab = -1, QWidget *parent = nullptr);
    ~MainWindow() override;

signals:
    void languageReloadRequested(const QString &langCode, const QRect &geometry, int page, int toolsTab);

protected:
    void changeEvent(QEvent *ev) override;

private:
    void applyNavStyle();
    QWidget *buildHostPage();
    QWidget *buildClientPage();
    QWidget *buildStatusPage();
    QWidget *buildToolsPage();
    QWidget *buildAboutPage();

    QString effectiveGameDir() const;
    QStringList watchedExeNames() const;
    void setInfoBanner(QLabel *lbl, int level, const QString &text);
    void setStatusBadge(QLabel *lbl, int level, const QString &text, const QString &tip = QString());

    void pollGameState();
    void updateAllPagesState();
    void refreshNetworkAsync();
    void refreshFirewallAsync();
    void onNetworkReport(const DiagReport &rep);
    void onFirewallStatus(const FirewallStatus &fw);

    void syncOptionCheckboxes();
    void onOptionsEdited(const QString &sourceRole);

    // Host actions
    const LocalAddr *selectedHostAddr() const;
    void onHostCopyAddr();
    void onHostCopyShareCode();
    void onHostCopyInvite();
    void onHostToggleResponder();
    void onHostApplyOrInject();

    // Client actions
    void onClientModeChanged();
    void onClientAddrChanged();
    void updateClientParseLabel();
    void onClientPaste();
    void onClientProbe();
    void onClientApplyOrInject();

    // Shared inject/config/unload/firewall operations
    void runApplyConfigAsync(const std::function<void(GameConfig &)> &patch, bool allowInject, QLabel *infoTarget,
                             const QString &recentHost = QString());
    void onUnloadClicked(QLabel *infoTarget);
    void onToggleFirewall(QLabel *infoTarget);

    // Tools actions
    void reloadLogView();
    void onErrorCodeLookup();
    void refreshAssetBadges();
    void onBrowseGameDir();
    void onBrowseDllDir();
    void onSaveSettingsTab();

    // Navigation
    QListWidget *navList_ = nullptr;
    QStackedWidget *pages_ = nullptr;

    // Host page widgets
    QComboBox *hostAddrCombo_ = nullptr;
    QPushButton *hostRefreshBtn_ = nullptr;
    QLabel *hostNetLbl_ = nullptr;
    QLabel *hostGameLbl_ = nullptr;
    QLabel *hostInjLbl_ = nullptr;
    QLabel *hostFwLbl_ = nullptr;
    QPushButton *hostFwBtn_ = nullptr;
    QPushButton *hostRespBtn_ = nullptr;
    QCheckBox *hostP2pCB_ = nullptr;
    QCheckBox *hostPatchCB_ = nullptr;
    QCheckBox *hostAutoCB_ = nullptr;
    QPushButton *hostApplyBtn_ = nullptr;
    QPushButton *hostUnloadBtn_ = nullptr;
    QLabel *hostInfoLbl_ = nullptr;

    // Client page widgets
    QCheckBox *clientVlanCB_ = nullptr;
    QLineEdit *clientAddrEdit_ = nullptr;
    QPushButton *clientPasteBtn_ = nullptr;
    QPushButton *clientProbeBtn_ = nullptr;
    QLabel *clientParseLbl_ = nullptr;
    QLabel *clientNetLbl_ = nullptr;
    QLabel *clientGameLbl_ = nullptr;
    QLabel *clientInjLbl_ = nullptr;
    QCheckBox *clientP2pCB_ = nullptr;
    QCheckBox *clientPatchCB_ = nullptr;
    QCheckBox *clientAutoCB_ = nullptr;
    QPushButton *clientApplyBtn_ = nullptr;
    QPushButton *clientUnloadBtn_ = nullptr;
    QLabel *clientInfoLbl_ = nullptr;

    // Status page widgets
    QLabel *stRoleLbl_ = nullptr;
    QLabel *stLocalVipLbl_ = nullptr;
    QLabel *stHostVipLbl_ = nullptr;
    QLabel *stPatchLbl_ = nullptr;
    QLabel *stModeLbl_ = nullptr;
    QLabel *stTrafficLbl_ = nullptr;
    QLabel *stRelayLbl_ = nullptr;
    QLabel *stErrLbl_ = nullptr;
    QTableWidget *peerTable_ = nullptr;
    TopoWidget *topoWidget_ = nullptr;
    QLabel *stSummaryLbl_ = nullptr;

    // Tools page widgets
    QPushButton *toolsDiagBtn_ = nullptr;
    QPushButton *toolsFwBtn_ = nullptr;
    QLabel *toolsV6Lbl_ = nullptr;
    QLabel *toolsV4Lbl_ = nullptr;
    QLabel *toolsDnsLbl_ = nullptr;
    QLabel *toolsVlanLbl_ = nullptr;
    QLabel *toolsFwLbl_ = nullptr;
    QPlainTextEdit *diagDetailEdit_ = nullptr;

    QLineEdit *errCodeEdit_ = nullptr;
    QLabel *errCodeResultLbl_ = nullptr;
    QPlainTextEdit *logViewEdit_ = nullptr;
    QLabel *logScanLbl_ = nullptr;

    QLineEdit *gameDirEdit_ = nullptr;
    QLineEdit *dllDirEdit_ = nullptr;
    QLabel *assetStatusLbl_ = nullptr;
    QLineEdit *customProcEdit_ = nullptr;
    QCheckBox *mtuCB_ = nullptr;
    QComboBox *logLevelCombo_ = nullptr;
    QComboBox *langCombo_ = nullptr;
    QTabWidget *toolsTabs_ = nullptr;
    QLabel *toolsInfoLbl_ = nullptr;

    // Runtime state
    AppSettings settings_;
    Civ6Process proc_;
    bool hasSnap_ = false;
    StateSnapshot snap_;
    QString snapErr_;
    StateFileReader stateReader_;
    QStringList discoveredGameDirs_;

    bool hasDiag_ = false;
    DiagReport diag_;
    QVector<LocalAddr> hostAddrs_;
    FirewallStatus fw_;

    bool hasParsedClient_ = false;
    HostInput parsedClient_;
    QString parseClientErr_;
    QString probedHost_;
    QString probeSummaryText_;
    QString probeSummaryTip_;
    int probeSummaryLevel_ = -1;

    ProbeResponder responder_;
    QTimer *pollTimer_ = nullptr;
    QTimer *respTimer_ = nullptr;
    std::chrono::steady_clock::time_point respDeadline_{};

    std::atomic<bool> opBusy_{false};
    QString busyLabel_;
    std::atomic<bool> diagBusy_{false};
    std::atomic<bool> probeBusy_{false};
    bool syncingChecks_ = false;

    QMap<uint32_t, std::chrono::steady_clock::time_point> firstSeen_;
    std::set<uint32_t> autoTried_;
};

} // namespace icv6_linux
