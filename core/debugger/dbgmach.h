/*
 * dbgmach -- what the engine needs from the machine it debugs: AppleWin (][ to
 * //e) or KEGS (the IIgs). Not installed. All of it belongs to the emulator
 * thread, or to any thread while that one is parked; reads tolerate a running
 * machine.
 *
 * Copyright (C) 2026 Thomas Cherryhomes
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#ifndef APPLE2_DBGMACH_H
#define APPLE2_DBGMACH_H

#include <stdint.h>

typedef struct {
    uint32_t pc;                /* 24 bits on the IIgs */
    int sp, a, x, y, p;         /* sp: $01xx on an 8-bit CPU */
    int d, dbr, e;              /* the 65816's; e: emulation mode */
    int jammed;                 /* an NMOS jam, or STP */
    uint64_t cycles;
    int line, horz;
    uint32_t frame;
} dbg_regs;

typedef void (*dbg_access_fn)(uint32_t addr, uint8_t value, int write);

/* The memory soft switches in APPLE2HOST_MF_* terms, the video ones in
 * APPLE2HOST_VF_* (apple2_host.h). */
typedef struct dbg_machine {
    int is816;
    uint32_t mask;              /* the highest address */
    void (*read)(uint32_t addr, uint8_t *dst, unsigned n);
    void (*write)(uint32_t addr, const uint8_t *src, unsigned n);
    void (*get_regs)(dbg_regs *r);
    void (*set_regs)(const dbg_regs *r);
    int  (*is_65c02)(void);

    /* One frame. step runs an instruction and returns its cycles, 0 when an
     * interrupt was taken instead; `done` says the frame is over. run_out (NULL if there is none) runs what is left of
     * it at full speed. */
    void (*frame_begin)(void);
    unsigned (*step)(int *done);
    unsigned (*run_out)(int *done);
    void (*frame_end)(void);
    void (*park)(void);         /* stopping: show the screen so far */
    void (*unpark)(void);

    /* fn sees data accesses in the ranges (and may see others); count 0 removes
     * it. */
    void (*watch)(const uint32_t (*ranges)[2], int count, dbg_access_fn fn);

    uint32_t (*mem_mode)(void);
    uint32_t (*video_mode)(void);
    int  (*altcharset)(void);
    int  (*has_aux)(void);
    /* What the video hardware reads: aux 0 or 1, $0000-$FFFF. */
    unsigned (*video_ram)(int aux, uint16_t addr, uint8_t *out, unsigned n);
    unsigned (*cycles_per_frame)(void);
    unsigned (*lines_per_frame)(void);
    /* is816: super hi-res on, the text colours ($C022: text high, background
     * low), and the picture inside the frame's border. */
    void (*video_extra)(int *shr, int *c022, int rect[4]);
    int  (*slot_card)(int slot, char *name, int namesz);
    const char *(*model)(void);
    unsigned (*ram_banks)(void);            /* is816: 64K banks from $00 up */
    /* is816: the registers no //e has, as text lines for the Slots & I/O tab */
    void (*extra_text)(char *dst, int dstsz);
    /* APPLE2HOST_BANKSTORE_* */
    int  (*bank_present)(int store);
    unsigned (*bank_read)(int store, unsigned off, uint8_t *out, unsigned n);
    unsigned (*bank_write)(int store, unsigned off, const uint8_t *in, unsigned n);
} dbg_machine;

extern const dbg_machine dbg_applewin, dbg_iigs;

#endif
