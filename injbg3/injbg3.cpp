#include "injbg3.h"
#include <stdio.h>
#include <shlobj.h>

/*
 * injbg3.exe [-s] [-p=<PID>]
 *   -s        silent (no confirmation boxes, used when re-launched elevated)
 *   -p=<PID>  target a specific process instead of auto-detecting Baldur's Gate 3
 */
int main(void) {
    int argc = 0;
    wchar_t **wargv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!wargv) return 1;
    bool silence = false;
    DWORD forced_pid = 0;
    for (int i = 1; i < argc; i++) {
        if (wcscmp(wargv[i], L"-s") == 0) silence = true;
        else if (wcsncmp(wargv[i], L"-p=", 3) == 0) forced_pid = (DWORD)wcstoul(wargv[i] + 3, NULL, 10);
    }
    wchar_t self_path[MAX_PATH * 2];
    wchar_t dll_path[MAX_PATH * 2];
    if (!GetModuleFileNameW(NULL, self_path, MAX_PATH * 2) || !sibling_path(dll_path, MAX_PATH * 2, L"hookdll64.dll")) {
        MessageBoxW(0, L"无法获取程序路径", L"错误", MB_ICONERROR);
        return 1;
    }
    if (GetFileAttributesW(dll_path) == INVALID_FILE_ATTRIBUTES) {
        MessageBoxW(0, L"找不到 hookdll64.dll，请确认它与 injbg3.exe 在同一目录", L"错误", MB_ICONERROR);
        return 1;
    }
    int msgres = 0;
    bool isadmin = IsUserAnAdmin();
    if (isadmin && !grant_se_debug_privilege() && !silence)
        MessageBoxW(0, L"获取 SE_DEBUG 权限失败，后续可能会出现拒绝访问的错误", L"警告", MB_ICONWARNING);

    DWORD bg3pid = forced_pid;
    while (bg3pid == 0) {
        bg3pid = get_bg3_proc();
        if (bg3pid != 0) break;
        msgres = MessageBoxW(0, L"请先运行博德之门3，然后点击重试", L"错误", MB_RETRYCANCEL | MB_ICONERROR);
        if (msgres != IDRETRY) return 0;
    }

    wchar_t args[64];
    swprintf(args, 64, L"-s -p=%lu", (unsigned long)bg3pid);
    bool reinj = false;
    HMODULE dll = find_module_handle_from_pid(bg3pid, L"hookdll64.dll");
    if (dll != 0) {
        msgres = IDYES;
        if (!silence)
            msgres = MessageBoxW(0, L"当前已经注入 DLL，是否重新注入（会重新加载配置与 DLL）？\n提示：修改配置无需重新注入，DLL 会自动热更新。",
                                 L"提示", MB_ICONQUESTION | MB_YESNO);
        if (msgres == IDNO) return 0;
        if (!remove_module(bg3pid, dll)) {
            if (!isadmin) {
                for (;;) {
                    if (runas_admin(self_path, args)) return 0;
                    msgres = MessageBoxW(0, L"移除失败，请允许管理员权限后重试", L"错误", MB_ICONERROR | MB_RETRYCANCEL);
                    if (msgres != IDRETRY) return 0;
                }
            }
            MessageBoxW(0, L"移除旧 DLL 失败（游戏可能正处于联机房间中，请回到主菜单后再试）", L"错误", MB_ICONERROR);
            return 0;
        }
        reinj = true;
    }
    for (;;) {
        if (inject_dll(bg3pid, dll_path)) {
            if (!silence || reinj)
                MessageBoxW(0, reinj ? L"重新注入成功！" : L"注入成功！", L"成功", MB_OK | MB_ICONINFORMATION);
            return 0;
        }
        DWORD err = GetLastError();
        if (isadmin) {
            wchar_t msg[256];
            swprintf(msg, 256, L"注入失败（错误码 %lu）。\n若已关闭杀毒软件仍失败，请查看游戏目录下的 injbg3-log.txt", (unsigned long)err);
            msgres = MessageBoxW(0, msg, L"错误", MB_RETRYCANCEL | MB_ICONERROR);
            if (msgres == IDRETRY) continue;
            return 0;
        }
        msgres = MessageBoxW(0, L"注入失败，是否以管理员权限重试？", L"错误", MB_ICONERROR | MB_RETRYCANCEL);
        if (msgres != IDRETRY) return 0;
        for (;;) {
            if (runas_admin(self_path, args)) return 0;
            msgres = MessageBoxW(0, L"请在弹出的窗口中点击“是”", L"错误", MB_ICONERROR | MB_RETRYCANCEL);
            if (msgres != IDRETRY) return 0;
        }
    }
}
