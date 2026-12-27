/*
 * The IIgs system ROMs built into this binary (roms/, WITH_APPLE_ROMS=ON; see
 * COMPLIANCE.md). version is 1 or 3; NULL when that one is not in the build.
 *
 * Copyright (C) 2026 Thomas Cherryhomes
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#ifndef IIGS_ROMS_H
#define IIGS_ROMS_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif
const uint8_t *iigs_rom_embedded(int version);
#ifdef __cplusplus
}
#endif
#endif
