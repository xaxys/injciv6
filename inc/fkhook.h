#pragma once

#include <windows.h>

/* Runtime entry points used by hookdll.cpp */
DWORD WINAPI icv6_runtime_thread(LPVOID self_module);
void icv6_set_runtime_thread(HANDLE h);
void icv6_request_stop();
void icv6_request_stop_and_wait(DWORD timeout_ms);
bool icv6_hooks_active();
void icv6_request_reload();
bool icv6_runtime_running();
void icv6_detach_fallback(); /* DllMain DLL_PROCESS_DETACH when the runtime is not running */
