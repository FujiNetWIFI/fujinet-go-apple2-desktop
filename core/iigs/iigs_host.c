/*
 * See iigs_host.h. Everything KEGS expects of a platform driver is here too:
 * sound, joystick, clock, log.
 *
 * Copyright (C) 2026 Thomas Cherryhomes
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#define IIGS_HOST_SOURCE        /* keep the real printf and exit */
#include "kegs_prefix.h"
#include "defc.h"
#include "sound.h"

#include <pthread.h>
#include <setjmp.h>
#include <stdarg.h>
#include <time.h>

#include "audioring_s16.h"
#include "iigs_host.h"
#include "iigs_internal.h"
#include "iigs_slip.h"

#define HOST_RATE         44100
#define TARGET_FRAMES     (HOST_RATE / 30)
#define EMERGENCY_FRAMES  (HOST_RATE / 5)

/* KEGS */
extern Engine_reg engine;
extern Iwm g_iwm;
extern Kimage g_mainwin_kimage;
extern byte g_bram[2][256];
extern byte *g_slow_memory_ptr;
extern word32 g_mem_size_exp, g_mem_size_total;
extern word32 *g_sound_shm_addr;
extern word32 g_slow_mem_changed[];
extern dword64 g_last_vbl_dfcyc;
extern int g_stepping;
extern double g_dtime_expected, g_dadjcycs;
extern int g_rom_version, g_limit_speed, g_zip_speed_mhz, g_audio_enable;
extern int g_config_control_panel, g_vbl_count, g_halt_sim, g_a2_fatal_err;
extern int g_status_enable, g_status_enable_previous, g_joystick_type;
extern int g_joystick_native_type1, g_warp_pointer, g_serial_cfg[2];
extern int g_serial_win_device[2], g_highest_smartport_unit;
extern int g_paddle_val[4];
extern int g_video_act_margin_left, g_video_act_margin_top;
extern word32 g_a2_filt_stat[200];
extern char *g_serial_device[2];
extern int g_debug_to_stdout, g_adb_swap_command_option;

int g_preferred_rate = HOST_RATE;
extern int g_paddle_buttons;

const int iigshost_memory_sizes[] = { 0, 1, 2, 3, 4, 6, 8, 10, 12, 14, -1 };

/* ---- state ---- */
static int g_inited, g_running;
static jmp_buf g_exit_jmp;
static int g_exit_armed;
static char g_error[256];

static const uint8_t *g_rom;
static size_t g_rom_size;
static char g_bram_path[1024];
static byte g_bram_saved[2][256];
static char g_disk[IIGSHOST_DRIVE_COUNT][1024];
static int g_fujinet, g_hd_first, g_border;

static iigshost_frame_cb g_frame_cb;
static void *g_frame_user;
static iigshost_log_cb g_log_cb;
static void *g_log_user;
static uint32_t g_frame[IIGSHOST_BORDER_WIDTH * IIGSHOST_BORDER_HEIGHT];

static audioring g_ring;
static AR_ATOMIC(int) g_audio_active;
static int g_snd_pos;
static float g_snd_in[2], g_snd_out[2];    /* the output's coupling capacitor */

static double g_virtual_base, g_virtual_from;   /* see get_dtime */
static double g_mhz, g_mhz_cycs, g_frame_cycs;
static int g_frame_open;
static int g_mhz_frames;

/* ---- input queue ---- */
enum { EV_KEY, EV_MOUSE, EV_PASTE };
typedef struct { int type, a, b, c; uint32_t u; } input_event;
#define QUEUE_LEN 4096
static pthread_mutex_t g_in_mtx = PTHREAD_MUTEX_INITIALIZER;
static input_event g_queue[QUEUE_LEN];
static int g_q_head, g_q_len;
static int g_axis[4] = { 0, 0, 32767, 32767 }, g_button[4];

/****************************************************************************/
/** What KEGS calls                                                        **/
/****************************************************************************/

static void host_log(int level, const char *msg)
{
    if (g_log_cb) g_log_cb(level, msg, g_log_user);
}

int iigs_kegs_log(const char *fmt, ...)
{
    char buf[1024];
    va_list ap;
    int n;
    if (!g_log_cb) return 0;
    va_start(ap, fmt);
    n = vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    if (n > 0 && n < (int)sizeof buf && buf[n - 1] == '\n') buf[n - 1] = '\0';
    host_log(0, buf);
    return n;
}

/* exit() inside KEGS: back to whichever entry point is running. */
void iigs_kegs_exit(int code)
{
    snprintf(g_error, sizeof g_error, "the IIgs core stopped (code %d)", code);
    host_log(3, g_error);
    if (g_exit_armed) longjmp(g_exit_jmp, 1);
    abort();
}

int iigs_kegs_load_rom(unsigned char *rom)
{
    if (!g_rom) return 0;
    memset(rom, 0, 4 * 65536);
    if (g_rom_size == 128 * 1024) {
        extern word32 g_mem_size_base;
        g_rom_version = 1;
        g_mem_size_base = 128 * 1024;
        memcpy(rom + 2 * 65536, g_rom, g_rom_size);
    } else if (g_rom_size == 256 * 1024) {
        extern word32 g_mem_size_base;
        g_rom_version = 3;
        g_mem_size_base = 1024 * 1024;
        memcpy(rom, g_rom, g_rom_size);
    } else {
        return 0;
    }
    return 1;
}

static double mono_now(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec + ts.tv_nsec * 1e-9;
}

/* KEGS works out how many cycles fit in a frame ("unlimited" speed) from this
 * clock. The session sleeps between frames, which must not count, so each frame
 * starts exactly one VBL after the last and only its own work is measured. */
double get_dtime(void)
{
    return g_virtual_base + (mono_now() - g_virtual_from);
}

/* ---- sound driver ---- */

void snddrv_init(void)
{
    g_sound_shm_addr = calloc(SOUND_SHM_SAMP_SIZE, SAMPLE_CHAN_SIZE);
    sound_set_audio_rate(HOST_RATE);
}

void snddrv_shutdown(void) { }

/* The output is AC coupled (10 Hz): KEGS's speaker rests at either end of its
 * swing. */
static int16_t couple(int side, int16_t in)
{
    float out = (float)in - g_snd_in[side] + 0.99858f * g_snd_out[side];
    g_snd_in[side] = in;
    if (out > -0.5f && out < 0.5f) out = 0;
    g_snd_out[side] = out;
    return (int16_t)(out > 32767 ? 32767 : out < -32768 ? -32768 : out);
}

void snddrv_send_sound(int real_samps, int size)
{
    static int16_t block[2 * 1024];
    while (size > 0) {
        int n = size > 1024 ? 1024 : size, i;
        for (i = 0; i < n; i++) {
            word32 v = real_samps ? g_sound_shm_addr[g_snd_pos] : 0;
            block[2 * i] = couple(0, (int16_t)(v & 0xffff));
            block[2 * i + 1] = couple(1, (int16_t)(v >> 16));
            g_snd_pos = (g_snd_pos + 1) % SOUND_SHM_SAMP_SIZE;
        }
        if (AR_LOAD_RLX(g_audio_active))
            audioring_push(&g_ring, block, n, TARGET_FRAMES);
        size -= n;
    }
}

/* ---- joystick driver ---- */

void joystick_init(void)
{
    g_joystick_native_type1 = 0;        /* "present" */
    g_joystick_type = 2;                /* native joystick 1 */
}

void joystick_update(dword64 dfcyc)
{
    int i;
    pthread_mutex_lock(&g_in_mtx);
    for (i = 0; i < 4; i++) g_paddle_val[i] = g_axis[i];
    pthread_mutex_unlock(&g_in_mtx);
    paddle_update_trigger_dcycs(dfcyc);
}

void joystick_update_buttons(void)
{
    int i, v = 0;
    pthread_mutex_lock(&g_in_mtx);
    for (i = 0; i < 4; i++) v |= g_button[i] ? 1 << i : 0;
    pthread_mutex_unlock(&g_in_mtx);
    g_paddle_buttons = v;
}

/****************************************************************************/
/** Settings                                                               **/
/****************************************************************************/

void iigshost_set_speed(iigshost_speed speed)
{
    static const int zip[] = { 8, 16, 32, 64, 128 };
    if (speed == IIGSHOST_SPEED_1MHZ) {
        g_limit_speed = 1;
    } else if (speed >= IIGSHOST_SPEED_ZIP8 && speed <= IIGSHOST_SPEED_ZIP128) {
        g_zip_speed_mhz = zip[speed - IIGSHOST_SPEED_ZIP8];
        g_limit_speed = 3;
    } else if (speed == IIGSHOST_SPEED_UNLIMITED) {
        g_limit_speed = 0;
    } else {
        g_limit_speed = 2;
    }
}

void iigshost_set_border(int on) { g_border = on != 0; }
double iigshost_effective_mhz(void) { return g_mhz; }
int iigshost_rom_version(void) { return g_inited ? g_rom_version : 0; }
unsigned iigshost_memory_size(void) { return g_inited ? g_mem_size_total : 0; }
const char *iigshost_last_error(void) { return g_error; }
double iigshost_frame_rate(void) { return VBL_RATE; }

int iigshost_fujinet_devices(void)
{
    return g_running && g_fujinet ? iigs_slip_device_count() : 0;
}

int iigshost_fujinet_enabled(void) { return g_running && g_fujinet; }

void iigshost_set_frame_sink(iigshost_frame_cb cb, void *user)
{
    g_frame_user = user;
    g_frame_cb = cb;
}

void iigshost_set_log_sink(iigshost_log_cb cb, void *user)
{
    g_log_user = user;
    g_log_cb = cb;
}

/* ---- battery RAM ---- */

static void bram_load(void)
{
    FILE *f;
    memset(g_bram, 0, sizeof g_bram);   /* the ROM sets defaults from zeroes */
    if (g_bram_path[0] && (f = fopen(g_bram_path, "rb")) != NULL) {
        if (fread(g_bram, 1, sizeof g_bram, f) != sizeof g_bram)
            memset(g_bram, 0, sizeof g_bram);
        fclose(f);
    }
    memcpy(g_bram_saved, g_bram, sizeof g_bram);
}

static void bram_save(void)
{
    FILE *f;
    if (!g_bram_path[0] || memcmp(g_bram_saved, g_bram, sizeof g_bram) == 0)
        return;
    if ((f = fopen(g_bram_path, "wb")) == NULL) return;
    fwrite(g_bram, 1, sizeof g_bram, f);
    fclose(f);
    memcpy(g_bram_saved, g_bram, sizeof g_bram);
}

/* ---- disks ---- */

static void drive_where(iigshost_drive d, int *slot, int *drive)
{
    *slot = d < IIGSHOST_DRIVE_525_1 ? 5 : d < IIGSHOST_DRIVE_HD_1 ? 6 : 7;
    *drive = d & 1;
}

static int drive_load(iigshost_drive d)
{
    int slot, drive;
    Disk *dsk;
    drive_where(d, &slot, &drive);
    dsk = iwm_get_dsk_from_slot_drive(slot, drive);
    if (dsk->fd >= 0) iwm_eject_disk(dsk);
    if (!g_disk[d][0]) return 1;
    insert_disk(slot, drive, g_disk[d], 0, NULL, -1, 0);
    return dsk->fd >= 0 || dsk->raw_data != NULL;
}

int iigshost_set_disk(iigshost_drive d, const char *path)
{
    if (d < 0 || d >= IIGSHOST_DRIVE_COUNT) return 0;
    snprintf(g_disk[d], sizeof g_disk[d], "%s", path ? path : "");
    if (!g_running) return 1;
    if (d >= IIGSHOST_DRIVE_HD_1) { /* cold_start opens it */
        FILE *f = g_disk[d][0] ? fopen(g_disk[d], "rb") : NULL;
        if (f) fclose(f);
        return !g_disk[d][0] || f != NULL;
    }
    if (setjmp(g_exit_jmp)) { g_exit_armed = 0; return 0; }
    g_exit_armed = 1;
    {
        int ok = drive_load(d);
        g_exit_armed = 0;
        return ok;
    }
}

/****************************************************************************/
/** Lifecycle                                                              **/
/****************************************************************************/

/* A cold machine: ROM in place, all memory zero, registers at power-on. */
static void cold_start(void)
{
    int i, hd = 0;

    g_frame_open = 0;
    g_config_control_panel = 0;
    load_roms_init_memory();
    memset(g_slow_memory_ptr, 0, 128 * 1024);
    for (i = 0; i < SLOW_MEM_CH_SIZE; i++) g_slow_mem_changed[i] = (word32)-1;
    init_reg();

    for (i = IIGSHOST_DRIVE_HD_1; i <= IIGSHOST_DRIVE_HD_2; i++) {
        if (!drive_load((iigshost_drive)i))
            fprintf(stderr, "iigs: cannot open %s\n", g_disk[i]);
        if (g_disk[i][0]) hd = i - IIGSHOST_DRIVE_HD_1 + 1;
    }
    iigs_sp_configure(g_fujinet, g_hd_first, hd);

    do_reset();
    clear_halt();
}

int iigshost_core_start(const iigshost_config *cfg)
{
    int i;

    g_error[0] = '\0';
    if (!cfg->rom || (cfg->rom_size != 128 * 1024 && cfg->rom_size != 256 * 1024)) {
        snprintf(g_error, sizeof g_error,
                 "an Apple IIgs ROM image is 128K (ROM 01) or 256K (ROM 03)");
        return 0;
    }
    g_rom = cfg->rom;
    g_rom_size = cfg->rom_size;
    g_fujinet = cfg->fujinet;
    g_hd_first = cfg->hd_first;
    snprintf(g_bram_path, sizeof g_bram_path, "%s", cfg->bram_path ? cfg->bram_path : "");
    for (i = 0; i < IIGSHOST_DRIVE_COUNT; i++)
        snprintf(g_disk[i], sizeof g_disk[i], "%s", cfg->disk[i] ? cfg->disk[i] : "");
    iigshost_set_border(cfg->border);
    iigshost_set_speed(cfg->speed);
    i = cfg->memory_mb < 0 ? 0 : cfg->memory_mb > 14 ? 14 : cfg->memory_mb;
    g_mem_size_exp = (word32)i << 20;

    pthread_mutex_lock(&g_in_mtx);
    g_q_head = g_q_len = 0;
    pthread_mutex_unlock(&g_in_mtx);

    if (setjmp(g_exit_jmp)) {
        g_exit_armed = 0;
        return 0;
    }
    g_exit_armed = 1;
    bram_load();
    g_virtual_from = mono_now();

    if (!g_inited) {
        audioring_init(&g_ring);
        AR_STORE(g_audio_active, 1);
        /* Output, menus, serial ports: none of KEGS's own. An empty device name
         * fails to open, which is an unplugged port. */
        g_status_enable = g_status_enable_previous = 0;
        g_audio_enable = 1;
        g_debug_to_stdout = 0;
        g_adb_swap_command_option = 0;  /* core/src/iigs_keys.c places them */
        g_warp_pointer = 1;             /* the mouse arrives as deltas */
        for (i = 0; i < 2; i++) {
            g_serial_cfg[i] = 0;
            g_serial_win_device[i] = 0;
            g_serial_device[i] = "";
        }
        video_set_red_mask(0xff0000);
        video_set_green_mask(0x00ff00);
        video_set_blue_mask(0x0000ff);
        video_set_palette();
        if (kegs_init(32, X_A2_WINDOW_WIDTH, X_A2_WINDOW_HEIGHT + 200, 1) != 0) {
            snprintf(g_error, sizeof g_error, "the IIgs core did not initialise");
            g_exit_armed = 0;
            return 0;
        }
        g_inited = 1;
    }
    cold_start();
    for (i = IIGSHOST_DRIVE_35_1; i <= IIGSHOST_DRIVE_525_2; i++)
        if (!drive_load((iigshost_drive)i))
            fprintf(stderr, "iigs: cannot open %s\n", g_disk[i]);
    g_exit_armed = 0;

    memset(g_snd_in, 0, sizeof g_snd_in);
    memset(g_snd_out, 0, sizeof g_snd_out);
    audioring_producer_reset(&g_ring);
    g_mhz = g_mhz_cycs = 0;
    g_mhz_frames = 0;
    g_running = 1;
    /* Last: once it is bound, FujiNet can connect. */
    if (g_fujinet)
        iigs_slip_start(cfg->slip_host, cfg->slip_port);
    else
        iigs_slip_stop();       /* the //e's outlives it */
    return 1;
}

void iigshost_core_stop(void)
{
    int i;
    if (!g_running) return;
    g_running = 0;
    if (g_fujinet) iigs_slip_stop();
    if (setjmp(g_exit_jmp) == 0) {
        g_exit_armed = 1;
        for (i = 0; i < IIGSHOST_DRIVE_COUNT; i++) {
            g_disk[i][0] = '\0';
            drive_load((iigshost_drive)i);      /* flushes and closes */
        }
    }
    g_exit_armed = 0;
    bram_save();
}

void iigshost_ctrl_reset(void)
{
    if (!g_running) return;
    if (setjmp(g_exit_jmp) == 0) {
        g_exit_armed = 1;
        do_reset();
        clear_halt();
    }
    g_exit_armed = 0;
}

void iigshost_power_cycle(void)
{
    if (!g_running) return;
    if (setjmp(g_exit_jmp) == 0) {
        g_exit_armed = 1;
        bram_save();
        cold_start();
    }
    g_exit_armed = 0;
}

static void drain_input(void)
{
    for (;;) {
        input_event e;
        pthread_mutex_lock(&g_in_mtx);
        if (g_q_len == 0) {
            pthread_mutex_unlock(&g_in_mtx);
            return;
        }
        e = g_queue[g_q_head];
        g_q_head = (g_q_head + 1) % QUEUE_LEN;
        g_q_len--;
        pthread_mutex_unlock(&g_in_mtx);
        switch (e.type) {
        case EV_KEY:
            adb_update_c025_mask(&g_mainwin_kimage, (word32)e.c, 7);
            if (e.b >= 0)
                adb_physical_key_update(&g_mainwin_kimage, e.b, e.u, !e.a);
            break;
        case EV_MOUSE:
            adb_update_mouse(&g_mainwin_kimage, e.a, e.b, e.c, 0x1001);
            break;
        case EV_PASTE:
            adb_paste_add_buf(e.u);
            break;
        }
    }
}

/* The 560 dots of a //e mode and super hi-res's 640 span the same width of the
 * screen, but KEGS draws both a dot to the pixel, the old modes from the left.
 * So a screen of old modes goes out 560 wide, and one that mixes the two has its
 * old lines stretched. */
static int g_rect[4];

void iigshost_picture_rect(int *x, int *y, int *w, int *h)
{
    *x = g_rect[0]; *y = g_rect[1]; *w = g_rect[2]; *h = g_rect[3];
}

static void publish_frame(void)
{
    const int pitch = g_mainwin_kimage.a2_width_full;
    int shr = 0, old = 0, active, side, top, w, h, i, x;
    if (!g_frame_cb) return;
    for (i = 0; i < 200; i++) {
        if (g_a2_filt_stat[i] & ALL_STAT_SUPER_HIRES) shr++;
        else if (!(g_a2_filt_stat[i] & ALL_STAT_BORDER)) old++;
    }
    active = shr ? IIGSHOST_WIDTH : IIGSHOST_OLD_WIDTH;
    side = !g_border ? 0 : shr ? BORDER_WIDTH : BORDER_WIDTH * 560 / 640;
    top = g_border ? g_video_act_margin_top : 0;
    w = active + 2 * side;
    h = g_border ? IIGSHOST_BORDER_HEIGHT : IIGSHOST_HEIGHT;
    g_rect[0] = side; g_rect[1] = top; g_rect[2] = active; g_rect[3] = IIGSHOST_HEIGHT;
    for (i = 0; i < h; i++) {
        const word32 *src = g_mainwin_kimage.wptr +
                            (g_video_act_margin_top - top + i) * pitch;
        const int line = (i - top) >> 1;
        uint32_t *dst = g_frame + i * w;
        if (shr && old && i >= top && line < 200 &&
            !(g_a2_filt_stat[line] & (ALL_STAT_SUPER_HIRES | ALL_STAT_BORDER))) {
            memcpy(dst, src + g_video_act_margin_left - side, (size_t)side * 4);
            for (x = 0; x < active; x++)
                dst[side + x] = src[g_video_act_margin_left + x * 7 / 8];
            for (x = side + active; x < w; x++) dst[x] = src[pitch - 1];
        } else {
            memcpy(dst, src + g_video_act_margin_left - side, (size_t)w * 4);
        }
    }
    g_frame_cb(g_frame, w, h, g_frame_user);
}

int iigs_frame_begin(void)
{
    if (!g_running) return 0;
    iigs_apply_watches();
    if (setjmp(g_exit_jmp)) {
        g_exit_armed = 0;
        g_running = 0;
        return 0;
    }
    g_exit_armed = 1;
    drain_input();
    g_exit_armed = 0;
    if (g_frame_open) return 1;
    g_frame_open = 1;

    g_virtual_base += 1.0 / VBL_RATE;
    g_virtual_from = mono_now();
    /* Unlimited speed settles where a frame's work takes this much of it; the
     * rest is for the frame copy and the thread's own pacing. */
    g_dtime_expected = g_virtual_base + 0.75 / VBL_RATE;
    g_frame_cycs = g_dadjcycs;
    return 1;
}

int iigs_run_cpu(int single_step)
{
    static dword64 vbl;         /* static: set before a longjmp may return */
    if (!g_running) return 1;
    iigs_apply_watches();
    vbl = g_last_vbl_dfcyc;
    if (setjmp(g_exit_jmp)) {
        g_exit_armed = 0;
        g_iigs_in_cpu = 0;
        g_running = 0;
        return 1;
    }
    g_exit_armed = 1;
    g_stepping = single_step;
    g_iigs_in_cpu = 1;
    run_a2_one_vbl();
    g_iigs_in_cpu = 0;
    g_stepping = 0;
    g_exit_armed = 0;
    return g_last_vbl_dfcyc != vbl;
}

void iigs_clock_hold(int hold)
{
    static double since;
    if (hold) since = mono_now();
    else g_virtual_from += mono_now() - since;
}

void iigs_publish_partial(void)
{
    unsigned line, horz;
    if (!g_running) return;
    iigshost_get_beam(&line, &horz);
    video_update_through_line(line > 199 ? 199 : (int)line);
    publish_frame();
}

void iigs_frame_end(int done)
{
    if (!g_running || !done) return;
    g_frame_open = 0;
    if (setjmp(g_exit_jmp)) {
        g_exit_armed = 0;
        g_running = 0;
        return;
    }
    g_exit_armed = 1;
    video_update();
    video_out_done(&g_mainwin_kimage);
    g_vbl_count++;
    g_exit_armed = 0;

    g_mhz_cycs += g_dadjcycs - g_frame_cycs;
    if (++g_mhz_frames >= 60) {
        g_mhz = g_mhz_cycs / g_mhz_frames * VBL_RATE / 1e6;
        g_mhz_cycs = 0;
        g_mhz_frames = 0;
        bram_save();
    }
    publish_frame();
}

void iigshost_core_run_frame(void)
{
    if (iigs_frame_begin()) iigs_frame_end(iigs_run_cpu(0));
}

/****************************************************************************/
/** Audio and input, other threads                                         **/
/****************************************************************************/

int iigshost_fill_audio(int16_t *out, int max_samples)
{
    int got;
    if (!out || max_samples <= 0) return 0;
    got = AR_LOAD_RLX(g_audio_active) && g_inited
              ? audioring_pull(&g_ring, out, max_samples / 2, TARGET_FRAMES,
                               EMERGENCY_FRAMES)
              : 0;
    memset(out + got * 2, 0, (size_t)(max_samples - got * 2) * sizeof(int16_t));
    return max_samples;
}

void iigshost_audio_set_active(int active) { AR_STORE(g_audio_active, active != 0); }
void iigshost_clear_audio(void) { audioring_flush(&g_ring); }

static void push(input_event e)
{
    pthread_mutex_lock(&g_in_mtx);
    if (e.type == EV_MOUSE && g_q_len) {        /* merge motion */
        input_event *l = &g_queue[(g_q_head + g_q_len - 1) % QUEUE_LEN];
        if (l->type == EV_MOUSE && l->c == e.c) {
            l->a += e.a;
            l->b += e.b;
            pthread_mutex_unlock(&g_in_mtx);
            return;
        }
    }
    if (g_q_len < QUEUE_LEN)
        g_queue[(g_q_head + g_q_len++) % QUEUE_LEN] = e;
    pthread_mutex_unlock(&g_in_mtx);
}

void iigshost_key(int down, int code, uint32_t unicode, int mods)
{
    input_event e = { EV_KEY, down != 0, code, mods, unicode };
    push(e);
}

void iigshost_mouse(int dx, int dy, int button)
{
    input_event e = { EV_MOUSE, dx, dy, button != 0, 0 };
    push(e);
}

void iigshost_paste(const char *text)
{
    for (; text && *text; text++) {
        input_event e = { EV_PASTE, 0, 0, 0, (unsigned char)*text };
        push(e);
    }
}

void iigshost_set_paddle(int axis, int value)
{
    if (axis < 0 || axis > 3) return;
    pthread_mutex_lock(&g_in_mtx);
    g_axis[axis] = value;
    pthread_mutex_unlock(&g_in_mtx);
}

void iigshost_set_paddle_button(int button, int down)
{
    if (button < 0 || button > 3) return;
    pthread_mutex_lock(&g_in_mtx);
    g_button[button] = down != 0;
    pthread_mutex_unlock(&g_in_mtx);
}
