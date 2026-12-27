/*
 * See iigs_roms.h.
 *
 * Copyright (C) 2026 Thomas Cherryhomes
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "iigs_roms.h"

#ifdef IIGS_HAVE_ROM01
extern unsigned char iigs_rom01_rom[];
#endif
#ifdef IIGS_HAVE_ROM03
extern unsigned char iigs_rom03_rom[];
#endif

const uint8_t *iigs_rom_embedded(int version) {
#ifdef IIGS_HAVE_ROM01
    if (version == 1) return iigs_rom01_rom;
#endif
#ifdef IIGS_HAVE_ROM03
    if (version == 3) return iigs_rom03_rom;
#endif
    (void)version;
    return nullptr;
}
