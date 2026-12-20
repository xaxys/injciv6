/*
 * injbg3 v2 - BG3 game process detection (never applies Civ6 memory hot patches).
 */
#pragma once

#include <stddef.h>
#include <stdint.h>

namespace icv6 {

int detect_game_kind(); /* ICV6GameKind: bg3.exe -> DX12, bg3_dx11.exe -> DX11, other -> OTHER */

/* Always a safe no-op for BG3; returns ICV6_PATCH_DISABLED. */
uint32_t engine_patch_set(bool enable);
uint32_t engine_patch_status();

} // namespace icv6
