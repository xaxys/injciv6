#include <windows.h>
#include "fkhook.h"

/*
 * DllMain does no real work under the loader lock: it only takes an extra
 * module reference and starts the runtime thread, which installs the hooks
 * and, on shutdown, releases that reference with FreeLibraryAndExitThread().
 */

extern "C" __declspec(dllexport) int InjBg3IsReady(void) { return icv6_hooks_active() ? 1 : 0; }
extern "C" __declspec(dllexport) int InjCiv6IsReady(void) { return icv6_hooks_active() ? 1 : 0; }

extern "C" __declspec(dllexport) int InjBg3Reload(void) {
    icv6_request_reload();
    return 1;
}
extern "C" __declspec(dllexport) int InjCiv6Reload(void) {
    icv6_request_reload();
    return 1;
}

/* Thread procedure compatible: CreateRemoteThread(proc = module + RVA(InjBg3Unload)). */
extern "C" __declspec(dllexport) DWORD WINAPI InjBg3Unload(LPVOID) {
    icv6_request_stop_and_wait(15000);
    return 1;
}
extern "C" __declspec(dllexport) DWORD WINAPI InjCiv6Unload(LPVOID) {
    icv6_request_stop_and_wait(15000);
    return 1;
}

BOOL APIENTRY DllMain(HINSTANCE hinst, DWORD reason, LPVOID reserved) {
    switch (reason) {
    case DLL_PROCESS_ATTACH: {
        DisableThreadLibraryCalls(hinst);
        HMODULE ref = NULL;
        if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS, (LPCWSTR)(void *)&DllMain, &ref)) return TRUE;
        HANDLE t = CreateThread(NULL, 0, icv6_runtime_thread, ref, 0, NULL);
        if (t) icv6_set_runtime_thread(t);
        else FreeLibrary(ref);
        break;
    }
    case DLL_PROCESS_DETACH:
        if (reserved == NULL && !icv6_runtime_running()) icv6_detach_fallback();
        break;
    }
    return TRUE;
}
