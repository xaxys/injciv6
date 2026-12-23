/*
 * injciv6 v2 - shared memory state writer (Local\InjCiv6State_<PID>)
 */
#pragma once

#include "injciv6_ipc.h"
#include <winsock2.h>
#include <windows.h>

namespace icv6 {

bool ipc_open(DWORD pid);
void ipc_close();
bool ipc_is_open();

/* Run fn(state) inside a SeqLock write section. */
template <typename F> void ipc_write(F fn);

/* Raw primitives used by ipc_write */
ICV6State *ipc_begin_write();
void ipc_end_write();

/* Mirrors current shared-memory state to the optional Wine/Proton state file.
 * No-op on native Windows unless INJCIV6_STATE_FILE is set. */
void ipc_flush_file();

/* Log sink: appends a line to the ring buffer */
void ipc_log_line(const char *line);

/* Reload event, created with a DACL that lets the (possibly non-elevated)
 * GUI signal it. */
HANDLE ipc_reload_event();

/* Security attributes allowing authenticated users + low integrity access. */
SECURITY_ATTRIBUTES *ipc_security_attributes();

template <typename F> void ipc_write(F fn) {
    ICV6State *s = ipc_begin_write();
    if (s) {
        fn(s);
        ipc_end_write();
    }
}

} // namespace icv6
