/*
 * injciv6 v2 - defensive Civilization VI engine hot patches.
 *
 * Patch 1: NetIntroduction::Execute skips FPendingConnQueue::PopFront() when
 *          relayed -> neutralise the `jne` (6 bytes) with `jmp +4` (EB 04).
 * Patch 2: enet_protocol_check_timeouts tests an always-zero .bss byte ->
 *          neutralise the `je +0x51` (74 51) with a 2-byte NOP (66 90).
 *
 * A patch is applied only if the signature matches exactly once in the
 * executable sections of the main module AND the process is
 * CivilizationVI.exe / CivilizationVI_DX12.exe. Both are reverted on unload.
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

const PatchDef *engine_patch_defs(size_t *count);

int detect_game_kind(); /* ICV6GameKind of the current process */

/* Applies (enable=true) or reverts (enable=false) all patches. Returns ICV6_PATCH_* bits. */
uint32_t engine_patch_set(bool enable);
uint32_t engine_patch_status();

/* Offline helper (tests): scans the executable sections of a PE file on disk.
 * Returns number of matches; file_off/rva receive the first match location. */
size_t aob_scan_pe_file(const std::wstring &path, const AobPattern &p, uint64_t *rva_out);

} // namespace icv6
