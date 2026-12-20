#include "icv6_ipc.h"
#include "icv6_util.h"

#include <sddl.h>
#include <stdio.h>

namespace icv6 {

static CritSec g_ipc_cs;
static HANDLE g_map = NULL;
static ICV6State *g_state = NULL;
static HANDLE g_reload = NULL;
static SECURITY_ATTRIBUTES g_sa;
static PSECURITY_DESCRIPTOR g_sd = NULL;
static bool g_sa_init = false;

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
    return true;
}

void ipc_close() {
    ErrorPreserver ep;
    CsGuard g(g_ipc_cs);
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

void ipc_log_line(const char *line) {
    ipc_write([&](ICV6State *s) {
        uint32_t idx = s->log_head % ICV6_LOG_LINES;
        copy_utf8(s->log_lines[idx], ICV6_LOG_LINE_LEN, line);
        s->log_head++;
    });
}

} // namespace icv6
