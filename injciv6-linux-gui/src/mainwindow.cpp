#include "mainwindow.h"
#include "i18n.h"

#include <QApplication>
#include <QClipboard>
#include <QDir>
#include <QEvent>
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

inline QString T(const char *s) { return trText(s); }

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
    case ICV6_LINK_P2P:         return T("P2P Direct");
    case ICV6_LINK_RELAY:       return T("Host Relay");
    case ICV6_LINK_HOST_DIRECT: return T("Direct Host");
    case ICV6_LINK_NATIVE:      return T("Native LAN");
    default:                    return "-";
    }
}

QString peerStateText(int s) {
    switch (s) {
    case ICV6_PEER_CONNECTING: return T("Connecting");
    case ICV6_PEER_CONNECTED:  return T("Online");
    case ICV6_PEER_TIMEOUT:    return T("Timeout");
    default:                   return "-";
    }
}

QString modeNameShort(int m) {
    switch (m) {
    case ICV6_MODE_IPV6:           return "IPv6";
    case ICV6_MODE_IPV4:           return "IPv4";
    case ICV6_MODE_VLAN_BROADCAST: return T("VLAN Bcast");
    default:                       return T("Auto");
    }
}

QPair<int, QString> patchSummary(uint32_t ps) {
    if (ps & ICV6_PATCH_DISABLED) return {LvNeutral, T("Disabled")};
    if (ps & ICV6_PATCH_NOT_CIV6) return {LvNeutral, T("Skipped")};
    if (ps & ICV6_PATCH_ERROR)    return {LvBad, T("Error")};
    int ok = 0;
    if (ps & ICV6_PATCH_NETINTRO_APPLIED) ok++;
    if (ps & ICV6_PATCH_ENET_APPLIED) ok++;
    if (ok == 2) return {LvOk, T("2/2 Applied")};
    if (ok == 1) return {LvWarn, T("1/2 Applied")};
    return {LvNeutral, T("No Match")};
}

QFrame *makeHLine() {
    auto *f = new QFrame;
    f->setFrameShape(QFrame::HLine);
    f->setFrameShadow(QFrame::Sunken);
    return f;
}

} // namespace

MainWindow::MainWindow(int initialPage, int initialToolsTab, QWidget *parent) : QMainWindow(parent) {
    settings_ = loadAppSettings();
    discoveredGameDirs_ = discoverSteamCiv6Dirs();

    setWindowTitle(T("injciv6 — Linux Native"));
    resize(820, 480);
    setMinimumSize(720, 420);

    auto *central = new QWidget(this);
    auto *rootLay = new QHBoxLayout(central);
    rootLay->setContentsMargins(0, 0, 0, 0);
    rootLay->setSpacing(0);

    navList_ = new QListWidget(central);
    navList_->setFixedWidth(144);
    navList_->setIconSize(QSize(20, 20));
    navList_->setSpacing(3);
    navList_->setFrameShape(QFrame::NoFrame);
    navList_->setFocusPolicy(Qt::NoFocus);
    applyNavStyle();

    auto addNav = [&](const QString &label, QStyle::StandardPixmap icon) {
        auto *item = new QListWidgetItem(style()->standardIcon(icon), label, navList_);
        navList_->addItem(item);
    };
    addNav(T("Host"), QStyle::SP_ComputerIcon);
    addNav(T("Client"), QStyle::SP_DriveNetIcon);
    addNav(T("Status"), QStyle::SP_FileDialogDetailedView);
    addNav(T("Tools"), QStyle::SP_FileDialogListView);
    addNav(T("About"), QStyle::SP_MessageBoxInformation);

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
        for (int i = 0; i < navList_->count(); ++i) {
            if (auto *it = navList_->item(i)) {
                QFont f = it->font();
                f.setBold(i == row);
                it->setFont(f);
            }
        }
        if (auto *cur = navList_->item(row)) {
            setWindowTitle(cur->text() + " — injciv6");
        }
        if (row == 3) {
            reloadLogView();
            refreshAssetBadges();
        }
        if (row <= 1) {
            settings_.lastPage = row;
            saveAppSettings(settings_);
        }
    });

    int startPage = initialPage;
    if (startPage < 0 || startPage >= pages_->count()) {
        startPage = (settings_.lastPage >= 0 && settings_.lastPage <= 1) ? settings_.lastPage : 0;
    }
    navList_->setCurrentRow(startPage);
    if (initialToolsTab >= 0 && toolsTabs_ && initialToolsTab < toolsTabs_->count()) {
        toolsTabs_->setCurrentIndex(initialToolsTab);
    }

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
            hostRespBtn_->setText(T("Probe"));
            return;
        }
        auto now = std::chrono::steady_clock::now();
        if (now >= respDeadline_) {
            responder_.stop();
            respTimer_->stop();
            hostRespBtn_->setText(T("Probe"));
            setInfoBanner(hostInfoLbl_, LvNeutral, T("Probe responder stopped automatically after 120s."));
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

void MainWindow::changeEvent(QEvent *ev) {
    QMainWindow::changeEvent(ev);
    if (ev->type() == QEvent::PaletteChange || ev->type() == QEvent::ApplicationPaletteChange ||
        ev->type() == QEvent::StyleChange) {
        applyNavStyle();
    }
}

void MainWindow::applyNavStyle() {
    if (!navList_) return;
    const QPalette pal = QApplication::palette();
    const QColor win = pal.color(QPalette::Active, QPalette::Window);
    const QColor text = pal.color(QPalette::Active, QPalette::WindowText);
    const QColor border = pal.color(QPalette::Active, QPalette::Mid);
    QColor hi = pal.color(QPalette::Active, QPalette::Highlight);
    QColor hiText = pal.color(QPalette::Active, QPalette::HighlightedText);
    if (!hi.isValid() || hi == win) {
        hi = QColor(0x3D, 0xAE, 0xE9);
        hiText = Qt::white;
    }
    const QColor edge = (hi.lightness() < 160) ? hi.lighter(145) : hi.darker(130);
    const QString hoverBg = QString("rgba(%1,%2,%3,50)").arg(hi.red()).arg(hi.green()).arg(hi.blue());

    navList_->setStyleSheet(QString(
        "QListWidget {"
        "  background-color: %1;"
        "  color: %2;"
        "  border-right: 1px solid %3;"
        "  padding: 6px 6px;"
        "  outline: 0;"
        "}"
        "QListWidget::item {"
        "  color: %2;"
        "  padding: 8px 10px;"
        "  border-radius: 6px;"
        "  border-left: 3px solid transparent;"
        "}"
        "QListWidget::item:hover:!selected {"
        "  background-color: %4;"
        "}"
        "QListWidget::item:selected,"
        "QListWidget::item:selected:active,"
        "QListWidget::item:selected:!active {"
        "  background-color: %5;"
        "  color: %6;"
        "  border-left: 3px solid %7;"
        "}")
        .arg(win.name(), text.name(), border.name(), hoverBg, hi.name(), hiText.name(), edge.name()));
}

QWidget *MainWindow::buildHostPage() {
    auto *w = new QWidget;
    auto *lay = new QVBoxLayout(w);
    lay->setContentsMargins(16, 14, 16, 12);
    lay->setSpacing(10);

    lay->addWidget(new QLabel(T("Local Address (share with friends):")));

    auto *addrRow = new QHBoxLayout;
    hostAddrCombo_ = new QComboBox;
    hostAddrCombo_->addItem(T("Detecting network interfaces..."));
    auto *copyBtn = new QPushButton(T("Copy IP"));
    auto *codeBtn = new QPushButton(T("Share Code"));
    codeBtn->setToolTip(T("Copy compact ICV6-... share code (compatible with Windows & Linux injciv6)"));
    auto *invBtn = new QPushButton(T("Invite"));
    invBtn->setToolTip(T("Copy full invite message with address + share code"));
    hostRefreshBtn_ = new QPushButton(T("Refresh"));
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

    hostNetLbl_ = new QLabel(T("Checking..."));
    hostGameLbl_ = new QLabel(T("Not running"));
    hostInjLbl_ = new QLabel(T("Not injected"));
    hostFwLbl_ = new QLabel(T("Checking..."));

    statusGrid->addWidget(new QLabel(T("Network:")), 0, 0);
    statusGrid->addWidget(hostNetLbl_, 0, 1, 1, 2);
    statusGrid->addWidget(new QLabel(T("Game:")), 1, 0);
    statusGrid->addWidget(hostGameLbl_, 1, 1, 1, 2);
    statusGrid->addWidget(new QLabel(T("DLL:")), 2, 0);
    statusGrid->addWidget(hostInjLbl_, 2, 1, 1, 2);

    auto *fwRow = new QHBoxLayout;
    fwRow->setSpacing(6);
    hostFwBtn_ = new QPushButton(T("Allow"));
    hostFwBtn_->setToolTip(T("Open UDP 62056 and 62900-62999 in Linux firewall (firewalld/ufw via pkexec)"));
    hostRespBtn_ = new QPushButton(T("Probe"));
    hostRespBtn_->setToolTip(T("Temporarily answer client 'Test Connection' probes before opening a Civ6 lobby (120s)"));
    fwRow->addWidget(hostFwLbl_);
    fwRow->addWidget(hostFwBtn_);
    fwRow->addWidget(hostRespBtn_);
    fwRow->addStretch();

    statusGrid->addWidget(new QLabel(T("Firewall:")), 3, 0);
    statusGrid->addLayout(fwRow, 3, 1, 1, 2);

    auto *optRow = new QHBoxLayout;
    hostP2pCB_ = new QCheckBox(T("P2P Direct"));
    hostP2pCB_->setToolTip(T("Allow client-to-client hole punching with automatic host relay fallback"));
    hostPatchCB_ = new QCheckBox(T("Engine Patch"));
    hostPatchCB_->setToolTip(T("Fix Civ6 4+ player 'Retrieving host info' hang & ENet disconnect freeze"));
    hostAutoCB_ = new QCheckBox(T("Auto-Inject"));
    hostAutoCB_->setToolTip(T("Automatically apply/inject in Host mode when Civ6 starts"));
    optRow->addWidget(hostP2pCB_);
    optRow->addWidget(hostPatchCB_);
    optRow->addWidget(hostAutoCB_);
    optRow->addStretch();
    statusGrid->addLayout(optRow, 4, 0, 1, 3);
    statusGrid->setColumnStretch(1, 1);

    auto *btnCol = new QVBoxLayout;
    hostApplyBtn_ = new QPushButton(T("Inject / Apply\n(Host Mode)"));
    hostApplyBtn_->setMinimumSize(175, 72);
    QFont bf = hostApplyBtn_->font();
    bf.setBold(true);
    bf.setPointSize(bf.pointSize() + 1);
    hostApplyBtn_->setFont(bf);

    hostUnloadBtn_ = new QPushButton(T("Unload DLL"));
    hostUnloadBtn_->setMinimumHeight(30);
    hostUnloadBtn_->setEnabled(false);
    hostUnloadBtn_->setToolTip(T("Return to Civ6 main menu before unloading hookdll64.dll"));

    btnCol->addWidget(hostApplyBtn_);
    btnCol->addWidget(hostUnloadBtn_);
    btnCol->addStretch();

    midRow->addLayout(statusGrid, 1);
    midRow->addLayout(btnCol);
    lay->addLayout(midRow);

    lay->addStretch();
    lay->addWidget(makeHLine());
    hostInfoLbl_ = new QLabel(T("Ready. Start Civ6 via Steam Proton, then click Inject / Apply."));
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
    topRow->addWidget(new QLabel(T("Host Address / Share Code / Invite:")));
    topRow->addStretch();
    clientVlanCB_ = new QCheckBox(T("VLAN Auto-Search (Broadcast Fanout)"));
    clientVlanCB_->setChecked(settings_.clientVlanSearch);
    clientVlanCB_->setToolTip(T("Fan out LAN broadcast to all VLAN interfaces (ZeroTier/OpenVPN/n2n). Tailscale requires direct IP."));
    topRow->addWidget(clientVlanCB_);
    lay->addLayout(topRow);

    auto *inputRow = new QHBoxLayout;
    clientAddrEdit_ = new QLineEdit(settings_.clientHostInput);
    clientAddrEdit_->setPlaceholderText(T("Paste IPv6, IPv4, domain, ICV6-... share code, or invite text"));
    clientPasteBtn_ = new QPushButton(T("Paste"));
    clientProbeBtn_ = new QPushButton(T("Test Connection"));
    clientProbeBtn_->setToolTip(T("Send UDP probe to host ports 62056 & 62900"));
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

    clientNetLbl_ = new QLabel(T("Checking..."));
    clientGameLbl_ = new QLabel(T("Not running"));
    clientInjLbl_ = new QLabel(T("Not injected"));

    statusGrid->addWidget(new QLabel(T("Network:")), 0, 0);
    statusGrid->addWidget(clientNetLbl_, 0, 1);
    statusGrid->addWidget(new QLabel(T("Game:")), 1, 0);
    statusGrid->addWidget(clientGameLbl_, 1, 1);
    statusGrid->addWidget(new QLabel(T("DLL:")), 2, 0);
    statusGrid->addWidget(clientInjLbl_, 2, 1);

    auto *optRow = new QHBoxLayout;
    clientP2pCB_ = new QCheckBox(T("P2P Direct"));
    clientP2pCB_->setToolTip(T("Allow client-to-client hole punching with automatic host relay fallback"));
    clientPatchCB_ = new QCheckBox(T("Engine Patch"));
    clientPatchCB_->setToolTip(T("Fix Civ6 4+ player 'Retrieving host info' hang & ENet disconnect freeze"));
    clientAutoCB_ = new QCheckBox(T("Auto-Inject"));
    clientAutoCB_->setToolTip(T("Automatically apply/inject in Client mode when Civ6 starts"));
    optRow->addWidget(clientP2pCB_);
    optRow->addWidget(clientPatchCB_);
    optRow->addWidget(clientAutoCB_);
    optRow->addStretch();
    statusGrid->addLayout(optRow, 3, 0, 1, 2);
    statusGrid->setColumnStretch(1, 1);

    auto *btnCol = new QVBoxLayout;
    clientApplyBtn_ = new QPushButton(T("Inject / Apply\n(Client Mode)"));
    clientApplyBtn_->setMinimumSize(175, 72);
    QFont bf = clientApplyBtn_->font();
    bf.setBold(true);
    bf.setPointSize(bf.pointSize() + 1);
    clientApplyBtn_->setFont(bf);

    clientUnloadBtn_ = new QPushButton(T("Unload DLL"));
    clientUnloadBtn_->setMinimumHeight(30);
    clientUnloadBtn_->setEnabled(false);
    clientUnloadBtn_->setToolTip(T("Return to Civ6 main menu before unloading hookdll64.dll"));

    btnCol->addWidget(clientApplyBtn_);
    btnCol->addWidget(clientUnloadBtn_);
    btnCol->addStretch();

    midRow->addLayout(statusGrid, 1);
    midRow->addLayout(btnCol);
    lay->addLayout(midRow);

    lay->addStretch();
    lay->addWidget(makeHLine());
    clientInfoLbl_ = new QLabel(T("Enter host address or share code, test connection, then inject/apply."));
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
    addField(0, 0, T("Role:"), stRoleLbl_);
    addField(0, 1, T("Local VIP:"), stLocalVipLbl_);
    addField(0, 2, T("Host VIP:"), stHostVipLbl_);
    addField(0, 3, T("Patch:"), stPatchLbl_);
    addField(1, 0, T("Mode:"), stModeLbl_);
    addField(1, 1, T("Traffic:"), stTrafficLbl_);
    addField(1, 2, T("Direct/Relay:"), stRelayLbl_);
    addField(1, 3, T("Errors:"), stErrLbl_);
    lay->addLayout(grid);
    lay->addWidget(makeHLine());

    auto *midRow = new QHBoxLayout;
    peerTable_ = new QTableWidget(0, 7);
    peerTable_->setHorizontalHeaderLabels(
        {T("Role"), T("Virtual IP"), T("Real Address"), T("Link"), T("State"), T("RTT"), T("Tx/Rx")});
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
    stSummaryLbl_ = new QLabel(T("Civ6 not running"));
    stSummaryLbl_->setWordWrap(true);
    lay->addWidget(stSummaryLbl_);

    return w;
}

QWidget *MainWindow::buildToolsPage() {
    auto *w = new QWidget;
    auto *lay = new QVBoxLayout(w);
    lay->setContentsMargins(14, 12, 14, 10);
    lay->setSpacing(8);

    toolsTabs_ = new QTabWidget;

    // --- Tab 1: Network & Files ---
    auto *netTab = new QWidget;
    auto *netLay = new QVBoxLayout(netTab);
    auto *btnRow = new QHBoxLayout;
    toolsDiagBtn_ = new QPushButton(T("Run Diagnostics"));
    toolsFwBtn_ = new QPushButton(T("Allow Firewall"));
    auto *openCfgBtn = new QPushButton(T("Open Config"));
    auto *openLogBtn = new QPushButton(T("Open Log"));
    auto *openDirBtn = new QPushButton(T("Game Folder"));
    btnRow->addWidget(toolsDiagBtn_);
    btnRow->addWidget(toolsFwBtn_);
    btnRow->addWidget(openCfgBtn);
    btnRow->addWidget(openLogBtn);
    btnRow->addWidget(openDirBtn);
    btnRow->addStretch();
    netLay->addLayout(btnRow);

    auto *badgeGrid = new QGridLayout;
    toolsV6Lbl_ = new QLabel(T("Checking..."));
    toolsV4Lbl_ = new QLabel(T("Checking..."));
    toolsDnsLbl_ = new QLabel(T("Checking..."));
    toolsVlanLbl_ = new QLabel(T("Checking..."));
    toolsFwLbl_ = new QLabel(T("Checking..."));
    badgeGrid->addWidget(new QLabel("IPv6:"), 0, 0);          badgeGrid->addWidget(toolsV6Lbl_, 0, 1);
    badgeGrid->addWidget(new QLabel("IPv4:"), 0, 2);          badgeGrid->addWidget(toolsV4Lbl_, 0, 3);
    badgeGrid->addWidget(new QLabel("DNSv6:"), 0, 4);         badgeGrid->addWidget(toolsDnsLbl_, 0, 5);
    badgeGrid->addWidget(new QLabel("VLAN:"), 1, 0);          badgeGrid->addWidget(toolsVlanLbl_, 1, 1, 1, 2);
    badgeGrid->addWidget(new QLabel(T("Firewall:")), 1, 3);   badgeGrid->addWidget(toolsFwLbl_, 1, 4, 1, 2);
    netLay->addLayout(badgeGrid);

    diagDetailEdit_ = new QPlainTextEdit;
    diagDetailEdit_->setReadOnly(true);
    diagDetailEdit_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    netLay->addWidget(diagDetailEdit_, 1);
    toolsTabs_->addTab(netTab, T("Network & Files"));

    // --- Tab 2: Logs & Errors ---
    auto *logTab = new QWidget;
    auto *logLay = new QVBoxLayout(logTab);
    auto *logRow = new QHBoxLayout;
    auto *refLogBtn = new QPushButton(T("Refresh"));
    auto *copyLogBtn = new QPushButton(T("Copy"));
    errCodeEdit_ = new QLineEdit;
    errCodeEdit_->setMaximumWidth(84);
    errCodeEdit_->setPlaceholderText(T("e.g. 10054"));
    errCodeResultLbl_ = new QLabel(T("Enter WSA/Windows error code to look up"));
    logRow->addWidget(refLogBtn);
    logRow->addWidget(copyLogBtn);
    logRow->addWidget(new QLabel(T("Code:")));
    logRow->addWidget(errCodeEdit_);
    logRow->addWidget(errCodeResultLbl_, 1);
    logLay->addLayout(logRow);

    logViewEdit_ = new QPlainTextEdit;
    logViewEdit_->setReadOnly(true);
    logViewEdit_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    logLay->addWidget(logViewEdit_, 1);

    logScanLbl_ = new QLabel(T("No log loaded yet."));
    logLay->addWidget(logScanLbl_);
    toolsTabs_->addTab(logTab, T("Logs"));

    // --- Tab 3: Settings & Proton ---
    auto *setTab = new QWidget;
    auto *setLay = new QVBoxLayout(setTab);
    auto *form = new QGridLayout;

    gameDirEdit_ = new QLineEdit(settings_.gameDirOverride);
    gameDirEdit_->setPlaceholderText(discoveredGameDirs_.isEmpty()
                                         ? T("Auto-detected when Civ6 runs (or browse Win64Steam)")
                                         : (T("Auto") + ": " + discoveredGameDirs_.first()));
    auto *browseGameBtn = new QPushButton(T("Browse..."));

    dllDirEdit_ = new QLineEdit(settings_.dllDirOverride);
    dllDirEdit_->setPlaceholderText(T("Default: ./bin (next to executable)"));
    auto *browseDllBtn = new QPushButton(T("Browse..."));

    customProcEdit_ = new QLineEdit(settings_.customProcesses.join(", "));
    customProcEdit_->setPlaceholderText(T("Leave empty for CivilizationVI_DX12.exe, CivilizationVI.exe"));

    form->addWidget(new QLabel(T("Civ6 Binaries Dir:")), 0, 0);
    form->addWidget(gameDirEdit_, 0, 1);
    form->addWidget(browseGameBtn, 0, 2);

    form->addWidget(new QLabel(T("DLL/Injector Dir:")), 1, 0);
    form->addWidget(dllDirEdit_, 1, 1);
    form->addWidget(browseDllBtn, 1, 2);

    form->addWidget(new QLabel(T("Custom Exes:")), 2, 0);
    form->addWidget(customProcEdit_, 2, 1, 1, 2);
    setLay->addLayout(form);

    assetStatusLbl_ = new QLabel;
    assetStatusLbl_->setWordWrap(true);
    setLay->addWidget(assetStatusLbl_);

    auto *advRow = new QHBoxLayout;
    mtuCB_ = new QCheckBox(T("MTU 1200 Clamp (small packets for mobile hotspots/tunnels)"));
    mtuCB_->setChecked(settings_.mtuClamp1200);
    advRow->addWidget(mtuCB_);
    advRow->addStretch();
    setLay->addLayout(advRow);

    auto *advRow2 = new QHBoxLayout;
    langCombo_ = new QComboBox;
    langCombo_->addItem(T("Auto (System)"), "auto");
    langCombo_->addItem("English", "en");
    langCombo_->addItem(QString::fromUtf8("简体中文"), "zh_CN");
    int langIdx = langCombo_->findData(settings_.language);
    langCombo_->setCurrentIndex(langIdx >= 0 ? langIdx : 0);

    logLevelCombo_ = new QComboBox;
    logLevelCombo_->addItems({"off", "error", "info", "debug"});
    int lvIdx = logLevelCombo_->findText(settings_.logLevel);
    logLevelCombo_->setCurrentIndex(lvIdx >= 0 ? lvIdx : 2);
    auto *saveSetBtn = new QPushButton(T("Save Settings"));

    advRow2->addWidget(new QLabel(T("Language:")));
    advRow2->addWidget(langCombo_);
    advRow2->addSpacing(12);
    advRow2->addWidget(new QLabel(T("Log Level:")));
    advRow2->addWidget(logLevelCombo_);
    advRow2->addStretch();
    advRow2->addWidget(saveSetBtn);
    setLay->addLayout(advRow2);

    auto *tips = new QPlainTextEdit;
    tips->setReadOnly(true);
    tips->setPlainText(T(
        "Linux / Steam Proton Notes:\n"
        "1. Run the Windows version of Civ6 via Steam Play (Proton / Proton-GE) so multiplayer matches Windows peers and engine patches apply.\n"
        "2. Build Windows binaries on Linux by installing x86_64 MinGW-w64 (x86_64-w64-mingw32-g++) via your distro's package manager and running `make core`.\n"
        "3. Inject while on the Civ6 Main Menu BEFORE clicking Multiplayer -> Local Network -> Create Game (so hookdll64.dll catches bind() for IPv6).\n"
        "4. Config changes (injciv6-config.json) hot-reload automatically within 500 ms; live peer/topology telemetry uses <game_dir>/injciv6-state.bin.\n"
        "5. For IPv6 hosting, allow UDP 62056 & 62900-62999 in your Linux firewall (firewalld/ufw/nftables) AND check your router's inbound IPv6 firewall."));
    setLay->addWidget(tips, 1);
    toolsTabs_->addTab(setTab, T("Settings & Proton"));

    lay->addWidget(toolsTabs_, 1);
    toolsInfoLbl_ = new QLabel(T("Ready."));
    lay->addWidget(toolsInfoLbl_);

    connect(toolsDiagBtn_, &QPushButton::clicked, this, [this]() {
        refreshNetworkAsync();
        refreshFirewallAsync();
    });
    connect(toolsFwBtn_, &QPushButton::clicked, this, [this]() { onToggleFirewall(toolsInfoLbl_); });
    connect(openCfgBtn, &QPushButton::clicked, this, [this]() {
        QString d = effectiveGameDir();
        if (d.isEmpty()) { setInfoBanner(toolsInfoLbl_, LvWarn, T("Game directory unknown. Start Civ6 or set it in Settings.")); return; }
        QString p = QDir(d).filePath(kConfigFileName);
        if (!QFileInfo::exists(p)) { setInfoBanner(toolsInfoLbl_, LvWarn, T("injciv6-config.json does not exist yet.")); return; }
        openDesktopPath(p);
    });
    connect(openLogBtn, &QPushButton::clicked, this, [this]() {
        QString d = effectiveGameDir();
        if (d.isEmpty()) { setInfoBanner(toolsInfoLbl_, LvWarn, T("Game directory unknown.")); return; }
        QString p = QDir(d).filePath(kLogFileName);
        if (!QFileInfo::exists(p)) { setInfoBanner(toolsInfoLbl_, LvWarn, T("injciv6-log.txt does not exist yet.")); return; }
        openDesktopPath(p);
    });
    connect(openDirBtn, &QPushButton::clicked, this, [this]() {
        QString d = effectiveGameDir();
        if (d.isEmpty()) { setInfoBanner(toolsInfoLbl_, LvWarn, T("Game directory unknown.")); return; }
        openDesktopPath(d);
    });
    connect(refLogBtn, &QPushButton::clicked, this, &MainWindow::reloadLogView);
    connect(copyLogBtn, &QPushButton::clicked, this, [this]() {
        QString t = logViewEdit_->toPlainText();
        if (t.trimmed().isEmpty()) { setInfoBanner(toolsInfoLbl_, LvWarn, T("No log text to copy.")); return; }
        QApplication::clipboard()->setText(t);
        setInfoBanner(toolsInfoLbl_, LvOk, T("Copied log to clipboard."));
    });
    connect(errCodeEdit_, &QLineEdit::textChanged, this, &MainWindow::onErrorCodeLookup);
    connect(browseGameBtn, &QPushButton::clicked, this, &MainWindow::onBrowseGameDir);
    connect(browseDllBtn, &QPushButton::clicked, this, &MainWindow::onBrowseDllDir);
    connect(saveSetBtn, &QPushButton::clicked, this, &MainWindow::onSaveSettingsTab);
    connect(langCombo_, &QComboBox::currentIndexChanged, this, [this](int idx) {
        if (idx < 0 || !langCombo_) return;
        QString newLang = langCombo_->itemData(idx).toString();
        if (newLang == settings_.language) return;
        settings_.language = newLang;
        saveAppSettings(settings_);
        emit languageReloadRequested(newLang, geometry(), navList_->currentRow(),
                                     toolsTabs_ ? toolsTabs_->currentIndex() : 2);
    });

    return w;
}

QWidget *MainWindow::buildAboutPage() {
    auto *w = new QWidget;
    auto *lay = new QVBoxLayout(w);
    lay->setContentsMargins(20, 20, 20, 16);
    lay->setSpacing(10);

    auto *title = new QLabel(T("injciv6 — Native Linux Qt6 Frontend (v0.4.0)"));
    QFont tf = title->font();
    tf.setBold(true);
    tf.setPointSize(tf.pointSize() + 3);
    title->setFont(tf);
    lay->addWidget(title);

    auto *desc = new QLabel(T(
        "Direct IPv4/IPv6 LAN discovery, Host-Master virtual overlay (169.254.254.0/24), "
        "P2P hole punching with host relay fallback, and Civ6 multiplayer engine bugfixes — "
        "controlled from a native Linux Wayland/KDE Qt6 GUI for Civ6 running under Steam Proton.\n\n"
        "• Wire protocol: ICV6 v2 (100% cross-play compatible with Windows injciv6 v0.4.0)\n"
        "• Share codes: ICV6-XXXX-... Crockford Base32 + CRC8 (compatible with Windows GUI)\n"
        "• Zero conflict: Windows injciv6-gui, hookdll, and injector remain intact."));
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

    int gameLv = running ? LvOk : LvBad;
    QString runtimeTag = proc_.protonName().isEmpty() ? QString() : (" · " + proc_.protonName());
    QString gameTxt = running ? T("Running (%1%2 · PID %3)").arg(proc_.kindLabel(), runtimeTag).arg(proc_.linuxPid)
                              : T("Not running");
    QString gameTip = running ? QString("Path: %1\nRuntime: %2\nSniper: %3\nPrefix: %4")
                                    .arg(proc_.exeLinuxPath,
                                         proc_.protonDir.isEmpty() ? proc_.wineLoader : proc_.protonDir,
                                         proc_.sniperEntry.isEmpty() ? "(direct)" : proc_.sniperEntry,
                                         proc_.winePrefix)
                              : (effectiveGameDir().isEmpty() ? "Start Civ6 via Steam Proton-GE / Proton"
                                                              : effectiveGameDir());
    setStatusBadge(hostGameLbl_, gameLv, gameTxt, gameTip);
    setStatusBadge(clientGameLbl_, gameLv, gameTxt, gameTip);

    int injLv = LvNeutral;
    QString injTxt = T("Not injected");
    QString injTip;
    if (!running) {
        injLv = LvNeutral;
        injTxt = T("Not injected");
    } else if (busy) {
        injLv = LvBusy;
        injTxt = busyLabel_.isEmpty() ? T("Working...") : busyLabel_;
    } else if (liveSnap) {
        QString role = snap_.role == ICV6_ROLE_HOST ? T("Host") : T("Client");
        injTip = QString("DLL v%1 · %2").arg(snap_.versionString(), role);
        if (snap_.dllState == ICV6_DLL_ERROR) {
            injLv = LvBad;
            injTxt = T("Error");
            injTip = snap_.lastError;
        } else if (!snap_.hasFlag(ICV6_FLAG_HOOKS_ACTIVE)) {
            injLv = LvWarn;
            injTxt = T("Initializing...");
        } else if (snap_.role == ICV6_ROLE_HOST && snap_.hasFlag(ICV6_FLAG_LOBBY_ACTIVE)) {
            injLv = LvOk;
            injTxt = T("Lobby Open (%1 player(s))").arg(snap_.peers.size() + 1);
        } else if (snap_.role == ICV6_ROLE_CLIENT && snap_.hasFlag(ICV6_FLAG_HOST_CONNECTED)) {
            injLv = LvOk;
            injTxt = snap_.hostRttMs >= 0 ? T("Connected to Host (%1 ms)").arg(snap_.hostRttMs)
                                          : T("Connected to Host");
        } else {
            injLv = LvOk;
            injTxt = T("Injected (%1)").arg(role);
        }
    } else if (proc_.dllLoaded) {
        injLv = LvWarn;
        injTxt = T("Injected (no state file)");
        injTip = T("hookdll64.dll is loaded, but injciv6-state.bin is absent (using an upstream DLL without the Wine bridge). Config hot-reload and logs still work.");
    } else {
        injLv = LvBad;
        injTxt = T("Not injected");
    }
    setStatusBadge(hostInjLbl_, injLv, injTxt, injTip);
    setStatusBadge(clientInjLbl_, injLv, injTxt, injTip);

    QString curRole = liveSnap ? (snap_.role == ICV6_ROLE_HOST ? "host" : "client") : QString();
    if (busy) {
        hostApplyBtn_->setText(busyLabel_);
        clientApplyBtn_->setText(busyLabel_);
    } else {
        if (injected && curRole == "client") hostApplyBtn_->setText(T("Switch to\nHost Mode"));
        else if (injected) hostApplyBtn_->setText(T("Hot-Reload\nHost Config"));
        else if (!running && !effectiveGameDir().isEmpty()) hostApplyBtn_->setText(T("Save Host\nConfig"));
        else hostApplyBtn_->setText(T("Inject / Apply\n(Host Mode)"));

        if (injected && curRole == "host") clientApplyBtn_->setText(T("Switch to\nClient Mode"));
        else if (injected) clientApplyBtn_->setText(T("Hot-Reload\nHost Address"));
        else if (!running && !effectiveGameDir().isEmpty()) clientApplyBtn_->setText(T("Save Client\nConfig"));
        else clientApplyBtn_->setText(T("Inject / Apply\n(Client Mode)"));
    }

    hostApplyBtn_->setEnabled(!busy);
    clientApplyBtn_->setEnabled(!busy);
    hostUnloadBtn_->setEnabled(!busy && running && injected);
    clientUnloadBtn_->setEnabled(!busy && running && injected);
    hostFwBtn_->setEnabled(!busy);
    toolsFwBtn_->setEnabled(!busy);
    hostRespBtn_->setEnabled(!(injected && curRole == "host") || responder_.running());

    if (!liveSnap) {
        for (QLabel *l : {stRoleLbl_, stLocalVipLbl_, stHostVipLbl_, stPatchLbl_,
                          stModeLbl_, stTrafficLbl_, stRelayLbl_, stErrLbl_}) {
            setStatusBadge(l, LvNeutral, "-");
        }
        peerTable_->setRowCount(0);
        topoWidget_->setSnapshot(nullptr, running, proc_.dllLoaded);
        if (!running) setInfoBanner(stSummaryLbl_, LvNeutral, T("Civ6 is not running."));
        else if (proc_.dllLoaded) {
            setInfoBanner(stSummaryLbl_, LvWarn,
                          T("hookdll64.dll is loaded, but injciv6-state.bin is absent (using an upstream DLL without the Wine bridge). Config hot-reload and logs still work."));
        } else {
            setInfoBanner(stSummaryLbl_, LvNeutral, T("Civ6 is running (not injected yet)."));
        }
        return;
    }

    setStatusBadge(stRoleLbl_, LvOk, snap_.role == ICV6_ROLE_HOST ? T("Host") : T("Client"));
    setStatusBadge(stLocalVipLbl_, LvNeutral, snap_.localVip.isEmpty() ? "-" : snap_.localVip);
    setStatusBadge(stHostVipLbl_, LvNeutral, snap_.hostVip.isEmpty() ? "-" : snap_.hostVip);
    auto [pLv, pTxt] = patchSummary(snap_.patchStatus);
    setStatusBadge(stPatchLbl_, pLv, pTxt);

    QString mode = modeNameShort(snap_.mode) + (snap_.hasFlag(ICV6_FLAG_P2P_ENABLED) ? " / P2P" : (" / " + T("Host Relay")));
    setStatusBadge(stModeLbl_, LvNeutral, mode);
    setStatusBadge(stTrafficLbl_, LvNeutral, QString("%1 / %2").arg(humanBytes(snap_.txBytes), humanBytes(snap_.rxBytes)));
    setStatusBadge(stRelayLbl_, LvNeutral, QString("%1 / %2").arg(snap_.directPackets).arg(snap_.relayedPackets));

    if (snap_.lastWsaError != 0) {
        setStatusBadge(stErrLbl_, LvWarn, QString("WSA %1").arg(snap_.lastWsaError), translateErrorCode(snap_.lastWsaError));
    } else if (snap_.droppedPackets > 0) {
        setStatusBadge(stErrLbl_, LvNeutral, T("Drop %1").arg(snap_.droppedPackets));
    } else {
        setStatusBadge(stErrLbl_, LvOk, T("None"));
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

        setCell(0, pe.isHost ? T("Host") : T("Peer"));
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
        setInfoBanner(stSummaryLbl_, LvBad, T("DLL Error: %1").arg(snap_.lastError));
    } else if (snap_.peers.isEmpty()) {
        setInfoBanner(stSummaryLbl_, LvNeutral,
                      T("DLL v%1 active · No peers connected yet · Reloads: %2")
                          .arg(snap_.versionString())
                          .arg(snap_.configReloadCount));
    } else {
        setInfoBanner(stSummaryLbl_, LvOk,
                      T("Connected: %1 peer(s) (%2 direct / %3 relay) · Config reloads: %4")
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
    toolsDiagBtn_->setText(T("Checking..."));
    setStatusBadge(hostNetLbl_, LvBusy, T("Checking..."));
    setStatusBadge(clientNetLbl_, LvBusy, T("Checking..."));
    setStatusBadge(toolsV6Lbl_, LvBusy, T("Checking..."));
    setStatusBadge(toolsV4Lbl_, LvBusy, T("Checking..."));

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
    toolsDiagBtn_->setText(T("Run Diagnostics"));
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
        hostAddrCombo_->addItem(T("No usable network address found"));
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
    QString netTxt = T("LAN IPv4 Only");
    if (hasV6 && rep.ipv6.ok && !vlans.isEmpty())      { netLv = LvOk;   netTxt = T("IPv6 + VLAN"); }
    else if (hasV6 && rep.ipv6.ok)                     { netLv = LvOk;   netTxt = T("IPv6 Ready"); }
    else if (hasV6 && !vlans.isEmpty())                { netLv = LvOk;   netTxt = T("IPv6 (local) + VLAN"); }
    else if (hasV6)                                    { netLv = LvWarn; netTxt = T("IPv6 (no internet)"); }
    else if (!vlans.isEmpty())                         { netLv = LvOk;   netTxt = T("VLAN: %1").arg(vlans.first()); }
    else if (rep.localAddrs.isEmpty())                 { netLv = LvBad;  netTxt = T("No network"); }

    QString netTip = QString("IPv6: %1 · IPv4: %2\nIPv6: %3\nVLAN: %4")
                         .arg(rep.ipv6.ok ? T("OK") : T("Failed"), rep.ipv4.ok ? T("OK") : T("Failed"),
                              rep.localV6.isEmpty() ? T("None") : rep.localV6.join(", "),
                              vlans.isEmpty() ? T("None") : vlans.join(", "));
    setStatusBadge(hostNetLbl_, netLv, netTxt, netTip);
    setStatusBadge(clientNetLbl_, netLv, netTxt, netTip);

    setStatusBadge(toolsV6Lbl_, (hasV6 && rep.ipv6.ok) ? LvOk : (hasV6 ? LvWarn : LvBad),
                   (hasV6 && rep.ipv6.ok) ? T("OK") : (hasV6 ? T("No Internet") : T("None")));
    setStatusBadge(toolsV4Lbl_, rep.ipv4.ok ? LvOk : LvWarn,
                   rep.ipv4.ok ? (rep.ipv4Nat ? T("OK (NAT)") : T("OK")) : T("No Internet"));
    setStatusBadge(toolsDnsLbl_, rep.dnsV6 ? LvOk : LvWarn, rep.dnsV6 ? T("OK") : T("Failed"));
    setStatusBadge(toolsVlanLbl_, vlans.isEmpty() ? LvNeutral : LvOk,
                   vlans.isEmpty() ? T("None") : vlans.first(), vlans.join("\n"));

    QString detail;
    detail += T("Diagnostics completed at %1 (%2 ms)\n")
                  .arg(QTime::currentTime().toString("HH:mm:ss"))
                  .arg(rep.elapsedMs);
    if (hasV6) detail += T("Global IPv6: ") + rep.localV6.join(", ") + "\n";
    if (!rep.ipv4.publicIP.isEmpty()) detail += T("Outbound IPv4: ") + rep.ipv4.publicIP + "\n";
    detail += T("\nActive Linux Interfaces:\n");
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
        setStatusBadge(hostFwLbl_, LvOk, T("Not blocking"), fw.summary);
        setStatusBadge(toolsFwLbl_, LvOk, T("Not blocking"), fw.summary);
        hostFwBtn_->setText(T("Check"));
        toolsFwBtn_->setText(T("Check Firewall"));
        return;
    }
    if (fw.portsOpen) {
        setStatusBadge(hostFwLbl_, LvOk, T("Allowed"), fw.summary);
        setStatusBadge(toolsFwLbl_, LvOk, T("Allowed"), fw.summary);
        hostFwBtn_->setText(T("Revert"));
        toolsFwBtn_->setText(T("Revert Firewall"));
    } else {
        setStatusBadge(hostFwLbl_, LvWarn, T("Blocked"), fw.summary);
        setStatusBadge(toolsFwLbl_, LvWarn, T("Blocked"), fw.summary);
        hostFwBtn_->setText(T("Allow"));
        toolsFwBtn_->setText(T("Allow Firewall"));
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
    if (!a) { setInfoBanner(hostInfoLbl_, LvWarn, T("No address available.")); return; }
    QApplication::clipboard()->setText(a->addr.toString());
    setInfoBanner(hostInfoLbl_, LvOk, T("Copied IP: %1").arg(a->addr.toString()));
}

void MainWindow::onHostCopyShareCode() {
    const auto *a = selectedHostAddr();
    if (!a) { setInfoBanner(hostInfoLbl_, LvWarn, T("No address available.")); return; }
    QString err;
    QString code = encodeShareCode(a->addr, &err);
    if (code.isEmpty()) { setInfoBanner(hostInfoLbl_, LvBad, err); return; }
    QApplication::clipboard()->setText(code);
    setInfoBanner(hostInfoLbl_, LvOk, T("Copied share code: %1").arg(code));
}

void MainWindow::onHostCopyInvite() {
    const auto *a = selectedHostAddr();
    if (!a) { setInfoBanner(hostInfoLbl_, LvWarn, T("No address available.")); return; }
    QString code = encodeShareCode(a->addr);
    QApplication::clipboard()->setText(buildInviteText(a->addr.toString(), code));
    setInfoBanner(hostInfoLbl_, LvOk, T("Copied invite text (IP + Share Code) to clipboard."));
}

void MainWindow::onHostToggleResponder() {
    if (responder_.running()) {
        responder_.stop();
        respTimer_->stop();
        hostRespBtn_->setText(T("Probe"));
        setInfoBanner(hostInfoLbl_, LvNeutral, T("Probe responder stopped."));
        return;
    }
    if (hasSnap_ && snap_.alive && snap_.role == ICV6_ROLE_HOST) {
        setInfoBanner(hostInfoLbl_, LvNeutral,
                      T("Already injected in Host mode — hookdll64.dll answers probes automatically."));
        return;
    }
    QPointer<MainWindow> self(this);
    responder_.setOnHit([self](const QString &from) {
        if (!self) return;
        QMetaObject::invokeMethod(self, [self, from]() {
            if (self) self->setInfoBanner(self->hostInfoLbl_, LvOk, T("Received probe from: %1").arg(from));
        }, Qt::QueuedConnection);
    });
    QStringList okList, failList;
    QString err;
    if (!responder_.start(okList, failList, &err)) {
        setInfoBanner(hostInfoLbl_, LvBad, T("Failed to start probe responder: %1").arg(err));
        return;
    }
    respDeadline_ = std::chrono::steady_clock::now() + std::chrono::seconds(120);
    respTimer_->start();
    hostRespBtn_->setText(T("Stop"));
    QString msg = T("Probe responder listening on %1 (auto-stops in 120s or on inject).").arg(okList.join(", "));
    if (!failList.isEmpty()) msg += T(" Partial failures: %1").arg(failList.join("; "));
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
            setStatusBadge(clientParseLbl_, LvOk, T("VLAN broadcast fanout mode (no host IP required)"));
        } else {
            setStatusBadge(clientParseLbl_, LvWarn, T("VLAN broadcast mode (no active VLAN interface detected)"));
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
        setStatusBadge(clientParseLbl_, LvBad, T("Invalid: %1").arg(parseClientErr_));
        return;
    }
    QString msg = QString("%1: %2").arg(addrKindName(parsedClient_.kind), parsedClient_.host);
    int lv = LvOk;
    if (parsedClient_.kind == AddrKind::IPv6 && hasDiag_ && diag_.localV6.isEmpty()) {
        msg += T(" (this machine has no global IPv6)");
        lv = LvWarn;
    }
    if (!parsedClient_.warn.isEmpty()) msg += " · " + parsedClient_.warn;
    setStatusBadge(clientParseLbl_, lv, msg, parsedClient_.desc);
}

void MainWindow::onClientPaste() {
    QString t = QApplication::clipboard()->text().trimmed();
    if (t.isEmpty()) {
        setInfoBanner(clientInfoLbl_, LvWarn, T("Clipboard is empty."));
        return;
    }
    clientAddrEdit_->setText(t);
    clientAddrEdit_->setFocus();
}

void MainWindow::onClientProbe() {
    if (clientVlanCB_->isChecked()) return;
    if (!hasParsedClient_) {
        setInfoBanner(clientInfoLbl_, LvBad,
                      parseClientErr_.isEmpty() ? T("Enter a host address first.") : parseClientErr_);
        clientAddrEdit_->setFocus();
        return;
    }
    if (probeBusy_.exchange(true)) return;
    HostInput target = parsedClient_;
    clientProbeBtn_->setEnabled(false);
    clientProbeBtn_->setText(T("Testing..."));
    probeSummaryLevel_ = LvBusy;
    probeSummaryText_ = T("Probing %1 (UDP 62056 / 62900)...").arg(target.host);
    probeSummaryTip_.clear();
    updateClientParseLabel();

    QPointer<MainWindow> self(this);
    std::thread([self, target]() {
        ProbeReport rep = probeHost(target, 2500);
        if (!self) return;
        QMetaObject::invokeMethod(self, [self, target, rep]() {
            if (!self) return;
            self->probeBusy_.store(false);
            self->clientProbeBtn_->setText(T("Test Connection"));
            self->clientProbeBtn_->setEnabled(!self->clientVlanCB_->isChecked());
            self->probedHost_ = target.host;
            self->probeSummaryTip_ = rep.title + "\n" + rep.detail;
            switch (rep.best) {
            case ProbeOutcome::OK:
                self->probeSummaryLevel_ = LvOk;
                if (rep.bestResp.responder_kind == icv6::RESP_DLL && rep.bestResp.lobby_active) {
                    self->probeSummaryText_ = T("Reachable (%1 ms · Host lobby open, %2 peer(s))")
                                                  .arg(rep.bestRttMs).arg(rep.bestResp.peer_count);
                } else if (rep.bestResp.responder_kind == icv6::RESP_DLL) {
                    self->probeSummaryText_ = T("Reachable (%1 ms · Host DLL ready)").arg(rep.bestRttMs);
                } else {
                    self->probeSummaryText_ = T("Reachable (%1 ms · Host helper online)").arg(rep.bestRttMs);
                }
                addRecentHost(self->settings_, target.host);
                saveAppSettings(self->settings_);
                break;
            case ProbeOutcome::ConnReset:
                self->probeSummaryLevel_ = LvWarn;
                self->probeSummaryText_ = T("Host reachable, but 62056/62900 not listening yet");
                break;
            case ProbeOutcome::Timeout:
                self->probeSummaryLevel_ = LvBad;
                self->probeSummaryText_ = T("Timed out (firewall/router block or wrong IP)");
                break;
            case ProbeOutcome::NoRoute:
                self->probeSummaryLevel_ = LvBad;
                self->probeSummaryText_ = T("No route (check IPv6 or VLAN connection)");
                break;
            case ProbeOutcome::ResolveFail:
                self->probeSummaryLevel_ = LvBad;
                self->probeSummaryText_ = T("DNS resolution failed");
                break;
            default:
                self->probeSummaryLevel_ = LvBad;
                self->probeSummaryText_ = T("Probe failed: %1").arg(rep.detail);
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
            setInfoBanner(clientInfoLbl_, LvBad,
                          parseClientErr_.isEmpty() ? T("Enter a host address first.") : parseClientErr_);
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
        setInfoBanner(infoTarget, LvWarn, T("Another operation is already in progress."));
        return;
    }

    responder_.stop();
    respTimer_->stop();
    hostRespBtn_->setText(T("Probe"));

    const QString gameDir = effectiveGameDir();
    const Civ6Process curProc = proc_;
    const AppSettings curSettings = settings_;
    busyLabel_ = curProc.valid() ? (curProc.dllLoaded ? T("Reloading...") : T("Injecting...")) : T("Saving...");
    updateAllPagesState();

    QPointer<MainWindow> self(this);
    std::thread([self, patch, allowInject, infoTarget, recentHost, gameDir, curProc, curSettings]() {
        QString msg;
        QString err;
        bool ok = false;

        do {
            if (gameDir.isEmpty()) {
                err = T("Civ6 directory not found. Start Civ6 via Steam Proton or set the Win64Steam folder in Tools -> Settings.");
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
                msg = T("Saved %1 (seq %2). Start Civ6 via Steam Proton, then click Inject.")
                          .arg(QDir(gameDir).filePath(kConfigFileName))
                          .arg(cfg.configSeq);
                break;
            }

            if (curProc.dllLoaded) {
                ok = true;
                msg = T("Config updated (seq %1) — hookdll64.dll will hot-reload within 500 ms (no restart needed).")
                          .arg(cfg.configSeq);
                break;
            }

            if (!allowInject) {
                ok = true;
                msg = T("Config saved (not injected).");
                break;
            }

            QString injOut;
            if (!runProtonInjector(curProc, curSettings.dllDirOverride, false, &injOut, &err)) {
                break;
            }
            ok = true;
            msg = T("Injected hookdll64.dll into Civ6 successfully!");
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
        setInfoBanner(infoTarget, LvWarn, T("Civ6 is not running."));
        return;
    }
    if (hasSnap_ && snap_.alive &&
        (snap_.hasFlag(ICV6_FLAG_GAME_SOCKET_ACTIVE) || snap_.hasFlag(ICV6_FLAG_LOBBY_ACTIVE))) {
        auto ans = QMessageBox::warning(
            this, T("Confirm Unload"),
            T("Civ6 appears to be inside an active multiplayer lobby or match!\n\n"
              "Unloading hookdll64.dll mid-game can freeze or disconnect the session. "
              "Return to the main menu first.\n\nUnload anyway?"),
            QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
        if (ans != QMessageBox::Yes) return;
    }
    if (opBusy_.exchange(true)) return;
    busyLabel_ = T("Unloading...");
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
                self->setInfoBanner(infoTarget, LvOk, T("Unloaded hookdll64.dll cleanly."));
            } else {
                self->setInfoBanner(infoTarget, LvBad, T("Unload failed: %1").arg(err));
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
        setInfoBanner(infoTarget, LvWarn, T("Wait for current operation to finish."));
        return;
    }
    bool allow = !fw_.portsOpen;
    busyLabel_ = allow ? T("Opening firewall...") : T("Reverting firewall...");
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
                                    allow ? T("Opened UDP 62056 and 62900-62999 in Linux firewall.")
                                          : T("Removed injciv6 UDP ports from Linux firewall."));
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
                      text.isEmpty() ? T("No injciv6-log.txt found yet (created after injection).")
                                     : T("No known error codes found in log."));
        return;
    }
    QStringList parts;
    for (auto it = errs.begin(); it != errs.end(); ++it) {
        ErrorInfo e;
        if (lookupErrorCode(it.key(), e)) {
            parts.push_back(QString("%1 (%2 x%3)").arg(it.key()).arg(e.meaning).arg(it.value()));
        }
    }
    setInfoBanner(logScanLbl_, LvWarn, T("Detected errors: %1").arg(parts.join("; ")));
}

void MainWindow::onErrorCodeLookup() {
    QString t = errCodeEdit_->text().trimmed();
    if (t.isEmpty()) {
        errCodeResultLbl_->setText(T("Enter WSA/Windows error code to look up"));
        return;
    }
    bool ok = false;
    int code = t.toInt(&ok);
    if (!ok) {
        errCodeResultLbl_->setText(T("Please enter a numeric error code"));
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
                       T("Windows backend ready:\n  hookdll64.dll -> %1\n  injector64.exe -> %2").arg(dll, inj));
    } else {
        setStatusBadge(assetStatusLbl_, LvWarn,
                       T("Missing Windows backend binaries (%1%2).\n"
                         "Install x86_64 MinGW-w64 (x86_64-w64-mingw32-g++) and run `make core`, or place v0.4.0 binaries in `bin/`.")
                           .arg(dll.isEmpty() ? "hookdll64.dll " : "", inj.isEmpty() ? "injector64.exe" : ""));
    }
}

void MainWindow::onBrowseGameDir() {
    QString start = effectiveGameDir().isEmpty() ? QDir::homePath() : effectiveGameDir();
    QString dir = QFileDialog::getExistingDirectory(this, T("Select Civ6 Win64Steam / Win64EOS Directory"), start);
    if (!dir.isEmpty()) {
        gameDirEdit_->setText(dir);
        onSaveSettingsTab();
    }
}

void MainWindow::onBrowseDllDir() {
    QString start = settings_.dllDirOverride.isEmpty() ? QDir::currentPath() : settings_.dllDirOverride;
    QString dir = QFileDialog::getExistingDirectory(this, T("Select Directory Containing hookdll64.dll & injector64.exe"), start);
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
    if (langCombo_) settings_.language = langCombo_->currentData().toString();

    QStringList procs;
    for (QString p : customProcEdit_->text().split(QRegularExpression("[,;，]"), Qt::SkipEmptyParts)) {
        p = p.trimmed();
        if (!p.isEmpty()) procs.push_back(p);
    }
    settings_.customProcesses = procs;

    saveAppSettings(settings_);
    refreshAssetBadges();
    pollGameState();
    setInfoBanner(toolsInfoLbl_, LvOk, T("Settings saved. Click Inject / Hot-Reload to apply to running game."));
}

} // namespace icv6_linux
