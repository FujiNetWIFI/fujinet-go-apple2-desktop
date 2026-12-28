/*
 * apple2session internals shared between the session, audio, gamepad, FujiNet
 * and debugger translation units. Nothing here is API; frontends must only
 * include apple2session.h / apple2debug.h.
 *
 * Copyright (C) 2026 Thomas Cherryhomes
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#ifndef APPLE2SESSION_INTERNAL_H
#define APPLE2SESSION_INTERNAL_H

#include <pthread.h>
#include <stdint.h>

#include "apple2session.h"

#define APPLE2_PATH_MAX 1024

/* Longest core-option label we store (AppleWin's longest is
 * "Enhanced Apple //e"); generous so a new card name cannot truncate. */
#define APPLE2_OPT_MAX 64

/* How long after the machine starts an external FujiNet's first connection
 * still cold-boots it (see emu_thread_main). */
#define APPLE2_LINK_REBOOT_US 60000000L

#define APPLE2_FB_MAX_PIXELS \
    (APPLE2SESSION_FB_MAX_WIDTH * APPLE2SESSION_FB_MAX_HEIGHT)

typedef struct setting_kv {
    char *key;
    char *val;
    struct setting_kv *next;
} setting_kv;

struct apple2session {
    /* ---- resolved paths ---- */
    char config_dir[APPLE2_PATH_MAX];
    char data_dir[APPLE2_PATH_MAX];
    char roms_dir[APPLE2_PATH_MAX];    /* user-supplied system ROMs */
    char symbols_dir[APPLE2_PATH_MAX]; /* AppleWin's *.SYM, for the debugger */
    char settings_file[APPLE2_PATH_MAX];
    char fujinet_lib[APPLE2_PATH_MAX];  /* "" = unavailable/disabled */
    char fujinet_src[APPLE2_PATH_MAX];  /* provisioning source override */
    char fujinet_root[APPLE2_PATH_MAX];
    char fujinet_config[APPLE2_PATH_MAX];
    char fujinet_sd[APPLE2_PATH_MAX];
    char fujinet_data[APPLE2_PATH_MAX];
    char webui_url[64];

    /* ---- settings store ---- */
    pthread_mutex_t settings_mtx;
    setting_kv *settings;
    int settings_dirty;

    /* ---- lifecycle ---- */
    pthread_mutex_t lifecycle_mtx;
    pthread_t emu_thread;
    int emu_thread_started;
    volatile int stop_flag;
    volatile int running;
    apple2session_start_opts opts;
    /* opts holds borrowed pointers; these own the strings it points at. */
    char opt_machine[APPLE2_OPT_MAX];
    char opt_slot3[APPLE2_OPT_MAX];
    char opt_slot4[APPLE2_OPT_MAX];
    char opt_slot5[APPLE2_OPT_MAX];
    char opt_slot6[APPLE2_OPT_MAX];
    char opt_slot7[APPLE2_OPT_MAX];
    char opt_video_mode[APPLE2_OPT_MAX];
    char opt_video_style[APPLE2_OPT_MAX];

    /* ---- which machine, and the IIgs's own options ---- */
    const struct machine_ops *mach;     /* set at start; never NULL */
    struct {
        int rom, memory_mb, speed, border, hd_first;
        char disk[APPLE2_IIGS_DRIVES][APPLE2_PATH_MAX];
    } iigs;
    pthread_mutex_t iigs_disk_mtx;
    volatile unsigned iigs_disk_pending; /* drives to reload, by bit */

    /* Reset requested from a UI thread, applied on the emulator thread
     * between frames: 0 none, 1 warm, 2 cold. AppleWin's reset entry points
     * touch core state that retro_run owns. */
    volatile int reset_request;
    /* A key combination asked for the same way: its id + 1, 0 = none. */
    volatile int combo_request;

    /* Handshake: the emulator thread publishes whether the core came up, so
     * apple2session_start can wait for AppleWin's SmartPort listener to be
     * bound before it starts FujiNet. 0 = pending, 1 = up, -1 = failed. */
    pthread_mutex_t start_mtx;
    pthread_cond_t start_cv;
    int core_started;

    /* ---- latest-frame store (emulator thread -> UI thread) ----
     * Sized for the largest geometry the core can produce; frame_w/frame_h
     * say how much of it is live, and change at runtime when a VidHD card is
     * configured. */
    pthread_mutex_t frame_mtx;
    uint32_t *frame; /* APPLE2_FB_MAX_PIXELS XRGB8888, heap: ~1.3MB */
    int frame_w;
    int frame_h;
    uint64_t frame_serial;
    /* Frames the machine has run (every retro_run, published or not), for
     * "is it running" checks; and the frontend's new-frame callback, which
     * runs under frame_cb_mtx so set(NULL) waits for a call in flight. */
    uint64_t frames_run;
    pthread_mutex_t frame_cb_mtx;
    apple2session_frame_cb frame_cb;
    void *frame_cb_ctx;

    /* ---- vsync phase-lock (UI tick -> emulator pacing) ---- */
    pthread_mutex_t vs_mtx;
    pthread_cond_t vs_cv; /* CLOCK_MONOTONIC */
    int64_t vs_ns;        /* latest tick time */
    long vs_iv_us;        /* most recent tick interval */
    int64_t vs_seen_ns;   /* last tick the emulator paced on */

    /* ---- backends ---- */
    void *audio;   /* audio_sdl.c state */
    volatile int audio_mute;

    /* ---- controllers ---- */
    /* cross-thread system-action latch (see apple2session_sysaction_post) */
    pthread_mutex_t sysact_mtx;
    unsigned sysact_pending;
    /* the gamepad thread has run for this session: a restart's first scan
     * finds the same pads again without announcing them (gamepad_sdl.c) */
    int pad_restarted;

    /* ---- FujiNet runtime (fujinet_runtime.c) ---- */
    int fujinet_loaded;  /* dlopen'd (kept for process lifetime) */
    int fujinet_running;
    int fujinet_external;      /* listening for a FujiNet that isn't ours */
    char slip_host[64];        /* where the SmartPort listener binds */
    int slip_port;
    char slip_endpoint[80];    /* "host:port" for display */
    int link_reboot;           /* external: cold-boot when the link first comes up */

    /* ---- debugger ---- */
    apple2debug *debugger;
    volatile int dbg_engaged; /* emulator loop runs the stepped path */
    /* The FujiNet trace: from session creation, not from the debugger's,
     * so it holds what happened before anyone looked. */
    struct sptrace *sptrace;

    char last_error[512];
};

/* session.c */
void session_set_error(apple2session *s, const char *fmt, ...);

/* settings.c */
void settings_init(apple2session *s);
void settings_free_all(apple2session *s);

/* paths.c */
int  paths_init(apple2session *s, const apple2session_paths *p);
int  paths_provision_fujinet(apple2session *s); /* fills fujinet_* or "" */
int  mkdir_p(const char *path);
int  copy_file(const char *src, const char *dst);
int  roms_dir_has_any_rom(const char *dir);

/* audio_sdl.c */
int  audio_start(apple2session *s);
void audio_stop(apple2session *s);

/* gamepad_sdl.c is private to its own header; input.c and bindings.c likewise
 * (input.h, bindings.h, gamepad_sdl.h). */

/* debugger.c -- all emulator-thread side except create/destroy. */
apple2debug *apple2debug_create(apple2session *s);
void apple2debug_destroy(apple2debug *d);
/* One debugger-controlled frame slice (steps the CPU itself and does retro_run's
 * per-frame work); returns 1 when a frame's worth of cycles ran, 0 if the
 * session is stopping. May block while stopped. */
int  apple2debug_session_frame(apple2session *s);
/* The machine came up (emulator thread, before its first frame): an attached
 * engine stops it at its first instruction. */
void apple2debug_core_started(apple2debug *d);
/* The session is stopping: unpark a stopped emulator thread so it can exit
 * (called before the thread is joined). */
void apple2debug_resume_for_stop(apple2debug *d);
/* The emulator thread is about to tear the core down: the engine stops
 * touching it. */
void apple2debug_core_gone(apple2debug *d);

/* fujinet_runtime.c */
int  fujinet_start(apple2session *s);
void fujinet_stop(apple2session *s);
int  fujinet_copy_log(apple2session *s, char *dst, int max);
void fujinet_mix_audio(apple2session *s, int16_t *buf, int nsamples, int rate);

#endif /* APPLE2SESSION_INTERNAL_H */
