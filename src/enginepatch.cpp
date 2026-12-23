#include "enginepatch.h"
#include "icv6_log.h"
#include "icv6_util.h"
#include "injciv6_ipc.h"
#include "platform.h"
#include "MinHook.h"

#include <atomic>
#include <ctype.h>
#include <stddef.h>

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

/*
 * Patch 3: FNetRelayMgr::ResolveBroadcastTarget(self, stream, target_player_id)
 * Offset +0x92 is `E8 rel32` calling PatchMessageHeader(stream, 0, 0, 0, &id, 0, 0, 0).
 */
static const HookPatchDef kRelayBcastPatch = {
    "FNetRelayMgr::ResolveBroadcastTarget header reset",
    "48 89 6C 24 10 44 89 44 24 18 56 57 41 56 48 83 "
    "EC 40 4C 8B F2 48 8B E9 8B 51 28 41 8B F8 48 8B "
    "0D ?? ?? ?? ?? E8 ?? ?? ?? ?? 48 8B F0 48 85 C0 "
    "74 7F 8B 55 28 48 8B 0D ?? ?? ?? ?? 48 89 5C 24 "
    "60 8B 5C 24 70 E8 ?? ?? ?? ?? 48 8B C8 48 8B 10 "
    "FF 92 48 01 00 00 44 8B C3 48 8B CD 8B D0 E8 ?? "
    "?? ?? ?? 48 8B 5C 24 60 84 C0 74 45 33 C0 45 33 "
    "C9 48 89 44 24 38 45 33 C0 48 89 44 24 30 33 D2 "
    "48 89 44 24 28 49 8B CE 48 8D 44 24 70 48 89 44 "
    "24 20 E8 ?? ?? ?? ??",
    0x92,
    ICV6_PATCH_RELAY_BCAST_APPLIED,
    ICV6_PATCH_RELAY_BCAST_NOMATCH,
};

struct PatchState {
    uint8_t *addr = nullptr;
    bool applied = false;
    bool searched = false;
    bool found = false;
};

struct RelayHookState {
    uint8_t *target = nullptr;
    uint8_t *patch_hdr = nullptr;
    bool searched = false;
    bool found = false;
    bool hook_created = false;
    bool applied = false;
    bool mh_self_init = false;
};

static PatchState g_patch[kPatchCount];
static RelayHookState g_relay;
static CritSec g_patch_cs;
static uint32_t g_status = 0;

#if defined(_M_X64) || defined(__x86_64__)
using ResolveBroadcastTargetFn = int32_t (*)(void *self, void *stream, int32_t target_player_id);
using PatchMessageHeaderFn = void (*)(void *stream, const void *f0, const void *f1, const void *f2,
                                      const int32_t *relayed_dest, const void *f4, const void *f5, const void *f6);

static ResolveBroadcastTargetFn o_resolve_broadcast_target = nullptr;
static PatchMessageHeaderFn g_patch_header = nullptr;
static std::atomic<bool> g_relay_hook_active{false};
static std::atomic<long> g_relay_inflight{0};

struct RelayInflightGuard {
    RelayInflightGuard() { g_relay_inflight.fetch_add(1, std::memory_order_acq_rel); }
    ~RelayInflightGuard() { g_relay_inflight.fetch_sub(1, std::memory_order_acq_rel); }
};

static int32_t d_resolve_broadcast_target(void *self, void *stream, int32_t target_player_id) {
    RelayInflightGuard guard;
    if (g_relay_hook_active.load(std::memory_order_acquire) && stream != nullptr) {
        PatchMessageHeaderFn patch_fn = g_patch_header;
        if (patch_fn != nullptr) {
            int32_t none = -1;
            patch_fn(stream, nullptr, nullptr, nullptr, &none, nullptr, nullptr, nullptr);
        }
    }
    return o_resolve_broadcast_target(self, stream, target_player_id);
}

static void drain_relay_inflight(uint64_t timeout_ms, bool double_check) {
    int rounds = double_check ? 2 : 1;
    for (int round = 0; round < rounds; round++) {
        uint64_t start = GetTickCount64();
        while (g_relay_inflight.load(std::memory_order_acquire) > 0 && GetTickCount64() - start < timeout_ms)
            Sleep(2);
        if (double_check) Sleep(20);
    }
    long rem = g_relay_inflight.load(std::memory_order_acquire);
    if (rem > 0) LOGE("patch: %ld ResolveBroadcastTarget calls still in flight", rem);
}
#endif

const PatchDef *engine_patch_defs(size_t *count) {
    if (count) *count = kPatchCount;
    return kPatches;
}

const HookPatchDef *engine_relay_bcast_def() { return &kRelayBcastPatch; }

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

#if defined(_M_X64) || defined(__x86_64__)
static bool is_in_exec_section(uint8_t *base, const uint8_t *ptr) {
    bool inside = false;
    for_each_exec_section(base, [&](uint8_t *sbase, size_t ssize) {
        if (ptr >= sbase && ptr < sbase + ssize) inside = true;
    });
    return inside;
}
#endif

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

#if defined(_M_X64) || defined(__x86_64__)
    if (!g_relay.searched) {
        g_relay.searched = true;
        AobPattern pat;
        if (aob_parse(kRelayBcastPatch.pattern, pat)) {
            size_t total = 0;
            uint8_t *hit = nullptr;
            for_each_exec_section(base, [&](uint8_t *sbase, size_t ssize) {
                size_t off = 0;
                size_t c = aob_count(sbase, ssize, pat, &off);
                if (c && !hit) hit = sbase + off;
                total += c;
            });
            if (total == 1 && hit[kRelayBcastPatch.call_offset] == 0xE8) {
                int32_t rel = 0;
                memcpy(&rel, hit + kRelayBcastPatch.call_offset + 1, sizeof(rel));
                uint8_t *patch_hdr = hit + kRelayBcastPatch.call_offset + 5 + (ptrdiff_t)rel;
                if (is_in_exec_section(base, patch_hdr)) {
                    g_relay.found = true;
                    g_relay.target = hit;
                    g_relay.patch_hdr = patch_hdr;
                    LOGI("patch: '%s' signature found at RVA 0x%llx (PatchMessageHeader RVA 0x%llx)",
                         kRelayBcastPatch.name, (unsigned long long)(hit - base),
                         (unsigned long long)(patch_hdr - base));
                } else {
                    LOGE("patch: '%s' resolved PatchMessageHeader outside executable section, skipped",
                         kRelayBcastPatch.name);
                }
            } else {
                LOGI("patch: '%s' signature matched %u times, skipped (game version not supported)",
                     kRelayBcastPatch.name, (unsigned)total);
            }
        }
    }
#endif
}

static uint32_t apply_relay_bcast_patch_locked(bool enable) {
#if defined(_M_X64) || defined(__x86_64__)
    if (enable) {
        if (!g_relay.found) return kRelayBcastPatch.nomatch_bit;
        if (!g_relay.applied) {
            if (!g_relay.hook_created) {
                MH_STATUS init_st = MH_Initialize();
                if (init_st == MH_OK) {
                    g_relay.mh_self_init = true;
                } else if (init_st != MH_ERROR_ALREADY_INITIALIZED) {
                    LOGE("patch: '%s' MinHook init failed: %s", kRelayBcastPatch.name, MH_StatusToString(init_st));
                    return ICV6_PATCH_ERROR;
                }
                g_patch_header = (PatchMessageHeaderFn)g_relay.patch_hdr;
                MH_STATUS st = MH_CreateHook((LPVOID)g_relay.target, (LPVOID)d_resolve_broadcast_target,
                                             (LPVOID *)&o_resolve_broadcast_target);
                if (st != MH_OK) {
                    LOGE("patch: '%s' MH_CreateHook failed: %s", kRelayBcastPatch.name, MH_StatusToString(st));
                    g_patch_header = nullptr;
                    return ICV6_PATCH_ERROR;
                }
                g_relay.hook_created = true;
            }
            g_relay_hook_active.store(true, std::memory_order_release);
            MH_STATUS st = MH_EnableHook((LPVOID)g_relay.target);
            if (st != MH_OK && st != MH_ERROR_ENABLED) {
                g_relay_hook_active.store(false, std::memory_order_release);
                LOGE("patch: '%s' MH_EnableHook failed: %s", kRelayBcastPatch.name, MH_StatusToString(st));
                return ICV6_PATCH_ERROR;
            }
            g_relay.applied = true;
            LOGI("patch: '%s' applied", kRelayBcastPatch.name);
        }
        return kRelayBcastPatch.applied_bit;
    }

    if (g_relay.applied) {
        g_relay_hook_active.store(false, std::memory_order_release);
        MH_STATUS st = MH_DisableHook((LPVOID)g_relay.target);
        drain_relay_inflight(1000, false);
        g_relay.applied = false;
        if (st == MH_OK || st == MH_ERROR_DISABLED) {
            LOGI("patch: '%s' reverted", kRelayBcastPatch.name);
        } else {
            LOGE("patch: '%s' revert failed: %s", kRelayBcastPatch.name, MH_StatusToString(st));
            return ICV6_PATCH_ERROR;
        }
    }
    return 0;
#else
    return enable ? kRelayBcastPatch.nomatch_bit : 0;
#endif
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
    status |= apply_relay_bcast_patch_locked(enable);
    if (!enable) status |= ICV6_PATCH_DISABLED;
    g_status = status;
    return status;
}

uint32_t engine_patch_shutdown() {
    uint32_t status = engine_patch_set(false);
    CsGuard g(g_patch_cs);
#if defined(_M_X64) || defined(__x86_64__)
    if (g_relay.hook_created) {
        g_relay_hook_active.store(false, std::memory_order_release);
        MH_DisableHook((LPVOID)g_relay.target);
        drain_relay_inflight(2000, true);
        MH_RemoveHook((LPVOID)g_relay.target);
        g_relay.hook_created = false;
        g_relay.applied = false;
        o_resolve_broadcast_target = nullptr;
        g_patch_header = nullptr;
    }
    if (g_relay.mh_self_init) {
        MH_Uninitialize();
        g_relay.mh_self_init = false;
    }
#endif
    return status;
}

void engine_patch_disable_fast() {
#if defined(_M_X64) || defined(__x86_64__)
    g_relay_hook_active.store(false, std::memory_order_relaxed);
#endif
}

uint32_t engine_patch_status() {
    CsGuard g(g_patch_cs);
    return g_status;
}

size_t aob_scan_pe_file_call_rva(const std::wstring &path, const AobPattern &p, size_t call_off,
                                 uint64_t *rva_out, uint64_t *call_target_rva_out) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) return (size_t)-1;
    HANDLE m = CreateFileMappingW(h, NULL, PAGE_READONLY, 0, 0, NULL);
    CloseHandle(h);
    if (!m) return (size_t)-1;
    uint8_t *base = (uint8_t *)MapViewOfFile(m, FILE_MAP_READ, 0, 0, 0);
    CloseHandle(m);
    if (!base) return (size_t)-1;
    size_t total = 0;
    if (rva_out) *rva_out = 0;
    if (call_target_rva_out) *call_target_rva_out = 0;
    IMAGE_DOS_HEADER *dos = (IMAGE_DOS_HEADER *)base;
    IMAGE_NT_HEADERS *nt = (IMAGE_NT_HEADERS *)(base + dos->e_lfanew);
    if (dos->e_magic == IMAGE_DOS_SIGNATURE && nt->Signature == IMAGE_NT_SIGNATURE) {
        IMAGE_SECTION_HEADER *sec = IMAGE_FIRST_SECTION(nt);
        for (WORD i = 0; i < nt->FileHeader.NumberOfSections; i++, sec++) {
            if (!(sec->Characteristics & IMAGE_SCN_MEM_EXECUTE)) continue;
            size_t off = 0;
            const uint8_t *sbase = base + sec->PointerToRawData;
            size_t ssize = sec->SizeOfRawData;
            size_t c = aob_count(sbase, ssize, p, &off);
            if (c && total == 0) {
                uint64_t hit_rva = (uint64_t)sec->VirtualAddress + (uint64_t)off;
                if (rva_out) *rva_out = hit_rva;
                if (call_target_rva_out && off + call_off + 5 <= ssize && sbase[off + call_off] == 0xE8) {
                    int32_t rel = 0;
                    memcpy(&rel, sbase + off + call_off + 1, sizeof(rel));
                    *call_target_rva_out = (uint64_t)((int64_t)(hit_rva + call_off + 5) + (int64_t)rel);
                }
            }
            total += c;
        }
    }
    UnmapViewOfFile(base);
    return total;
}

size_t aob_scan_pe_file(const std::wstring &path, const AobPattern &p, uint64_t *rva_out) {
    return aob_scan_pe_file_call_rva(path, p, 0, rva_out, nullptr);
}

bool engine_relay_bcast_test_install(void *target_fn, void *patch_hdr_fn) {
#if defined(_M_X64) || defined(__x86_64__)
    CsGuard g(g_patch_cs);
    if (!target_fn || !patch_hdr_fn) return false;
    g_relay.searched = true;
    g_relay.found = true;
    g_relay.target = (uint8_t *)target_fn;
    g_relay.patch_hdr = (uint8_t *)patch_hdr_fn;
    return (apply_relay_bcast_patch_locked(true) & kRelayBcastPatch.applied_bit) != 0;
#else
    (void)target_fn;
    (void)patch_hdr_fn;
    return false;
#endif
}

bool engine_relay_bcast_test_set_active(bool enable) {
    CsGuard g(g_patch_cs);
    uint32_t bits = apply_relay_bcast_patch_locked(enable);
    return enable ? ((bits & kRelayBcastPatch.applied_bit) != 0) : ((bits & ICV6_PATCH_ERROR) == 0);
}

void engine_relay_bcast_test_remove() {
    CsGuard g(g_patch_cs);
#if defined(_M_X64) || defined(__x86_64__)
    if (g_relay.hook_created) {
        g_relay_hook_active.store(false, std::memory_order_release);
        MH_DisableHook((LPVOID)g_relay.target);
        drain_relay_inflight(1000, false);
        MH_RemoveHook((LPVOID)g_relay.target);
        g_relay.hook_created = false;
        g_relay.applied = false;
        o_resolve_broadcast_target = nullptr;
        g_patch_header = nullptr;
    }
    if (g_relay.mh_self_init) {
        MH_Uninitialize();
        g_relay.mh_self_init = false;
    }
    g_relay = RelayHookState{};
#endif
}

} // namespace icv6
