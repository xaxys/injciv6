// Package winx 封装与 Windows 进程/权限/注入/防火墙相关的纯 Go 实现（无 cgo）。
package winx

import (
	"errors"
	"fmt"
	"os"
	"path/filepath"
	"strings"
	"syscall"
	"time"
	"unsafe"

	"golang.org/x/sys/windows"
)

var (
	kernel32               = windows.NewLazySystemDLL("kernel32.dll")
	procVirtualAllocEx     = kernel32.NewProc("VirtualAllocEx")
	procVirtualFreeEx      = kernel32.NewProc("VirtualFreeEx")
	procCreateRemoteThread = kernel32.NewProc("CreateRemoteThread")
	procGetExitCodeThread  = kernel32.NewProc("GetExitCodeThread")
	procLoadLibraryW       = kernel32.NewProc("LoadLibraryW")
	procFreeLibrary        = kernel32.NewProc("FreeLibrary")
	procOpenFileMappingW   = kernel32.NewProc("OpenFileMappingW")
	procIsWow64Process     = kernel32.NewProc("IsWow64Process")

	shell32             = windows.NewLazySystemDLL("shell32.dll")
	procShellExecuteExW = shell32.NewProc("ShellExecuteExW")
)

// DefaultGameExes 默认识别的文明6进程名
var DefaultGameExes = []string{"CivilizationVI_DX12.exe", "CivilizationVI.exe"}

// HookDLLName DLL 文件名
const HookDLLName = "hookdll64.dll"

// ProcInfo 进程信息
type ProcInfo struct {
	PID     uint32
	ExeName string
	Path    string // 完整路径（可能因权限为空）
	PathErr error
}

// Dir 游戏 EXE 所在目录
func (p *ProcInfo) Dir() string {
	if p.Path == "" {
		return ""
	}
	return filepath.Dir(p.Path)
}

// Kind DX11 / DX12 / 自定义
func (p *ProcInfo) Kind() string {
	switch strings.ToLower(p.ExeName) {
	case "civilizationvi_dx12.exe":
		return "DX12"
	case "civilizationvi.exe":
		return "DX11"
	}
	return "自定义"
}

// FindProcess 按名称列表（不区分大小写，按顺序优先）查找进程
func FindProcess(names []string) (*ProcInfo, error) {
	snap, err := windows.CreateToolhelp32Snapshot(windows.TH32CS_SNAPPROCESS, 0)
	if err != nil {
		return nil, err
	}
	defer windows.CloseHandle(snap)
	var pe windows.ProcessEntry32
	pe.Size = uint32(unsafe.Sizeof(pe))
	found := map[string]uint32{}
	for err = windows.Process32First(snap, &pe); err == nil; err = windows.Process32Next(snap, &pe) {
		name := windows.UTF16ToString(pe.ExeFile[:])
		ln := strings.ToLower(name)
		for _, n := range names {
			if strings.ToLower(n) == ln {
				if _, ok := found[ln]; !ok {
					found[ln] = pe.ProcessID
				}
			}
		}
	}
	for _, n := range names {
		if pid, ok := found[strings.ToLower(n)]; ok {
			info := &ProcInfo{PID: pid, ExeName: n}
			info.Path, info.PathErr = ProcessPath(pid)
			return info, nil
		}
	}
	return nil, nil
}

// ProcessPath 获取进程完整路径（PROCESS_QUERY_LIMITED_INFORMATION，普通权限也可查询管理员进程）
func ProcessPath(pid uint32) (string, error) {
	h, err := windows.OpenProcess(windows.PROCESS_QUERY_LIMITED_INFORMATION, false, pid)
	if err != nil {
		return "", err
	}
	defer windows.CloseHandle(h)
	buf := make([]uint16, windows.MAX_LONG_PATH)
	size := uint32(len(buf))
	if err := windows.QueryFullProcessImageName(h, 0, &buf[0], &size); err != nil {
		return "", err
	}
	return windows.UTF16ToString(buf[:size]), nil
}

// ProcessAlive 进程是否仍存在
func ProcessAlive(pid uint32) bool {
	h, err := windows.OpenProcess(windows.SYNCHRONIZE|windows.PROCESS_QUERY_LIMITED_INFORMATION, false, pid)
	if err != nil {
		return errors.Is(err, windows.ERROR_ACCESS_DENIED)
	}
	defer windows.CloseHandle(h)
	ev, _ := windows.WaitForSingleObject(h, 0)
	return ev == uint32(windows.WAIT_TIMEOUT)
}

// ModuleInfo 模块信息
type ModuleInfo struct {
	Base uintptr
	Path string
}

// FindModule 在目标进程中查找模块；返回 (nil, nil) 表示未加载。
// 返回 ERROR_ACCESS_DENIED 说明权限不足（游戏以管理员运行）。
func FindModule(pid uint32, module string) (*ModuleInfo, error) {
	var snap windows.Handle
	var err error
	for i := 0; i < 5; i++ {
		snap, err = windows.CreateToolhelp32Snapshot(windows.TH32CS_SNAPMODULE|windows.TH32CS_SNAPMODULE32, pid)
		if err != windows.ERROR_BAD_LENGTH {
			break
		}
		time.Sleep(20 * time.Millisecond)
	}
	if err != nil {
		return nil, err
	}
	defer windows.CloseHandle(snap)
	var me windows.ModuleEntry32
	me.Size = uint32(unsafe.Sizeof(me))
	lm := strings.ToLower(module)
	for err = windows.Module32First(snap, &me); err == nil; err = windows.Module32Next(snap, &me) {
		if strings.ToLower(windows.UTF16ToString(me.Module[:])) == lm {
			return &ModuleInfo{Base: me.ModBaseAddr, Path: windows.UTF16ToString(me.ExePath[:])}, nil
		}
	}
	return nil, nil
}

// IsAdmin 当前进程是否已提权
func IsAdmin() bool {
	return windows.GetCurrentProcessToken().IsElevated()
}

// EnableSeDebug 尝试开启 SeDebugPrivilege（仅管理员有效）
func EnableSeDebug() bool {
	var tok windows.Token
	if err := windows.OpenProcessToken(windows.CurrentProcess(), windows.TOKEN_ADJUST_PRIVILEGES|windows.TOKEN_QUERY, &tok); err != nil {
		return false
	}
	defer tok.Close()
	var luid windows.LUID
	name, _ := windows.UTF16PtrFromString("SeDebugPrivilege")
	if err := windows.LookupPrivilegeValue(nil, name, &luid); err != nil {
		return false
	}
	tp := windows.Tokenprivileges{PrivilegeCount: 1}
	tp.Privileges[0].Luid = luid
	tp.Privileges[0].Attributes = windows.SE_PRIVILEGE_ENABLED
	err := windows.AdjustTokenPrivileges(tok, false, &tp, 0, nil, nil)
	return err == nil
}

// InjectError 结构化注入错误
type InjectError struct {
	Step string
	Err  error
}

func (e *InjectError) Error() string { return e.Step + "：" + e.Err.Error() }
func (e *InjectError) Unwrap() error { return e.Err }

// NeedAdmin 错误是否因权限不足
func NeedAdmin(err error) bool {
	return errors.Is(err, windows.ERROR_ACCESS_DENIED)
}

func openForThread(pid uint32) (windows.Handle, error) {
	access := uint32(windows.PROCESS_CREATE_THREAD | windows.PROCESS_QUERY_INFORMATION |
		windows.PROCESS_VM_OPERATION | windows.PROCESS_VM_WRITE | windows.PROCESS_VM_READ | windows.SYNCHRONIZE)
	return windows.OpenProcess(access, false, pid)
}

func is32BitProcess(h windows.Handle) bool {
	if procIsWow64Process.Find() != nil {
		return false
	}
	var wow int32
	r, _, _ := procIsWow64Process.Call(uintptr(h), uintptr(unsafe.Pointer(&wow)))
	return r != 0 && wow != 0
}

// runRemote 在目标进程执行 fn(arg)，返回线程退出码
func runRemote(h windows.Handle, fn, arg uintptr, timeout time.Duration) (uint32, error) {
	th, _, e := procCreateRemoteThread.Call(uintptr(h), 0, 0, fn, arg, 0, 0)
	if th == 0 {
		return 0, &InjectError{"创建远程线程失败", errnoOr(e)}
	}
	defer windows.CloseHandle(windows.Handle(th))
	ev, err := windows.WaitForSingleObject(windows.Handle(th), uint32(timeout/time.Millisecond))
	if err != nil {
		return 0, &InjectError{"等待远程线程失败", err}
	}
	if ev == uint32(windows.WAIT_TIMEOUT) {
		return 0, &InjectError{"远程线程超时", errors.New("游戏无响应（可能正在加载），请稍后重试")}
	}
	var code uint32
	r, _, e := procGetExitCodeThread.Call(th, uintptr(unsafe.Pointer(&code)))
	if r == 0 {
		return 0, &InjectError{"获取远程线程结果失败", errnoOr(e)}
	}
	return code, nil
}

func errnoOr(e error) error {
	if e == nil {
		return errors.New("未知错误")
	}
	if en, ok := e.(syscall.Errno); ok && en == 0 {
		return errors.New("未知错误")
	}
	return e
}

// Inject 将 dllPath 注入到 pid（LoadLibraryW 远程线程）
func Inject(pid uint32, dllPath string) error {
	if _, err := os.Stat(dllPath); err != nil {
		return &InjectError{"找不到 " + filepath.Base(dllPath), windows.ERROR_FILE_NOT_FOUND}
	}
	h, err := openForThread(pid)
	if err != nil {
		return &InjectError{"打开游戏进程失败", err}
	}
	defer windows.CloseHandle(h)
	if is32BitProcess(h) {
		return &InjectError{"架构不匹配", errors.New("检测到 32 位游戏进程，本助手只支持 64 位文明6")}
	}

	pathW, err := windows.UTF16FromString(dllPath)
	if err != nil {
		return &InjectError{"DLL 路径无效", err}
	}
	size := uintptr(len(pathW) * 2)
	mem, _, e := procVirtualAllocEx.Call(uintptr(h), 0, size, windows.MEM_COMMIT|windows.MEM_RESERVE, windows.PAGE_READWRITE)
	if mem == 0 {
		return &InjectError{"申请游戏内存失败", errnoOr(e)}
	}
	freeMem := true
	defer func() {
		if freeMem {
			procVirtualFreeEx.Call(uintptr(h), mem, 0, windows.MEM_RELEASE)
		}
	}()
	if err := windows.WriteProcessMemory(h, mem, (*byte)(unsafe.Pointer(&pathW[0])), size, nil); err != nil {
		return &InjectError{"写入游戏内存失败", err}
	}
	code, err := runRemote(h, procLoadLibraryW.Addr(), mem, 15*time.Second)
	if err != nil {
		var ie *InjectError
		if errors.As(err, &ie) && ie.Step == "远程线程超时" {
			freeMem = false // 线程仍可能在读取路径，避免释放
		}
		return err
	}
	if code == 0 {
		return &InjectError{"游戏加载 DLL 失败", errors.New("LoadLibrary 返回失败：DLL 可能被杀毒软件拦截、文件损坏或缺少依赖")}
	}
	return nil
}

// Unload 让目标进程 FreeLibrary 指定模块
func Unload(pid uint32, module string) error {
	mod, err := FindModule(pid, module)
	if err != nil {
		return &InjectError{"查询模块失败", err}
	}
	if mod == nil {
		return nil
	}
	h, err := openForThread(pid)
	if err != nil {
		return &InjectError{"打开游戏进程失败", err}
	}
	defer windows.CloseHandle(h)
	code, err := runRemote(h, procFreeLibrary.Addr(), mod.Base, 15*time.Second)
	if err != nil {
		return err
	}
	if code == 0 {
		return &InjectError{"卸载失败", errors.New("FreeLibrary 返回失败")}
	}
	// 确认已卸载
	for i := 0; i < 20; i++ {
		m, _ := FindModule(pid, module)
		if m == nil {
			return nil
		}
		time.Sleep(100 * time.Millisecond)
	}
	return &InjectError{"卸载未完成", errors.New("DLL 仍在游戏中（可能被多次加载），请重试")}
}

// ExeDir 本程序所在目录
func ExeDir() string {
	p, err := os.Executable()
	if err != nil {
		return "."
	}
	if r, err := filepath.EvalSymlinks(p); err == nil {
		p = r
	}
	return filepath.Dir(p)
}

// HookDLLPath hookdll64.dll 路径（与本程序同目录）
func HookDLLPath() string {
	return filepath.Join(ExeDir(), HookDLLName)
}

// OpenFileMapping 只读打开命名共享内存
func OpenFileMapping(name string, access uint32) (windows.Handle, error) {
	p, err := windows.UTF16PtrFromString(name)
	if err != nil {
		return 0, err
	}
	r, _, e := procOpenFileMappingW.Call(uintptr(access), 0, uintptr(unsafe.Pointer(p)))
	if r == 0 {
		return 0, errnoOr(e)
	}
	return windows.Handle(r), nil
}

// ===== ShellExecuteEx =====

type shellExecuteInfo struct {
	cbSize       uint32
	fMask        uint32
	hwnd         uintptr
	lpVerb       *uint16
	lpFile       *uint16
	lpParameters *uint16
	lpDirectory  *uint16
	nShow        int32
	hInstApp     uintptr
	lpIDList     uintptr
	lpClass      *uint16
	hkeyClass    uintptr
	dwHotKey     uint32
	hIcon        uintptr
	hProcess     windows.Handle
}

const (
	seeMaskNoCloseProcess = 0x00000040
	seeMaskFlagNoUI       = 0x00000400
)

// ShellRun 通过 ShellExecuteEx 运行程序；verb="runas" 时请求管理员权限。
// wait>0 时等待其退出并返回退出码。
func ShellRun(verb, file, args string, show bool, wait time.Duration) (uint32, error) {
	sei := shellExecuteInfo{fMask: seeMaskNoCloseProcess | seeMaskFlagNoUI}
	sei.cbSize = uint32(unsafe.Sizeof(sei))
	if verb != "" {
		sei.lpVerb, _ = windows.UTF16PtrFromString(verb)
	}
	sei.lpFile, _ = windows.UTF16PtrFromString(file)
	if args != "" {
		sei.lpParameters, _ = windows.UTF16PtrFromString(args)
	}
	if show {
		sei.nShow = windows.SW_SHOWNORMAL
	} else {
		sei.nShow = windows.SW_HIDE
	}
	r, _, e := procShellExecuteExW.Call(uintptr(unsafe.Pointer(&sei)))
	if r == 0 {
		return 0, errnoOr(e)
	}
	if sei.hProcess == 0 {
		return 0, nil
	}
	defer windows.CloseHandle(sei.hProcess)
	if wait <= 0 {
		return 0, nil
	}
	ev, err := windows.WaitForSingleObject(sei.hProcess, uint32(wait/time.Millisecond))
	if err != nil {
		return 0, err
	}
	if ev == uint32(windows.WAIT_TIMEOUT) {
		return 0, fmt.Errorf("等待超时")
	}
	var code uint32
	if err := windows.GetExitCodeProcess(sei.hProcess, &code); err != nil {
		return 0, err
	}
	return code, nil
}

// ErrCancelled 用户在 UAC 弹窗中点了“否”
func ErrCancelled(err error) bool {
	return errors.Is(err, windows.ERROR_CANCELLED)
}

// RestartAsAdmin 以管理员身份重新启动本程序
func RestartAsAdmin(args string) error {
	exe, err := os.Executable()
	if err != nil {
		return err
	}
	_, err = ShellRun("runas", exe, args, true, 0)
	return err
}

// OpenPath 用系统默认方式打开文件/文件夹/网址
func OpenPath(path string) error {
	_, err := ShellRun("open", path, "", true, 0)
	return err
}

// SelectInExplorer 在资源管理器中定位文件
func SelectInExplorer(path string) error {
	_, err := ShellRun("open", "explorer.exe", "/select,\""+path+"\"", true, 0)
	return err
}
