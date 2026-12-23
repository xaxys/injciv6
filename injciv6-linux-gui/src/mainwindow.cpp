#include "mainwindow.h"

#include <QApplication>
#include <QClipboard>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QFontDatabase>
#include <QFrame>
#include <QGridLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QMessageBox>
#include <QPointer>
#include <QStyle>
#include <QTabWidget>
#include <QTime>
#include <QVBoxLayout>

#include <thread>

namespace icv6_linux {

namespace {

enum StatusLevel { LvNeutral = 0, LvOk = 1, LvWarn = 2, LvBad = 3, LvBusy = 4 };

QString badgeStyle(int lv) {
    switch (lv) {
    case LvOk:   return "color: #2ea043; font-weight: 600;";
    case LvWarn: return "color: #d29922; font-weight: 600;";
    case LvBad:  return "color: #f85149; font-weight: 600;";
    case LvBusy: return "color: #58a6ff; font-weight: 600;";
    default:     return "font-weight: 500;";
    }
}

QString humanBytes(uint64_t n) {
    if (n >= (1ULL << 30)) return QString::number(double(n) / double(1ULL << 30), 'f', 1) + "G";
    if (n >= (1ULL << 20)) return QString::number(double(n) / double(1ULL << 20), 'f', 1) + "M";
    if (n >= (1ULL << 10)) return QString::number(double(n) / double(1ULL << 10), 'f', 1) + "K";
    return QString::number(n) + "B";
}

QString linkTypeName(int t) {
    switch (t) {
    case ICV6_LINK_P2P:         return "P2P Direct";
    case ICV6_LINK_RELAY:       return "Host Relay";
    case ICV6_LINK_HOST_DIRECT: return "Direct Host";
    case ICV6_LINK_NATIVE:      return "Native LAN";
    default:                    return "-";
    }
}

QString peerStateText(int s) {
    switch (s) {
    case ICV6_PEER_CONNECTING: return "Connecting";
    case ICV6_PEER_CONNECTED:  return "Online";
    case ICV6_PEER_TIMEOUT:    return "Timeout";
    default:                   return "-";
    }
}

QString modeNameShort(int m) {
    switch (m) {
    case ICV6_MODE_IPV6:           return "IPv6";
    case ICV6_MODE_IPV4:           return "IPv4";
    case ICV6_MODE_VLAN_BROADCAST: return "VLAN Bcast";
    default:                       return "Auto";
    }
}

QPair<int, QString> patchSummary(uint32_t ps) {
    if (ps & ICV6_PATCH_DISABLED) return {LvNeutral, "Disabled"};
    if (ps & ICV6_PATCH_NOT_CIV6) return {LvNeutral, "Skipped"};
    if (ps & ICV6_PATCH_ERROR)    return {LvBad, "Error"};
    int ok = 0;
    if (ps & ICV6_PATCH_NETINTRO_APPLIED) ok++;
    if (ps & ICV6_PATCH_ENET_APPLIED) ok++;
    if (ok == 2) return {LvOk, "2/2 Applied"};
    if (ok == 1) return {LvWarn, "1/2 Applied"};
    return {LvNeutral, "No Match"};
}

QFrame *makeHLine() {
    auto *f = new QFrame;
    f->setFrameShape(QFrame::HLine);
    f->setFrameShadow(QFrame::Sunken);
    return f;
}

} // namespace

MainWindow::MainWindow(QWidget *parent) : QMainWindow(parent) {
    settings_ = loadAppSettings();
    discoveredGameDirs_ = discoverSteamCiv6Dirs();

    setWindowTitle("injciv6 — Linux Native");
    resize(820, 480);
    setMinimumSize(720, 420);

    auto *central = new QWidget(this);
    auto *rootLay = new QHBoxLayout(central);
    rootLay->setContentsMargins(0, 0, 0, 0);
    rootLay->setSpacing(0);

    navList_ = new QListWidget(central);
    navList_->setFixedWidth(138);
    navList_->setIconSize(QSize(20, 20));
    navList_->setSpacing(2);
    navList_->setFrameShape(QFrame::NoFrame);
    navList_->setStyleSheet("QListWidget { border-right: 1px solid palette(mid); padding: 6px 4px; }"
                            "QListWidget::item { padding: 8px 10px; border-radius: 5px; }");

    auto addNav = [&](const QString &label, QStyle::StandardPixmap icon) {
        auto *item = new QListWidgetItem(style()->standardIcon(icon), label, navList_);
        navList_->addItem(item);
    };
    addNav("Host", QStyle::SP_ComputerIcon);
    addNav("Client", QStyle::SP_DriveNetIcon);
    addNav("Status", QStyle::SP_FileDialogDetailedView);
    addNav("Tools", QStyle::SP_FileDialogListView);
    addNav("About", QStyle::SP_MessageBoxInformation);

    pages_ = new QStackedWidget(central);
    pages_->addWidget(buildHostPage());
    pages_->addWidget(buildClientPage());
    pages_->addWidget(buildStatusPage());
    pages_->addWidget(buildToolsPage());
    pages_->addWidget(buildAboutPage());

    rootLay->addWidget(navList_);
    rootLay->addWidget(pages_, 1);
    setCentralWidget(central);

    connect(navList_, &QListWidget::currentRowChanged, this, [this](int row) {
        if (row < 0 || row >= pages_->count()) return;
        pages_->setCurrentIndex(row);
        if (row == 3) {
            reloadLogView();
            refreshAssetBadges();
        }
        if (row <= 1) {
            settings_.lastPage = row;
            saveAppSettings(settings_);
        }
    });

    int startPage = (settings_.lastPage >= 0 && settings_.lastPage <= 1) ? settings_.lastPage : 0;
    navList_->setCurrentRow(startPage);

    syncOptionCheckboxes();
    onClientModeChanged();
    onClientAddrChanged();
    refreshAssetBadges();

    pollTimer_ = new QTimer(this);
    pollTimer_->setInterval(1000);
    connect(pollTimer_, &QTimer::timeout, this, &MainWindow::pollGameState);
    pollTimer_->start();

    respTimer_ = new QTimer(this);
    respTimer_->setInterval(1000);
    connect(respTimer_, &QTimer::timeout, this, [this]() {
        if (!responder_.running()) {
            respTimer_->stop();
            hostRespBtn_->setText("Probe");
            return;
        }
        auto now = std::chrono::steady_clock::now();
        if (now >= respDeadline_) {
            responder_.stop();
            respTimer_->stop();
            hostRespBtn_->setText("Probe");
            setInfoBanner(hostInfoLbl_, LvNeutral, "Probe responder stopped automatically after 120s.");
        }
    });

    pollGameState();
    refreshNetworkAsync();
    refreshFirewallAsync();
}

MainWindow::~MainWindow() {
    responder_.stop();
    stateReader_.close();
}

QWidget *MainWindow::buildHostPage() {
    auto *w = new QWidget;
    auto *lay = new QVBoxLayout(w);
    lay->setContentsMargins(16, 14, 16, 12);
    lay->setSpacing(10);

    auto *addrLbl = new QLabel("Local Address (share with friends):");
    lay->addWidget(addrLbl);

    auto *addrRow = new QHBoxLayout;
    hostAddrCombo_ = new QComboBox;
    hostAddrCombo_->addItem("Detecting network interfaces...");
    auto *copyBtn = new QPushButton("Copy IP");
    auto *codeBtn = new QPushButton("Share Code");
    codeBtn->setToolTip("Copy compact ICV6-... share code (compatible with Windows & Linux injciv6)");
    auto *invBtn = new QPushButton("Invite");
    invBtn->setToolTip("Copy full invite message with address + share code");
    hostRefreshBtn_ = new QPushButton("Refresh");
    addrRow->addWidget(hostAddrCombo_, 1);
    addrRow->addWidget(copyBtn);
    addrRow->addWidget(codeBtn);
    addrRow->addWidget(invBtn);
    addrRow->addWidget(hostRefreshBtn_);
    lay->addLayout(addrRow);
    lay->addWidget(makeHLine());

    auto *midRow = new QHBoxLayout;
    midRow->setSpacing(16);

    auto *statusGrid = new QGridLayout;
    statusGrid->setHorizontalSpacing(10);
    statusGrid->setVerticalSpacing(8);

    hostNetLbl_ = new QLabel("Checking...");
    hostGameLbl_ = new QLabel("Not running");
    hostInjLbl_ = new QLabel("Not injected");
    hostFwLbl_ = new QLabel("Checking...");

    statusGrid->addWidget(new QLabel("Network:"), 0, 0);
    statusGrid->addWidget(hostNetLbl_, 0, 1, 1, 2);
    statusGrid->addWidget(new QLabel("Game:"), 1, 0);
    statusGrid->addWidget(hostGameLbl_, 1, 1, 1, 2);
    statusGrid->addWidget(new QLabel("DLL:"), 2, 0);
    statusGrid->addWidget(hostInjLbl_, 2, 1, 1, 2);

    auto *fwRow = new QHBoxLayout;
    fwRow->setSpacing(6);
    hostFwBtn_ = new QPushButton("Allow");
    hostFwBtn_->setToolTip("Open UDP 62056 and 62900-62999 in Linux firewall (firewalld/ufw via pkexec)");
    hostRespBtn_ = new QPushButton("Probe");
    hostRespBtn_->setToolTip("Temporarily answer client 'Test Connection' probes before opening a Civ6 lobby (120s)");
    fwRow->addWidget(hostFwLbl_);
    fwRow->addWidget(hostFwBtn_);
    fwRow->addWidget(hostRespBtn_);
    fwRow->addStretch();

    statusGrid->addWidget(new QLabel("Firewall:"), 3, 0);
    statusGrid->addLayout(fwRow, 3, 1, 1, 2);

    auto *optRow = new QHBoxLayout;
    hostP2pCB_ = new QCheckBox("P2P Direct");
    hostP2pCB_->setToolTip("Allow client-to-client hole punching with automatic host relay fallback");
    hostPatchCB_ = new QCheckBox("Engine Patch");
    hostPatchCB_->setToolTip("Fix Civ6 4+ player 'Retrieving host info' hang & ENet disconnect freeze");
    hostAutoCB_ = new QCheckBox("Auto-Inject");
    hostAutoCB_->setToolTip("Automatically apply/inject in Host mode when Civ6 starts");
    optRow->addWidget(hostP2pCB_);
    optRow->addWidget(hostPatchCB_);
    optRow->addWidget(hostAutoCB_);
    optRow->addStretch();
    statusGrid->addLayout(optRow, 4, 0, 1, 3);
    statusGrid->setColumnStretch(1, 1);

    auto *btnCol = new QVBoxLayout;
    hostApplyBtn_ = new QPushButton("Inject / Apply\n(Host Mode)");
    hostApplyBtn_->setMinimumSize(175, 72);
    QFont bf = hostApplyBtn_->font();
    bf.setBold(true);
    bf.setPointSize(bf.pointSize() + 1);
    hostApplyBtn_->setFont(bf);

    hostUnloadBtn_ = new QPushButton("Unload DLL");
    hostUnloadBtn_->setMinimumHeight(30);
    hostUnloadBtn_->setEnabled(false);
    hostUnloadBtn_->setToolTip("Return to Civ6 main menu before unloading hookdll64.dll");

    btnCol->addWidget(hostApplyBtn_);
    btnCol->addWidget(hostUnloadBtn_);
    btnCol->addStretch();

    midRow->addLayout(statusGrid, 1);
    midRow->addLayout(btnCol);
    lay->addLayout(midRow);

    lay->addStretch();
    lay->addWidget(makeHLine());
    hostInfoLbl_ = new QLabel("Ready. Start Civ6 via Steam Proton, then click Inject / Apply.");
    hostInfoLbl_->setWordWrap(true);
    lay->addWidget(hostInfoLbl_);

    connect(copyBtn, &QPushButton::clicked, this, &MainWindow::onHostCopyAddr);
    connect(codeBtn, &QPushButton::clicked, this, &MainWindow::onHostCopyShareCode);
    connect(invBtn, &QPushButton::clicked, this, &MainWindow::onHostCopyInvite);
    connect(hostRefreshBtn_, &QPushButton::clicked, this, [this]() {
        refreshNetworkAsync();
        refreshFirewallAsync();
    });
    connect(hostFwBtn_, &QPushButton::clicked, this, [this]() { onToggleFirewall(hostInfoLbl_); });
    connect(hostRespBtn_, &QPushButton::clicked, this, &MainWindow::onHostToggleResponder);
    connect(hostApplyBtn_, &QPushButton::clicked, this, &MainWindow::onHostApplyOrInject);
    connect(hostUnloadBtn_, &QPushButton::clicked, this, [this]() { onUnloadClicked(hostInfoLbl_); });

    auto wireOpt = [this](QCheckBox *cb) {
        connect(cb, &QCheckBox::toggled, this, [this]() { onOptionsEdited("host"); });
    };
    wireOpt(hostP2pCB_);
    wireOpt(hostPatchCB_);
    wireOpt(hostAutoCB_);

    return w;
}

QWidget *MainWindow::buildClientPage() {
    auto *w = new QWidget;
    auto *lay = new QVBoxLayout(w);
    lay->setContentsMargins(16, 14, 16, 12);
    lay->setSpacing(10);

    auto *topRow = new QHBoxLayout;
    topRow->addWidget(new QLabel("Host Address / Share Code / Invite:"));
    topRow->addStretch();
    clientVlanCB_ = new QCheckBox("VLAN Auto-Search (Broadcast Fanout)");
    clientVlanCB_->setChecked(settings_.clientVlanSearch);
    clientVlanCB_->setToolTip("Fan out LAN broadcast to all VLAN interfaces (ZeroTier/OpenVPN/n2n). Tailscale requires direct IP.");
    topRow->addWidget(clientVlanCB_);
    lay->addLayout(topRow);

    auto *inputRow = new QHBoxLayout;
    clientAddrEdit_ = new QLineEdit(settings_.clientHostInput);
    clientAddrEdit_->setPlaceholderText("Paste IPv6, IPv4, domain, ICV6-... share code, or invite text");
    clientPasteBtn_ = new QPushButton("Paste");
    clientProbeBtn_ = new QPushButton("Test Connection");
    clientProbeBtn_->setToolTip("Send UDP probe to host ports 62056 & 62900");
    inputRow->addWidget(clientAddrEdit_, 1);
    inputRow->addWidget(clientPasteBtn_);
    inputRow->addWidget(clientProbeBtn_);
    lay->addLayout(inputRow);

    clientParseLbl_ = new QLabel(" ");
    clientParseLbl_->setWordWrap(true);
    lay->addWidget(clientParseLbl_);
    lay->addWidget(makeHLine());

    auto *midRow = new QHBoxLayout;
    midRow->setSpacing(16);

    auto *statusGrid = new QGridLayout;
    statusGrid->setHorizontalSpacing(10);
    statusGrid->setVerticalSpacing(8);

    clientNetLbl_ = new QLabel("Checking...");
    clientGameLbl_ = new QLabel("Not running");
    clientInjLbl_ = new QLabel("Not injected");

    statusGrid->addWidget(new QLabel("Network:"), 0, 0);
    statusGrid->addWidget(clientNetLbl_, 0, 1);
    statusGrid->addWidget(new QLabel("Game:"), 1, 0);
    statusGrid->addWidget(clientGameLbl_, 1, 1);
    statusGrid->addWidget(new QLabel("DLL:"), 2, 0);
    statusGrid->addWidget(clientInjLbl_, 2, 1);

    auto *optRow = new QHBoxLayout;
    clientP2pCB_ = new QCheckBox("P2P Direct");
    clientPatchCB_ = new QCheckBox("Engine Patch");
    clientAutoCB_ = new QCheckBox("Auto-Inject");
    optRow->addWidget(clientP2pCB_);
    optRow->addWidget(clientPatchCB_);
    optRow->addWidget(clientAutoCB_);
    optRow->addStretch();
    statusGrid->addLayout(optRow, 3, 0, 1, 2);
    statusGrid->setColumnStretch(1, 1);

    auto *btnCol = new QVBoxLayout;
    clientApplyBtn_ = new QPushButton("Inject / Apply\n(Client Mode)");
    clientApplyBtn_->setMinimumSize(175, 72);
    QFont bf = clientApplyBtn_->font();
    bf.setBold(true);
    bf.setPointSize(bf.pointSize() + 1);
    clientApplyBtn_->setFont(bf);

    clientUnloadBtn_ = new QPushButton("Unload DLL");
    clientUnloadBtn_->setMinimumHeight(30);
    clientUnloadBtn_->setEnabled(false);

    btnCol->addWidget(clientApplyBtn_);
    btnCol->addWidget(clientUnloadBtn_);
    btnCol->addStretch();

    midRow->addLayout(statusGrid, 1);
    midRow->addLayout(btnCol);
    lay->addLayout(midRow);

    lay->addStretch();
    lay->addWidget(makeHLine());
    clientInfoLbl_ = new QLabel("Enter host address or share code, test connection, then inject/apply.");
    clientInfoLbl_->setWordWrap(true);
    lay->addWidget(clientInfoLbl_);

    connect(clientVlanCB_, &QCheckBox::toggled, this, &MainWindow::onClientModeChanged);
    connect(clientAddrEdit_, &QLineEdit::textChanged, this, &MainWindow::onClientAddrChanged);
    connect(clientPasteBtn_, &QPushButton::clicked, this, &MainWindow::onClientPaste);
    connect(clientProbeBtn_, &QPushButton::clicked, this, &MainWindow::onClientProbe);
    connect(clientApplyBtn_, &QPushButton::clicked, this, &MainWindow::onClientApplyOrInject);
    connect(clientUnloadBtn_, &QPushButton::clicked, this, [this]() { onUnloadClicked(clientInfoLbl_); });

    auto wireOpt = [this](QCheckBox *cb) {
        connect(cb, &QCheckBox::toggled, this, [this]() { onOptionsEdited("client"); });
    };
    wireOpt(clientP2pCB_);
    wireOpt(clientPatchCB_);
    wireOpt(clientAutoCB_);

    return w;
}

QWidget *MainWindow::buildStatusPage() {
    auto *w = new QWidget;
    auto *lay = new QVBoxLayout(w);
    lay->setContentsMargins(16, 14, 16, 12);
    lay->setSpacing(10);

    auto *grid = new QGridLayout;
    grid->setHorizontalSpacing(14);
    grid->setVerticalSpacing(6);

    auto addField = [&](int row, int col, const QString &k, QLabel *&outVal) {
        auto *hl = new QHBoxLayout;
        hl->setSpacing(4);
        hl->addWidget(new QLabel(k));
        outVal = new QLabel("-");
        hl->addWidget(outVal, 1);
        grid->addLayout(hl, row, col);
    };
    addField(0, 0, "Role:", stRoleLbl_);
    addField(0, 1, "Local VIP:", stLocalVipLbl_);
    addField(0, 2, "Host VIP:", stHostVipLbl_);
    addField(0, 3, "Patch:", stPatchLbl_);
    addField(1, 0, "Mode:", stModeLbl_);
    addField(1, 1, "Traffic:", stTrafficLbl_);
    addField(1, 2, "Direct/Relay:", stRelayLbl_);
    addField(1, 3, "Errors:", stErrLbl_);
    lay->addLayout(grid);
    lay->addWidget(makeHLine());

    auto *midRow = new QHBoxLayout;
    peerTable_ = new QTableWidget(0, 7);
    peerTable_->setHorizontalHeaderLabels({"Role", "Virtual IP", "Real Address", "Link", "State", "RTT", "Tx/Rx"});
    peerTable_->verticalHeader()->setVisible(false);
    peerTable_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    peerTable_->setSelectionBehavior(QAbstractItemView::SelectRows);
    peerTable_->setAlternatingRowColors(true);
    peerTable_->horizontalHeader()->setStretchLastSection(true);
    peerTable_->horizontalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents);

    topoWidget_ = new TopoWidget;

    midRow->addWidget(peerTable_, 1);
    midRow->addWidget(topoWidget_);
    lay->addLayout(midRow, 1);

    lay->addWidget(makeHLine());
    stSummaryLbl_ = new QLabel("Civ6 not running");
    stSummaryLbl_->setWordWrap(true);
    lay->addWidget(stSummaryLbl_);

    return w;
}

QWidget *MainWindow::buildToolsPage() {
    auto *w = new QWidget;
    auto *lay = new QVBoxLayout(w);
    lay->setContentsMargins(14, 12, 14, 10);
    lay->setSpacing(8);

    auto *tabs = new QTabWidget;

    // --- Tab 1: Network & Files ---
    auto *netTab = new QWidget;
    auto *netLay = new QVBoxLayout(netTab);
    auto *btnRow = new QHBoxLayout;
    toolsDiagBtn_ = new QPushButton("Run Diagnostics");
    toolsFwBtn_ = new QPushButton("Allow Firewall");
    auto *openCfgBtn = new QPushButton("Open Config");
    auto *openLogBtn = new QPushButton("Open Log");
    auto *openDirBtn = new QPushButton("Game Folder");
    btnRow->addWidget(toolsDiagBtn_);
    btnRow->addWidget(toolsFwBtn_);
    btnRow->addWidget(openCfgBtn);
    btnRow->addWidget(openLogBtn);
    btnRow->addWidget(openDirBtn);
    btnRow->addStretch();
    netLay->addLayout(btnRow);

    auto *badgeGrid = new QGridLayout;
    toolsV6Lbl_ = new QLabel("Checking...");
    toolsV4Lbl_ = new QLabel("Checking...");
    toolsDnsLbl_ = new QLabel("Checking...");
    toolsVlanLbl_ = new QLabel("Checking...");
    toolsFwLbl_ = new QLabel("Checking...");
    badgeGrid->addWidget(new QLabel("IPv6:"), 0, 0);     badgeGrid->addWidget(toolsV6Lbl_, 0, 1);
    badgeGrid->addWidget(new QLabel("IPv4:"), 0, 2);     badgeGrid->addWidget(toolsV4Lbl_, 0, 3);
    badgeGrid->addWidget(new QLabel("DNSv6:"), 0, 4);    badgeGrid->addWidget(toolsDnsLbl_, 0, 5);
    badgeGrid->addWidget(new QLabel("VLAN:"), 1, 0);     badgeGrid->addWidget(toolsVlanLbl_, 1, 1, 1, 2);
    badgeGrid->addWidget(new QLabel("Firewall:"), 1, 3); badgeGrid->addWidget(toolsFwLbl_, 1, 4, 1, 2);
    netLay->addLayout(badgeGrid);

    diagDetailEdit_ = new QPlainTextEdit;
    diagDetailEdit_->setReadOnly(true);
    diagDetailEdit_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    netLay->addWidget(diagDetailEdit_, 1);
    tabs->addTab(netTab, "Network & Files");

    // --- Tab 2: Logs & Errors ---
    auto *logTab = new QWidget;
    auto *logLay = new QVBoxLayout(logTab);
    auto *logRow = new QHBoxLayout;
    auto *refLogBtn = new QPushButton("Refresh");
    auto *copyLogBtn = new QPushButton("Copy");
    errCodeEdit_ = new QLineEdit;
    errCodeEdit_->setMaximumWidth(84);
    errCodeEdit_->setPlaceholderText("e.g. 10054");
    errCodeResultLbl_ = new QLabel("Enter WSA/Windows error code to look up");
    logRow->addWidget(refLogBtn);
    logRow->addWidget(copyLogBtn);
    logRow->addWidget(new QLabel("Code:"));
    logRow->addWidget(errCodeEdit_);
    logRow->addWidget(errCodeResultLbl_, 1);
    logLay->addLayout(logRow);

    logViewEdit_ = new QPlainTextEdit;
    logViewEdit_->setReadOnly(true);
    logViewEdit_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    logLay->addWidget(logViewEdit_, 1);

    logScanLbl_ = new QLabel("No log loaded yet.");
    logLay->addWidget(logScanLbl_);
    tabs->addTab(logTab, "Logs");

    // --- Tab 3: Settings & Proton ---
    auto *setTab = new QWidget;
    auto *setLay = new QVBoxLayout(setTab);
    auto *form = new QGridLayout;

    gameDirEdit_ = new QLineEdit(settings_.gameDirOverride);
    gameDirEdit_->setPlaceholderText(discoveredGameDirs_.isEmpty()
                                         ? "Auto-detected when Civ6 runs (or browse Win64Steam)"
                                         : ("Auto: " + discoveredGameDirs_.first()));
    auto *browseGameBtn = new QPushButton("Browse...");

    dllDirEdit_ = new QLineEdit(settings_.dllDirOverride);
    dllDirEdit_->setPlaceholderText("Default: ./bin (next to executable)");
    auto *browseDllBtn = new QPushButton("Browse...");

    customProcEdit_ = new QLineEdit(settings_.customProcesses.join(", "));
    customProcEdit_->setPlaceholderText("Leave empty for CivilizationVI_DX12.exe, CivilizationVI.exe");

    form->addWidget(new QLabel("Civ6 Binaries Dir:"), 0, 0);
    form->addWidget(gameDirEdit_, 0, 1);
    form->addWidget(browseGameBtn, 0, 2);

    form->addWidget(new QLabel("DLL/Injector Dir:"), 1, 0);
    form->addWidget(dllDirEdit_, 1, 1);
    form->addWidget(browseDllBtn, 1, 2);

    form->addWidget(new QLabel("Custom Exes:"), 2, 0);
    form->addWidget(customProcEdit_, 2, 1, 1, 2);
    setLay->addLayout(form);

    assetStatusLbl_ = new QLabel;
    assetStatusLbl_->setWordWrap(true);
    setLay->addWidget(assetStatusLbl_);

    auto *advRow = new QHBoxLayout;
    mtuCB_ = new QCheckBox("MTU 1200 Clamp (small packets for mobile hotspots/tunnels)");
    mtuCB_->setChecked(settings_.mtuClamp1200);
    logLevelCombo_ = new QComboBox;
    logLevelCombo_->addItems({"off", "error", "info", "debug"});
    int lvIdx = logLevelCombo_->findText(settings_.logLevel);
    logLevelCombo_->setCurrentIndex(lvIdx >= 0 ? lvIdx : 2);
    auto *saveSetBtn = new QPushButton("Save Settings");
    advRow->addWidget(mtuCB_);
    advRow->addStretch();
    advRow->addWidget(new QLabel("Log Level:"));
    advRow->addWidget(logLevelCombo_);
    advRow->addWidget(saveSetBtn);
    setLay->addLayout(advRow);

    auto *tips = new QPlainTextEdit;
    tips->setReadOnly(true);
    tips->setPlainText(
        "Linux / Steam Proton Notes:\n"
        "1. Run the Windows version of Civ6 via Steam Play (Proton) so multiplayer matches Windows peers and engine patches apply.\n"
        "2. Build Windows binaries on Linux with: sudo dnf install mingw64-gcc-c++ && make core (produces bin/hookdll64.dll and bin/injector64.exe).\n"
        "3. Config changes (injciv6-config.json) hot-reload automatically inside hookdll64.dll within 500 ms -- no restart needed.\n"
        "4. Live peer telemetry & topology use <game_dir>/injciv6-state.bin (automatically enabled by our Wine/Proton bridge in hookdll64.dll).\n"
        "5. For IPv6 hosting, allow UDP 62056 & 62900-62999 in firewalld AND check your router's inbound IPv6 firewall.");
    setLay->addWidget(tips, 1);
    tabs->addTab(setTab, "Settings & Proton");

    lay->addWidget(tabs, 1);
    toolsInfoLbl_ = new QLabel("Ready.");
    lay->addWidget(toolsInfoLbl_);

    connect(toolsDiagBtn_, &QPushButton::clicked, this, [this]() {
        refreshNetworkAsync();
        refreshFirewallAsync();
    });
    connect(toolsFwBtn_, &QPushButton::clicked, this, [this]() { onToggleFirewall(toolsInfoLbl_); });
    connect(openCfgBtn, &QPushButton::clicked, this, [this]() {
        QString d = effectiveGameDir();
        if (d.isEmpty()) { setInfoBanner(toolsInfoLbl_, LvWarn, "Game directory unknown. Start Civ6 or set it in Settings."); return; }
        QString p = QDir(d).filePath(kConfigFileName);
        if (!QFileInfo::exists(p)) { setInfoBanner(toolsInfoLbl_, LvWarn, "injciv6-config.json does not exist yet."); return; }
        openDesktopPath(p);
    });
    connect(openLogBtn, &QPushButton::clicked, this, [this]() {
        QString d = effectiveGameDir();
        if (d.isEmpty()) { setInfoBanner(toolsInfoLbl_, LvWarn, "Game directory unknown."); return; }
        QString p = QDir(d).filePath(kLogFileName);
        if (!QFileInfo::exists(p)) { setInfoBanner(toolsInfoLbl_, LvWarn, "injciv6-log.txt does not exist yet."); return; }
        openDesktopPath(p);
    });
    connect(openDirBtn, &QPushButton::clicked, this, [this]() {
        QString d = effectiveGameDir();
        if (d.isEmpty()) { setInfoBanner(toolsInfoLbl_, LvWarn, "Game directory unknown."); return; }
        openDesktopPath(d);
    });
    connect(refLogBtn, &QPushButton::clicked, this, &MainWindow::reloadLogView);
    connect(copyLogBtn, &QPushButton::clicked, this, [this]() {
        QString t = logViewEdit_->toPlainText();
        if (t.trimmed().isEmpty()) { setInfoBanner(toolsInfoLbl_, LvWarn, "No log text to copy."); return; }
        QApplication::clipboard()->setText(t);
        setInfoBanner(toolsInfoLbl_, LvOk, "Copied log to clipboard.");
    });
    connect(errCodeEdit_, &QLineEdit::textChanged, this, &MainWindow::onErrorCodeLookup);
    connect(browseGameBtn, &QPushButton::clicked, this, &MainWindow::onBrowseGameDir);
    connect(browseDllBtn, &QPushButton::clicked, this, &MainWindow::onBrowseDllDir);
    connect(saveSetBtn, &QPushButton::clicked, this, &MainWindow::onSaveSettingsTab);

    return w;
}

QWidget *MainWindow::buildAboutPage() {
    auto *w = new QWidget;
    auto *lay = new QVBoxLayout(w);
    lay->setContentsMargins(20, 20, 20, 16);
    lay->setSpacing(10);

    auto *title = new QLabel("injciv6 — Native Linux Qt6 Frontend (v0.4.0)");
    QFont tf = title->font();
    tf.setBold(true);
    tf.setPointSize(tf.pointSize() + 3);
    title->setFont(tf);
    lay->addWidget(title);

    auto *desc = new QLabel(
        "Direct IPv4/IPv6 LAN discovery, Host-Master virtual overlay (169.254.254.0/24), "
        "P2P hole punching with host relay fallback, and Civ6 multiplayer engine bugfixes — "
        "controlled from a native Linux Wayland/KDE Qt6 GUI for Civ6 running under Steam Proton.\n\n"
        "• Wire protocol: ICV6 v2 (100% cross-play compatible with Windows injciv6 v0.4.0)\n"
        "• Share codes: ICV6-XXXX-... Crockford Base32 + CRC8 (compatible with Windows GUI)\n"
        "• Zero conflict: Windows injciv6-gui, hookdll, and injector remain intact.");
    desc->setWordWrap(true);
    lay->addWidget(desc);
    lay->addStretch();
    return w;
}

QString MainWindow::effectiveGameDir() const {
    if (proc_.valid() && !proc_.gameDir.isEmpty()) return proc_.gameDir;
    if (!settings_.gameDirOverride.isEmpty()) return settings_.gameDirOverride;
    if (!discoveredGameDirs_.isEmpty()) return discoveredGameDirs_.first();
    return QString();
}

QStringList MainWindow::watchedExeNames() const {
    QStringList names = settings_.customProcesses;
    names.append(defaultGameExes());
    return names;
}

void MainWindow::setInfoBanner(QLabel *lbl, int level, const QString &text) {
    if (!lbl) return;
    lbl->setStyleSheet(badgeStyle(level));
    lbl->setText(text);
}

void MainWindow::setStatusBadge(QLabel *lbl, int level, const QString &text, const QString &tip) {
    if (!lbl) return;
    lbl->setStyleSheet(badgeStyle(level));
    lbl->setText(text);
    lbl->setToolTip(tip);
}

void MainWindow::syncOptionCheckboxes() {
    syncingChecks_ = true;
    hostP2pCB_->setChecked(settings_.enableP2P);
    clientP2pCB_->setChecked(settings_.enableP2P);
    hostPatchCB_->setChecked(settings_.enableEnginePatch);
    clientPatchCB_->setChecked(settings_.enableEnginePatch);
    hostAutoCB_->setChecked(settings_.autoInject && settings_.autoInjectRole == "host");
    clientAutoCB_->setChecked(settings_.autoInject && settings_.autoInjectRole == "client");
    syncingChecks_ = false;
}

void MainWindow::onOptionsEdited(const QString &sourceRole) {
    if (syncingChecks_) return;
    bool fromHost = (sourceRole == "host");
    settings_.enableP2P = fromHost ? hostP2pCB_->isChecked() : clientP2pCB_->isChecked();
    settings_.enableEnginePatch = fromHost ? hostPatchCB_->isChecked() : clientPatchCB_->isChecked();
    bool autoChecked = fromHost ? hostAutoCB_->isChecked() : clientAutoCB_->isChecked();
    if (autoChecked) {
        settings_.autoInject = true;
        settings_.autoInjectRole = sourceRole;
        autoTried_.clear();
    } else if (settings_.autoInjectRole == sourceRole) {
        settings_.autoInject = false;
    }
    saveAppSettings(settings_);
    syncOptionCheckboxes();
}

void MainWindow::pollGameState() {
    proc_ = findCiv6Process(watchedExeNames());
    hasSnap_ = false;
    snapErr_.clear();

    QString dir = effectiveGameDir();
    if (proc_.valid() && !dir.isEmpty()) {
        QString statePath = QDir(dir).filePath(kStateFileName);
        QString err;
        if (stateReader_.read(statePath, snap_, &err)) {
            hasSnap_ = true;
        } else {
            snapErr_ = err;
        }
    } else {
        stateReader_.close();
    }

    // Auto-inject check (8s after Civ6 appears)
    if (proc_.valid()) {
        if (!firstSeen_.contains(proc_.linuxPid)) {
            firstSeen_.insert(proc_.linuxPid, std::chrono::steady_clock::now());
        }
        bool injected = proc_.dllLoaded || (hasSnap_ && snap_.alive);
        if (settings_.autoInject && !injected && !opBusy_.load() && !autoTried_.count(proc_.linuxPid)) {
            auto elapsed = std::chrono::steady_clock::now() - firstSeen_.value(proc_.linuxPid);
            if (elapsed >= std::chrono::seconds(8)) {
                autoTried_.insert(proc_.linuxPid);
                if (settings_.autoInjectRole == "client") {
                    if (clientVlanCB_->isChecked() || hasParsedClient_) onClientApplyOrInject();
                } else {
                    onHostApplyOrInject();
                }
            }
        }
    }

    updateAllPagesState();
}

void MainWindow::updateAllPagesState() {
    const bool running = proc_.valid();
    const bool busy = opBusy_.load();
    const bool liveSnap = hasSnap_ && snap_.alive;
    const bool injected = proc_.dllLoaded || liveSnap;

    // Game badge
    int gameLv = running ? LvOk : LvBad;
    QString runtimeTag = proc_.protonName().isEmpty() ? QString() : (" · " + proc_.protonName());
    QString gameTxt = running ? QString("Running (%1%2 · PID %3)").arg(proc_.kindLabel(), runtimeTag).arg(proc_.linuxPid)
                              : "Not running";
    QString gameTip = running ? QString("Path: %1\nRuntime: %2\nSniper: %3\nPrefix: %4")
                                    .arg(proc_.exeLinuxPath,
                                         proc_.protonDir.isEmpty() ? proc_.wineLoader : proc_.protonDir,
                                         proc_.sniperEntry.isEmpty() ? "(direct)" : proc_.sniperEntry,
                                         proc_.winePrefix)
                              : (effectiveGameDir().isEmpty() ? "Start Civ6 via Steam Proton-GE / Proton"
                                                              : "Detected install: " + effectiveGameDir());
    setStatusBadge(hostGameLbl_, gameLv, gameTxt, gameTip);
    setStatusBadge(clientGameLbl_, gameLv, gameTxt, gameTip);

    // DLL badge
    int injLv = LvNeutral;
    QString injTxt = "Not injected";
    QString injTip;
    if (!running) {
        injLv = LvNeutral;
        injTxt = "Not injected";
    } else if (busy) {
        injLv = LvBusy;
        injTxt = busyLabel_.isEmpty() ? "Working..." : busyLabel_;
    } else if (liveSnap) {
        QString role = snap_.role == ICV6_ROLE_HOST ? "Host" : "Client";
        injTip = QString("DLL v%1 · %2 mode").arg(snap_.versionString(), role);
        if (snap_.dllState == ICV6_DLL_ERROR) {
            injLv = LvBad;
            injTxt = "Error";
            injTip = snap_.lastError;
        } else if (!snap_.hasFlag(ICV6_FLAG_HOOKS_ACTIVE)) {
            injLv = LvWarn;
            injTxt = "Initializing...";
        } else if (snap_.role == ICV6_ROLE_HOST && snap_.hasFlag(ICV6_FLAG_LOBBY_ACTIVE)) {
            injLv = LvOk;
            injTxt = QString("Lobby Open (%1 player(s))").arg(snap_.peers.size() + 1);
        } else if (snap_.role == ICV6_ROLE_CLIENT && snap_.hasFlag(ICV6_FLAG_HOST_CONNECTED)) {
            injLv = LvOk;
            injTxt = snap_.hostRttMs >= 0 ? QString("Connected to Host (%1 ms)").arg(snap_.hostRttMs)
                                          : "Connected to Host";
        } else {
            injLv = LvOk;
            injTxt = QString("Injected (%1)").arg(role);
        }
    } else if (proc_.dllLoaded) {
        injLv = LvWarn;
        injTxt = "Injected (no state file)";
        injTip = "hookdll64.dll is loaded in Civ6. Rebuild hookdll64.dll from this repo to enable live state telemetry.";
    } else {
        injLv = LvBad;
        injTxt = "Not injected";
    }
    setStatusBadge(hostInjLbl_, injLv, injTxt, injTip);
    setStatusBadge(clientInjLbl_, injLv, injTxt, injTip);

    // Buttons
    QString curRole = liveSnap ? (snap_.role == ICV6_ROLE_HOST ? "host" : "client") : QString();
    if (busy) {
        hostApplyBtn_->setText(busyLabel_);
        clientApplyBtn_->setText(busyLabel_);
    } else {
        if (injected && curRole == "client") hostApplyBtn_->setText("Switch to\nHost Mode");
        else if (injected) hostApplyBtn_->setText("Hot-Reload\nHost Config");
        else if (!running && !effectiveGameDir().isEmpty()) hostApplyBtn_->setText("Save Host\nConfig");
        else hostApplyBtn_->setText("Inject / Apply\n(Host Mode)");

        if (injected && curRole == "host") clientApplyBtn_->setText("Switch to\nClient Mode");
        else if (injected) clientApplyBtn_->setText("Hot-Reload\nHost Address");
        else if (!running && !effectiveGameDir().isEmpty()) clientApplyBtn_->setText("Save Client\nConfig");
        else clientApplyBtn_->setText("Inject / Apply\n(Client Mode)");
    }

    hostApplyBtn_->setEnabled(!busy);
    clientApplyBtn_->setEnabled(!busy);
    hostUnloadBtn_->setEnabled(!busy && running && injected);
    clientUnloadBtn_->setEnabled(!busy && running && injected);
    hostFwBtn_->setEnabled(!busy);
    toolsFwBtn_->setEnabled(!busy);
    hostRespBtn_->setEnabled(!(injected && curRole == "host") || responder_.running());

    // Status page
    if (!liveSnap) {
        for (QLabel *l : {stRoleLbl_, stLocalVipLbl_, stHostVipLbl_, stPatchLbl_,
                          stModeLbl_, stTrafficLbl_, stRelayLbl_, stErrLbl_}) {
            setStatusBadge(l, LvNeutral, "-");
        }
        peerTable_->setRowCount(0);
        topoWidget_->setSnapshot(nullptr, running, proc_.dllLoaded);
        if (!running) setInfoBanner(stSummaryLbl_, LvNeutral, "Civ6 is not running.");
        else if (proc_.dllLoaded) {
            setInfoBanner(stSummaryLbl_, LvWarn,
                          "hookdll64.dll is loaded, but injciv6-state.bin is absent (using an upstream DLL without the Wine bridge). Config hot-reload and logs still work.");
        } else {
            setInfoBanner(stSummaryLbl_, LvNeutral, "Civ6 is running (not injected yet).");
        }
        return;
    }

    setStatusBadge(stRoleLbl_, LvOk, snap_.role == ICV6_ROLE_HOST ? "Host" : "Client");
    setStatusBadge(stLocalVipLbl_, LvNeutral, snap_.localVip.isEmpty() ? "-" : snap_.localVip);
    setStatusBadge(stHostVipLbl_, LvNeutral, snap_.hostVip.isEmpty() ? "-" : snap_.hostVip);
    auto [pLv, pTxt] = patchSummary(snap_.patchStatus);
    setStatusBadge(stPatchLbl_, pLv, pTxt);

    QString mode = modeNameShort(snap_.mode) + (snap_.hasFlag(ICV6_FLAG_P2P_ENABLED) ? " / P2P" : " / Relay");
    setStatusBadge(stModeLbl_, LvNeutral, mode);
    setStatusBadge(stTrafficLbl_, LvNeutral, QString("%1 / %2").arg(humanBytes(snap_.txBytes), humanBytes(snap_.rxBytes)));
    setStatusBadge(stRelayLbl_, LvNeutral, QString("%1 / %2").arg(snap_.directPackets).arg(snap_.relayedPackets));

    if (snap_.lastWsaError != 0) {
        setStatusBadge(stErrLbl_, LvWarn, QString("WSA %1").arg(snap_.lastWsaError), translateErrorCode(snap_.lastWsaError));
    } else if (snap_.droppedPackets > 0) {
        setStatusBadge(stErrLbl_, LvNeutral, QString("Drop %1").arg(snap_.droppedPackets));
    } else {
        setStatusBadge(stErrLbl_, LvOk, "None");
    }

    peerTable_->setRowCount(snap_.peers.size());
    int direct = 0, relay = 0;
    for (int i = 0; i < snap_.peers.size(); ++i) {
        const auto &pe = snap_.peers[i];
        if (pe.linkType == ICV6_LINK_P2P || pe.linkType == ICV6_LINK_HOST_DIRECT) direct++;
        else if (pe.linkType == ICV6_LINK_RELAY) relay++;

        auto setCell = [&](int col, const QString &text, const QColor *fg = nullptr) {
            auto *it = new QTableWidgetItem(text);
            if (fg) it->setForeground(*fg);
            peerTable_->setItem(i, col, it);
        };
        const QColor cGreen(0x2E, 0xA0, 0x43);
        const QColor cOrange(0xD2, 0x99, 0x22);
        const QColor cRed(0xF8, 0x51, 0x49);

        setCell(0, pe.isHost ? "Host" : "Peer");
        setCell(1, pe.vip.isEmpty() ? "-" : pe.vip);
        setCell(2, pe.realAddr);
        const QColor *linkColor = (pe.linkType == ICV6_LINK_P2P || pe.linkType == ICV6_LINK_HOST_DIRECT)
                                      ? &cGreen
                                      : (pe.linkType == ICV6_LINK_RELAY ? &cOrange : nullptr);
        setCell(3, linkTypeName(pe.linkType), linkColor);
        const QColor *stColor = pe.state == ICV6_PEER_CONNECTED ? &cGreen
                                                                : (pe.state == ICV6_PEER_TIMEOUT ? &cRed : nullptr);
        setCell(4, peerStateText(pe.state), stColor);
        const QColor *rttColor = pe.rttMs >= 200 ? &cRed : (pe.rttMs >= 100 ? &cOrange : nullptr);
        setCell(5, pe.rttMs < 0 ? "-" : QString("%1 ms").arg(pe.rttMs), rttColor);
        setCell(6, QString("%1 / %2").arg(pe.txPackets).arg(pe.rxPackets));
    }

    topoWidget_->setSnapshot(&snap_, running, injected);

    if (!snap_.lastError.isEmpty()) {
        setInfoBanner(stSummaryLbl_, LvBad, "DLL Error: " + snap_.lastError);
    } else if (snap_.peers.isEmpty()) {
        setInfoBanner(stSummaryLbl_, LvNeutral,
                      QString("DLL v%1 active · No peers connected yet · Reloads: %2")
                          .arg(snap_.versionString())
                          .arg(snap_.configReloadCount));
    } else {
        setInfoBanner(stSummaryLbl_, LvOk,
                      QString("Connected: %1 peer(s) (%2 direct / %3 relay) · Config reloads: %4")
                          .arg(snap_.peers.size())
                          .arg(direct)
                          .arg(relay)
                          .arg(snap_.configReloadCount));
    }
}

void MainWindow::refreshNetworkAsync() {
    if (diagBusy_.exchange(true)) return;
    hostRefreshBtn_->setEnabled(false);
    toolsDiagBtn_->setEnabled(false);
    toolsDiagBtn_->setText("Checking...");
    setStatusBadge(hostNetLbl_, LvBusy, "Checking...");
    setStatusBadge(clientNetLbl_, LvBusy, "Checking...");
    setStatusBadge(toolsV6Lbl_, LvBusy, "Checking...");
    setStatusBadge(toolsV4Lbl_, LvBusy, "Checking...");

    QPointer<MainWindow> self(this);
    std::thread([self]() {
        DiagReport rep = runNetworkDiagnosis(3000);
        if (!self) return;
        QMetaObject::invokeMethod(self, [self, rep]() {
            if (self) self->onNetworkReport(rep);
        }, Qt::QueuedConnection);
    }).detach();
}

void MainWindow::onNetworkReport(const DiagReport &rep) {
    diagBusy_.store(false);
    hostRefreshBtn_->setEnabled(true);
    toolsDiagBtn_->setEnabled(true);
    toolsDiagBtn_->setText("Run Diagnostics");
    hasDiag_ = true;
    diag_ = rep;

    QString prev;
    if (const auto *a = selectedHostAddr()) prev = a->addr.toString();

    hostAddrs_ = rep.localAddrs;
    hostAddrCombo_->clear();
    int sel = 0;
    for (int i = 0; i < hostAddrs_.size(); ++i) {
        hostAddrCombo_->addItem(hostAddrs_[i].displayChoice());
        if (!prev.isEmpty() && hostAddrs_[i].addr.toString() == prev) sel = i;
        else if (prev.isEmpty() && hostAddrs_[i].recommended) sel = i;
    }
    if (hostAddrs_.isEmpty()) {
        hostAddrCombo_->addItem("No usable network address found");
        sel = 0;
    }
    hostAddrCombo_->setCurrentIndex(sel);

    bool hasV6 = !rep.localV6.isEmpty();
    QStringList vlans;
    for (const auto &a : rep.adapters) {
        if (a.up && a.isVlan && !a.ipv4.isEmpty()) {
            vlans.push_back(QString("%1 (%2)").arg(a.vlanName, a.ipv4.first()));
        }
    }

    int netLv = LvWarn;
    QString netTxt = "LAN IPv4 Only";
    if (hasV6 && rep.ipv6.ok && !vlans.isEmpty())      { netLv = LvOk;   netTxt = "IPv6 + VLAN"; }
    else if (hasV6 && rep.ipv6.ok)                     { netLv = LvOk;   netTxt = "IPv6 Ready"; }
    else if (hasV6 && !vlans.isEmpty())                { netLv = LvOk;   netTxt = "IPv6 (local) + VLAN"; }
    else if (hasV6)                                    { netLv = LvWarn; netTxt = "IPv6 (no internet)"; }
    else if (!vlans.isEmpty())                         { netLv = LvOk;   netTxt = "VLAN: " + vlans.first(); }
    else if (rep.localAddrs.isEmpty())                 { netLv = LvBad;  netTxt = "No network"; }

    QString netTip = QString("IPv6 Online: %1 · IPv4 Online: %2\nLocal IPv6: %3\nVLAN: %4")
                         .arg(rep.ipv6.ok ? "Yes" : "No", rep.ipv4.ok ? "Yes" : "No",
                              rep.localV6.isEmpty() ? "None" : rep.localV6.join(", "),
                              vlans.isEmpty() ? "None" : vlans.join(", "));
    setStatusBadge(hostNetLbl_, netLv, netTxt, netTip);
    setStatusBadge(clientNetLbl_, netLv, netTxt, netTip);

    setStatusBadge(toolsV6Lbl_, (hasV6 && rep.ipv6.ok) ? LvOk : (hasV6 ? LvWarn : LvBad),
                   (hasV6 && rep.ipv6.ok) ? "OK" : (hasV6 ? "No Internet" : "None"));
    setStatusBadge(toolsV4Lbl_, rep.ipv4.ok ? LvOk : LvWarn,
                   rep.ipv4.ok ? (rep.ipv4Nat ? "OK (NAT)" : "OK") : "No Internet");
    setStatusBadge(toolsDnsLbl_, rep.dnsV6 ? LvOk : LvWarn, rep.dnsV6 ? "OK" : "Failed");
    setStatusBadge(toolsVlanLbl_, vlans.isEmpty() ? LvNeutral : LvOk,
                   vlans.isEmpty() ? "None" : vlans.first(), vlans.join("\n"));

    QString detail;
    detail += QString("Diagnostics completed at %1 (%2 ms)\n")
                  .arg(QTime::currentTime().toString("HH:mm:ss"))
                  .arg(rep.elapsedMs);
    if (hasV6) detail += "Global IPv6: " + rep.localV6.join(", ") + "\n";
    if (!rep.ipv4.publicIP.isEmpty()) detail += "Outbound IPv4: " + rep.ipv4.publicIP + "\n";
    detail += "\nActive Linux Interfaces:\n";
    for (const auto &a : rep.adapters) {
        if (!a.up) continue;
        detail += QString("- %1%2\n").arg(a.name, a.isVlan ? (" [" + a.vlanName + "]") : "");
        for (const auto &ip : a.ipv4) detail += "    v4: " + ip + "\n";
        for (const auto &ip : a.ipv6) detail += "    v6: " + ip + "\n";
    }
    diagDetailEdit_->setPlainText(detail);
    updateClientParseLabel();
}

void MainWindow::refreshFirewallAsync() {
    QPointer<MainWindow> self(this);
    std::thread([self]() {
        FirewallStatus st = checkLinuxFirewall();
        if (!self) return;
        QMetaObject::invokeMethod(self, [self, st]() {
            if (self) self->onFirewallStatus(st);
        }, Qt::QueuedConnection);
    }).detach();
}

void MainWindow::onFirewallStatus(const FirewallStatus &fw) {
    fw_ = fw;
    if (!fw.active) {
        setStatusBadge(hostFwLbl_, LvOk, "Not blocking", fw.summary);
        setStatusBadge(toolsFwLbl_, LvOk, "Not blocking", fw.summary);
        hostFwBtn_->setText("Check");
        toolsFwBtn_->setText("Check Firewall");
        return;
    }
    if (fw.portsOpen) {
        setStatusBadge(hostFwLbl_, LvOk, "Allowed", fw.summary);
        setStatusBadge(toolsFwLbl_, LvOk, "Allowed", fw.summary);
        hostFwBtn_->setText("Revert");
        toolsFwBtn_->setText("Revert Firewall");
    } else {
        setStatusBadge(hostFwLbl_, LvWarn, "Blocked", fw.summary + "\nClick Allow to open UDP 62056 & 62900-62999");
        setStatusBadge(toolsFwLbl_, LvWarn, "Blocked", fw.summary);
        hostFwBtn_->setText("Allow");
        toolsFwBtn_->setText("Allow Firewall");
    }
}

const LocalAddr *MainWindow::selectedHostAddr() const {
    if (hostAddrs_.isEmpty()) return nullptr;
    int idx = hostAddrCombo_->currentIndex();
    if (idx < 0 || idx >= hostAddrs_.size()) return &hostAddrs_[0];
    return &hostAddrs_[idx];
}

void MainWindow::onHostCopyAddr() {
    const auto *a = selectedHostAddr();
    if (!a) { setInfoBanner(hostInfoLbl_, LvWarn, "No address available."); return; }
    QApplication::clipboard()->setText(a->addr.toString());
    setInfoBanner(hostInfoLbl_, LvOk, "Copied IP: " + a->addr.toString());
}

void MainWindow::onHostCopyShareCode() {
    const auto *a = selectedHostAddr();
    if (!a) { setInfoBanner(hostInfoLbl_, LvWarn, "No address available."); return; }
    QString err;
    QString code = encodeShareCode(a->addr, &err);
    if (code.isEmpty()) { setInfoBanner(hostInfoLbl_, LvBad, err); return; }
    QApplication::clipboard()->setText(code);
    setInfoBanner(hostInfoLbl_, LvOk, "Copied share code: " + code);
}

void MainWindow::onHostCopyInvite() {
    const auto *a = selectedHostAddr();
    if (!a) { setInfoBanner(hostInfoLbl_, LvWarn, "No address available."); return; }
    QString code = encodeShareCode(a->addr);
    QApplication::clipboard()->setText(buildInviteText(a->addr.toString(), code));
    setInfoBanner(hostInfoLbl_, LvOk, "Copied invite text (IP + Share Code) to clipboard.");
}

void MainWindow::onHostToggleResponder() {
    if (responder_.running()) {
        responder_.stop();
        respTimer_->stop();
        hostRespBtn_->setText("Probe");
        setInfoBanner(hostInfoLbl_, LvNeutral, "Probe responder stopped.");
        return;
    }
    if (hasSnap_ && snap_.alive && snap_.role == ICV6_ROLE_HOST) {
        setInfoBanner(hostInfoLbl_, LvNeutral, "Already injected in Host mode — hookdll64.dll answers probes automatically.");
        return;
    }
    QPointer<MainWindow> self(this);
    responder_.setOnHit([self](const QString &from) {
        if (!self) return;
        QMetaObject::invokeMethod(self, [self, from]() {
            if (self) self->setInfoBanner(self->hostInfoLbl_, LvOk, "Received probe from: " + from);
        }, Qt::QueuedConnection);
    });
    QStringList okList, failList;
    QString err;
    if (!responder_.start(okList, failList, &err)) {
        setInfoBanner(hostInfoLbl_, LvBad, "Failed to start probe responder: " + err);
        return;
    }
    respDeadline_ = std::chrono::steady_clock::now() + std::chrono::seconds(120);
    respTimer_->start();
    hostRespBtn_->setText("Stop");
    QString msg = "Probe responder listening on " + okList.join(", ") + " (auto-stops in 120s or on inject).";
    if (!failList.isEmpty()) msg += " Partial failures: " + failList.join("; ");
    setInfoBanner(hostInfoLbl_, LvOk, msg);
}

void MainWindow::onHostApplyOrInject() {
    runApplyConfigAsync([](GameConfig &cfg) {
        cfg.role = "host";
        cfg.mode = "auto";
        cfg.hostAddress.clear();
        cfg.vlanBroadcastFanout = false;
    }, true, hostInfoLbl_);
}

void MainWindow::onClientModeChanged() {
    bool vlan = clientVlanCB_->isChecked();
    settings_.clientVlanSearch = vlan;
    saveAppSettings(settings_);
    clientAddrEdit_->setEnabled(!vlan);
    clientPasteBtn_->setEnabled(!vlan);
    clientProbeBtn_->setEnabled(!vlan && !probeBusy_.load());
    updateClientParseLabel();
}

void MainWindow::onClientAddrChanged() {
    QString raw = clientAddrEdit_->text();
    hasParsedClient_ = parseHostInput(raw, parsedClient_, &parseClientErr_);
    if (!hasParsedClient_ || parsedClient_.host != probedHost_) {
        probeSummaryText_.clear();
        probeSummaryTip_.clear();
        probeSummaryLevel_ = -1;
    }
    settings_.clientHostInput = raw;
    saveAppSettings(settings_);
    updateClientParseLabel();
}

void MainWindow::updateClientParseLabel() {
    if (clientVlanCB_->isChecked()) {
        bool hasVlan = false;
        for (const auto &a : diag_.adapters) {
            if (a.up && a.isVlan && !a.ipv4.isEmpty()) hasVlan = true;
        }
        if (hasVlan) {
            setStatusBadge(clientParseLbl_, LvOk, "VLAN broadcast fanout mode (no host IP required)");
        } else {
            setStatusBadge(clientParseLbl_, LvWarn, "VLAN broadcast mode (no active VLAN interface detected)");
        }
        return;
    }
    if (!probeSummaryText_.isEmpty()) {
        setStatusBadge(clientParseLbl_, probeSummaryLevel_, probeSummaryText_, probeSummaryTip_);
        return;
    }
    QString raw = clientAddrEdit_->text().trimmed();
    if (raw.isEmpty()) {
        setStatusBadge(clientParseLbl_, LvNeutral, " ");
        return;
    }
    if (!hasParsedClient_) {
        setStatusBadge(clientParseLbl_, LvBad, "Invalid: " + parseClientErr_);
        return;
    }
    QString msg = QString("%1: %2").arg(addrKindName(parsedClient_.kind), parsedClient_.host);
    int lv = LvOk;
    if (parsedClient_.kind == AddrKind::IPv6 && hasDiag_ && diag_.localV6.isEmpty()) {
        msg += " (this machine has no global IPv6)";
        lv = LvWarn;
    }
    if (!parsedClient_.warn.isEmpty()) msg += " · " + parsedClient_.warn;
    setStatusBadge(clientParseLbl_, lv, msg, parsedClient_.desc);
}

void MainWindow::onClientPaste() {
    QString t = QApplication::clipboard()->text().trimmed();
    if (t.isEmpty()) {
        setInfoBanner(clientInfoLbl_, LvWarn, "Clipboard is empty.");
        return;
    }
    clientAddrEdit_->setText(t);
    clientAddrEdit_->setFocus();
}

void MainWindow::onClientProbe() {
    if (clientVlanCB_->isChecked()) return;
    if (!hasParsedClient_) {
        setInfoBanner(clientInfoLbl_, LvBad, parseClientErr_.isEmpty() ? "Enter a host address first." : parseClientErr_);
        clientAddrEdit_->setFocus();
        return;
    }
    if (probeBusy_.exchange(true)) return;
    HostInput target = parsedClient_;
    clientProbeBtn_->setEnabled(false);
    clientProbeBtn_->setText("Testing...");
    probeSummaryLevel_ = LvBusy;
    probeSummaryText_ = "Probing " + target.host + " (UDP 62056 / 62900)...";
    probeSummaryTip_.clear();
    updateClientParseLabel();

    QPointer<MainWindow> self(this);
    std::thread([self, target]() {
        ProbeReport rep = probeHost(target, 2500);
        if (!self) return;
        QMetaObject::invokeMethod(self, [self, target, rep]() {
            if (!self) return;
            self->probeBusy_.store(false);
            self->clientProbeBtn_->setText("Test Connection");
            self->clientProbeBtn_->setEnabled(!self->clientVlanCB_->isChecked());
            self->probedHost_ = target.host;
            self->probeSummaryTip_ = rep.title + "\n" + rep.detail;
            switch (rep.best) {
            case ProbeOutcome::OK:
                self->probeSummaryLevel_ = LvOk;
                if (rep.bestResp.responder_kind == icv6::RESP_DLL && rep.bestResp.lobby_active) {
                    self->probeSummaryText_ = QString("Reachable (%1 ms · Host lobby open, %2 peer(s))")
                                                  .arg(rep.bestRttMs).arg(rep.bestResp.peer_count);
                } else if (rep.bestResp.responder_kind == icv6::RESP_DLL) {
                    self->probeSummaryText_ = QString("Reachable (%1 ms · Host DLL ready)").arg(rep.bestRttMs);
                } else {
                    self->probeSummaryText_ = QString("Reachable (%1 ms · Host helper online)").arg(rep.bestRttMs);
                }
                addRecentHost(self->settings_, target.host);
                saveAppSettings(self->settings_);
                break;
            case ProbeOutcome::ConnReset:
                self->probeSummaryLevel_ = LvWarn;
                self->probeSummaryText_ = "Host reachable, but 62056/62900 not listening yet";
                break;
            case ProbeOutcome::Timeout:
                self->probeSummaryLevel_ = LvBad;
                self->probeSummaryText_ = "Timed out (firewall/router block or wrong IP)";
                break;
            case ProbeOutcome::NoRoute:
                self->probeSummaryLevel_ = LvBad;
                self->probeSummaryText_ = "No route (check IPv6 or VLAN connection)";
                break;
            case ProbeOutcome::ResolveFail:
                self->probeSummaryLevel_ = LvBad;
                self->probeSummaryText_ = "DNS resolution failed";
                break;
            default:
                self->probeSummaryLevel_ = LvBad;
                self->probeSummaryText_ = "Probe failed: " + rep.detail;
                break;
            }
            self->updateClientParseLabel();
            self->setInfoBanner(self->clientInfoLbl_, self->probeSummaryLevel_, rep.title);
        }, Qt::QueuedConnection);
    }).detach();
}

void MainWindow::onClientApplyOrInject() {
    bool vlan = clientVlanCB_->isChecked();
    HostInput in;
    if (!vlan) {
        if (!hasParsedClient_) {
            setInfoBanner(clientInfoLbl_, LvBad, parseClientErr_.isEmpty() ? "Enter a host address first." : parseClientErr_);
            clientAddrEdit_->setFocus();
            return;
        }
        in = parsedClient_;
    }

    runApplyConfigAsync([vlan, in](GameConfig &cfg) {
        cfg.role = "client";
        if (vlan) {
            cfg.mode = "vlan_broadcast";
            cfg.hostAddress.clear();
            cfg.vlanBroadcastFanout = true;
            return;
        }
        cfg.hostAddress = in.host;
        cfg.hostPort = in.port;
        cfg.vlanBroadcastFanout = false;
        if (in.kind == AddrKind::IPv6) cfg.mode = "ipv6";
        else if (in.kind == AddrKind::Domain) cfg.mode = "auto";
        else cfg.mode = "ipv4";
    }, true, clientInfoLbl_, vlan ? QString() : in.host);
}

void MainWindow::runApplyConfigAsync(const std::function<void(GameConfig &)> &patch, bool allowInject,
                                     QLabel *infoTarget, const QString &recentHost) {
    if (opBusy_.exchange(true)) {
        setInfoBanner(infoTarget, LvWarn, "Another operation is already in progress.");
        return;
    }

    responder_.stop();
    respTimer_->stop();
    hostRespBtn_->setText("Probe");

    const QString gameDir = effectiveGameDir();
    const Civ6Process curProc = proc_;
    const AppSettings curSettings = settings_;
    busyLabel_ = curProc.valid() ? (curProc.dllLoaded ? "Reloading..." : "Injecting...") : "Saving...";
    updateAllPagesState();

    QPointer<MainWindow> self(this);
    std::thread([self, patch, allowInject, infoTarget, recentHost, gameDir, curProc, curSettings]() {
        QString msg;
        QString err;
        bool ok = false;

        do {
            if (gameDir.isEmpty()) {
                err = "Civ6 directory not found. Start Civ6 via Steam Proton or set the Win64Steam folder in Tools -> Settings.";
                break;
            }
            GameConfig cfg;
            readGameConfig(gameDir, cfg, nullptr);
            cfg.enableP2P = curSettings.enableP2P;
            cfg.enableEnginePatch = curSettings.enableEnginePatch;
            cfg.mtuClamp1200 = curSettings.mtuClamp1200;
            cfg.logLevel = curSettings.logLevel.isEmpty() ? "info" : curSettings.logLevel;
            if (cfg.hostPort == 0) cfg.hostPort = kGamePort;
            if (cfg.gamePort == 0) cfg.gamePort = kGamePort;
            if (cfg.discoveryPortBase == 0) cfg.discoveryPortBase = kLobbyPortFirst;
            patch(cfg);

            if (!writeGameConfig(gameDir, cfg, &err)) break;

            if (!curProc.valid()) {
                ok = true;
                msg = QString("Saved %1 (seq %2). Start Civ6 via Steam Proton, then click Inject.")
                          .arg(QDir(gameDir).filePath(kConfigFileName))
                          .arg(cfg.configSeq);
                break;
            }

            if (curProc.dllLoaded) {
                ok = true;
                msg = QString("Config updated (seq %1) — hookdll64.dll will hot-reload within 500 ms (no restart needed).")
                          .arg(cfg.configSeq);
                break;
            }

            if (!allowInject) {
                ok = true;
                msg = "Config saved (not injected).";
                break;
            }

            QString injOut;
            if (!runProtonInjector(curProc, curSettings.dllDirOverride, false, &injOut, &err)) {
                break;
            }
            ok = true;
            msg = "Injected hookdll64.dll into Civ6 successfully!";
        } while (false);

        if (!self) return;
        QMetaObject::invokeMethod(self, [self, ok, msg, err, infoTarget, recentHost]() {
            if (!self) return;
            self->opBusy_.store(false);
            self->busyLabel_.clear();
            if (ok) {
                if (!recentHost.isEmpty()) {
                    addRecentHost(self->settings_, recentHost);
                    saveAppSettings(self->settings_);
                }
                self->setInfoBanner(infoTarget, LvOk, msg);
            } else {
                self->setInfoBanner(infoTarget, LvBad, err);
            }
            self->pollGameState();
        }, Qt::QueuedConnection);
    }).detach();
}

void MainWindow::onUnloadClicked(QLabel *infoTarget) {
    if (!proc_.valid()) {
        setInfoBanner(infoTarget, LvWarn, "Civ6 is not running.");
        return;
    }
    if (hasSnap_ && snap_.alive &&
        (snap_.hasFlag(ICV6_FLAG_GAME_SOCKET_ACTIVE) || snap_.hasFlag(ICV6_FLAG_LOBBY_ACTIVE))) {
        auto ans = QMessageBox::warning(
            this, "Confirm Unload",
            "Civ6 appears to be inside an active multiplayer lobby or match!\n\n"
            "Unloading hookdll64.dll mid-game can freeze or disconnect the session. "
            "Return to the main menu first.\n\nUnload anyway?",
            QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
        if (ans != QMessageBox::Yes) return;
    }
    if (opBusy_.exchange(true)) return;
    busyLabel_ = "Unloading...";
    updateAllPagesState();

    const Civ6Process curProc = proc_;
    const QString dllDir = settings_.dllDirOverride;
    QPointer<MainWindow> self(this);
    std::thread([self, curProc, dllDir, infoTarget]() {
        QString out, err;
        bool ok = runProtonInjector(curProc, dllDir, true, &out, &err);
        if (!self) return;
        QMetaObject::invokeMethod(self, [self, ok, err, infoTarget]() {
            if (!self) return;
            self->opBusy_.store(false);
            self->busyLabel_.clear();
            if (ok) {
                self->stateReader_.close();
                self->setInfoBanner(infoTarget, LvOk, "Unloaded hookdll64.dll cleanly.");
            } else {
                self->setInfoBanner(infoTarget, LvBad, "Unload failed: " + err);
            }
            self->pollGameState();
        }, Qt::QueuedConnection);
    }).detach();
}

void MainWindow::onToggleFirewall(QLabel *infoTarget) {
    if (!fw_.active) {
        refreshFirewallAsync();
        setInfoBanner(infoTarget, LvNeutral, fw_.summary);
        return;
    }
    if (opBusy_.exchange(true)) {
        setInfoBanner(infoTarget, LvWarn, "Wait for current operation to finish.");
        return;
    }
    bool allow = !fw_.portsOpen;
    busyLabel_ = allow ? "Opening firewall..." : "Reverting firewall...";
    updateAllPagesState();

    QPointer<MainWindow> self(this);
    std::thread([self, allow, infoTarget]() {
        QString err;
        bool ok = setLinuxFirewallPorts(allow, &err);
        if (!self) return;
        QMetaObject::invokeMethod(self, [self, ok, allow, err, infoTarget]() {
            if (!self) return;
            self->opBusy_.store(false);
            self->busyLabel_.clear();
            if (ok) {
                self->setInfoBanner(infoTarget, LvOk,
                                    allow ? "Opened UDP 62056 and 62900-62999 in Linux firewall."
                                          : "Removed injciv6 UDP ports from Linux firewall.");
            } else {
                self->setInfoBanner(infoTarget, LvBad, err);
            }
            self->refreshFirewallAsync();
            self->updateAllPagesState();
        }, Qt::QueuedConnection);
    }).detach();
}

void MainWindow::reloadLogView() {
    QString text;
    QString dir = effectiveGameDir();
    if (!dir.isEmpty()) {
        text = tailLogFile(QDir(dir).filePath(kLogFileName), 250);
    }
    if (text.isEmpty() && hasSnap_ && !snap_.logLines.isEmpty()) {
        text = snap_.logLines.join('\n');
    }
    logViewEdit_->setPlainText(text);
    auto cur = logViewEdit_->textCursor();
    cur.movePosition(QTextCursor::End);
    logViewEdit_->setTextCursor(cur);

    auto errs = scanLogErrors(text);
    if (errs.isEmpty()) {
        setInfoBanner(logScanLbl_, text.isEmpty() ? LvNeutral : LvOk,
                      text.isEmpty() ? "No injciv6-log.txt found yet (created after injection)."
                                     : "No known error codes found in log.");
        return;
    }
    QStringList parts;
    for (auto it = errs.begin(); it != errs.end(); ++it) {
        ErrorInfo e;
        if (lookupErrorCode(it.key(), e)) {
            parts.push_back(QString("%1 (%2 x%3)").arg(it.key()).arg(e.meaning).arg(it.value()));
        }
    }
    setInfoBanner(logScanLbl_, LvWarn, "Detected errors: " + parts.join("; "));
}

void MainWindow::onErrorCodeLookup() {
    QString t = errCodeEdit_->text().trimmed();
    if (t.isEmpty()) {
        errCodeResultLbl_->setText("Enter WSA/Windows error code to look up");
        return;
    }
    bool ok = false;
    int code = t.toInt(&ok);
    if (!ok) {
        errCodeResultLbl_->setText("Please enter a numeric error code");
        return;
    }
    QString full = translateErrorCode(code);
    errCodeResultLbl_->setText(full);
    errCodeResultLbl_->setToolTip(full);
}

void MainWindow::refreshAssetBadges() {
    QString dll = locateBinAsset("hookdll64.dll", settings_.dllDirOverride);
    QString inj = locateBinAsset("injector64.exe", settings_.dllDirOverride);
    if (!dll.isEmpty() && !inj.isEmpty()) {
        setStatusBadge(assetStatusLbl_, LvOk,
                       QString("Windows backend ready:\n  hookdll64.dll -> %1\n  injector64.exe -> %2").arg(dll, inj));
    } else {
        setStatusBadge(assetStatusLbl_, LvWarn,
                       QString("Missing Windows backend binaries (%1%2).\n"
                               "Build with `sudo dnf install mingw64-gcc-c++ && make core` or place v0.4.0 binaries in `bin/`.")
                           .arg(dll.isEmpty() ? "hookdll64.dll " : "", inj.isEmpty() ? "injector64.exe" : ""));
    }
}

void MainWindow::onBrowseGameDir() {
    QString start = effectiveGameDir().isEmpty() ? QDir::homePath() : effectiveGameDir();
    QString dir = QFileDialog::getExistingDirectory(this, "Select Civ6 Win64Steam / Win64EOS Directory", start);
    if (!dir.isEmpty()) {
        gameDirEdit_->setText(dir);
        onSaveSettingsTab();
    }
}

void MainWindow::onBrowseDllDir() {
    QString start = settings_.dllDirOverride.isEmpty() ? QDir::currentPath() : settings_.dllDirOverride;
    QString dir = QFileDialog::getExistingDirectory(this, "Select Directory Containing hookdll64.dll & injector64.exe", start);
    if (!dir.isEmpty()) {
        dllDirEdit_->setText(dir);
        onSaveSettingsTab();
    }
}

void MainWindow::onSaveSettingsTab() {
    settings_.gameDirOverride = gameDirEdit_->text().trimmed();
    settings_.dllDirOverride = dllDirEdit_->text().trimmed();
    settings_.mtuClamp1200 = mtuCB_->isChecked();
    settings_.logLevel = logLevelCombo_->currentText();

    QStringList procs;
    for (QString p : customProcEdit_->text().split(QRegularExpression("[,;，]"), Qt::SkipEmptyParts)) {
        p = p.trimmed();
        if (!p.isEmpty()) procs.push_back(p);
    }
    settings_.customProcesses = procs;

    saveAppSettings(settings_);
    refreshAssetBadges();
    pollGameState();
    setInfoBanner(toolsInfoLbl_, LvOk, "Settings saved. Click Inject / Hot-Reload to apply to running game.");
}

} // namespace icv6_linux
