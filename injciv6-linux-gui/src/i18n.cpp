#include "i18n.h"

#include <QDir>
#include <QHash>
#include <QLocale>
#include <QTranslator>
#include <memory>

namespace icv6_linux {

namespace {

class ZhCnTranslator : public QTranslator {
public:
    bool isEmpty() const override { return false; }

    QString translate(const char *context, const char *sourceText, const char *disambiguation = nullptr,
                      int n = -1) const override {
        (void)disambiguation;
        (void)n;
        if (!sourceText) return QString();
        if (context && QByteArrayView(context) != "icv6") return QString();
        static const QHash<QByteArray, QString> kDict = buildDict();
        auto it = kDict.constFind(QByteArray(sourceText));
        if (it != kDict.constEnd()) return it.value();
        return QString();
    }

private:
    static QHash<QByteArray, QString> buildDict() {
        return {
            // Navigation & window
            {"Host", "服务器"},
            {"Client", "客户端"},
            {"Status", "状态"},
            {"Tools", "工具"},
            {"About", "关于"},
            {"injciv6 — Linux Native", "injciv6 — Linux 原生版"},

            // Common labels & status badges
            {"Network:", "网络状态:"},
            {"Game:", "游戏状态:"},
            {"DLL:", "注入状态:"},
            {"Firewall:", "防火墙:"},
            {"Checking...", "检测中…"},
            {"Not running", "未运行"},
            {"Not injected", "未注入"},
            {"Working...", "处理中…"},
            {"Initializing...", "初始化中…"},
            {"Error", "出错"},
            {"Disabled", "关闭"},
            {"Skipped", "跳过"},
            {"2/2 Applied", "2/2 生效"},
            {"1/2 Applied", "1/2 生效"},
            {"No Match", "未匹配"},
            {"None", "无"},
            {"OK", "正常"},
            {"OK (NAT)", "正常 (NAT)"},
            {"No Internet", "外网未通"},
            {"Failed", "失败"},
            {"Allowed", "已放行"},
            {"Blocked", "未放行"},
            {"Not blocking", "未拦截"},
            {"Ready.", "就绪。"},

            // Shared options
            {"P2P Direct", "P2P 直连"},
            {"Allow client-to-client hole punching with automatic host relay fallback",
             "开启：客机间能直连就直连，不通自动走房主中继；关闭：全员经房主中继"},
            {"Engine Patch", "引擎补丁"},
            {"Fix Civ6 4+ player 'Retrieving host info' hang & ENet disconnect freeze",
             "修复 4 人卡“正在检索创建人信息”与掉线卡死（特征码唯一匹配才生效）"},
            {"Auto-Inject", "自动注入"},
            {"Automatically apply/inject in Host mode when Civ6 starts",
             "检测到文明6启动后自动以服务器模式注入"},
            {"Automatically apply/inject in Client mode when Civ6 starts",
             "检测到文明6启动后自动以客户端模式注入"},

            // Host page
            {"Local Address (share with friends):", "本机地址（复制发给朋友）:"},
            {"Detecting network interfaces...", "检测网卡中…"},
            {"No usable network address found", "无可用网络地址"},
            {"Copy IP", "复制 IP"},
            {"Share Code", "分享码"},
            {"Copy compact ICV6-... share code (compatible with Windows & Linux injciv6)",
             "复制短分享码（与 Windows 和 Linux 版 injciv6 完全互通）"},
            {"Invite", "邀请文本"},
            {"Copy full invite message with address + share code", "复制包含地址和分享码的完整邀请文本"},
            {"Refresh", "刷新"},
            {"Allow", "放行"},
            {"Revert", "恢复"},
            {"Check", "检查"},
            {"Open UDP 62056 and 62900-62999 in Linux firewall (firewalld/ufw via pkexec)",
             "一键在 Linux 防火墙（firewalld/ufw，经 pkexec）放行 UDP 62056 与 62900-62999"},
            {"Probe", "测通"},
            {"Stop", "停测"},
            {"Temporarily answer client 'Test Connection' probes before opening a Civ6 lobby (120s)",
             "开房前临时应答客机的「测试连接」（120 秒或注入时自动关闭）"},
            {"Inject / Apply\n(Host Mode)", "以服务器模式\n注入 / 应用"},
            {"Switch to\nHost Mode", "切换为\n服务器模式"},
            {"Hot-Reload\nHost Config", "热更新\n服务器配置"},
            {"Save Host\nConfig", "保存服务器\n配置"},
            {"Unload DLL", "移除注入"},
            {"Return to Civ6 main menu before unloading hookdll64.dll",
             "请先退回文明6主菜单后再移除 hookdll64.dll"},
            {"Ready. Start Civ6 via Steam Proton, then click Inject / Apply.",
             "就绪。通过 Steam Proton 启动文明6后，点击「以服务器模式注入 / 应用」。"},
            {"Probe responder stopped automatically after 120s.", "测通应答已自动关闭（120 秒超时）。"},
            {"Probe responder stopped.", "已关闭测通应答。"},
            {"No address available.", "无可用地址。"},
            {"Copied IP: %1", "已复制地址: %1"},
            {"Copied share code: %1", "已复制分享码: %1"},
            {"Copied invite text (IP + Share Code) to clipboard.", "已复制邀请文本（含地址与分享码）。"},
            {"Already injected in Host mode — hookdll64.dll answers probes automatically.",
             "已注入服务器模式，hookdll64.dll 会自动应答客机测通。"},
            {"Received probe from: %1", "收到测通请求: %1"},
            {"Failed to start probe responder: %1", "开启测通应答失败: %1"},
            {"Probe responder listening on %1 (auto-stops in 120s or on inject).",
             "测通应答已开启：%1（120 秒或注入时自动关闭）。"},
            {" Partial failures: %1", " 部分端口失败: %1"},

            // Client page
            {"Host Address / Share Code / Invite:", "服务器地址 / 分享码 / 邀请文本:"},
            {"VLAN Auto-Search (Broadcast Fanout)", "虚拟局域网自动搜索（多网卡广播）"},
            {"Fan out LAN broadcast to all VLAN interfaces (ZeroTier/OpenVPN/n2n). Tailscale requires direct IP.",
             "将局域网搜房广播扇出到全部活跃虚网网卡（ZeroTier/OpenVPN/n2n 免填地址；Tailscale 需直填地址）"},
            {"Paste IPv6, IPv4, domain, ICV6-... share code, or invite text",
             "粘贴 IPv6、IPv4、域名、ICV6-... 分享码或整段邀请文本"},
            {"Paste", "粘贴"},
            {"Test Connection", "测试连接"},
            {"Testing...", "测试中…"},
            {"Send UDP probe to host ports 62056 & 62900", "探测房主 UDP 62056 / 62900 端口是否可达"},
            {"Inject / Apply\n(Client Mode)", "以客户端模式\n注入 / 应用"},
            {"Switch to\nClient Mode", "切换为\n客户端模式"},
            {"Hot-Reload\nHost Address", "热更新\n房主地址"},
            {"Save Client\nConfig", "保存客户端\n配置"},
            {"Enter host address or share code, test connection, then inject/apply.",
             "填写房主地址或分享码，可先点击「测试连接」，再注入或热更新。"},
            {"Clipboard is empty.", "剪贴板为空。"},
            {"Enter a host address first.", "请先输入服务器地址或分享码。"},
            {"VLAN broadcast fanout mode (no host IP required)", "虚拟局域网广播模式（无需填写房主地址）"},
            {"VLAN broadcast mode (no active VLAN interface detected)",
             "虚拟局域网广播模式（未检测到活跃虚网网卡）"},
            {"Invalid: %1", "无效: %1"},
            {" (this machine has no global IPv6)", "（本机无公网 IPv6）"},
            {"Probing %1 (UDP 62056 / 62900)...", "正在测试 %1（UDP 62056 / 62900）…"},
            {"Reachable (%1 ms · Host lobby open, %2 peer(s))", "连接正常 (%1 ms · 房主已开房，%2 人)"},
            {"Reachable (%1 ms · Host DLL ready)", "连接正常 (%1 ms · 房主待开房)"},
            {"Reachable (%1 ms · Host helper online)", "连接正常 (%1 ms · 房主助手在线)"},
            {"Host reachable, but 62056/62900 not listening yet", "房主在线，但 62056/62900 端口尚未监听（未开房/未注入）"},
            {"Timed out (firewall/router block or wrong IP)", "无回应（防火墙/光猫拦截或地址错误）"},
            {"No route (check IPv6 or VLAN connection)", "本机无路由（本机不支持 IPv6 或未连接虚网）"},
            {"DNS resolution failed", "域名解析失败"},
            {"Probe failed: %1", "测试失败: %1"},

            // Status page
            {"Role", "身份"},
            {"Role:", "角色:"},
            {"Local VIP:", "本机 VIP:"},
            {"Host VIP:", "房主 VIP:"},
            {"Patch:", "引擎补丁:"},
            {"Mode:", "模式:"},
            {"Traffic:", "流量:"},
            {"Direct/Relay:", "直连/中继:"},
            {"Errors:", "错误:"},
            {"Virtual IP", "虚拟 IP"},
            {"Real Address", "真实地址"},
            {"Link", "方式"},
            {"State", "状态"},
            {"RTT", "延迟"},
            {"Tx/Rx", "收发"},
            {"Peer", "客机"},
            {"P2P Direct", "P2P 直连"},
            {"Host Relay", "房主中继"},
            {"Direct Host", "直连房主"},
            {"Native LAN", "原版局域网"},
            {"Connecting", "连接中"},
            {"Online", "在线"},
            {"Timeout", "超时"},
            {"VLAN Bcast", "虚网广播"},
            {"Auto", "自动"},
            {"Civ6 not running", "游戏未运行"},
            {"Civ6 is not running.", "文明6未运行。"},
            {"Civ6 is running (not injected yet).", "文明6运行中（尚未注入）。"},
            {"DLL loaded\n(no live state file)", "已注入\n(无状态文件)"},
            {"hookdll64.dll is loaded, but injciv6-state.bin is absent (using an upstream DLL without the Wine bridge). Config hot-reload and logs still work.",
             "hookdll64.dll 已加载，但未检测到 injciv6-state.bin（可能是未含 Wine 桥接的旧版/上游 DLL）。配置热更新与日志仍可正常使用。"},
            {"DLL Error: %1", "DLL 错误: %1"},
            {"DLL v%1 active · No peers connected yet · Reloads: %2",
             "DLL v%1 运行中 · 暂无已连玩家 · 热重载 %2 次"},
            {"Connected: %1 peer(s) (%2 direct / %3 relay) · Config reloads: %4",
             "已连 %1 人（直连 %2 / 中继 %3）· 热重载 %4 次"},
            {"Me", "我"},
            {"── Direct   ┄┄ Relay", "── 直连   ┄┄ 中继"},

            // Dynamic game/DLL/network statuses
            {"Running (%1%2 · PID %3)", "运行中 (%1%2 · PID %3)"},
            {"Lobby Open (%1 player(s))", "已开房 (%1 人)"},
            {"Connected to Host (%1 ms)", "已连房主 (%1 ms)"},
            {"Connected to Host", "已连房主"},
            {"Injected (%1)", "已注入 (%1)"},
            {"Injected (no state file)", "已注入 (无实时状态)"},
            {"IPv6 + VLAN", "IPv6 + 虚拟网"},
            {"IPv6 Ready", "支持 IPv6"},
            {"IPv6 (local) + VLAN", "IPv6(待测) + 虚拟网"},
            {"IPv6 (no internet)", "有 IPv6 (外网未通)"},
            {"LAN IPv4 Only", "仅局域网 IPv4"},
            {"No network", "无可用网络"},
            {"VLAN: %1", "虚拟网: %1"},
            {"Drop %1", "丢包 %1"},

            // Apply / Inject / Unload / Firewall operations
            {"Another operation is already in progress.", "请等待当前操作完成。"},
            {"Reloading...", "热更新中…"},
            {"Injecting...", "注入中…"},
            {"Saving...", "保存中…"},
            {"Unloading...", "卸载中…"},
            {"Opening firewall...", "放行防火墙中…"},
            {"Reverting firewall...", "恢复防火墙中…"},
            {"Civ6 directory not found. Start Civ6 via Steam Proton or set the Win64Steam folder in Tools -> Settings.",
             "未找到文明6目录。请先通过 Steam Proton 启动游戏，或在「工具 → 设置」中指定 Win64Steam 目录。"},
            {"Saved %1 (seq %2). Start Civ6 via Steam Proton, then click Inject.",
             "已保存配置 %1（seq %2）。通过 Steam Proton 启动文明6后再点击注入。"},
            {"Config updated (seq %1) — hookdll64.dll will hot-reload within 500 ms (no restart needed).",
             "配置已更新（seq %1）— hookdll64.dll 将在 500 ms 内自动热重载，无需重启游戏。"},
            {"Config saved (not injected).", "配置已保存（尚未注入）。"},
            {"Injected hookdll64.dll into Civ6 successfully!", "注入成功，联机功能已生效！"},
            {"Confirm Unload", "确认卸载"},
            {"Civ6 appears to be inside an active multiplayer lobby or match!\n\n"
             "Unloading hookdll64.dll mid-game can freeze or disconnect the session. "
             "Return to the main menu first.\n\nUnload anyway?",
             "检测到游戏仍在联机房间或对局中！\n\n"
             "此时卸载 hookdll64.dll 可能导致游戏卡死或掉线，强烈建议先退回游戏主菜单。\n\n仍然要卸载吗？"},
            {"Unloaded hookdll64.dll cleanly.", "已安全卸载 hookdll64.dll，游戏恢复原版联机行为。"},
            {"Unload failed: %1", "卸载失败: %1"},
            {"Wait for current operation to finish.", "请等待当前操作完成。"},
            {"Opened UDP 62056 and 62900-62999 in Linux firewall.", "已在 Linux 防火墙放行 UDP 62056 与 62900-62999。"},
            {"Removed injciv6 UDP ports from Linux firewall.", "已从 Linux 防火墙移除 injciv6 放行规则。"},

            // Tools page
            {"Network & Files", "网络与文件"},
            {"Logs", "日志"},
            {"Settings & Proton", "设置与 Proton"},
            {"Run Diagnostics", "网络检测"},
            {"Allow Firewall", "放行防火墙"},
            {"Revert Firewall", "恢复防火墙"},
            {"Check Firewall", "检查防火墙"},
            {"Open Config", "打开配置"},
            {"Open Log", "打开日志"},
            {"Game Folder", "游戏目录"},
            {"Copy", "复制"},
            {"Code:", "错误码:"},
            {"e.g. 10054", "如 10054"},
            {"Enter WSA/Windows error code to look up", "输入 WSA/Windows 错误码速查（如 10054/10049/5）"},
            {"Please enter a numeric error code", "请输入数字错误码"},
            {"No log loaded yet.", "暂无日志。"},
            {"No injciv6-log.txt found yet (created after injection).", "暂无 injciv6-log.txt（注入后自动生成）。"},
            {"No known error codes found in log.", "日志未检出已知错误码。"},
            {"Detected errors: %1", "检出错误: %1"},
            {"No log text to copy.", "无日志可复制。"},
            {"Copied log to clipboard.", "已复制日志到剪贴板。"},
            {"Game directory unknown. Start Civ6 or set it in Settings.", "游戏目录未知，请先启动游戏或在设置中指定。"},
            {"Game directory unknown.", "游戏目录未知。"},
            {"injciv6-config.json does not exist yet.", "injciv6-config.json 尚未生成。"},
            {"injciv6-log.txt does not exist yet.", "injciv6-log.txt 尚未生成。"},

            // Settings tab
            {"Civ6 Binaries Dir:", "文明6目录:"},
            {"DLL/Injector Dir:", "DLL/注入器目录:"},
            {"Custom Exes:", "自定义进程:"},
            {"Browse...", "浏览…"},
            {"Auto-detected when Civ6 runs (or browse Win64Steam)", "游戏运行时自动识别（或手动选择 Win64Steam 目录）"},
            {"Default: ./bin (next to executable)", "默认：./bin（程序同目录）"},
            {"Leave empty for CivilizationVI_DX12.exe, CivilizationVI.exe", "留空默认识别 CivilizationVI_DX12.exe / CivilizationVI.exe"},
            {"MTU 1200 Clamp (small packets for mobile hotspots/tunnels)", "MTU 1200 小包模式（手机热点或隧道丢大包时开启）"},
            {"Log Level:", "日志级别:"},
            {"Language:", "界面语言:"},
            {"Auto (System)", "自动（跟随系统）"},
            {"Save Settings", "保存设置"},
            {"Settings saved. Click Inject / Hot-Reload to apply to running game.", "设置已保存，点击注入或热更新即可生效。"},
            {"Select Civ6 Win64Steam / Win64EOS Directory", "选择文明6 Win64Steam / Win64EOS 目录"},
            {"Select Directory Containing hookdll64.dll & injector64.exe", "选择包含 hookdll64.dll 与 injector64.exe 的目录"},
            {"Windows backend ready:\n  hookdll64.dll -> %1\n  injector64.exe -> %2",
             "Windows 后端就绪:\n  hookdll64.dll -> %1\n  injector64.exe -> %2"},
            {"Missing Windows backend binaries (%1%2).\n"
             "Install x86_64 MinGW-w64 (x86_64-w64-mingw32-g++) and run `make core`, or place v0.4.0 binaries in `bin/`.",
             "缺少 Windows 后端文件（%1%2）。\n"
             "请通过发行版包管理器安装 x86_64 MinGW-w64（x86_64-w64-mingw32-g++）并执行 `make core`，或将 v0.4.0 文件放入 `bin/` 目录。"},
            {"Linux / Steam Proton Notes:\n"
             "1. Run the Windows version of Civ6 via Steam Play (Proton / Proton-GE) so multiplayer matches Windows peers and engine patches apply.\n"
             "2. Build Windows binaries on Linux by installing x86_64 MinGW-w64 (x86_64-w64-mingw32-g++) via your distro's package manager and running `make core`.\n"
             "3. Inject while on the Civ6 Main Menu BEFORE clicking Multiplayer -> Local Network -> Create Game (so hookdll64.dll catches bind() for IPv6).\n"
             "4. Config changes (injciv6-config.json) hot-reload automatically within 500 ms; live peer/topology telemetry uses <game_dir>/injciv6-state.bin.\n"
             "5. For IPv6 hosting, allow UDP 62056 & 62900-62999 in your Linux firewall (firewalld/ufw/nftables) AND check your router's inbound IPv6 firewall.",
             "Linux / Steam Proton 使用说明：\n"
             "1. 请使用 Steam Play (Proton / Proton-GE) 运行 Windows 版文明6，以兼容 Windows 联机玩家并启用引擎补丁。\n"
             "2. 通过发行版包管理器安装 x86_64 MinGW-w64（x86_64-w64-mingw32-g++）后运行 `make core`，即可在 Linux 下编译 bin/hookdll64.dll 和 bin/injector64.exe。\n"
             "3. 房主请在游戏主菜单先点击注入，再进入「多人游戏 → 局域网 → 创建游戏」（确保 hookdll64.dll 捕获建房 bind() 以开启 IPv6 监听）。\n"
             "4. 修改 injciv6-config.json 会在 500 ms 内自动热重载；实时玩家表与拓扑图通过 <游戏目录>/injciv6-state.bin 读取。\n"
             "5. IPv6 房主请放行 Linux 防火墙（firewalld/ufw/nftables）的 UDP 62056 与 62900-62999，并在光猫/路由器放通入站 IPv6。"},

            // About page
            {"injciv6 — Native Linux Qt6 Frontend (v0.4.0)", "injciv6 — Linux 原生 Qt6 助手 (v0.4.0)"},
            {"Direct IPv4/IPv6 LAN discovery, Host-Master virtual overlay (169.254.254.0/24), "
             "P2P hole punching with host relay fallback, and Civ6 multiplayer engine bugfixes — "
             "controlled from a native Linux Wayland/KDE Qt6 GUI for Civ6 running under Steam Proton.\n\n"
             "• Wire protocol: ICV6 v2 (100% cross-play compatible with Windows injciv6 v0.4.0)\n"
             "• Share codes: ICV6-XXXX-... Crockford Base32 + CRC8 (compatible with Windows GUI)\n"
             "• Zero conflict: Windows injciv6-gui, hookdll, and injector remain intact.",
             "公网 IPv4/IPv6 直连游戏发现、全局一致虚拟覆盖网 (169.254.254.0/24)、"
             "星型房主中继 + 异步 P2P 打洞直连，以及文明6多人引擎卡死补丁 —— "
             "专为 Linux + Steam Proton / Proton-GE 打造的原生 Qt6 图形界面。\n\n"
             "• 覆盖网协议：ICV6 v2（与 Windows 版 injciv6 v0.4.0 完全跨平台联机互通）\n"
             "• 分享码：ICV6-XXXX-...（Crockford Base32 + CRC8，与 Windows 助手互通）\n"
             "• 零冲突：保留原版 Windows injciv6-gui、hookdll 与 injector 完整兼容。"},

            // net_utils strings
            {"Public IPv6", "公网 IPv6"},
            {"Public IPv4", "公网 IPv4"},
            {"LAN IPv4", "局域网 IPv4"},
            {"VLAN IPv4", "虚拟局域网 IPv4"},
            {"Domain", "域名"},
            {"Invalid", "无效"},
            {"Recommended IPv6", "推荐 IPv6"},
            {"Temp IPv6", "临时 IPv6"},
            {"Recommended Public IPv4", "推荐 公网IPv4"},
            {"Recommended LAN", "推荐 局域网"},
            {"LAN", "局域网"},
            {"Reachable! Host lobby open (%1 ms, %2 peer(s))", "✔ 通畅！房主已开房（延迟 %1 ms，房间内 %2 人）"},
            {"Reachable! Host DLL ready (%1 ms)", "✔ 通畅！房主已准备好（延迟 %1 ms）"},
            {"Reachable! Host helper online (%1 ms)", "✔ 网络通畅！房主助手在线（延迟 %1 ms）"},
            {"Host is online, but ports 62056/62900 are not listening", "⚠ 能连到房主电脑，但 62056/62900 端口尚未监听"},
            {"No response from host (timed out)", "✖ 收不到房主任何回应（超时）"},
            {"No IPv6 route on this machine", "✖ 本机没有可用的 IPv6 网络"},
            {"No route to target address", "✖ 本机到该地址没有可用路由"},
            {"Domain name resolution failed", "✖ 域名解析失败"},
            {"Probe failed (local network error)", "✖ 测试失败（本机网络错误）"},
            {"Diagnostics completed at %1 (%2 ms)\n", "检测完成 %1（耗时 %2 ms）\n"},
            {"Global IPv6: ", "本地公网 IPv6: "},
            {"Outbound IPv4: ", "出口 IPv4: "},
            {"\nActive Linux Interfaces:\n", "\n活跃 Linux 网卡:\n"},
        };
    }
};

std::unique_ptr<QTranslator> g_builtinTr;
std::unique_ptr<QTranslator> g_externalTr;
QString g_activeLang = "en";

QString resolveLanguage(const QString &langCode) {
    QString code = langCode.trimmed();
    if (code.isEmpty() || code.compare("auto", Qt::CaseInsensitive) == 0) {
        QLocale sys = QLocale::system();
        if (sys.language() == QLocale::Chinese) return "zh_CN";
        return "en";
    }
    if (code.startsWith("zh", Qt::CaseInsensitive)) return "zh_CN";
    return "en";
}

} // namespace

QString installAppLanguage(const QString &langCode) {
    auto *app = QCoreApplication::instance();
    if (app) {
        if (g_builtinTr) app->removeTranslator(g_builtinTr.get());
        if (g_externalTr) app->removeTranslator(g_externalTr.get());
    }
    g_builtinTr.reset();
    g_externalTr.reset();

    QString resolved = resolveLanguage(langCode);
    g_activeLang = resolved;

    if (app && resolved != "en") {
        // 1. Optional external .qm override next to binary (translations/injciv6_<lang>.qm)
        auto ext = std::make_unique<QTranslator>();
        QString qmPath = QDir(QCoreApplication::applicationDirPath())
                             .filePath(QString("translations/injciv6_%1.qm").arg(resolved));
        if (ext->load(qmPath)) {
            app->installTranslator(ext.get());
            g_externalTr = std::move(ext);
        }
        // 2. Built-in zero-dependency zh_CN translator
        if (resolved == "zh_CN") {
            auto bt = std::make_unique<ZhCnTranslator>();
            app->installTranslator(bt.get());
            g_builtinTr = std::move(bt);
        }
    }
    return resolved;
}

QString activeAppLanguage() { return g_activeLang; }

} // namespace icv6_linux
