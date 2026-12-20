#include "enginepatch.h"
#include "icv6_util.h"
#include "injciv6_ipc.h"

#include <wctype.h>

namespace icv6 {

int detect_game_kind() {
    wchar_t buf[MAX_PATH * 2];
    DWORD n = GetModuleFileNameW(NULL, buf, sizeof(buf) / sizeof(buf[0]));
    if (n == 0) return ICV6_GAME_UNKNOWN;
    std::wstring p(buf, n);
    size_t pos = p.find_last_of(L"\\/");
    std::wstring name = pos == std::wstring::npos ? p : p.substr(pos + 1);
    for (auto &c : name) c = (wchar_t)towlower(c);
    if (name == L"bg3.exe") return ICV6_GAME_DX12;
    if (name == L"bg3_dx11.exe") return ICV6_GAME_DX11;
    return ICV6_GAME_OTHER;
}

/* BG3 never applies Civ6 engine memory hot patches. */
uint32_t engine_patch_set(bool enable) {
    (void)enable;
    return ICV6_PATCH_DISABLED;
}

uint32_t engine_patch_status() { return ICV6_PATCH_DISABLED; }

} // namespace icv6
