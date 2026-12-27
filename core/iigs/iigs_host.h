/*
 * iigshost -- the Apple IIgs, on KEGS. Same shape as apple2_host.h, so the
 * session drives either machine through one table (core/src/machine.h).
 *
 * KEGS is all globals and initialises once per process; a later start loads
 * the ROM again, clears memory and resets, the path KEGS itself takes when its
 * ROM file changes.
 *
 * Everything runs on the emulator thread except where noted.
 *
 * Copyright (C) 2026 Thomas Cherryhomes
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#ifndef IIGS_HOST_H
#define IIGS_HOST_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The picture without and with the border; the widths are 560 and 616 when no
 * line of it is super hi-res. Either way it fills the same screen. */
#define IIGSHOST_OLD_WIDTH      560
#define IIGSHOST_OLD_BORDER_WIDTH 616
#define IIGSHOST_WIDTH          640
#define IIGSHOST_HEIGHT         400
#define IIGSHOST_BORDER_WIDTH   704
#define IIGSHOST_BORDER_HEIGHT  462

typedef enum {
    IIGSHOST_SPEED_1MHZ = 0,
    IIGSHOST_SPEED_NORMAL,      /* 2.8 MHz */
    IIGSHOST_SPEED_ZIP8,
    IIGSHOST_SPEED_ZIP16,
    IIGSHOST_SPEED_ZIP32,
    IIGSHOST_SPEED_ZIP64,
    IIGSHOST_SPEED_ZIP128,
    IIGSHOST_SPEED_UNLIMITED,
    IIGSHOST_SPEED_COUNT
} iigshost_speed;

/* The memory card sizes offered, in MB, ending with -1. */
extern const int iigshost_memory_sizes[];

typedef enum {
    IIGSHOST_DRIVE_35_1 = 0, IIGSHOST_DRIVE_35_2,     /* slot 5 */
    IIGSHOST_DRIVE_525_1, IIGSHOST_DRIVE_525_2,       /* slot 6 */
    IIGSHOST_DRIVE_HD_1, IIGSHOST_DRIVE_HD_2,         /* slot 7, after FujiNet */
    IIGSHOST_DRIVE_COUNT
} iigshost_drive;

typedef struct {
    const uint8_t *rom;             /* 128K (ROM 01) or 256K (ROM 03) */
    size_t rom_size;
    int memory_mb;                  /* on the expansion card */
    iigshost_speed speed;
    int border;                     /* show it */
    const char *bram_path;          /* battery RAM file; NULL = not kept */
    const char *disk[IIGSHOST_DRIVE_COUNT];  /* NULL or "" = empty */
    int fujinet;                    /* FujiNet in slot 7 */
    int hd_first;                   /* the hard disk images ahead of FujiNet */
    const char *slip_host;
    int slip_port;
} iigshost_config;

/* 0 on failure, with iigshost_last_error() set. */
int  iigshost_core_start(const iigshost_config *cfg);
void iigshost_core_stop(void);
void iigshost_core_run_frame(void);
double iigshost_frame_rate(void);
const char *iigshost_last_error(void);

void iigshost_ctrl_reset(void);
void iigshost_power_cycle(void);

void iigshost_set_speed(iigshost_speed speed);
void iigshost_set_border(int on);
/* The measured CPU speed over the last second, in MHz (what the guest got,
 * whatever the setting asked for). */
double iigshost_effective_mhz(void);

/* Insert `path`, or empty the drive with NULL/"". Hard disks take effect at the
 * next power cycle. 0 when the image cannot be opened. */
int  iigshost_set_disk(iigshost_drive drive, const char *path);

/* The 24-bit address space as the CPU sees it now. The soft switches and empty
 * space read as 0 and are not written: a look must not flip one. */
void iigshost_read_mem(uint32_t addr, uint8_t *out, unsigned len);
void iigshost_write_mem(uint32_t addr, const uint8_t *in, unsigned len);

/* ---- debugger seam: emulator thread, or any thread while it is parked ---- */
typedef struct {
    uint32_t pc;                /* bank in bits 16-23 */
    uint16_t a, x, y, sp, d;    /* a: all 16 bits, whatever M says */
    uint8_t  dbr, p;
    int      e;                 /* emulation mode */
    int      stopped;           /* STP ran; a reset restarts it */
} iigshost_regs;
void iigshost_get_regs(iigshost_regs *r);
void iigshost_set_regs(const iigshost_regs *r);

/* One frame in single steps, in place of iigshost_core_run_frame():
 * step_begin, then step or run_out until *frame_done, then step_end. A step is
 * one instruction, or the entry to an interrupt handler. Both return 1 MHz
 * cycles, the interrupt entry 0. step_end before the frame is done leaves it open for whichever call
 * comes next. */
void iigshost_step_begin(void);
unsigned iigshost_step(int *frame_done);
unsigned iigshost_run_out(int *frame_done);     /* the rest, at full speed */
void iigshost_step_end(void);
/* Stopped mid-frame: publish the screen as far as it is drawn, and keep the
 * wait out of the speed sums. */
void iigshost_park(void);
void iigshost_unpark(void);

/* Data accesses inside the ranges go to `cb`: reads with the value read, writes
 * before they happen. Past some 30 ranges it may see others too. Applied on the
 * emulator thread at the next step. */
typedef void (*iigshost_access_cb)(uint32_t addr, uint8_t value, int write);
void iigshost_set_watches(const uint32_t (*ranges)[2], int count,
                          iigshost_access_cb cb);

uint64_t iigshost_cycles(void);         /* 1 MHz cycles since power-on */
#define IIGSHOST_CYCLES_PER_FRAME 17030
void iigshost_get_beam(unsigned *line, unsigned *horz);
unsigned iigshost_frame_count(void);
/* The part of the last frame inside the border. */
void iigshost_picture_rect(int *x, int *y, int *w, int *h);
unsigned iigshost_ram_banks(void);      /* 64K banks from $00 up */

/* The registers behind the soft switches, by their $C0xx address. */
typedef struct {
    uint8_t c022, c023, c029, c02d, c034, c035, c036, c068;
    int lc_write;               /* language card RAM takes writes */
    /* the //e's video switches; an3: set, so no double modes */
    int text, mixed, page2, hires, col80, store80, altcharset, an3;
} iigshost_switches;
void iigshost_get_switches(iigshost_switches *s);

/* RAM where it is, past the memory map: `fast` picks banks $00-$01 over
 * $E0-$E1, `off` runs over both ($00000-$1FFFF). The language card's RAM is at
 * $C000 (bank 1 of $D000), $D000 (bank 2) and $E000. */
unsigned iigshost_read_ram(int fast, uint32_t off, uint8_t *out, unsigned len);
unsigned iigshost_write_ram(int fast, uint32_t off, const uint8_t *in, unsigned len);
/* System ROM, 0 = $FC0000. */
unsigned iigshost_read_rom(uint32_t off, uint8_t *out, unsigned len);

int  iigshost_rom_version(void);        /* 1, 3, or 0 before the first start */
unsigned iigshost_memory_size(void);    /* total RAM, bytes */

/* Sinks, set before the start. The frame is XRGB8888 with no padding. */
typedef void (*iigshost_frame_cb)(const uint32_t *px, int w, int h, void *user);
typedef void (*iigshost_log_cb)(int level, const char *msg, void *user);
void iigshost_set_frame_sink(iigshost_frame_cb cb, void *user);
void iigshost_set_log_sink(iigshost_log_cb cb, void *user);

/* Audio: interleaved stereo int16 at 44100 Hz. Any one consumer thread. */
int  iigshost_fill_audio(int16_t *out, int max_samples);
void iigshost_audio_set_active(int active);
void iigshost_clear_audio(void);

/* Input, from any thread: queued and applied before the next frame. */
/* `code` is the ADB key code, `unicode` the character or 0. `mods` is
 * IIGSHOST_MOD_ bits as they stand with this event. */
#define IIGSHOST_MOD_SHIFT 1
#define IIGSHOST_MOD_CTRL  2
#define IIGSHOST_MOD_CAPS  4
#define IIGSHOST_KEY_COMMAND 0x37
#define IIGSHOST_KEY_OPTION  0x3a
void iigshost_key(int down, int code, uint32_t unicode, int mods);
void iigshost_mouse(int dx, int dy, int button);
void iigshost_paste(const char *text);
/* axis 0-3 (paddles), -32768..32767; button 0-3. */
void iigshost_set_paddle(int axis, int value);
void iigshost_set_paddle_button(int button, int down);

int  iigshost_fujinet_devices(void);
int  iigshost_fujinet_enabled(void);    /* slot 7 is FujiNet's */

#ifdef __cplusplus
}
#endif
#endif
