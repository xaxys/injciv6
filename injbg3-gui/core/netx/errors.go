package netx

import (
	"errors"
	"fmt"
	"regexp"
	"sort"
	"strconv"
	"syscall"
)

// ErrorInfo 错误码的大白话翻译
type ErrorInfo struct {
	Code    int
	Name    string
	Meaning string // 是什么意思
	Advice  string // 该怎么办
}

var errorTable = map[int]ErrorInfo{
	2:     {2, "ERROR_FILE_NOT_FOUND", "找不到文件", "请确认 hookdll64.dll 与本程序放在同一个文件夹，且没有被杀毒软件删除。"},
	5:     {5, "ERROR_ACCESS_DENIED", "拒绝访问（权限不足）", "游戏可能以管理员身份运行，请点「以管理员身份重启助手」；若仍失败，多半是杀毒软件拦截了注入，请将本程序加入信任或暂时关闭杀软。"},
	87:    {87, "ERROR_INVALID_PARAMETER", "参数错误/进程已退出", "游戏进程可能刚刚退出或正在启动，请等游戏完全进入主菜单后再试。"},
	126:   {126, "ERROR_MOD_NOT_FOUND", "DLL 加载失败（找不到模块）", "hookdll64.dll 可能缺失或被杀软隔离，请重新解压完整的程序包。"},
	193:   {193, "ERROR_BAD_EXE_FORMAT", "DLL 架构不匹配", "请使用 64 位 hookdll64.dll，并确认游戏是 64 位版本。"},
	1450:  {1450, "ERROR_NO_SYSTEM_RESOURCES", "系统资源不足", "关闭部分程序后重试。"},
	10013: {10013, "WSAEACCES", "端口访问被拒绝", "端口被系统保留或被安全软件禁止。可尝试以管理员运行 `netsh int ipv4 show excludedportrange protocol=udp` 查看保留端口，或重启电脑。"},
	10035: {10035, "WSAEWOULDBLOCK", "暂时没有数据（正常现象）", "非阻塞套接字的正常返回，可忽略。"},
	10040: {10040, "WSAEMSGSIZE", "数据包过大", "网络 MTU 过小（常见于手机热点/部分隧道）。可在配置里开启 mtu_clamp_1200 后重试。"},
	10047: {10047, "WSAEAFNOSUPPORT", "不支持该地址类型", "本机未启用 IPv6 协议：在网卡属性里勾选「Internet 协议版本 6 (TCP/IPv6)」。"},
	10048: {10048, "WSAEADDRINUSE", "端口已被占用", "23243/23253 被其它程序占用（可能是另一个博德之门3或助手的测通应答）。关闭占用程序或先关闭测通应答。"},
	10049: {10049, "WSAEADDRNOTAVAIL", "地址不可用", "目标/本机地址无效（如把 ::0、0.0.0.0 当成房主地址）。客机请填写房主的真实地址；房主无需填写地址。"},
	10050: {10050, "WSAENETDOWN", "网络已断开", "检查网线/Wi-Fi 是否连接。"},
	10051: {10051, "WSAENETUNREACH", "网络不可达", "本机没有到对方的路由：IPv6 地址说明你没有 IPv6 网络；虚拟局域网地址说明虚拟网未连接。"},
	10052: {10052, "WSAENETRESET", "网络连接被重置", "网络波动，稍后重试。"},
	10053: {10053, "WSAECONNABORTED", "连接被本机中止", "可能被安全软件拦截，检查防火墙/杀软。"},
	10054: {10054, "WSAECONNRESET", "对方端口没有程序在监听（ICMP 端口不可达）", "说明能连到对方电脑，但对方没开房/没注入，或游戏端口已关闭。新版助手已自动屏蔽此错误对游戏的干扰。"},
	10055: {10055, "WSAENOBUFS", "缓冲区不足", "系统网络资源耗尽，重启游戏或电脑。"},
	10060: {10060, "WSAETIMEDOUT", "连接超时", "对方无响应：多为对方防火墙/光猫拦截或地址错误。"},
	10061: {10061, "WSAECONNREFUSED", "连接被拒绝", "对方端口未开放。"},
	10064: {10064, "WSAEHOSTDOWN", "对方主机已关闭", "对方电脑离线。"},
	10065: {10065, "WSAEHOSTUNREACH", "主机不可达", "到对方的路由不存在：检查 IPv6 是否可用、虚拟局域网是否已连接。"},
	10093: {10093, "WSANOTINITIALISED", "网络未初始化", "游戏网络模块尚未初始化，进入游戏主菜单后再试。"},
	11001: {11001, "WSAHOST_NOT_FOUND", "域名不存在", "检查房主域名是否拼写正确，或改用 IP 地址/分享码。"},
	11002: {11002, "WSATRY_AGAIN", "DNS 暂时失败", "DNS 服务器无响应，稍后重试或改用 IP 地址。"},
	11004: {11004, "WSANO_DATA", "域名没有对应地址", "该域名没有 IPv6/IPv4 记录，请改用 IP 地址。"},
}

// LookupError 查询错误码
func LookupError(code int) (ErrorInfo, bool) {
	e, ok := errorTable[code]
	return e, ok
}

// AllErrors 按错误码排序返回所有已知错误
func AllErrors() []ErrorInfo {
	var out []ErrorInfo
	for _, e := range errorTable {
		out = append(out, e)
	}
	sort.Slice(out, func(i, j int) bool { return out[i].Code < out[j].Code })
	return out
}

// TranslateError 把 Go 错误翻译成人话
func TranslateError(err error) string {
	if err == nil {
		return ""
	}
	var errno syscall.Errno
	if errors.As(err, &errno) {
		if e, ok := errorTable[int(errno)]; ok {
			return fmt.Sprintf("%s（%d）：%s", e.Meaning, e.Code, e.Advice)
		}
		return fmt.Sprintf("系统错误 %d：%s", int(errno), errno.Error())
	}
	return err.Error()
}

// TranslateCode 把错误码翻译成一行人话
func TranslateCode(code int) string {
	if e, ok := errorTable[code]; ok {
		return fmt.Sprintf("%d %s：%s —— %s", e.Code, e.Name, e.Meaning, e.Advice)
	}
	return fmt.Sprintf("%d：未知错误码", code)
}

var logErrRe = regexp.MustCompile(`(?i)(?:err(?:or)?|wsa|code|错误)\D{0,12}(1[01]\d{3}|\b5\b|\b87\b|\b126\b|\b193\b)`)

// ScanLogErrors 扫描日志文本，返回出现过的已知错误码及次数
func ScanLogErrors(text string) map[int]int {
	out := map[int]int{}
	for _, m := range logErrRe.FindAllStringSubmatch(text, -1) {
		n, err := strconv.Atoi(m[1])
		if err != nil {
			continue
		}
		if _, ok := errorTable[n]; ok && n != 10035 {
			out[n]++
		}
	}
	return out
}
