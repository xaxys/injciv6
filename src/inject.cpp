/* NOTE: must stay valid C99 as well as C++ (included by the Go GUI via cgo). */
#include "inject.h"
#include <tlhelp32.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#ifdef __cplusplus
extern "C" {
#endif

#define ICV6INJ_PROC_RIGHTS                                                                                  \
    (PROCESS_CREATE_THREAD | PROCESS_QUERY_INFORMATION | PROCESS_VM_OPERATION | PROCESS_VM_WRITE |           \
     PROCESS_VM_READ | SYNCHRONIZE)

bool grant_se_debug_privilege(void) {
    HANDLE htoken;
    TOKEN_PRIVILEGES tp;
    DWORD err;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &htoken)) return false;
    tp.PrivilegeCount = 1;
    if (!LookupPrivilegeValueW(NULL, L"SeDebugPrivilege", &tp.Privileges[0].Luid)) {
        CloseHandle(htoken);
        return false;
    }
    tp.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
    if (!AdjustTokenPrivileges(htoken, FALSE, &tp, sizeof(TOKEN_PRIVILEGES), NULL, NULL)) {
        CloseHandle(htoken);
        return false;
    }
    err = GetLastError();
    CloseHandle(htoken);
    return err != ERROR_NOT_ALL_ASSIGNED;
}

bool inject_dll(DWORD pid, const wchar_t *dll_path) {
    SIZE_T path_len;
    HANDLE hproc = NULL, hthread = NULL;
    LPVOID pmem = NULL;
    SIZE_T written = 0;
    DWORD exit_code = 0, wait;
    bool result = false;
    bool may_free = true;
    LPTHREAD_START_ROUTINE loadlib;
    if (!dll_path || !*dll_path || pid == 0) return false;
    path_len = (wcslen(dll_path) + 1) * sizeof(wchar_t);
    loadlib = (LPTHREAD_START_ROUTINE)(void *)GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "LoadLibraryW");
    if (!loadlib) return false;
    hproc = OpenProcess(ICV6INJ_PROC_RIGHTS, FALSE, pid);
    if (!hproc) goto finally;
    pmem = VirtualAllocEx(hproc, NULL, path_len, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!pmem) goto finally;
    if (!WriteProcessMemory(hproc, pmem, dll_path, path_len, &written) || written != path_len) goto finally;
    hthread = CreateRemoteThread(hproc, NULL, 0, loadlib, pmem, 0, NULL);
    if (!hthread) goto finally;
    wait = WaitForSingleObject(hthread, 15000);
    if (wait != WAIT_OBJECT_0) {
        may_free = false; /* remote thread may still read the path */
        SetLastError(WAIT_TIMEOUT);
        goto finally;
    }
    if (GetExitCodeThread(hthread, &exit_code)) result = exit_code != 0; /* low 32 bits of HMODULE */
finally:
    {
        DWORD saved = GetLastError();
        if (pmem && may_free) VirtualFreeEx(hproc, pmem, 0, MEM_RELEASE);
        if (hthread) CloseHandle(hthread);
        if (hproc) CloseHandle(hproc);
        SetLastError(saved);
    }
    return result;
}

DWORD find_pid_by_name(const wchar_t *name) {
    HANDLE snap;
    PROCESSENTRY32W pe;
    DWORD pid = 0;
    if (!name || !*name) return 0;
    snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return 0;
    pe.dwSize = sizeof(pe);
    if (Process32FirstW(snap, &pe)) {
        do {
            if (_wcsicmp(pe.szExeFile, name) == 0) {
                pid = pe.th32ProcessID;
                break;
            }
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
    return pid;
}

static HANDLE icv6inj_module_snapshot(DWORD pid) {
    HANDLE snap = INVALID_HANDLE_VALUE;
    int i;
    for (i = 0; i < 5; i++) {
        snap = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32, pid);
        if (snap != INVALID_HANDLE_VALUE || GetLastError() != ERROR_BAD_LENGTH) break;
        Sleep(10);
    }
    return snap;
}

HMODULE find_module_handle_from_pid(DWORD pid, const wchar_t *module_name) {
    HMODULE h = NULL;
    MODULEENTRY32W me;
    HANDLE snap;
    if (pid == 0 || !module_name) return NULL;
    snap = icv6inj_module_snapshot(pid);
    if (snap == INVALID_HANDLE_VALUE) return NULL;
    me.dwSize = sizeof(me);
    if (Module32FirstW(snap, &me)) {
        do {
            if (_wcsicmp(me.szModule, module_name) == 0) {
                h = me.hModule;
                break;
            }
        } while (Module32NextW(snap, &me));
    }
    CloseHandle(snap);
    return h;
}

bool is_module_loaded(DWORD pid, HMODULE module_handle) {
    bool found = false;
    MODULEENTRY32W me;
    HANDLE snap = icv6inj_module_snapshot(pid);
    if (snap == INVALID_HANDLE_VALUE) return false;
    me.dwSize = sizeof(me);
    if (Module32FirstW(snap, &me)) {
        do {
            if (me.hModule == module_handle) {
                found = true;
                break;
            }
        } while (Module32NextW(snap, &me));
    }
    CloseHandle(snap);
    return found;
}

/* Reads the export table of a module in another (same architecture) process. */
static FARPROC icv6inj_remote_export(HANDLE hproc, HMODULE mod, const char *name) {
    BYTE *base = (BYTE *)mod;
    IMAGE_DOS_HEADER dos;
    IMAGE_NT_HEADERS nt;
    IMAGE_DATA_DIRECTORY dir;
    IMAGE_EXPORT_DIRECTORY ed;
    DWORD *names = NULL, *funcs = NULL;
    WORD *ords = NULL;
    FARPROC result = NULL;
    DWORD i;
    size_t nlen = strlen(name);
    if (!ReadProcessMemory(hproc, base, &dos, sizeof(dos), NULL) || dos.e_magic != IMAGE_DOS_SIGNATURE) return NULL;
    if (!ReadProcessMemory(hproc, base + dos.e_lfanew, &nt, sizeof(nt), NULL) || nt.Signature != IMAGE_NT_SIGNATURE)
        return NULL;
    if (nt.OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR_MAGIC) return NULL; /* other architecture */
    dir = nt.OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT];
    if (!dir.VirtualAddress || dir.Size < sizeof(ed)) return NULL;
    if (!ReadProcessMemory(hproc, base + dir.VirtualAddress, &ed, sizeof(ed), NULL)) return NULL;
    if (ed.NumberOfNames == 0 || ed.NumberOfNames > 65536 || ed.NumberOfFunctions > 65536) return NULL;
    names = (DWORD *)malloc(ed.NumberOfNames * sizeof(DWORD));
    ords = (WORD *)malloc(ed.NumberOfNames * sizeof(WORD));
    funcs = (DWORD *)malloc(ed.NumberOfFunctions * sizeof(DWORD));
    if (!names || !ords || !funcs) goto done;
    if (!ReadProcessMemory(hproc, base + ed.AddressOfNames, names, ed.NumberOfNames * sizeof(DWORD), NULL) ||
        !ReadProcessMemory(hproc, base + ed.AddressOfNameOrdinals, ords, ed.NumberOfNames * sizeof(WORD), NULL) ||
        !ReadProcessMemory(hproc, base + ed.AddressOfFunctions, funcs, ed.NumberOfFunctions * sizeof(DWORD), NULL))
        goto done;
    for (i = 0; i < ed.NumberOfNames; i++) {
        char buf[64];
        SIZE_T rd = 0;
        memset(buf, 0, sizeof(buf));
        if (!ReadProcessMemory(hproc, base + names[i], buf, sizeof(buf) - 1, &rd) && rd == 0) continue;
        if (strncmp(buf, name, nlen + 1) == 0) {
            if (ords[i] < ed.NumberOfFunctions) result = (FARPROC)(void *)(base + funcs[ords[i]]);
            break;
        }
    }
done:
    free(names);
    free(ords);
    free(funcs);
    return result;
}

static bool icv6inj_wait_gone(DWORD pid, HMODULE h, DWORD timeout_ms) {
    DWORD waited = 0;
    while (waited <= timeout_ms) {
        if (!is_module_loaded(pid, h)) return true;
        Sleep(100);
        waited += 100;
    }
    return false;
}

bool remove_module(DWORD pid, HMODULE module_handle) {
    HANDLE hproc, hthread;
    FARPROC unload;
    bool result = false;
    if (pid == 0 || !module_handle) return false;
    hproc = OpenProcess(ICV6INJ_PROC_RIGHTS, FALSE, pid);
    if (!hproc) return false;
    unload = icv6inj_remote_export(hproc, module_handle, "InjCiv6Unload");
    if (unload) {
        /* injciv6 v2: ask the DLL to shut down its runtime thread and hooks first */
        hthread = CreateRemoteThread(hproc, NULL, 0, (LPTHREAD_START_ROUTINE)(void *)unload, NULL, 0, NULL);
        if (hthread) {
            WaitForSingleObject(hthread, 15000);
            CloseHandle(hthread);
        }
        /* The runtime thread dropped its own reference; now drop the injector's LoadLibraryW reference */
        if (!is_module_loaded(pid, module_handle)) {
            result = true;
        } else {
            LPTHREAD_START_ROUTINE freelib =
                (LPTHREAD_START_ROUTINE)(void *)GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "FreeLibrary");
            hthread = freelib ? CreateRemoteThread(hproc, NULL, 0, freelib, module_handle, 0, NULL) : NULL;
            if (hthread) {
                DWORD code = 0;
                if (WaitForSingleObject(hthread, 10000) == WAIT_OBJECT_0 && GetExitCodeThread(hthread, &code))
                    result = code != 0;
                CloseHandle(hthread);
                if (result) result = icv6inj_wait_gone(pid, module_handle, 5000);
            }
        }
    } else {
        LPTHREAD_START_ROUTINE freelib =
            (LPTHREAD_START_ROUTINE)(void *)GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "FreeLibrary");
        hthread = freelib ? CreateRemoteThread(hproc, NULL, 0, freelib, module_handle, 0, NULL) : NULL;
        if (hthread) {
            DWORD code = 0;
            if (WaitForSingleObject(hthread, 10000) == WAIT_OBJECT_0 && GetExitCodeThread(hthread, &code))
                result = code != 0;
            CloseHandle(hthread);
            if (result) result = icv6inj_wait_gone(pid, module_handle, 3000);
        }
    }
    CloseHandle(hproc);
    return result;
}

#ifdef __cplusplus
}
#endif
