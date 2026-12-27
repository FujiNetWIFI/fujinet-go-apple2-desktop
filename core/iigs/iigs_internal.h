/*
 * Shared between iigs_host.c and iigs_smartport.c; included after KEGS's
 * defc.h, so nothing outside core/iigs may include it.
 *
 * Copyright (C) 2026 Thomas Cherryhomes
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#ifndef IIGS_INTERNAL_H
#define IIGS_INTERNAL_H

/* Slot 7's devices: FujiNet's units (when `fuji`) and the local hard disk
 * images, FujiNet first unless `local_first`. Forgets what it knew of either;
 * called at every cold start. */
void iigs_sp_configure(int fuji, int local_first, int local_count);

/* iigs_debug.c */
extern __thread int g_iigs_in_cpu;      /* KEGS runs on this thread now */
void iigs_apply_watches(void);

/* iigs_host.c: open a frame if none is open; close it if it is done. */
int  iigs_frame_begin(void);
void iigs_frame_end(int done);
/* run_a2_one_vbl() behind the exit() guard. 1 when the frame is done. */
int  iigs_run_cpu(int single_step);
void iigs_publish_partial(void);
void iigs_clock_hold(int hold);

#endif
