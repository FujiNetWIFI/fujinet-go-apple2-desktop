/*
 * See dbgmach.h.
 *
 * Copyright (C) 2026 Thomas Cherryhomes
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "dbgmach.h"

#include <stdio.h>
#include <string.h>

#include "apple2_host.h"
#include "iigs_host.h"

/* ---- AppleWin ---------------------------------------------------------------- */

#define BATCH_CYC 1023      /* the cards catch up every ~1ms, as AppleWin does */

static unsigned g_spent, g_batch;
static dbg_access_fn g_aw_fn;

static void aw_read(uint32_t a, uint8_t *dst, unsigned n)
{
    for (; n--; a++) apple2host_read_mem((uint16_t)a, dst++, 1);
}

static void aw_write(uint32_t a, const uint8_t *src, unsigned n)
{
    for (; n--; a++) apple2host_write_mem((uint16_t)a, src++, 1);
}

static void aw_get_regs(dbg_regs *r)
{
    apple2host_regs h;
    unsigned line = 0, horz = 0;
    const unsigned cpf = apple2host_cycles_per_frame();

    memset(r, 0, sizeof *r);
    apple2host_get_regs(&h);
    apple2host_get_beam(&line, &horz);
    r->pc = h.pc;
    r->sp = 0x100 | (h.sp & 0xFF);
    r->a = h.a; r->x = h.x; r->y = h.y;
    r->p = h.ps | 0x20;
    r->jammed = h.jammed;
    r->cycles = apple2host_cycles();
    r->line = (int)line;
    r->horz = (int)horz;
    r->frame = cpf ? (uint32_t)(r->cycles / cpf) : 0;
}

static void aw_set_regs(const dbg_regs *r)
{
    apple2host_regs h;
    apple2host_get_regs(&h);
    h.pc = (uint16_t)r->pc;
    h.sp = (uint16_t)(0x100 | (r->sp & 0xFF));
    h.a = (uint8_t)r->a; h.x = (uint8_t)r->x; h.y = (uint8_t)r->y;
    h.ps = (uint8_t)(r->p | 0x20);
    h.jammed = (uint8_t)r->jammed;
    apple2host_set_regs(&h);
}

static void aw_frame_begin(void)
{
    g_spent = g_batch = 0;
    apple2host_step_begin();
}

static void aw_catch_up(void)
{
    apple2host_step_work(g_batch);
    g_batch = 0;
}

static unsigned aw_step(int *done)
{
    unsigned c = apple2host_step_instruction();
    if (!c) c = 1;
    g_batch += c;
    g_spent += c;
    if (g_batch >= BATCH_CYC) aw_catch_up();
    *done = g_spent >= apple2host_cycles_per_frame();
    return c;
}

static void aw_frame_end(void)
{
    aw_catch_up();
    apple2host_step_end();
}

static void aw_park(void)
{
    aw_catch_up();
    apple2host_present_screen();
}

static void aw_unpark(void) { }

static void aw_access(uint16_t addr, uint8_t value, int write)
{
    if (g_aw_fn) g_aw_fn(addr, value, write);
}

static void aw_watch(const uint32_t (*ranges)[2], int count, dbg_access_fn fn)
{
    (void)ranges;               /* the hook sees every access */
    g_aw_fn = count ? fn : NULL;
    apple2host_set_access_hook(count ? aw_access : NULL);
}

const dbg_machine dbg_applewin = {
    .mask = 0xFFFF,
    .read = aw_read,
    .write = aw_write,
    .get_regs = aw_get_regs,
    .set_regs = aw_set_regs,
    .is_65c02 = apple2host_is_65c02,
    .frame_begin = aw_frame_begin,
    .step = aw_step,
    .frame_end = aw_frame_end,
    .park = aw_park,
    .unpark = aw_unpark,
    .watch = aw_watch,
    .mem_mode = apple2host_mem_mode,
    .video_mode = apple2host_video_mode,
    .altcharset = apple2host_altcharset,
    .has_aux = apple2host_has_aux,
    .video_ram = apple2host_read_video_ram,
    .cycles_per_frame = apple2host_cycles_per_frame,
    .lines_per_frame = apple2host_lines_per_frame,
    .slot_card = apple2host_slot_card,
    .model = apple2host_model_name,
    .bank_present = apple2host_bank_present,
    .bank_read = apple2host_bank_read,
    .bank_write = apple2host_bank_write,
};

/* ---- the IIgs ------------------------------------------------------------------ */

static void gs_get_regs(dbg_regs *r)
{
    iigshost_regs h;
    unsigned line, horz;

    memset(r, 0, sizeof *r);
    iigshost_get_regs(&h);
    iigshost_get_beam(&line, &horz);
    r->pc = h.pc; r->sp = h.sp;
    r->a = h.a; r->x = h.x; r->y = h.y; r->p = h.p;
    r->d = h.d; r->dbr = h.dbr; r->e = h.e;
    r->jammed = h.stopped;
    r->cycles = iigshost_cycles();
    r->line = (int)line;
    r->horz = (int)horz;
    r->frame = iigshost_frame_count();
}

static void gs_set_regs(const dbg_regs *r)
{
    iigshost_regs h;
    iigshost_get_regs(&h);
    h.pc = r->pc; h.sp = (uint16_t)r->sp;
    h.a = (uint16_t)r->a; h.x = (uint16_t)r->x; h.y = (uint16_t)r->y;
    h.p = (uint8_t)r->p; h.d = (uint16_t)r->d; h.dbr = (uint8_t)r->dbr;
    h.e = r->e;
    h.stopped = r->jammed;
    iigshost_set_regs(&h);
}

static int yes(void) { return 1; }

static uint32_t gs_mem_mode(void)
{
    iigshost_switches s;
    iigshost_get_switches(&s);
    return (s.store80 ? APPLE2HOST_MF_80STORE : 0) |
           (s.hires ? APPLE2HOST_MF_HIRES : 0) |
           (s.page2 ? APPLE2HOST_MF_PAGE2 : 0) |
           (s.c068 & 0x80 ? APPLE2HOST_MF_ALTZP : 0) |
           (s.c068 & 0x20 ? APPLE2HOST_MF_RAMRD : 0) |
           (s.c068 & 0x10 ? APPLE2HOST_MF_RAMWRT : 0) |
           (s.c068 & 0x08 ? 0 : APPLE2HOST_MF_HIGHRAM) |
           (s.c068 & 0x04 ? APPLE2HOST_MF_BANK2 : 0) |
           (s.c068 & 0x01 ? APPLE2HOST_MF_INTCXROM : 0) |
           (s.c02d & 0x08 ? APPLE2HOST_MF_SLOTC3ROM : 0) |
           (s.lc_write ? APPLE2HOST_MF_WRITERAM : 0);
}

static uint32_t gs_video_mode(void)
{
    iigshost_switches s;
    iigshost_get_switches(&s);
    return (s.col80 ? APPLE2HOST_VF_80COL : 0) |
           (s.an3 ? 0 : APPLE2HOST_VF_DHIRES) |
           (s.hires ? APPLE2HOST_VF_HIRES : 0) |
           (s.store80 ? APPLE2HOST_VF_80STORE : 0) |
           (s.mixed ? APPLE2HOST_VF_MIXED : 0) |
           (s.page2 ? APPLE2HOST_VF_PAGE2 : 0) |
           (s.text ? APPLE2HOST_VF_TEXT : 0);
}

static int gs_altcharset(void)
{
    iigshost_switches s;
    iigshost_get_switches(&s);
    return s.altcharset;
}

/* The screen is always the slow banks, $E0 and $E1. */
static unsigned gs_video_ram(int aux, uint16_t addr, uint8_t *out, unsigned n)
{
    return iigshost_read_ram(0, (aux ? 0x10000u : 0) + addr, out, n);
}

static unsigned gs_cycles_per_frame(void) { return IIGSHOST_CYCLES_PER_FRAME; }
static unsigned gs_lines_per_frame(void) { return IIGSHOST_CYCLES_PER_FRAME / 65; }

static void gs_video_extra(int *shr, int *c022, int rect[4])
{
    iigshost_switches s;
    iigshost_get_switches(&s);
    *shr = (s.c029 & 0x80) != 0;
    *c022 = s.c022;
    iigshost_picture_rect(&rect[0], &rect[1], &rect[2], &rect[3]);
}

static int gs_slot_card(int slot, char *name, int namesz)
{
    static const char *const k[8] = {
        "", "Printer port", "Modem port", "80-column text", "Mouse",
        "SmartPort (3.5\" drives)", "Disk II (5.25\" drives)", "SmartPort",
    };
    const int fuji = slot == 7 && iigshost_fujinet_enabled();
    snprintf(name, (size_t)namesz, "%s",
             slot < 0 || slot > 7 ? "" : fuji ? "FujiNet SmartPort" : k[slot]);
    return fuji;
}

static const char *gs_model(void)
{
    return iigshost_rom_version() == 3 ? "Apple IIgs, ROM 03" : "Apple IIgs, ROM 01";
}

static void gs_extra_text(char *dst, int dstsz)
{
    static const char *const color[16] = {
        "black", "deep red", "dark blue", "purple", "dark green", "dark gray",
        "medium blue", "light blue", "brown", "orange", "light gray", "pink",
        "light green", "yellow", "aquamarine", "white",
    };
    iigshost_switches s;
    iigshost_get_switches(&s);
    snprintf(dst, (size_t)dstsz,
             "\nIIgs registers\n"
             "  C022    $%02X  text %s on %s\n"
             "  C029    $%02X  super hi-res %s, double hi-res %s\n"
             "  C034    border %s\n"
             "  C035    $%02X  shadowed:%s%s%s%s%s%s\n"
             "  C036    $%02X  %s\n"
             "  C068    $%02X  memory state\n",
             s.c022, color[s.c022 >> 4], color[s.c022 & 15],
             s.c029, s.c029 & 0x80 ? "on" : "off",
             s.c029 & 0x20 ? "monochrome" : "color",
             color[s.c034 & 15],
             s.c035, s.c035 & 1 ? "" : " text 1", s.c035 & 0x20 ? "" : " text 2",
             s.c035 & 2 ? "" : " hi-res 1", s.c035 & 4 ? "" : " hi-res 2",
             s.c035 & 8 ? "" : " super hi-res", s.c035 & 0x40 ? "" : " I/O and LC",
             s.c036, s.c036 & 0x80 ? "fast" : "1 MHz", s.c068);
}

static int gs_bank_present(int store)
{
    return store >= 0 && store <= APPLE2HOST_BANKSTORE_ROM;
}

/* The language card's 16K is the top of each 64K here as well, in the same
 * order: bank 1, bank 2, $E000. */
static int gs_store(int store, unsigned off, unsigned n, uint32_t *at)
{
    if (store < 0 || store > APPLE2HOST_BANKSTORE_LCAUX ||
        off >= APPLE2HOST_BANKSTORE_SIZE(store) ||
        n > APPLE2HOST_BANKSTORE_SIZE(store) - off)
        return 0;
    *at = off + (store >= APPLE2HOST_BANKSTORE_LCMAIN ? 0xC000 : 0) +
          (store & 1 ? 0x10000 : 0);
    return 1;
}

static unsigned gs_bank_read(int store, unsigned off, uint8_t *out, unsigned n)
{
    uint32_t at;
    if (store == APPLE2HOST_BANKSTORE_ROM)
        return off < 0x4000 ? iigshost_read_rom(0x3C000 + off, out, n) : 0;
    return gs_store(store, off, n, &at) ? iigshost_read_ram(1, at, out, n) : 0;
}

static unsigned gs_bank_write(int store, unsigned off, const uint8_t *in, unsigned n)
{
    uint32_t at;
    return gs_store(store, off, n, &at) ? iigshost_write_ram(1, at, in, n) : 0;
}

const dbg_machine dbg_iigs = {
    .is816 = 1,
    .mask = 0xFFFFFF,
    .read = iigshost_read_mem,
    .write = iigshost_write_mem,
    .get_regs = gs_get_regs,
    .set_regs = gs_set_regs,
    .is_65c02 = yes,
    .frame_begin = iigshost_step_begin,
    .step = iigshost_step,
    .run_out = iigshost_run_out,
    .frame_end = iigshost_step_end,
    .park = iigshost_park,
    .unpark = iigshost_unpark,
    .watch = iigshost_set_watches,
    .mem_mode = gs_mem_mode,
    .video_mode = gs_video_mode,
    .altcharset = gs_altcharset,
    .has_aux = yes,
    .video_ram = gs_video_ram,
    .cycles_per_frame = gs_cycles_per_frame,
    .lines_per_frame = gs_lines_per_frame,
    .video_extra = gs_video_extra,
    .slot_card = gs_slot_card,
    .model = gs_model,
    .ram_banks = iigshost_ram_banks,
    .extra_text = gs_extra_text,
    .bank_present = gs_bank_present,
    .bank_read = gs_bank_read,
    .bank_write = gs_bank_write,
};
