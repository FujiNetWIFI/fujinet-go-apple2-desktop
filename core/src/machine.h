/*
 * The two machines behind the session: AppleWin (][ to //e, applewin/) and
 * KEGS (the IIgs, iigs/). Everything the session does to a running machine goes
 * through this table; what only one of them has (AppleWin's core options, the
 * 6502 debugger seam) stays with its owner.
 *
 * Threads are as in apple2_host.h: start, stop, run_frame and the resets belong
 * to the emulator thread, the rest may come from any.
 *
 * Copyright (C) 2026 Thomas Cherryhomes
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#ifndef APPLE2_MACHINE_H
#define APPLE2_MACHINE_H

#include "session_internal.h"

typedef void (*machine_frame_sink)(const uint32_t *px, int w, int h, void *user);
typedef void (*machine_log_sink)(int level, const char *msg, void *user);

typedef struct machine_ops {
    /* Reads its options from the session. 0 on failure; may have set the
     * session's error itself. */
    int    (*start)(apple2session *s);
    void   (*stop)(void);
    void   (*run_frame)(void);
    double (*frame_rate)(void);
    void   (*warm_reset)(void);
    void   (*power_cycle)(void);
    int    (*fujinet_devices)(void);
    void   (*set_frame_sink)(machine_frame_sink sink, void *user);
    void   (*set_log_sink)(machine_log_sink sink, void *user);
    int    (*fill_audio)(int16_t *out, int max_samples);
    void   (*audio_set_active)(int active);
    /* As apple2session_key. */
    void   (*key)(int down, uint32_t keysym, uint32_t unicode, int ctrl, int shift);
    void   (*axis)(int axis, int16_t value);        /* PDL0, PDL1 */
    void   (*button)(int button, int pressed);      /* Open Apple, Closed Apple */
} machine_ops;

extern const machine_ops machine_applewin;
extern const machine_ops machine_iigs;

/* The IIgs ROM image for the "iigs_rom" setting: one the user imported, else
 * the built-in one. NULL when there is neither. Valid until the next call. */
const uint8_t *iigs_rom_find(apple2session *s, int version, size_t *size);

/* A key as an ADB code and modifier bits (iigs_keys.c). Returns 0 for a key the
 * IIgs does not have; *code is -1 for a modifier alone. */
int iigs_key_from_event(int down, uint32_t keysym, uint32_t unicode, int ctrl,
                        int shift, int *code, uint32_t *unicode_out, int *mods);

/* The unshifted character on the same key of a US layout (input_map.c). */
uint32_t apple2_unshift_us(uint32_t ch);

#endif
