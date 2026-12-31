/*
 * apple2session -- session lifecycle and the paced emulator loop.
 *
 * Port of the Android host layer (apple2_host.cpp + session_runtime.cpp): the
 * emulator thread free-runs apple2host_core_run_frame (one retro_run, one
 * emulated frame) at the core's declared rate on a wall-clock sleeper,
 * phase-locking to the UI's vsync ticks whenever a steady ~60 Hz stream of
 * them arrives (apple2session_notify_vsync). Frames are published to a
 * latest-frame store the UI thread pulls on its own tick, so a stalled paint
 * can never freeze the 6502 -- and therefore never stall the SmartPort/SLIP
 * traffic FujiNet depends on.
 *
 * Copyright (C) 2026 Thomas Cherryhomes
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "apple2_host.h"
#include "apple2debug.h"
#include "bindings.h"
#include "compat.h"
#include "gamepad_sdl.h"
#include "iigs_host.h"
#include "input.h"
#include "machine.h"
#include "session_internal.h"
#include "sptrace.h"

/****************************************************************************/
/** Small helpers                                                          **/
/****************************************************************************/

void session_set_error(apple2session *s, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(s->last_error, sizeof(s->last_error), fmt, ap);
    va_end(ap);
    fprintf(stderr, "apple2session: %s\n", s->last_error);
}

static long read_timer_us(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long)(ts.tv_sec * 1000000L + ts.tv_nsec / 1000L);
}

/* Absolute-deadline sleeping and monotonic condvars live in compat.h so
 * the same code paces correctly on Linux, macOS and Windows. */

static void core_log_sink(int level, const char *msg, void *user)
{
    (void)user;
    if (level >= 2) fprintf(stderr, "apple2core: %s\n", msg);
}

/****************************************************************************/
/** Core option tables                                                     **/
/****************************************************************************/

/* Except for the IIgs, which is not AppleWin's:
 * exactly the labels its retroregistry.cpp registers -- the core
 * matches on the string, so a typo here silently falls back to the option's
 * first value. */
static const char *const k_machines[] = {
    "Enhanced Apple //e", "Apple ][ (Original)", "Apple ][+",
    "Apple ][ J-Plus",    "Apple //e",           "Pravets 82",
    "Pravets 8M",         "Pravets 8A",          "Base64A",
    "TK3000 //e",         APPLE2_MACHINE_IIGS,   NULL
};
static const char *const k_slot3[] = { "Empty", "Video HD", NULL };
static const char *const k_slot4[] = { "Empty", "Mockingboard", "Mouse",
                                       "Phasor", NULL };
static const char *const k_slot5[] = { "Empty", "CP/M", "Mockingboard",
                                       "Phasor", "SAM/DAC", "FujiNet", NULL };
/* Slot 6 is the Disk ][ controller. AppleWin hard-inserts it in
 * CardManager's constructor and upstream exposes no core option for it, so
 * one is added by tools/applewin/patch-staged-tree.py. It matters here
 * because the Disk ][ ROM carries the ProDOS boot signature ($Cn07 = $3C)
 * that the //e autostart scans for, and a SmartPort card does not. */
static const char *const k_slot6[] = { "Disk II", "Empty", NULL };
static const char *const k_slot7[] = { "Empty", "Hard Disk", "FujiNet", NULL };
/* Order matters only for the menus; the default is chosen by name below. */
static const char *const k_video_modes[] = {
    "Color (Composite Monitor)", "Color (Composite Idealized)", "Color TV",
    "B&W TV", "Monochrome (Amber)", "Monochrome (Green)",
    "Monochrome (White)", "Color (RGB Card/Monitor)", NULL
};
/* AppleWin's own core option, VS_HALF_SCANLINES vs VS_NONE. */
static const char *const k_video_styles[] = { "Half Scanlines", "None", NULL };

/* The core's own default video mode is "Color (RGB Card/Monitor)", which
 * emulates an RGB card. On a machine with no such card it renders a *blank
 * text screen* as blue horizontal banding instead of black -- the boot screen
 * is unreadable. Every other mode renders correctly, so default to the
 * composite monitor, which is also the most faithful to what an Apple II
 * actually looked like (and gives correct hi-res artifact colours). */
#define APPLE2_DEFAULT_VIDEO_MODE "Color (Composite Monitor)"

/* The core's own hidden default (Config_Load_Video's REGLOAD_DEFAULT) is
 * already VS_HALF_SCANLINES, so this preserves existing behaviour for
 * anyone who never touches the setting. */
#define APPLE2_DEFAULT_VIDEO_STYLE "Half Scanlines"

static const char *table_at(const char *const *tab, int idx)
{
    int n = 0;
    if (idx < 0) return NULL;
    while (tab[n]) n++;
    return idx < n ? tab[idx] : NULL;
}

const char *apple2session_machine_name(int idx) { return table_at(k_machines, idx); }
const char *apple2session_slot3_name(int idx)   { return table_at(k_slot3, idx); }
const char *apple2session_slot4_name(int idx)   { return table_at(k_slot4, idx); }
const char *apple2session_slot5_name(int idx)   { return table_at(k_slot5, idx); }
const char *apple2session_slot6_name(int idx)   { return table_at(k_slot6, idx); }
const char *apple2session_slot7_name(int idx)   { return table_at(k_slot7, idx); }
const char *apple2session_video_mode_name(int idx)
{
    return table_at(k_video_modes, idx);
}

/* Copy a setting into session-owned storage, falling back to def when the
 * stored value is not one the core would recognise (a hand-edited INI, or a
 * card that a future AppleWin dropped). */
static void adopt_opt(apple2session *s, char *dst, const char *const *tab,
                      const char *value, const char *def)
{
    const char *chosen = def;
    int i;
    (void)s;

    if (value) {
        for (i = 0; tab[i]; i++) {
            if (strcmp(tab[i], value) == 0) {
                chosen = tab[i];
                break;
            }
        }
    }
    /* Copy from the TABLE's static string, never from `value` itself.
     * default_opts() hands back opts->slotN pointing straight at
     * s->opt_slotN, so a start() with those opts calls this with
     * dst == value -- and snprintf with overlapping buffers is undefined
     * (glibc leaves dst empty). That silently blanked every core option, so
     * the core fell back to its own defaults and slot 7 lost FujiNet. */
    snprintf(dst, APPLE2_OPT_MAX, "%s", chosen);
}

/****************************************************************************/
/** The IIgs's settings                                                    **/
/****************************************************************************/

static const char *const k_iigs_speeds[] = {
    "1 MHz", "2.8 MHz (normal)", "8 MHz (Zip)", "16 MHz (Zip)", "32 MHz (Zip)",
    "64 MHz (Zip)", "128 MHz (Zip)", "Unlimited", NULL
};
static const char *const k_iigs_drive_keys[APPLE2_IIGS_DRIVES] = {
    "iigs_disk_35_1", "iigs_disk_35_2", "iigs_disk_525_1", "iigs_disk_525_2",
    "iigs_disk_hd_1", "iigs_disk_hd_2"
};
static const char *const k_iigs_drives[] = {
    "3.5\" drive 1", "3.5\" drive 2", "5.25\" drive 1", "5.25\" drive 2",
    "Hard disk 1", "Hard disk 2", NULL
};

int apple2session_machine_is_iigs(const char *machine)
{
    return machine && strcmp(machine, APPLE2_MACHINE_IIGS) == 0;
}

int apple2session_is_iigs(const apple2session *s)
{
    return s->running && s->mach == &machine_iigs;
}

const char *apple2session_iigs_speed_name(int idx) { return table_at(k_iigs_speeds, idx); }
const char *apple2session_iigs_drive_name(int idx) { return table_at(k_iigs_drives, idx); }

int apple2session_iigs_drive_is_hd(int idx) { return idx == 4 || idx == 5; }

int apple2session_iigs_memory_size(int idx)
{
    int i;
    for (i = 0; iigshost_memory_sizes[i] >= 0; i++)
        if (i == idx) return iigshost_memory_sizes[i];
    return -1;
}

const char *apple2session_iigs_memory_name(int idx)
{
    static char names[16][24];
    const int mb = apple2session_iigs_memory_size(idx);
    if (mb < 0 || idx >= 16) return NULL;
    if (mb == 0) return "None";
    snprintf(names[idx], sizeof names[idx], "%d MB%s", mb,
             apple2session_iigs_memory_size(idx + 1) < 0 ? " (maximum)" : "");
    return names[idx];
}

const char *apple2session_iigs_rom_name(apple2session *s, int idx)
{
    if (idx == 0)
        return apple2session_iigs_has_rom(s, 1) ? "ROM 01" : "ROM 01 (not imported)";
    if (idx == 1)
        return apple2session_iigs_has_rom(s, 3) ? "ROM 03" : "ROM 03 (not imported)";
    return NULL;
}

int apple2session_iigs_has_rom(apple2session *s, int version)
{
    size_t size;
    return iigs_rom_find(s, version, &size) != NULL;
}

static int clamped(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

static void iigs_defaults(apple2session *s, apple2session_iigs_opts *o)
{
    int i;
    o->rom = apple2session_get_int(s, "iigs_rom", 1) == 3 ? 3 : 1;
    o->memory_mb = clamped(apple2session_get_int(s, "iigs_memory", 8), 0, 14);
    o->speed = clamped(apple2session_get_int(s, "iigs_speed", APPLE2_IIGS_SPEED_NORMAL),
                       0, APPLE2_IIGS_SPEED_UNLIMITED);
    o->border = apple2session_get_int(s, "iigs_border", 0) != 0;
    o->hd_first = apple2session_get_int(s, "iigs_hd_first", 0) != 0;
    for (i = 0; i < APPLE2_IIGS_DRIVES; i++)
        o->disk[i] = apple2session_get_str(s, k_iigs_drive_keys[i], "");
}

/* Own copies, as for the options above. A caller that filled in nothing gets a
 * working machine: ROM 0 is not a ROM. */
static void iigs_adopt(apple2session *s, const apple2session_iigs_opts *o)
{
    int i;
    if (o->rom != 1 && o->rom != 3) {
        memset(&s->iigs, 0, sizeof s->iigs);
        s->iigs.rom = 1;
        s->iigs.memory_mb = 8;
        s->iigs.speed = APPLE2_IIGS_SPEED_NORMAL;
        return;
    }
    s->iigs.rom = o->rom;
    s->iigs.memory_mb = clamped(o->memory_mb, 0, 14);
    s->iigs.speed = clamped(o->speed, 0, APPLE2_IIGS_SPEED_UNLIMITED);
    s->iigs.border = o->border != 0;
    s->iigs.hd_first = o->hd_first != 0;
    for (i = 0; i < APPLE2_IIGS_DRIVES; i++)
        if (o->disk[i] != s->iigs.disk[i])
            snprintf(s->iigs.disk[i], sizeof s->iigs.disk[i], "%s",
                     o->disk[i] ? o->disk[i] : "");
}

void apple2session_iigs_set_speed(apple2session *s, int speed)
{
    speed = clamped(speed, 0, APPLE2_IIGS_SPEED_UNLIMITED);
    apple2session_set_int(s, "iigs_speed", speed);
    s->iigs.speed = speed;
    if (apple2session_is_iigs(s)) iigshost_set_speed((iigshost_speed)speed);
}

int apple2session_iigs_speed(apple2session *s)
{
    return clamped(apple2session_get_int(s, "iigs_speed", APPLE2_IIGS_SPEED_NORMAL),
                   0, APPLE2_IIGS_SPEED_UNLIMITED);
}

void apple2session_iigs_set_border(apple2session *s, int on)
{
    apple2session_set_int(s, "iigs_border", on != 0);
    s->iigs.border = on != 0;
    if (apple2session_is_iigs(s)) iigshost_set_border(on);
}

double apple2session_iigs_mhz(const apple2session *s)
{
    return apple2session_is_iigs(s) ? iigshost_effective_mhz() : 0;
}

const char *apple2session_iigs_disk(apple2session *s, int drive)
{
    if (drive < 0 || drive >= APPLE2_IIGS_DRIVES) return "";
    return apple2session_get_str(s, k_iigs_drive_keys[drive], "");
}

int apple2session_iigs_set_disk(apple2session *s, int drive, const char *path)
{
    if (drive < 0 || drive >= APPLE2_IIGS_DRIVES) return -1;
    if (!path) path = "";
    if (*path) {
        FILE *f = fopen(path, "rb");
        if (!f) {
            session_set_error(s, "Cannot open %s", path);
            return -1;
        }
        fclose(f);
    }
    apple2session_set_str(s, k_iigs_drive_keys[drive], path);
    /* The emulator thread owns the drives: it takes this between frames. */
    pthread_mutex_lock(&s->iigs_disk_mtx);
    snprintf(s->iigs.disk[drive], sizeof s->iigs.disk[drive], "%s", path);
    s->iigs_disk_pending |= 1u << drive;
    pthread_mutex_unlock(&s->iigs_disk_mtx);
    return 0;
}

static void iigs_apply_disks(apple2session *s)
{
    char path[APPLE2_PATH_MAX];
    int i;
    for (i = 0; i < APPLE2_IIGS_DRIVES; i++) {
        int pending;
        pthread_mutex_lock(&s->iigs_disk_mtx);
        pending = (s->iigs_disk_pending >> i) & 1;
        s->iigs_disk_pending &= ~(1u << i);
        snprintf(path, sizeof path, "%s", s->iigs.disk[i]);
        pthread_mutex_unlock(&s->iigs_disk_mtx);
        if (pending && !iigshost_set_disk((iigshost_drive)i, path))
            fprintf(stderr, "apple2session: %s is not a disk image the IIgs can use\n", path);
    }
}

void apple2session_mouse(apple2session *s, int dx, int dy, int button)
{
    if (apple2session_is_iigs(s)) iigshost_mouse(dx, dy, button);
}

/****************************************************************************/
/** Vsync phase-lock (ticks fed by the frontends)                          **/
/****************************************************************************/

void apple2session_notify_vsync(apple2session *s, int64_t frame_time_ns)
{
    if (!s) return;
    pthread_mutex_lock(&s->vs_mtx);
    if (s->vs_ns)
        s->vs_iv_us = (long)((frame_time_ns - s->vs_ns) / 1000);
    s->vs_ns = frame_time_ns;
    pthread_cond_broadcast(&s->vs_cv);
    pthread_mutex_unlock(&s->vs_mtx);
}

/* True while ~60Hz ticks are arriving (window visible on a ~60Hz display). */
static int vsync_fresh(apple2session *s, long now_us)
{
    int fresh;
    pthread_mutex_lock(&s->vs_mtx);
    fresh = s->vs_ns != 0 &&
            (now_us - (long)(s->vs_ns / 1000)) < 100000 && /* fresh (<100ms) */
            s->vs_iv_us >= 15000 && s->vs_iv_us <= 18500;  /* ~55-66Hz */
    pthread_mutex_unlock(&s->vs_mtx);
    return fresh;
}

/* Block until the next UI tick after the one we last paced on and return its
 * time (us). Self-correcting: if a frame's work overran a tick, the next call
 * returns at once. Bails on a short timeout so it can never hang if the ticks
 * stop mid-wait (window hidden). */
static long wait_next_vsync(apple2session *s)
{
    long v;
    pthread_mutex_lock(&s->vs_mtx);
    while (!s->stop_flag && s->vs_ns <= s->vs_seen_ns) {
        /* 40ms safety timeout so this can never hang if the ticks stop. */
        if (apple2_cond_timedwait_ms(&s->vs_cv, &s->vs_mtx, 40) == ETIMEDOUT)
            break;
    }
    s->vs_seen_ns = s->vs_ns;
    v = (long)(s->vs_ns / 1000);
    pthread_mutex_unlock(&s->vs_mtx);
    return v;
}

/****************************************************************************/
/** Frame store                                                            **/
/****************************************************************************/

/* Called by the libretro host from inside retro_run, on the emulator thread.
 * The core only calls the video callback for a real frame (a duplicate is
 * signalled with a NULL buffer, which the host drops), so every call here is
 * a genuine change and the serial only advances on new content. */
static void on_core_frame(const uint32_t *px, int w, int h, void *user)
{
    apple2session *s = user;
    size_t n;

    if (w <= 0 || h <= 0) return;
    if (w > APPLE2SESSION_FB_MAX_WIDTH || h > APPLE2SESSION_FB_MAX_HEIGHT) {
        /* Should be impossible (the IIgs with its border is the largest), but
         * dropping beats scribbling past the buffer if a core ever grows a
         * bigger one. */
        fprintf(stderr, "apple2session: dropping oversized %dx%d frame "
                        "(max %dx%d)\n",
                w, h, APPLE2SESSION_FB_MAX_WIDTH, APPLE2SESSION_FB_MAX_HEIGHT);
        return;
    }

    n = (size_t)w * (size_t)h;
    pthread_mutex_lock(&s->frame_mtx);
    memcpy(s->frame, px, n * sizeof(uint32_t));
    s->frame_w = w;
    s->frame_h = h;
    s->frame_serial++;
    pthread_mutex_unlock(&s->frame_mtx);

    pthread_mutex_lock(&s->frame_cb_mtx);
    if (s->frame_cb)
        s->frame_cb(s->frame_cb_ctx);
    pthread_mutex_unlock(&s->frame_cb_mtx);
}

void apple2session_set_frame_callback(apple2session *s, apple2session_frame_cb cb,
                                      void *ctx)
{
    pthread_mutex_lock(&s->frame_cb_mtx);
    s->frame_cb = cb;
    s->frame_cb_ctx = ctx;
    pthread_mutex_unlock(&s->frame_cb_mtx);
}

uint64_t apple2session_frame_count(apple2session *s)
{
    return __atomic_load_n(&s->frames_run, __ATOMIC_RELAXED);
}

/* The SmartPort card's packets, for the debugger's FujiNet tab. Called on the
 * emulator thread and on the Listener's; sptrace locks. */
static void on_sp_packet(int kind, uint8_t seq, const uint8_t *buf,
                         size_t len, void *user)
{
    sptrace_feed(((apple2session *)user)->sptrace, kind, seq, buf, len);
}

int apple2session_copy_frame(apple2session *s, uint32_t *dst,
                             uint64_t *serial_inout, int *w_out, int *h_out)
{
    int copied = 0;
    pthread_mutex_lock(&s->frame_mtx);
    if (s->frame_serial != *serial_inout && s->frame_w > 0) {
        memcpy(dst, s->frame,
               (size_t)s->frame_w * (size_t)s->frame_h * sizeof(uint32_t));
        *serial_inout = s->frame_serial;
        if (w_out) *w_out = s->frame_w;
        if (h_out) *h_out = s->frame_h;
        copied = 1;
    }
    pthread_mutex_unlock(&s->frame_mtx);
    return copied;
}

/****************************************************************************/
/** Emulator thread                                                        **/
/****************************************************************************/

/* How long a combination's keys stay down, in frames. The ROM looks at the
 * Apple keys soon after a reset; a key alone needs only to be seen. */
#define COMBO_RESET_FRAMES 30
#define COMBO_KEY_FRAMES   6

/* The keys of a combination but Reset, down or up. Emulator thread. */
static void combo_keys(const machine_ops *mach, int combo, int down)
{
    const int esc = combo == APPLE2SESSION_COMBO_DESK_ACC;
    const int closed = combo == APPLE2SESSION_COMBO_STARTUP ||
                       combo == APPLE2SESSION_COMBO_SELF_TEST;
    const int open = esc || combo == APPLE2SESSION_COMBO_REBOOT;

    if (esc && down) mach->key(1, APPLE2SESSION_KEYSYM_LCTRL, 0, 0, 0);
    if (esc && !down) mach->key(0, APPLE2SESSION_KEYSYM_ESCAPE, 0, 1, 0);
    if (open) mach->key(down, APPLE2SESSION_KEYSYM_LALT, 0, esc, 0);
    if (closed) mach->key(down, APPLE2SESSION_KEYSYM_RALT, 0, 0, 0);
    if (esc && down) mach->key(1, APPLE2SESSION_KEYSYM_ESCAPE, 0, 1, 0);
    if (esc && !down) mach->key(0, APPLE2SESSION_KEYSYM_LCTRL, 0, 1, 0);
}

static void *emu_thread_main(void *arg)
{
    int combo = 0, combo_frames = 0;    /* the one held, and for how long yet */
    apple2session *s = arg;
    const machine_ops *const mach = s->mach;
    long next_us;
    long frame_us;
    long link_deadline_us;
    const int pace_log = getenv("APPLE2_PACE_LOG") != NULL;

    apple2_thread_setname("apple2-emu");
    apple_realtime_begin(1e9 / 60.0);   /* a real-time slot on macOS; a no-op elsewhere */

    mach->set_log_sink(core_log_sink, s);
    mach->set_frame_sink(on_core_frame, s);
    /* Before the core starts: inserting the card starts its Listener, whose
     * INIT scan is the first thing FujiNet sees. */
    apple2host_set_sp_trace(on_sp_packet, s);

    {
        int ok = mach->start(s);
        if (!ok) {
            mach->set_frame_sink(NULL, NULL);
        }
        /* Publish the result either way: apple2session_start is blocked on
         * this, and a failed core must not leave it waiting. By the time
         * core_start returns, AppleWin has inserted the slot cards -- so the
         * SmartPort listener is bound and FujiNet can be started. */
        pthread_mutex_lock(&s->start_mtx);
        /* An engine that exists is told before core_started is published; one
         * created later sees core_started (apple2session_debugger takes the
         * same lock), so none misses the machine. */
        if (ok && s->debugger)
            apple2debug_core_started(s->debugger);
        s->core_started = ok ? 1 : -1;
        pthread_cond_broadcast(&s->start_cv);
        pthread_mutex_unlock(&s->start_mtx);
        if (!ok) {
            s->running = 0;
            return NULL;
        }
    }

    /* Pace from what the core actually declares rather than a hard-coded
     * constant, so a core change (or a PAL-rate machine) is picked up. */
    {
        double fps = mach->frame_rate();
        if (!(fps > 1.0)) fps = 60.0;
        frame_us = (long)(1000000.0 / fps + 0.5);
    }

    next_us = read_timer_us();
    link_deadline_us = next_us + APPLE2_LINK_REBOOT_US;
    while (!s->stop_flag) {
        /* Resets are requested from UI threads but must be applied here:
         * they reach into core state that retro_run owns. */
        int req = s->reset_request;
        if (req) {
            s->reset_request = 0;
            if (req == 2)
                mach->power_cycle();
            else
                mach->warm_reset();
        }

        if ((req = s->combo_request) != 0) {
            s->combo_request = 0;
            if (combo_frames) combo_keys(mach, combo, 0);
            combo = req - 1;
            combo_keys(mach, combo, 1);
            if (combo != APPLE2SESSION_COMBO_DESK_ACC) mach->warm_reset();
            combo_frames = combo == APPLE2SESSION_COMBO_DESK_ACC ? COMBO_KEY_FRAMES
                                                                 : COMBO_RESET_FRAMES;
        } else if (combo_frames && --combo_frames == 0) {
            combo_keys(mach, combo, 0);
        }

        if (mach == &machine_iigs && s->iigs_disk_pending)
            iigs_apply_disks(s);

        if (s->dbg_engaged)
            apple2debug_session_frame(s);
        else
            mach->run_frame();
        __atomic_fetch_add(&s->frames_run, 1, __ATOMIC_RELAXED);

        /* An external FujiNet connects whenever it likes. The built-in one is
         * cold-booted into (apple2session_start); here the first link-up soon
         * after the machine started does the same, so the autostart ROM finds
         * the device. A FujiNet that turns up later leaves the machine alone
         * (it would wipe what the user is doing): Reset boots it. */
        if (s->link_reboot) {
            if (mach->fujinet_devices() > 0) {
                s->link_reboot = 0;
                s->reset_request = 2;
            } else if (read_timer_us() > link_deadline_us) {
                s->link_reboot = 0;
            }
        }

        /* Pacing: one emulated frame per UI vsync tick while ticks arrive,
         * else the wall clock. Once-per-second diagnostics with
         * APPLE2_PACE_LOG=1. */
        {
            long now = read_timer_us();
            int vfresh = vsync_fresh(s, now);
            static long dbg_t0;
            static int dbg_frames, dbg_behind, dbg_vsync;

            if (dbg_t0 == 0) dbg_t0 = now;
            dbg_frames++;
            if (vfresh) dbg_vsync++;

            next_us += frame_us;
            if (now >= next_us) dbg_behind++;

            if (now - dbg_t0 >= 1000000L) {
                if (pace_log)
                    fprintf(stderr,
                            "apple2session pace: %d fps over %ld ms (%d behind, "
                            "%d on vsync)\n",
                            dbg_frames, (now - dbg_t0) / 1000, dbg_behind,
                            dbg_vsync);
                dbg_t0 = now;
                dbg_frames = dbg_behind = dbg_vsync = 0;
            }

            if (vfresh) {
                /* Snap the wall clock so a later fallback resumes from real
                 * time rather than a stale schedule. */
                next_us = wait_next_vsync(s);
            } else if (now < next_us) {
                apple2_sleep_until_us(next_us);
            } else {
                next_us = now; /* behind: don't accumulate debt */
            }
        }
    }

    /* Stopped with a combination held: KEGS keeps its modifiers from one start
     * to the next, and takes keys only as a frame begins. */
    if (combo_frames) {
        combo_keys(mach, combo, 0);
        mach->run_frame();
    }

    /* The engine lets go of the core before it is torn down. */
    if (s->debugger)
        apple2debug_core_gone(s->debugger);
    mach->stop();
    /* Drop the sink before the session's frame buffer can go away. */
    mach->set_frame_sink(NULL, NULL);
    s->running = 0;
    return NULL;
}

/****************************************************************************/
/** Lifecycle                                                              **/
/****************************************************************************/

apple2session *apple2session_new(const apple2session_paths *paths)
{
    apple2session *s = calloc(1, sizeof(*s));
    if (!s) return NULL;

    /* ~1MB, so heap rather than inline in the struct. */
    s->frame = calloc(APPLE2_FB_MAX_PIXELS, sizeof(uint32_t));
    s->sptrace = sptrace_new();
    if (!s->frame || !s->sptrace) {
        sptrace_free(s->sptrace);
        free(s->frame);
        free(s);
        return NULL;
    }

    if (paths_init(s, paths) != 0) {
        sptrace_free(s->sptrace);
        free(s->frame);
        free(s);
        return NULL;
    }

    pthread_mutex_init(&s->lifecycle_mtx, NULL);
    pthread_mutex_init(&s->frame_mtx, NULL);
    pthread_mutex_init(&s->frame_cb_mtx, NULL);
    pthread_mutex_init(&s->vs_mtx, NULL);
    pthread_mutex_init(&s->start_mtx, NULL);
    pthread_mutex_init(&s->sysact_mtx, NULL);
    pthread_mutex_init(&s->iigs_disk_mtx, NULL);
    s->mach = &machine_applewin;
    apple2_cond_init_monotonic(&s->vs_cv);
    apple2_cond_init_monotonic(&s->start_cv);

    settings_init(s);
    bindings_init(s);
    apple2_input_attach(s);
    return s;
}

void apple2session_free(apple2session *s)
{
    if (!s) return;
    apple2session_stop(s);
    apple2_gamepad_stop();   /* a session that never started a machine may still have pads */
    apple2_input_detach(s);
    apple2session_settings_flush(s);
    settings_free_all(s);
    apple2debug_destroy(s->debugger);
    sptrace_free(s->sptrace);
    pthread_mutex_destroy(&s->lifecycle_mtx);
    pthread_mutex_destroy(&s->frame_mtx);
    pthread_mutex_destroy(&s->frame_cb_mtx);
    pthread_mutex_destroy(&s->vs_mtx);
    pthread_mutex_destroy(&s->start_mtx);
    pthread_mutex_destroy(&s->sysact_mtx);
    pthread_mutex_destroy(&s->iigs_disk_mtx);
    pthread_cond_destroy(&s->vs_cv);
    pthread_cond_destroy(&s->start_cv);
    free(s->frame);
    free(s);
}

void apple2session_default_opts(apple2session *s,
                                apple2session_start_opts *opts)
{
    memset(opts, 0, sizeof(*opts));
    /* FujiNet in slot 7 by default: it is the bootable SmartPort slot the
     * //e autostart scans before the Disk][ in slot 6, so the machine comes
     * up in FujiNet's CONFIG. */
    adopt_opt(s, s->opt_machine, k_machines,
              apple2session_get_str(s, "machine", NULL), k_machines[0]);
    adopt_opt(s, s->opt_slot3, k_slot3,
              apple2session_get_str(s, "slot3", NULL), "Empty");
    adopt_opt(s, s->opt_slot4, k_slot4,
              apple2session_get_str(s, "slot4", NULL), "Mockingboard");
    adopt_opt(s, s->opt_slot5, k_slot5,
              apple2session_get_str(s, "slot5", NULL), "Empty");
    adopt_opt(s, s->opt_slot6, k_slot6,
              apple2session_get_str(s, "slot6", NULL), "Disk II");
    adopt_opt(s, s->opt_slot7, k_slot7,
              apple2session_get_str(s, "slot7", NULL), "FujiNet");
    adopt_opt(s, s->opt_video_mode, k_video_modes,
              apple2session_get_str(s, "video_mode", NULL),
              APPLE2_DEFAULT_VIDEO_MODE);
    {
        int scanlines = apple2session_get_int(s, "scanlines", 1);
        adopt_opt(s, s->opt_video_style, k_video_styles,
                  scanlines ? "Half Scanlines" : "None",
                  APPLE2_DEFAULT_VIDEO_STYLE);
        opts->scanlines = scanlines;
    }

    opts->machine = s->opt_machine;
    opts->slot3 = s->opt_slot3;
    opts->slot4 = s->opt_slot4;
    opts->slot5 = s->opt_slot5;
    opts->slot6 = s->opt_slot6;
    opts->slot7 = s->opt_slot7;
    opts->video_mode = s->opt_video_mode;
    iigs_defaults(s, &opts->iigs);
    opts->enable_fujinet = 1;
    opts->external_fujinet = apple2session_get_int(s, "fujinet_external", 0);
    opts->slip_listen = apple2session_get_str(s, "fujinet_external_addr", NULL);
    opts->enable_audio = 1;
    opts->enable_gamepad = apple2session_get_int(s, "enable_gamepad", 1);
}

/* The card finds FujiNet's devices with a scan of its own, which starts when
 * FujiNet connects and can end after fujinet_start returns. A machine that asks
 * slot 7 before that is told there is nothing there, and stays at its name. */
#define FUJINET_SCAN_MS 5000
#define FUJINET_GONE_MS 1000
static void fujinet_wait_devices(apple2session *s, int there, int limit_ms)
{
    const unsigned long start_us = (unsigned long)read_timer_us();   /* wraps where long is 32 bits */
    const struct timespec step = { 0, 5000000L };
    if (!apple2session_fujinet_slot(s)) return;     /* no card to look */
    while ((s->mach->fujinet_devices() > 0) != there && !s->stop_flag &&
           (unsigned long)read_timer_us() - start_us < limit_ms * 1000UL)
        nanosleep(&step, NULL);
}

/* Start, or restart, the built-in FujiNet and wait until the card has it. */
static int fujinet_bring_up(apple2session *s)
{
    if (s->fujinet_running) {
        fujinet_stop(s);
        fujinet_wait_devices(s, 0, FUJINET_GONE_MS);
    }
    if (fujinet_start(s) != 0) return -1;
    fujinet_wait_devices(s, 1, FUJINET_SCAN_MS);
    return 0;
}

int apple2session_start(apple2session *s, const apple2session_start_opts *opts)
{
    pthread_mutex_lock(&s->lifecycle_mtx);
    if (s->running) {
        pthread_mutex_unlock(&s->lifecycle_mtx);
        return 0;
    }

    s->opts = *opts;
    s->fujinet_external = 0;
    snprintf(s->slip_host, sizeof s->slip_host, "127.0.0.1");
    s->slip_port = APPLE2SESSION_SLIP_PORT;
    if (opts->external_fujinet) {
        if (apple2session_parse_hostport(opts->slip_listen, s->slip_host,
                                         sizeof s->slip_host,
                                         &s->slip_port) != 0) {
            session_set_error(s, "\"%s\" is not an address:port for the "
                              "external FujiNet (example: 0.0.0.0:%d)",
                              opts->slip_listen ? opts->slip_listen : "",
                              APPLE2SESSION_SLIP_PORT);
            pthread_mutex_unlock(&s->lifecycle_mtx);
            return -1;
        }
        s->fujinet_external = 1;
        s->webui_url[0] = '\0';
    }
    snprintf(s->slip_endpoint, sizeof s->slip_endpoint, "%s:%d", s->slip_host,
             s->slip_port);
    s->opts.slip_listen = NULL; /* the caller's storage; not kept */
    /* Take our own copies: opts may point at caller storage that goes away,
     * and the emulator thread reads these after this call returns. */
    adopt_opt(s, s->opt_machine, k_machines, opts->machine, k_machines[0]);
    adopt_opt(s, s->opt_slot3, k_slot3, opts->slot3, "Empty");
    adopt_opt(s, s->opt_slot4, k_slot4, opts->slot4, "Mockingboard");
    adopt_opt(s, s->opt_slot5, k_slot5, opts->slot5, "Empty");
    adopt_opt(s, s->opt_slot6, k_slot6, opts->slot6, "Disk II");
    adopt_opt(s, s->opt_slot7, k_slot7, opts->slot7, "FujiNet");
    adopt_opt(s, s->opt_video_mode, k_video_modes, opts->video_mode,
              APPLE2_DEFAULT_VIDEO_MODE);
    adopt_opt(s, s->opt_video_style, k_video_styles,
              opts->scanlines ? "Half Scanlines" : "None",
              APPLE2_DEFAULT_VIDEO_STYLE);
    s->opts.machine = s->opt_machine;
    s->opts.slot3 = s->opt_slot3;
    s->opts.slot4 = s->opt_slot4;
    s->opts.slot5 = s->opt_slot5;
    s->opts.slot6 = s->opt_slot6;
    s->opts.slot7 = s->opt_slot7;
    s->opts.video_mode = s->opt_video_mode;
    iigs_adopt(s, &opts->iigs);
    s->mach = apple2session_machine_is_iigs(s->opt_machine) ? &machine_iigs
                                                            : &machine_applewin;

    s->stop_flag = 0;
    s->reset_request = 0;
    s->combo_request = 0;
    s->iigs_disk_pending = 0;
    s->last_error[0] = '\0';
    s->link_reboot = s->fujinet_external;
    s->frame_serial = 0;
    __atomic_store_n(&s->frames_run, 0, __ATOMIC_RELAXED);
    s->frame_w = 0;
    s->frame_h = 0;
    s->vs_ns = 0;
    s->vs_seen_ns = 0;
    s->vs_iv_us = 0;
    s->core_started = 0;
    s->running = 1;
    if (pthread_create(&s->emu_thread, NULL, emu_thread_main, s) != 0) {
        s->running = 0;
        session_set_error(s, "could not start the emulator thread");
        pthread_mutex_unlock(&s->lifecycle_mtx);
        return -1;
    }
    s->emu_thread_started = 1;

    /* THE EMULATOR MUST BE UP BEFORE FUJINET.
     *
     * This is the opposite of the ADAM target's order, and the difference is
     * not cosmetic. On ADAM the FujiNet BoIP client retries in the background
     * and start_runtime returns immediately, so either order works. Here,
     * FujiNet's APPLE build blocks inside its setup (iwm_slip::setup_spi)
     * until the SmartPort/SLIP connection is made -- so starting it first
     * deadlocks the whole session: start_runtime never returns, the emulator
     * thread is never created, AppleWin never binds the listener, and FujiNet
     * waits for a connection that nothing will ever accept. The Android app
     * starts the emulator first for this same reason.
     *
     * Wait for the core to report itself up (AppleWin inserts the slot cards
     * during core_start, which is what binds the listener), then start
     * FujiNet. The wait is bounded so a wedged core cannot hang the caller.
     *
     * The wait happens WHETHER OR NOT FujiNet is enabled: the caller needs to
     * know if the machine actually came up. Waiting only for FujiNet's sake
     * meant a session started with it disabled reported success even when the
     * core had failed -- so a ROM-less build handed the frontend a black
     * window and no error. */
    {
        int up;
        pthread_mutex_lock(&s->start_mtx);
        while (s->core_started == 0) {
            if (apple2_cond_timedwait_ms(&s->start_cv, &s->start_mtx, 15000)
                == ETIMEDOUT)
                break;
        }
        up = s->core_started;
        pthread_mutex_unlock(&s->start_mtx);

        if (up != 1) {
            /* The emulator thread has already exited (or is wedged); reap it
             * so a later stop() does not join a thread twice. last_error was
             * set by the thread itself. */
            s->stop_flag = 1;
            pthread_join(s->emu_thread, NULL);
            apple2host_set_sp_trace(NULL, NULL);
            s->emu_thread_started = 0;
            s->running = 0;
            if (!s->last_error[0])
                session_set_error(s, "the emulator core did not come up");
            pthread_mutex_unlock(&s->lifecycle_mtx);
            return -1;
        }

        /* The core zeroed the host's axes and buttons as it started: hand it
         * whatever is held (a key, a pad button, the stick) again. */
        apple2_input_resync();

        /* An external FujiNet needs nothing started: it dials the listener
         * the card has just bound, and the emulator thread cold-boots the
         * machine when it does (link_reboot). */
        if (!s->fujinet_external && opts->enable_fujinet) {
            /* A missing or broken runtime is not fatal: the machine still
             * boots, just with no FujiNet device on the bus. */
            if (fujinet_bring_up(s) == 0) {
                /* The Apple II finishes its boot-slot scan in about a second,
                 * long before FujiNet has finished connecting -- so it finds
                 * no SmartPort device and falls through to whatever is in a
                 * lower slot. fujinet_start only returns once the runtime is
                 * up, its SLIP client has attached and the card has found its
                 * devices, so this is exactly the moment to restart the
                 * machine and let the //e autostart ROM find the device this
                 * time. */
                s->reset_request = 2; /* cold: re-runs the boot scan */
            }
        }
    }

    if (opts->enable_audio)
        audio_start(s);
    if (opts->enable_gamepad)
        apple2_gamepad_start(s);

    pthread_mutex_unlock(&s->lifecycle_mtx);
    return 0;
}

void apple2session_stop(apple2session *s)
{
    pthread_mutex_lock(&s->lifecycle_mtx);
    if (!s->emu_thread_started) {
        pthread_mutex_unlock(&s->lifecycle_mtx);
        return;
    }
    apple2session_keyboard_release(s);  /* while the caps are still this machine's */
    s->stop_flag = 1;
    if (s->debugger)
        apple2debug_resume_for_stop(s->debugger);
    pthread_mutex_lock(&s->start_mtx);
    if (s->core_started == 0) s->core_started = -1;
    pthread_cond_broadcast(&s->start_cv);
    pthread_mutex_unlock(&s->start_mtx);
    pthread_mutex_lock(&s->vs_mtx);
    pthread_cond_broadcast(&s->vs_cv);
    pthread_mutex_unlock(&s->vs_mtx);
    /* Unblock a fill_audio parked waiting for samples the stopped emulator
     * will never produce. */
    s->mach->audio_set_active(0);
    pthread_join(s->emu_thread, NULL);
    s->emu_thread_started = 0;
    audio_stop(s);
    apple2_gamepad_stop();
    apple2_input_clear_all();
    fujinet_stop(s);
    /* The Listener outlives the core (a process-wide singleton): nothing it
     * does may reach a session that is going away. */
    apple2host_set_sp_trace(NULL, NULL);
    s->mach->audio_set_active(1);
    s->fujinet_external = 0;
    s->link_reboot = 0;
    s->running = 0;
    pthread_mutex_unlock(&s->lifecycle_mtx);
}

int apple2session_is_running(const apple2session *s)
{
    return s && s->running;
}

const char *apple2session_last_error(const apple2session *s)
{
    return s->last_error;
}

/****************************************************************************/
/** Input / audio / misc accessors                                         **/
/****************************************************************************/

void apple2session_key(apple2session *s, int down, uint32_t keysym,
                       uint32_t unicode, int ctrl_down, int shift_down)
{
    /* Alt, Meta and Super are the Open and Closed Apple keys: the core presses
     * the buttons itself; this is for the Controllers window's held lights. */
    switch (keysym) {
    case APPLE2SESSION_KEYSYM_LALT: case APPLE2SESSION_KEYSYM_LMETA:
    case APPLE2SESSION_KEYSYM_LSUPER:
        apple2_input_apple_key(0, down);
        break;
    case APPLE2SESSION_KEYSYM_RALT: case APPLE2SESSION_KEYSYM_RMETA:
    case APPLE2SESSION_KEYSYM_RSUPER:
        apple2_input_apple_key(1, down);
        break;
    default:
        break;
    }

    if (!s->running) return;
    s->mach->key(down, keysym, unicode, ctrl_down, shift_down);
}

void apple2session_paddle(apple2session *s, float x, float y)
{
    if (!s->running) return;
    if (x < -1.0f) x = -1.0f;
    if (x > 1.0f) x = 1.0f;
    if (y < -1.0f) y = -1.0f;
    if (y > 1.0f) y = 1.0f;
    s->mach->axis(0, (int16_t)(x * 32767.0f));
    s->mach->axis(1, (int16_t)(y * 32767.0f));
}

void apple2session_paddle_button(apple2session *s, int button, int pressed)
{
    if (!s->running) return;
    s->mach->button(button, pressed);
}

void apple2session_reset(apple2session *s, int mode)
{
    pthread_mutex_lock(&s->lifecycle_mtx);
    if (!s->running) {
        pthread_mutex_unlock(&s->lifecycle_mtx);
        return;
    }

    /* A power cycle reboots the machine's peripheral cards too, not just the
     * 6502/RAM -- on real hardware that means FujiNet's own firmware restarts
     * along with it. Restart it here, on the caller's thread, exactly the way
     * apple2session_start() does for the very first boot: the emulator thread
     * keeps pumping frames throughout (fujinet_start blocks on the SLIP
     * handshake, not on the core), and once FujiNet's SLIP client has
     * reattached, reset_request re-runs the //e autostart boot scan so it
     * finds the device again. A warm reset (Ctrl-Reset) leaves FujiNet alone,
     * matching real hardware -- it does not power-cycle peripheral cards. An
     * external FujiNet is not ours to restart (fujinet_running is 0 then). */
    if (mode && s->fujinet_running) {
        fujinet_bring_up(s); /* not fatal if it fails; the machine still reboots */
    }

    /* Latched here and applied by the emulator thread between frames. */
    s->reset_request = mode ? 2 : 1;
    pthread_mutex_unlock(&s->lifecycle_mtx);
}

static const apple2session_combo k_combos_ii[] = {
    { APPLE2SESSION_COMBO_RESET, "Reset", "Reset (Control-Reset)" },
};
static const apple2session_combo k_combos_iie[] = {      /* Self-Test last */
    { APPLE2SESSION_COMBO_RESET, "Reset", "Reset (Control-Reset)" },
    { APPLE2SESSION_COMBO_REBOOT, "Reboot", "Reboot (Control-Open Apple-Reset)" },
    { APPLE2SESSION_COMBO_SELF_TEST, "Self-Test", "Self-Test (Control-Closed Apple-Reset)" },
};
static const apple2session_combo k_combos_iigs[] = {
    { APPLE2SESSION_COMBO_RESET, "Reset", "Reset (Control-Reset)" },
    { APPLE2SESSION_COMBO_REBOOT, "Reboot", "Reboot (Control-Command-Reset)" },
    { APPLE2SESSION_COMBO_STARTUP, "Startup Options", "Startup Options (Control-Option-Reset)" },
    { APPLE2SESSION_COMBO_DESK_ACC, "Desk Accessories", "Desk Accessories (Control-Command-Esc)" },
};
#define COUNT_OF(a) ((int)(sizeof(a) / sizeof((a)[0])))

const apple2session_combo *apple2session_combo_at(apple2session *s, int idx)
{
    const apple2session_combo *list = k_combos_ii;
    int n = COUNT_OF(k_combos_ii);
    if (apple2session_is_iigs(s)) {
        list = k_combos_iigs;
        n = COUNT_OF(k_combos_iigs);
    } else if (s->running && strstr(s->opt_machine, "//e")) {
        list = k_combos_iie;
        n = COUNT_OF(k_combos_iie) - (strstr(s->opt_machine, "TK3000") != NULL);
    }
    return idx >= 0 && idx < n ? &list[idx] : NULL;
}

const apple2session_combo *apple2session_combo_run(apple2session *s,
                                                   apple2session_combo_id id)
{
    const apple2session_combo *c = NULL;
    int i;
    pthread_mutex_lock(&s->lifecycle_mtx);
    for (i = 0; s->running && (c = apple2session_combo_at(s, i)) && c->id != id; i++) { }
    if (c) s->combo_request = (int)id + 1;
    pthread_mutex_unlock(&s->lifecycle_mtx);
    return c;
}

/****************************************************************************/
/** Controllers: mode, model, system actions                               **/
/****************************************************************************/

int apple2session_controller_mode(apple2session *s)
{
    (void)s;
    return apple2_input_mode();
}

void apple2session_set_controller_mode(apple2session *s, int mode)
{
    mode = mode == APPLE2_MODE_PADDLES ? APPLE2_MODE_PADDLES : APPLE2_MODE_JOYSTICK;
    apple2session_set_int(s, "controller_mode", mode);
    apple2_input_set_mode(mode);
}

int apple2session_controller_model(apple2session *s)
{
    return apple2session_get_int(s, "controller_model", APPLE2_MODEL_IIE) ==
                   APPLE2_MODEL_IIC ? APPLE2_MODEL_IIC : APPLE2_MODEL_IIE;
}

void apple2session_set_controller_model(apple2session *s, int model)
{
    apple2session_set_int(s, "controller_model",
                          model == APPLE2_MODEL_IIC ? APPLE2_MODEL_IIC : APPLE2_MODEL_IIE);
}

int apple2session_controller_ports(apple2session *s)
{
    (void)s;
    return apple2_input_mode() == APPLE2_MODE_PADDLES ? APPLE2SESSION_PADDLES : 1;
}

void apple2session_sysaction_fire(apple2session *s, apple2session_sysaction a)
{
    switch (a) {
    case APPLE2SESSION_SYSACT_RESET:      apple2session_reset(s, 0); break;
    case APPLE2SESSION_SYSACT_POWER:      apple2session_reset(s, 1); break;
    case APPLE2SESSION_SYSACT_DEBUG_STOP: apple2debug_stop(apple2session_debugger(s)); break;
    default: break;
    }
}

void apple2session_sysaction_post(apple2session *s, apple2session_sysaction a)
{
    if ((int)a < 0 || a >= APPLE2SESSION_SYSACT_COUNT)
        return;
    pthread_mutex_lock(&s->sysact_mtx);
    s->sysact_pending |= (1u << a);
    pthread_mutex_unlock(&s->sysact_mtx);
}

unsigned apple2session_sysaction_take(apple2session *s)
{
    unsigned pending;
    pthread_mutex_lock(&s->sysact_mtx);
    pending = s->sysact_pending;
    s->sysact_pending = 0;
    pthread_mutex_unlock(&s->sysact_mtx);
    return pending;
}

int apple2session_render_audio(apple2session *s, int16_t *out, int nsamples)
{
    if (!s->running || s->audio_mute) {
        memset(out, 0, (size_t)nsamples * sizeof(int16_t));
        return nsamples;
    }
    s->mach->fill_audio(out, nsamples);
    fujinet_mix_audio(s, out, nsamples, 44100);
    return nsamples;
}

const char *apple2session_roms_path(const apple2session *s) { return s->roms_dir; }
const char *apple2session_config_path(const apple2session *s) { return s->config_dir; }
const char *apple2session_data_path(const apple2session *s) { return s->data_dir; }
const char *apple2session_sd_path(const apple2session *s) { return s->fujinet_sd; }

const char *apple2session_fujinet_webui_url(const apple2session *s)
{
    return s->webui_url;
}

int apple2session_fujinet_running(const apple2session *s)
{
    return s->fujinet_running;
}

int apple2session_fujinet_external(const apple2session *s)
{
    return s->fujinet_external;
}

const char *apple2session_slip_endpoint(const apple2session *s)
{
    return s->slip_endpoint[0] ? s->slip_endpoint : "127.0.0.1:1985";
}

int apple2session_parse_hostport(const char *text, char *host, int hostsz,
                                 int *port)
{
    char buf[80], *colon, *end;
    const char *name = "127.0.0.1";
    long num = APPLE2SESSION_SLIP_PORT;
    size_t len;

    if (!text) text = "";
    while (*text == ' ' || *text == '\t') text++;
    len = strlen(text);
    while (len && (text[len - 1] == ' ' || text[len - 1] == '\t' ||
                   text[len - 1] == '\n' || text[len - 1] == '\r'))
        len--;
    if (len >= sizeof(buf)) return -1;
    memcpy(buf, text, len);
    buf[len] = '\0';

    if (len) {
        colon = strrchr(buf, ':');
        if (colon) {
            *colon = '\0';
            name = buf;
            if (!*name) return -1;
            text = colon + 1;
        } else {
            text = buf;
        }
        if (!*text) return -1;
        num = strtol(text, &end, 10);
        if (*end || num < 1 || num > 65535) return -1;
        if (colon) {
            /* The listener binds with inet_pton: an IPv4 literal only. */
            int octet[4], used = 0, k;
            if (strcmp(name, "localhost") == 0) {
                name = "127.0.0.1";
            } else {
                if (sscanf(name, "%d.%d.%d.%d%n", &octet[0], &octet[1],
                           &octet[2], &octet[3], &used) != 4 || name[used])
                    return -1;
                for (k = 0; k < 4; k++)
                    if (octet[k] < 0 || octet[k] > 255) return -1;
            }
        }
    }
    if ((int)strlen(name) >= hostsz) return -1;
    memcpy(host, name, strlen(name) + 1);
    *port = (int)num;
    return 0;
}

int apple2session_fujinet_link(const apple2session *s)
{
    return s->running && (s->fujinet_running || s->fujinet_external) &&
           s->mach->fujinet_devices() > 0;
}

int apple2session_fujinet_slot(const apple2session *s)
{
    if (strcmp(s->opt_machine, APPLE2_MACHINE_IIGS) == 0) return 7;
    if (strcmp(s->opt_slot7, "FujiNet") == 0) return 7;
    if (strcmp(s->opt_slot5, "FujiNet") == 0) return 5;
    return 0;
}

int apple2session_fujinet_copy_log(apple2session *s, char *dst, int max)
{
    return fujinet_copy_log(s, dst, max);
}

apple2debug *apple2session_debugger(apple2session *s)
{
    /* Created lazily: a session that never opens the debugger pays nothing,
     * and while it is disengaged the emulator loop costs one volatile read
     * per frame. */
    pthread_mutex_lock(&s->lifecycle_mtx);
    if (!s->debugger) {
        apple2debug *d;
        pthread_mutex_lock(&s->start_mtx);  /* vs emu_thread_main's core_started */
        d = apple2debug_create(s);
        s->debugger = d;
        pthread_mutex_unlock(&s->start_mtx);
        if (s->debugger) {
            /* AppleWin ships these and the staging step copies them in, so
             * unlike the ADAM target there is no extraction script to run.
             * Best effort: a missing file just means no labels. */
            static const char *const k_syms[] = {
                "APPLE2E.SYM", "A2_BASIC.SYM", "A2_DOS33.SYM2", NULL
            };
            static const char *const k_tables[] = {
                "applewin", "basic", "dos33"
            };
            char path[APPLE2_PATH_MAX];
            int i;
            for (i = 0; k_syms[i]; i++) {
                snprintf(path, sizeof(path), "%s/%s", s->symbols_dir,
                         k_syms[i]);
                apple2debug_symbols_load(s->debugger, path, k_tables[i]);
            }
        }
    }
    pthread_mutex_unlock(&s->lifecycle_mtx);
    return s->debugger;
}

/****************************************************************************/
/** Media import                                                           **/
/****************************************************************************/

/* The file name part of a path. Windows file dialogs return "C:\dir\f.dsk",
 * so a backslash separates just as a slash does (issue #1). */
static const char *path_base(const char *path)
{
    const char *base = path, *p;
    for (p = path; *p; p++)
        if (*p == '/' || *p == '\\') base = p + 1;
    return base;
}

static const char *path_ext(const char *path)
{
    const char *base = path_base(path);
    const char *dot = strrchr(base, '.');
    if (!dot) return "";
    return dot + 1;
}

static int ext_is(const char *ext, const char *want)
{
    for (; *ext && *want; ext++, want++)
        if ((*ext | 0x20) != *want) return 0;
    return *ext == '\0' && *want == '\0';
}

int apple2session_import_rom(apple2session *s, const char *src_path,
                            char *dest_out, int dest_sz)
{
    const char *base = path_base(src_path);
    char dst[APPLE2_PATH_MAX];

    if (!*base) {
        session_set_error(s, "Not a file: %s", src_path);
        return -1;
    }

    mkdir_p(s->roms_dir);
    snprintf(dst, sizeof(dst), "%s/%s", s->roms_dir, base);
    if (copy_file(src_path, dst) != 0) {
        session_set_error(s, "Could not copy %s to %s", src_path, dst);
        return -1;
    }
    if (dest_out && dest_sz > 0)
        snprintf(dest_out, (size_t)dest_sz, "%s", dst);
    return 0;
}

int apple2session_import_media(apple2session *s, const char *src_path,
                               char *dest_out, int dest_sz)
{
    static const char *const k_disk_exts[] = {
        "dsk", "do", "po", "2mg", "nib", "woz", "hdv", NULL
    };
    const char *ext = path_ext(src_path);
    const char *base = path_base(src_path);
    char dst[APPLE2_PATH_MAX];
    int i, ok = 0;

    for (i = 0; k_disk_exts[i]; i++) {
        if (ext_is(ext, k_disk_exts[i])) { ok = 1; break; }
    }
    if (!ok) {
        session_set_error(s, "Unsupported media type \".%s\" (expected a disk "
                          "image: .dsk .do .po .2mg .nib .woz or .hdv)", ext);
        return -1;
    }
    if (!s->fujinet_sd[0]) {
        session_set_error(s, "No FujiNet SD directory (FujiNet runtime "
                          "unavailable)");
        return -1;
    }

    mkdir_p(s->fujinet_sd);
    snprintf(dst, sizeof(dst), "%s/%s", s->fujinet_sd, base);
    if (copy_file(src_path, dst) != 0) {
        session_set_error(s, "Could not copy %s to %s", src_path, dst);
        return -1;
    }
    if (dest_out && dest_sz > 0)
        snprintf(dest_out, (size_t)dest_sz, "%s", dst);
    return 0;
}
