#include "injciv6.h"
#include <shlobj.h>

/* civ6remove.exe [-p=<PID>] : cleanly unloads hookdll64.dll from Civilization VI */
int main(void) {
    int argc = 0;
    wchar_t **wargv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!wargv) return 1;
    DWORD pid = 0;
    for (int i = 1; i < argc; i++)
        if (wcsncmp(wargv[i], L"-p=", 3) == 0) pid = (DWORD)wcstoul(wargv[i] + 3, NULL, 10);
    if (pid == 0) pid = get_civ6_proc();
    if (pid == 0) {
        MessageBoxW(0, L"找不到游戏进程", L"错误", MB_ICONERROR);
        return 0;
    }
    HMODULE module_handle = find_module_handle_from_pid(pid, L"hookdll64.dll");
    if (module_handle == 0) {
        MessageBoxW(0, L"当前没有注入 DLL", L"提示", MB_ICONINFORMATION);
        return 0;
    }
    bool isadmin = IsUserAnAdmin();
    if (isadmin) grant_se_debug_privilege();
    if (remove_module(pid, module_handle)) {
        MessageBoxW(0, L"成功移除 DLL！", L"成功", MB_OK | MB_ICONINFORMATION);
        return 0;
    }
    if (!isadmin) {
        wchar_t self_path[MAX_PATH * 2];
        wchar_t args[32];
        swprintf(args, 32, L"-p=%lu", (unsigned long)pid);
        if (GetModuleFileNameW(NULL, self_path, MAX_PATH * 2)) {
            for (;;) {
                if (runas_admin(self_path, args)) return 0;
                if (MessageBoxW(0, L"移除失败，请允许管理员权限", L"错误", MB_ICONERROR | MB_RETRYCANCEL) != IDRETRY)
                    return 0;
            }
        }
    }
    MessageBoxW(0, L"移除失败（请回到游戏主菜单后再试）", L"错误", MB_ICONERROR);
    return 0;
}
