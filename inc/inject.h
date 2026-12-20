#pragma once
/* Plain C API (also compiled as C by Go cgo if needed). */
#include <stdbool.h>
#include <winsock2.h>
#include <windows.h>

#ifdef __cplusplus
extern "C" {
#endif

bool grant_se_debug_privilege(void);
/* Injects dll_path (absolute) into pid with LoadLibraryW. Waits up to 15 s. */
bool inject_dll(DWORD pid, const wchar_t *dll_path);
/* Case-insensitive exe name lookup, 0 when not found. */
DWORD find_pid_by_name(const wchar_t *name);
/* Case-insensitive module lookup, NULL when not found. */
HMODULE find_module_handle_from_pid(DWORD pid, const wchar_t *module_name);
/* Unloads a module. Prefers InjBg3Unload() (fallback InjCiv6Unload()), then
 * drops the LoadLibraryW reference with FreeLibrary. */
bool remove_module(DWORD pid, HMODULE module_handle);
/* Returns true while module_handle is still loaded in pid. */
bool is_module_loaded(DWORD pid, HMODULE module_handle);

#ifdef __cplusplus
}
#endif
