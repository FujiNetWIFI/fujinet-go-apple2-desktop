/*
 * See machine.h.
 *
 * Copyright (C) 2026 Thomas Cherryhomes
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "apple2_host.h"
#include "compat.h"
#include "iigs_host.h"
#include "iigs_roms.h"
#include "machine.h"

/****************************************************************************/
/** AppleWin                                                               **/
/****************************************************************************/

/* Core options are registered by AppleWin's retroregistry.cpp under this
 * prefix ("applewin_machine", "applewin_slot7", ...). */
#define OPT_PREFIX "applewin_"

static int aw_start(apple2session *s)
{
    /* Core options must be pushed before the core loads: it reads them at
     * load time, and SET_VARIABLES deliberately will not clobber a key that
     * is already present. */
    apple2host_set_variable(OPT_PREFIX "machine", s->opt_machine);
    apple2host_set_variable(OPT_PREFIX "slot3", s->opt_slot3);
    apple2host_set_variable(OPT_PREFIX "slot4", s->opt_slot4);
    apple2host_set_variable(OPT_PREFIX "slot5", s->opt_slot5);
    apple2host_set_variable(OPT_PREFIX "slot6", s->opt_slot6);
    apple2host_set_variable(OPT_PREFIX "slot7", s->opt_slot7);
    apple2host_set_variable(OPT_PREFIX "video_mode", s->opt_video_mode);
    apple2host_set_variable(OPT_PREFIX "video_style", s->opt_video_style);

    /* Where the card's listener binds: the card binds it as it is inserted,
     * during core_start. */
    apple2host_set_slip_listener(s->slip_host, s->slip_port);

    /* Tell the external ROM loader where to look. Only a
     * WITH_APPLE_ROMS=OFF build reads this; setting it always keeps the two
     * configurations behaving the same from the session's point of view. */
    apple2_setenv("APPLE2_ROM_DIR", s->roms_dir);

    if (apple2host_core_start()) return 1;
#ifndef APPLE2_ROMS_EMBEDDED
    /* This build doesn't carry Apple's copyrighted ROMs (see COMPLIANCE.md) --
     * by far the most likely reason the core just failed to start is that none
     * have been imported yet. Say so instead of the generic message: the
     * alternative is a black window with no clue why. */
    if (!roms_dir_has_any_rom(s->roms_dir)) {
        session_set_error(s,
            "No Apple II ROM files found in %s.\n\n"
            "This build does not include Apple's copyrighted system "
            "ROMs. Use Media > Import System ROMs... to supply your "
            "own (or set APPLE2_ROM_DIR to point at a folder that "
            "already has them).", s->roms_dir);
        return 0;
    }
#endif
    session_set_error(s, "the AppleWin core failed to start");
    return 0;
}

static void aw_key(int down, uint32_t keysym, uint32_t unicode, int ctrl, int shift)
{
    unsigned keycode = 0;
    uint32_t ch = 0;
    uint16_t mods = 0;
    if (apple2_key_from_event(keysym, unicode, ctrl, shift, &keycode, &ch, &mods))
        apple2host_inject_key(down, keycode, ch, mods);
}

static void aw_axis(int axis, int16_t value) { apple2host_set_joystick_axis(0, axis, value); }

static void aw_button(int button, int pressed)
{
    /* RETRO_DEVICE_ID_JOYPAD_A (8) is Apple button 0 / Open Apple;
     * RETRO_DEVICE_ID_JOYPAD_B (0) is Apple button 1 / Closed Apple. */
    apple2host_set_joystick_button(0, button == 0 ? 8 : 0, pressed);
}

const machine_ops machine_applewin = {
    .start = aw_start,
    .stop = apple2host_core_stop,
    .run_frame = apple2host_core_run_frame,
    .frame_rate = apple2host_frame_rate,
    .warm_reset = apple2host_ctrl_reset,
    .power_cycle = apple2host_power_cycle,
    .fujinet_devices = apple2host_fujinet_devices,
    .set_frame_sink = apple2host_set_frame_sink,
    .set_log_sink = apple2host_set_log_sink,
    .fill_audio = apple2host_fill_audio,
    .audio_set_active = apple2host_audio_set_active,
    .key = aw_key,
    .axis = aw_axis,
    .button = aw_button,
};

/****************************************************************************/
/** The IIgs                                                               **/
/****************************************************************************/

const uint8_t *iigs_rom_find(apple2session *s, int version, size_t *size)
{
    static uint8_t file_rom[256 * 1024];
    const size_t want = version == 3 ? 256 * 1024 : 128 * 1024;
    const uint8_t *found = NULL;
    struct dirent *e;
    DIR *d = opendir(s->roms_dir);

    /* Any file of the right size whose reset vector points into the ROM: the
     * images go by many names. */
    while (d && !found && (e = readdir(d)) != NULL) {
        char path[APPLE2_PATH_MAX + 300];
        FILE *f;
        snprintf(path, sizeof path, "%s/%s", s->roms_dir, e->d_name);
        if ((f = fopen(path, "rb")) == NULL) continue;
        if (fseek(f, 0, SEEK_END) == 0 && ftell(f) == (long)want) {
            rewind(f);
            if (fread(file_rom, 1, want, f) == want && file_rom[want - 3] >= 0xc0)
                found = file_rom;
        }
        fclose(f);
    }
    if (d) closedir(d);
    if (!found) found = iigs_rom_embedded(version);
    *size = want;
    return found;
}

static int gs_start(apple2session *s)
{
    char bram[APPLE2_PATH_MAX + 32];
    iigshost_config cfg;
    int i;

    memset(&cfg, 0, sizeof cfg);
    cfg.rom = iigs_rom_find(s, s->iigs.rom, &cfg.rom_size);
    if (!cfg.rom) {
        session_set_error(s, "No Apple IIgs ROM 0%d image found. Use Media > Import "
                          "System ROMs... to supply one (%d KB).", s->iigs.rom,
                          (int)(cfg.rom_size / 1024));
        return 0;
    }
    snprintf(bram, sizeof bram, "%s/iigs-battery-ram.bin", s->data_dir);
    cfg.bram_path = bram;
    cfg.memory_mb = s->iigs.memory_mb;
    cfg.speed = (iigshost_speed)s->iigs.speed;
    cfg.border = s->iigs.border;
    cfg.hd_first = s->iigs.hd_first;
    for (i = 0; i < APPLE2_IIGS_DRIVES; i++) cfg.disk[i] = s->iigs.disk[i];
    cfg.fujinet = s->fujinet_external || s->opts.enable_fujinet;
    cfg.slip_host = s->slip_host;
    cfg.slip_port = s->slip_port;
    if (iigshost_core_start(&cfg)) return 1;
    session_set_error(s, "The Apple IIgs did not start: %s", iigshost_last_error());
    return 0;
}

static void gs_key(int down, uint32_t keysym, uint32_t unicode, int ctrl, int shift)
{
    int code, mods;
    uint32_t ch;
    if (iigs_key_from_event(down, keysym, unicode, ctrl, shift, &code, &ch, &mods))
        iigshost_key(down, code, ch, mods);
}

static void gs_axis(int axis, int16_t value) { iigshost_set_paddle(axis, value); }

const machine_ops machine_iigs = {
    .start = gs_start,
    .stop = iigshost_core_stop,
    .run_frame = iigshost_core_run_frame,
    .frame_rate = iigshost_frame_rate,
    .warm_reset = iigshost_ctrl_reset,
    .power_cycle = iigshost_power_cycle,
    .fujinet_devices = iigshost_fujinet_devices,
    .set_frame_sink = iigshost_set_frame_sink,
    .set_log_sink = iigshost_set_log_sink,
    .fill_audio = iigshost_fill_audio,
    .audio_set_active = iigshost_audio_set_active,
    .key = gs_key,
    .axis = gs_axis,
    .button = iigshost_set_paddle_button,
};
