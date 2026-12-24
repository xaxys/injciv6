#include "icv6_ipc.h"
#include "icv6_config.h"
#include "icv6_util.h"

#include <sddl.h>
#include <stdio.h>

namespace icv6 {

static CritSec g_ipc_cs;
static HANDLE g_map = NULL;
static ICV6State *g_state = NULL;
static HANDLE g_reload = NULL;
/* Optional file-backed mirror (used automatically under Wine/Proton or when
 * INJCIV6_STATE_FILE is set) so Linux-side tooling can read ICV6State directly. */
static HANDLE g_file_handle = INVALID_HANDLE_VALUE;
static HANDLE g_file_map = NULL;
static ICV6State *g_file_state = NULL;
static std::wstring g_file_path;
static SECURITY_ATTRIBUTES g_sa;
static PSECURITY_DESCRIPTOR g_sd = NULL;
static bool g_sa_init = false;

static bool running_under_wine() {
    HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    return ntdll && GetProcAddress(ntdll, "wine_get_version") != NULL;
}

static std::wstring resolve_state_file_path() {
    wchar_t buf[MAX_PATH * 2];
    DWORD n = GetEnvironmentVariableW(L"INJCIV6_STATE_FILE", buf, sizeof(buf) / sizeof(buf[0]));
    if (n > 0 && n < sizeof(buf) / sizeof(buf[0])) return std::wstring(buf, n);
    if (running_under_wine()) return config_dir() + L"\\" + ICV6_STATE_FILE;
    return std::wstring();
}

static void mirror_to_file_locked() {
    if (!g_file_state || !g_state) return;
    InterlockedIncrement((volatile LONG *)&g_file_state->seq); /* odd */
    MemoryBarrier();
    uint32_t seq = g_file_state->seq;
    memcpy((char *)g_file_state, (const char *)g_state, 12);
    memcpy((char *)g_file_state + 16, (const char *)g_state + 16, sizeof(ICV6State) - 16);
    MemoryBarrier();
    g_file_state->seq = (seq | 1u) + 1u; /* even */
}

static void open_state_file_locked() {
    g_file_path = resolve_state_file_path();
    if (g_file_path.empty()) return;

    /* Initialize on a fresh temporary file, close it, then atomically replace
     * g_file_path so an existing Linux reader never sees an in-place 0-byte
     * truncation (and MoveFileExW never races with an open section mapping). */
    wchar_t pidbuf[32];
    swprintf(pidbuf, 32, L".tmp.%lu", (unsigned long)GetCurrentProcessId());
    std::wstring tmp_path = g_file_path + pidbuf;
    DeleteFileW(tmp_path.c_str());

    HANDLE tmp_h = CreateFileW(tmp_path.c_str(), GENERIC_READ | GENERIC_WRITE,
                               FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, CREATE_ALWAYS,
                               FILE_ATTRIBUTE_NORMAL, NULL);
    if (tmp_h == INVALID_HANDLE_VALUE) {
        g_file_path.clear();
        return;
    }
    ICV6State init_buf;
    if (g_state) memcpy(&init_buf, g_state, sizeof(ICV6State));
    else memset(&init_buf, 0, sizeof(ICV6State));
    DWORD written = 0;
    BOOL ok = WriteFile(tmp_h, &init_buf, sizeof(ICV6State), &written, NULL) && written == sizeof(ICV6State);
    CloseHandle(tmp_h);
    if (!ok) {
        DeleteFileW(tmp_path.c_str());
        g_file_path.clear();
        return;
    }

    if (!MoveFileExW(tmp_path.c_str(), g_file_path.c_str(), MOVEFILE_REPLACE_EXISTING)) {
        DeleteFileW(g_file_path.c_str());
        if (!MoveFileExW(tmp_path.c_str(), g_file_path.c_str(), MOVEFILE_REPLACE_EXISTING)) {
            DeleteFileW(tmp_path.c_str());
            g_file_path.clear();
            return;
        }
    }

    g_file_handle = CreateFileW(g_file_path.c_str(), GENERIC_READ | GENERIC_WRITE,
                                FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING,
                                FILE_ATTRIBUTE_NORMAL, NULL);
    if (g_file_handle == INVALID_HANDLE_VALUE) {
        g_file_path.clear();
        return;
    }
    g_file_map = CreateFileMappingW(g_file_handle, NULL, PAGE_READWRITE, 0, sizeof(ICV6State), NULL);
    if (!g_file_map) {
        CloseHandle(g_file_handle);
        g_file_handle = INVALID_HANDLE_VALUE;
        g_file_path.clear();
        return;
    }
    g_file_state = (ICV6State *)MapViewOfFile(g_file_map, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(ICV6State));
    if (!g_file_state) {
        CloseHandle(g_file_map);
        g_file_map = NULL;
        CloseHandle(g_file_handle);
        g_file_handle = INVALID_HANDLE_VALUE;
        g_file_path.clear();
        return;
    }
    mirror_to_file_locked();
}

static void close_state_file_locked() {
    if (g_file_state) {
        UnmapViewOfFile(g_file_state);
        g_file_state = NULL;
    }
    if (g_file_map) {
        CloseHandle(g_file_map);
        g_file_map = NULL;
    }
    if (g_file_handle != INVALID_HANDLE_VALUE) {
        CloseHandle(g_file_handle);
        g_file_handle = INVALID_HANDLE_VALUE;
    }
    if (!g_file_path.empty()) {
        DeleteFileW(g_file_path.c_str());
        g_file_path.clear();
    }
}

SECURITY_ATTRIBUTES *ipc_security_attributes() {
    if (!g_sa_init) {
        /* SYSTEM, Administrators, Authenticated users and the interactive user get full
         * access; mandatory label Low with no-write-up so a non elevated GUI may open it
         * even when the game runs elevated. */
        const wchar_t *sddl = L"D:(A;;GA;;;SY)(A;;GA;;;BA)(A;;GA;;;AU)(A;;GA;;;IU)S:(ML;;NW;;;LW)";
        if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl, SDDL_REVISION_1, &g_sd, NULL)) {
            /* label part may be rejected on old systems, retry without it */
            ConvertStringSecurityDescriptorToSecurityDescriptorW(L"D:(A;;GA;;;SY)(A;;GA;;;BA)(A;;GA;;;AU)(A;;GA;;;IU)",
                                                                 SDDL_REVISION_1, &g_sd, NULL);
        }
        g_sa.nLength = sizeof(g_sa);
        g_sa.lpSecurityDescriptor = g_sd;
        g_sa.bInheritHandle = FALSE;
        g_sa_init = true;
    }
    return g_sd ? &g_sa : NULL;
}

bool ipc_open(DWORD pid) {
    ErrorPreserver ep;
    CsGuard g(g_ipc_cs);
    if (g_state) return true;
    wchar_t name[64];
    swprintf(name, 64, ICV6_SHM_NAME_FMT, (unsigned long)pid);
    g_map = CreateFileMappingW(INVALID_HANDLE_VALUE, ipc_security_attributes(), PAGE_READWRITE, 0, sizeof(ICV6State),
                               name);
    if (!g_map) return false;
    g_state = (ICV6State *)MapViewOfFile(g_map, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(ICV6State));
    if (!g_state) {
        CloseHandle(g_map);
        g_map = NULL;
        return false;
    }
    InterlockedIncrement((volatile LONG *)&g_state->seq);
    MemoryBarrier();
    uint32_t seq = g_state->seq;
    memset((char *)g_state + 16, 0, sizeof(ICV6State) - 16);
    g_state->magic = ICV6_IPC_MAGIC;
    g_state->abi_version = ICV6_IPC_ABI_VERSION;
    g_state->struct_size = sizeof(ICV6State);
    g_state->pid = pid;
    g_state->host_rtt_ms = 0xFFFF;
    g_state->start_time_unix_ms = unix_ms();
    g_state->last_update_unix_ms = g_state->start_time_unix_ms;
    MemoryBarrier();
    g_state->seq = (seq | 1) + 1; /* even: stable */

    swprintf(name, 64, ICV6_RELOAD_EVENT_FMT, (unsigned long)pid);
    g_reload = CreateEventW(ipc_security_attributes(), FALSE, FALSE, name);
    open_state_file_locked();
    return true;
}

void ipc_close() {
    ErrorPreserver ep;
    CsGuard g(g_ipc_cs);
    close_state_file_locked();
    if (g_state) {
        UnmapViewOfFile(g_state);
        g_state = NULL;
    }
    if (g_map) {
        CloseHandle(g_map);
        g_map = NULL;
    }
    if (g_reload) {
        CloseHandle(g_reload);
        g_reload = NULL;
    }
}

bool ipc_is_open() { return g_state != NULL; }

HANDLE ipc_reload_event() { return g_reload; }

ICV6State *ipc_begin_write() {
    g_ipc_cs.lock();
    if (!g_state) {
        g_ipc_cs.unlock();
        return NULL;
    }
    InterlockedIncrement((volatile LONG *)&g_state->seq); /* odd */
    MemoryBarrier();
    return g_state;
}

void ipc_end_write() {
    MemoryBarrier();
    InterlockedIncrement((volatile LONG *)&g_state->seq); /* even */
    g_ipc_cs.unlock();
}

void ipc_flush_file() {
    CsGuard g(g_ipc_cs);
    mirror_to_file_locked();
}

void ipc_log_line(const char *line) {
    ipc_write([&](ICV6State *s) {
        uint32_t idx = s->log_head % ICV6_LOG_LINES;
        copy_utf8(s->log_lines[idx], ICV6_LOG_LINE_LEN, line);
        s->log_head++;
    });
}

} // namespace icv6
