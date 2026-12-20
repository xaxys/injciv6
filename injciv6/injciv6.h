#pragma once

#include <winsock2.h>
#include <windows.h>
#include <shellapi.h>
#include <stdio.h>
#include <wchar.h>
#include "inject.h"

inline bool runas_admin(const wchar_t *exename, const wchar_t *args = NULL) {
    SHELLEXECUTEINFOW sei;
    memset(&sei, 0, sizeof(sei));
    sei.cbSize = sizeof(sei);
    sei.fMask = SEE_MASK_FLAG_DDEWAIT | SEE_MASK_FLAG_NO_UI;
    sei.lpVerb = L"runas";
    sei.lpFile = exename;
    sei.nShow = SW_SHOWNORMAL;
    sei.lpParameters = args;
    return ShellExecuteExW(&sei);
}

inline DWORD get_civ6_proc() {
    DWORD pid = find_pid_by_name(L"CivilizationVI_DX12.exe");
    if (pid == 0) pid = find_pid_by_name(L"CivilizationVI.exe");
    return pid;
}

/* Directory of this exe + file name */
inline bool sibling_path(wchar_t *out, DWORD cap, const wchar_t *file) {
    DWORD n = GetModuleFileNameW(NULL, out, cap);
    if (n == 0 || n >= cap) return false;
    wchar_t *pos = wcsrchr(out, L'\\');
    if (!pos) return false;
    pos[1] = L'\0';
    return wcscat_s(out, cap, file) == 0;
}
