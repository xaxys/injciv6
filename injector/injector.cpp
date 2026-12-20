#include "inject.h"
#include "platform.h"
#include <stdio.h>
#include <stdlib.h>
#include <wchar.h>
#include <shellapi.h>

#ifdef _CPU_X64
#define DLL_NAME L"hookdll64.dll"
#endif
#ifdef _CPU_X86
#define DLL_NAME L"hookdll32.dll"
#endif

static void write_help(int code) {
    printf("Usage: injector32/injector64 <options>\n");
    printf("The options can be:\n");
    printf("  -h:          Show this help\n");
    printf("  -s:          Grant SE_DEBUG privilege\n");
    printf("  -i=<PID>:    Inject to the PID\n");
    printf("  -x=<EXE>:    Inject to the EXE (case-insensitive)\n");
    printf("  -u=<PID>:    Unload the DLL from the PID\n");
    printf("  -ux=<EXE>:   Unload the DLL from the EXE\n");
    printf("\n");
    printf("e.g. injector64 -s -x=bg3.exe\n");
    printf("     injector64 -s -x=bg3_dx11.exe\n");
    exit(code);
}

static DWORD parse_pid(const wchar_t *param) {
    wchar_t *end = NULL;
    unsigned long v = wcstoul(param, &end, 10);
    if (!param[0] || (end && *end) || v == 0 || v > 0xFFFFFFF0UL) {
        printf("\"%ls\" is not a valid PID\n", param);
        return 0;
    }
    return (DWORD)v;
}

static DWORD resolve_target(bool by_name, const wchar_t *param) {
    if (!param || !*param) return 0;
    if (!by_name) return parse_pid(param);
    DWORD pid = find_pid_by_name(param);
    if (pid == 0) printf("Can not find process \"%ls\"\n", param);
    return pid;
}

int main(void) {
    int argc = 0;
    wchar_t **wargv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!wargv) return 1;
    wchar_t dll_path[MAX_PATH * 2];
    DWORD n = GetModuleFileNameW(NULL, dll_path, MAX_PATH * 2);
    if (n == 0 || n >= MAX_PATH * 2) {
        printf("Can not get module path\n");
        return 1;
    }
    wchar_t *pos = wcsrchr(dll_path, L'\\');
    if (!pos) return 1;
    pos[1] = L'\0';
    wcscat(dll_path, DLL_NAME);
    if (GetFileAttributesW(dll_path) == INVALID_FILE_ATTRIBUTES) {
        printf("Can not find DLL \"%ls\"\n", dll_path);
        return 1;
    }
    if (argc <= 1) write_help(1);
    bool did_something = false;
    bool ok = true;
    for (int i = 1; i < argc; i++) {
        const wchar_t *a = wargv[i];
        if (a[0] != L'-') write_help(1);
        if (wcscmp(a, L"-h") == 0) write_help(0);
        else if (wcscmp(a, L"-s") == 0) {
            if (!grant_se_debug_privilege()) printf("Grant SE_DEBUG privilege failed\n");
        } else if (wcsncmp(a, L"-i=", 3) == 0 || wcsncmp(a, L"-x=", 3) == 0) {
            DWORD pid = resolve_target(a[1] == L'x', a + 3);
            did_something = true;
            if (!pid) { ok = false; continue; }
            if (find_module_handle_from_pid(pid, DLL_NAME)) {
                printf("Already injected into %lu\n", (unsigned long)pid);
                continue;
            }
            if (inject_dll(pid, dll_path)) printf("Inject OK (pid %lu)\n", (unsigned long)pid);
            else {
                printf("Inject failed (pid %lu), error %lu\n", (unsigned long)pid, GetLastError());
                ok = false;
            }
        } else if (wcsncmp(a, L"-u=", 3) == 0 || wcsncmp(a, L"-ux=", 4) == 0) {
            bool by_name = a[2] == L'x';
            DWORD pid = resolve_target(by_name, a + (by_name ? 4 : 3));
            did_something = true;
            if (!pid) { ok = false; continue; }
            HMODULE h = find_module_handle_from_pid(pid, DLL_NAME);
            if (!h) {
                printf("DLL not loaded in %lu\n", (unsigned long)pid);
                continue;
            }
            if (remove_module(pid, h)) printf("Unload OK (pid %lu)\n", (unsigned long)pid);
            else {
                printf("Unload failed (pid %lu)\n", (unsigned long)pid);
                ok = false;
            }
        } else {
            printf("Unknown option \"%ls\"\n", a);
            write_help(1);
        }
    }
    LocalFree(wargv);
    if (!did_something) write_help(1);
    return ok ? 0 : 2;
}
