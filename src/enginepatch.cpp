#include "enginepatch.h"
#include "icv6_log.h"
#include "icv6_util.h"
#include "injciv6_ipc.h"
#include "platform.h"

#include <ctype.h>

namespace icv6 {

static const PatchDef kPatches[] = {
    {"NetIntroduction::Execute PopFront",
     "48 8B CA 48 89 78 D8 48 8B 02 FF 90 88 02 00 00 "
     "48 8B C8 8B D3 E8 ?? ?? ?? ?? 84 C0 0F 85 CD 02 "
     "00 00 48 8B 0D ?? ?? ?? ?? 41 8B 57 10",
     28,
     {0x0F, 0x85, 0xCD, 0x02, 0x00, 0x00},
     6,
     {0xEB, 0x04}, /* jmp +4 -> lands right after the 6-byte jne == fall through */
     2,
     ICV6_PATCH_NETINTRO_APPLIED,
     ICV6_PATCH_NETINTRO_NOMATCH},
    {"enet_protocol_check_timeouts switch",
     "3D 00 5C 26 05 72 03 89 4B 5C 80 3D ?? ?? ?? ?? "
     "00 74 51 8B 4B 5C 85 C9 74 4A",
     17,
     {0x74, 0x51, 0, 0, 0, 0},
     2,
     {0x66, 0x90}, /* 2-byte NOP */
     2,
     ICV6_PATCH_ENET_APPLIED,
     ICV6_PATCH_ENET_NOMATCH},
};
static const size_t kPatchCount = sizeof(kPatches) / sizeof(kPatches[0]);

struct PatchState {
    uint8_t *addr = nullptr;
    bool applied = false;
    bool searched = false;
    bool found = false;
};

static PatchState g_patch[kPatchCount];
static CritSec g_patch_cs;
static uint32_t g_status = 0;

const PatchDef *engine_patch_defs(size_t *count) {
    if (count) *count = kPatchCount;
    return kPatches;
}

bool aob_parse(const char *text, AobPattern &out) {
    out.bytes.clear();
    out.mask.clear();
    const char *p = text;
    while (*p) {
        while (*p == ' ' || *p == '\t' || *p == '\n') p++;
        if (!*p) break;
        if (p[0] == '?') {
            out.bytes.push_back(0);
            out.mask.push_back(0);
            p += (p[1] == '?') ? 2 : 1;
            continue;
        }
        if (!isxdigit((unsigned char)p[0]) || !isxdigit((unsigned char)p[1])) return false;
        char h[3] = {p[0], p[1], 0};
        out.bytes.push_back((uint8_t)strtoul(h, NULL, 16));
        out.mask.push_back(1);
        p += 2;
    }
    return !out.bytes.empty() && out.mask[0] == 1;
}

size_t aob_count(const uint8_t *base, size_t size, const AobPattern &p, size_t *first_off) {
    size_t n = p.bytes.size();
    if (n == 0 || size < n) return 0;
    size_t count = 0;
    const uint8_t first = p.bytes[0];
    const uint8_t *cur = base;
    const uint8_t *end = base + size - n + 1;
    while (cur < end) {
        cur = (const uint8_t *)memchr(cur, first, (size_t)(end - cur));
        if (!cur) break;
        size_t k = 1;
        for (; k < n; k++)
            if (p.mask[k] && cur[k] != p.bytes[k]) break;
        if (k == n) {
            if (count == 0 && first_off) *first_off = (size_t)(cur - base);
            count++;
        }
        cur++;
    }
    return count;
}

int detect_game_kind() {
    wchar_t buf[MAX_PATH * 2];
    DWORD n = GetModuleFileNameW(NULL, buf, sizeof(buf) / sizeof(buf[0]));
    if (n == 0) return ICV6_GAME_UNKNOWN;
    std::wstring p(buf, n);
    size_t pos = p.find_last_of(L"\\/");
    std::wstring name = pos == std::wstring::npos ? p : p.substr(pos + 1);
    for (auto &c : name) c = (wchar_t)towlower(c);
    if (name == L"civilizationvi_dx12.exe") return ICV6_GAME_DX12;
    if (name == L"civilizationvi.exe") return ICV6_GAME_DX11;
    return ICV6_GAME_OTHER;
}

/* Iterate executable sections of an in-memory image */
template <typename F> static void for_each_exec_section(uint8_t *base, F fn) {
    IMAGE_DOS_HEADER *dos = (IMAGE_DOS_HEADER *)base;
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return;
    IMAGE_NT_HEADERS *nt = (IMAGE_NT_HEADERS *)(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) return;
    IMAGE_SECTION_HEADER *sec = IMAGE_FIRST_SECTION(nt);
    for (WORD i = 0; i < nt->FileHeader.NumberOfSections; i++, sec++) {
        if (!(sec->Characteristics & IMAGE_SCN_MEM_EXECUTE)) continue;
        DWORD size = sec->Misc.VirtualSize ? sec->Misc.VirtualSize : sec->SizeOfRawData;
        fn(base + sec->VirtualAddress, (size_t)size);
    }
}

/* Writes `len` (<= 8) bytes atomically when they fit in an aligned 8/16 byte block. */
static bool atomic_code_write(uint8_t *addr, const uint8_t *bytes, size_t len) {
    DWORD old;
    if (!VirtualProtect(addr, len, PAGE_EXECUTE_READWRITE, &old)) return false;
    bool done = false;
    uintptr_t a = (uintptr_t)addr;
    if ((a & 7) + len <= 8) {
        volatile LONG64 *q = (volatile LONG64 *)(a & ~(uintptr_t)7);
        for (;;) {
            LONG64 cur = *q;
            LONG64 nv = cur;
            memcpy((uint8_t *)&nv + (a & 7), bytes, len);
            if (InterlockedCompareExchange64(q, nv, cur) == cur) break;
        }
        done = true;
    } else if (len == 2 && (a & 63) != 63) {
        /* a 2-byte store that does not split a cache line is single-copy atomic on x86/x64 */
        uint16_t v;
        memcpy(&v, bytes, 2);
        *(volatile uint16_t *)addr = v;
        done = true;
    }
    if (!done) {
        memcpy(addr, bytes, len);
        done = true;
    }
    DWORD tmp;
    VirtualProtect(addr, len, old, &tmp);
    FlushInstructionCache(GetCurrentProcess(), addr, len);
    return done;
}

static void search_all(uint8_t *base) {
    for (size_t i = 0; i < kPatchCount; i++) {
        PatchState &st = g_patch[i];
        if (st.searched) continue;
        st.searched = true;
        AobPattern pat;
        if (!aob_parse(kPatches[i].pattern, pat)) continue;
        size_t total = 0;
        uint8_t *hit = nullptr;
        for_each_exec_section(base, [&](uint8_t *sbase, size_t ssize) {
            size_t off = 0;
            size_t c = aob_count(sbase, ssize, pat, &off);
            if (c && !hit) hit = sbase + off;
            total += c;
        });
        if (total == 1) {
            st.found = true;
            st.addr = hit + kPatches[i].patch_offset;
            LOGI("patch: '%s' signature found at RVA 0x%llx", kPatches[i].name,
                 (unsigned long long)(st.addr - base));
        } else {
            LOGI("patch: '%s' signature matched %u times, skipped (game version not supported)", kPatches[i].name,
                 (unsigned)total);
        }
    }
}

uint32_t engine_patch_set(bool enable) {
    CsGuard g(g_patch_cs);
    uint32_t status = 0;
    int kind = detect_game_kind();
    if (kind != ICV6_GAME_DX11 && kind != ICV6_GAME_DX12) {
        g_status = ICV6_PATCH_NOT_CIV6 | (enable ? 0 : ICV6_PATCH_DISABLED);
        return g_status;
    }
    uint8_t *base = (uint8_t *)GetModuleHandleW(NULL);
    if (enable) search_all(base);
    for (size_t i = 0; i < kPatchCount; i++) {
        const PatchDef &d = kPatches[i];
        PatchState &st = g_patch[i];
        if (enable) {
            if (!st.found) {
                status |= d.nomatch_bit;
                continue;
            }
            if (!st.applied) {
                if (memcmp(st.addr, d.expect, d.expect_len) != 0) {
                    LOGE("patch: '%s' original bytes differ, skipped", d.name);
                    status |= ICV6_PATCH_ERROR;
                    continue;
                }
                if (!atomic_code_write(st.addr, d.patch, d.patch_len)) {
                    LOGE("patch: '%s' write failed (%lu)", d.name, GetLastError());
                    status |= ICV6_PATCH_ERROR;
                    continue;
                }
                st.applied = true;
                LOGI("patch: '%s' applied", d.name);
            }
            status |= d.applied_bit;
        } else {
            if (st.applied) {
                if (memcmp(st.addr, d.patch, d.patch_len) == 0 && atomic_code_write(st.addr, d.expect, d.patch_len)) {
                    LOGI("patch: '%s' reverted", d.name);
                } else {
                    LOGE("patch: '%s' revert failed (code modified by someone else?)", d.name);
                    status |= ICV6_PATCH_ERROR;
                }
                st.applied = false;
            }
        }
    }
    if (!enable) status |= ICV6_PATCH_DISABLED;
    g_status = status;
    return status;
}

uint32_t engine_patch_status() {
    CsGuard g(g_patch_cs);
    return g_status;
}

size_t aob_scan_pe_file(const std::wstring &path, const AobPattern &p, uint64_t *rva_out) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) return (size_t)-1;
    HANDLE m = CreateFileMappingW(h, NULL, PAGE_READONLY, 0, 0, NULL);
    CloseHandle(h);
    if (!m) return (size_t)-1;
    uint8_t *base = (uint8_t *)MapViewOfFile(m, FILE_MAP_READ, 0, 0, 0);
    CloseHandle(m);
    if (!base) return (size_t)-1;
    size_t total = 0;
    IMAGE_DOS_HEADER *dos = (IMAGE_DOS_HEADER *)base;
    IMAGE_NT_HEADERS *nt = (IMAGE_NT_HEADERS *)(base + dos->e_lfanew);
    if (dos->e_magic == IMAGE_DOS_SIGNATURE && nt->Signature == IMAGE_NT_SIGNATURE) {
        IMAGE_SECTION_HEADER *sec = IMAGE_FIRST_SECTION(nt);
        for (WORD i = 0; i < nt->FileHeader.NumberOfSections; i++, sec++) {
            if (!(sec->Characteristics & IMAGE_SCN_MEM_EXECUTE)) continue;
            size_t off = 0;
            size_t c = aob_count(base + sec->PointerToRawData, sec->SizeOfRawData, p, &off);
            if (c && total == 0 && rva_out) *rva_out = sec->VirtualAddress + off;
            total += c;
        }
    }
    UnmapViewOfFile(base);
    return total;
}

} // namespace icv6
