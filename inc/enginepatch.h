/*
 * injciv6 v2 - defensive Civilization VI engine hot patches.
 *
 * Patch 1: NetIntroduction::Execute skips FPendingConnQueue::PopFront() when
 *          relayed -> neutralise the `jne` (6 bytes) with `jmp +4` (EB 04).
 * Patch 2: enet_protocol_check_timeouts tests an always-zero .bss byte ->
 *          neutralise the `je +0x51` (74 51) with a 2-byte NOP (66 90).
 * Patch 3: FNetSession::BroadcastMessage reuses one serialized stream across
 *          playerID = 0..63 while FNetRelayMgr::ResolveBroadcastTarget writes
 *          m_iRelayedDestPlayerID in-place for relayed peers without resetting
 *          it back to -1 for subsequent direct peers (e.g. HostID > 0 after
 *          host swap/migration) -> hook ResolveBroadcastTarget via MinHook to
 *          reset m_iRelayedDestPlayerID = -1 via PatchMessageHeader first.
 *
 * A patch is applied only if the signature matches exactly once in the
 * executable sections of the main module AND the process is
 * CivilizationVI.exe / CivilizationVI_DX12.exe. All are reverted on unload.
 */
#pragma once

#include <stddef.h>
#include <stdint.h>
#include <string>
#include <vector>

namespace icv6 {

struct AobPattern {
    std::vector<uint8_t> bytes;
    std::vector<uint8_t> mask; /* 1 = must match */
};

bool aob_parse(const char *text, AobPattern &out);
/* Counts matches in [base, base+size). first_off receives the first match offset. */
size_t aob_count(const uint8_t *base, size_t size, const AobPattern &p, size_t *first_off);

struct PatchDef {
    const char *name;
    const char *pattern;
    size_t patch_offset;      /* offset from match start */
    uint8_t expect[6];        /* original bytes expected at patch_offset */
    size_t expect_len;
    uint8_t patch[2];         /* replacement for the first bytes */
    size_t patch_len;
    uint32_t applied_bit;
    uint32_t nomatch_bit;
};

struct HookPatchDef {
    const char *name;
    const char *pattern;
    size_t call_offset;       /* offset of E8 rel32 calling PatchMessageHeader */
    uint32_t applied_bit;
    uint32_t nomatch_bit;
};

const PatchDef *engine_patch_defs(size_t *count);
const HookPatchDef *engine_relay_bcast_def();

int detect_game_kind(); /* ICV6GameKind of the current process */

/* Applies (enable=true) or reverts (enable=false) all patches. Returns ICV6_PATCH_* bits. */
uint32_t engine_patch_set(bool enable);
/* Reverts all byte patches and removes all MinHook engine hooks cleanly before MH_Uninitialize(). */
uint32_t engine_patch_shutdown();
/* Lock-free emergency disarm safe to call from DllMain detach fallback. */
void engine_patch_disable_fast();
uint32_t engine_patch_status();

/* Offline helpers (tests): scans executable sections of a PE file on disk.
 * Returns number of matches; rva_out receives the first match RVA. */
size_t aob_scan_pe_file(const std::wstring &path, const AobPattern &p, uint64_t *rva_out);
size_t aob_scan_pe_file_call_rva(const std::wstring &path, const AobPattern &p, size_t call_off,
                                 uint64_t *rva_out, uint64_t *call_target_rva_out);

/* Unit-test helpers for exercising the Patch 3 MinHook detour against mock functions. */
bool engine_relay_bcast_test_install(void *target_fn, void *patch_hdr_fn);
bool engine_relay_bcast_test_set_active(bool enable);
void engine_relay_bcast_test_remove();

} // namespace icv6
