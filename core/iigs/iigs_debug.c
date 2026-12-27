/*
 * The debugger's side of iigs_host.h: registers, single steps, watched
 * addresses, and memory read around the soft switches.
 *
 * Copyright (C) 2026 Thomas Cherryhomes
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#define IIGS_HOST_SOURCE
#include "kegs_prefix.h"
#include "defc.h"

#include <pthread.h>

#include "iigs_host.h"
#include "iigs_internal.h"

extern Engine_reg engine;
extern Page_info page_info_rd_wr[];
extern byte *g_memory_ptr, *g_slow_memory_ptr, *g_rom_fc_ff_ptr, *g_rom_cards_ptr;
extern dword64 g_cur_dfcyc, g_last_vbl_dfcyc;
extern word32 g_mem_size_total;
extern word32 g_c023_val, g_c034_val, g_c035_shadow_reg, g_c036_val_speed;
extern word32 g_c02d_int_crom, g_c068_statereg;
extern int g_cur_a2_stat, g_vbl_count, g_num_breakpoints, g_stp_pending;
extern word32 g_irq_pending;
extern Break_point g_break_pts[];

/* ---- registers ---- */

void iigshost_get_regs(iigshost_regs *r)
{
    r->pc = engine.kpc & 0xffffff;
    r->a = (uint16_t)engine.acc;
    r->x = (uint16_t)engine.xreg;
    r->y = (uint16_t)engine.yreg;
    r->sp = (uint16_t)engine.stack;
    r->d = (uint16_t)engine.direct;
    r->dbr = (uint8_t)engine.dbank;
    r->p = (uint8_t)engine.psr;
    r->e = (engine.psr & 0x100) != 0;
    r->stopped = g_stp_pending;
}

void iigshost_set_regs(const iigshost_regs *r)
{
    word32 psr = r->p | (r->e ? 0x130 : 0);
    const word32 index = psr & 0x10 ? 0xff : 0xffff;
    engine.kpc = r->pc & 0xffffff;
    engine.acc = r->a;
    engine.xreg = r->x & index;
    engine.yreg = r->y & index;
    engine.stack = r->e ? 0x100 | (r->sp & 0xff) : r->sp;
    engine.direct = r->d;
    engine.dbank = r->dbr;
    engine.psr = psr;
    g_stp_pending = r->stopped;
}

/* ---- stepping ---- */

__thread int g_iigs_in_cpu;
static int g_done;

void iigshost_step_begin(void)
{
    g_done = !iigs_frame_begin();
}

static unsigned run(int single, int *frame_done)
{
    const dword64 from = g_cur_dfcyc;
    const int irq = single && g_irq_pending && !(engine.psr & 4);
    if (!g_done) g_done = iigs_run_cpu(single);
    *frame_done = g_done;
    if (irq) return 0;
    {   /* above 2.8 MHz an instruction can be less than one of these cycles */
        const unsigned n = (unsigned)((g_cur_dfcyc >> 16) - (from >> 16));
        return n ? n : 1;
    }
}

unsigned iigshost_step(int *frame_done) { return run(1, frame_done); }
unsigned iigshost_run_out(int *frame_done) { return run(0, frame_done); }
void iigshost_step_end(void) { iigs_frame_end(g_done); }

void iigshost_park(void)
{
    iigs_clock_hold(1);
    iigs_publish_partial();
}

void iigshost_unpark(void) { iigs_clock_hold(0); }

/* ---- watched addresses ---- */

int iigs_kegs_fetching;

static pthread_mutex_t g_watch_mtx = PTHREAD_MUTEX_INITIALIZER;
static uint32_t g_watch[MAX_BREAK_POINTS][2];
static int g_watch_count, g_watch_dirty;
static iigshost_access_cb g_watch_cb;


void iigshost_set_watches(const uint32_t (*ranges)[2], int count,
                          iigshost_access_cb cb)
{
    int i, n = 0;
    pthread_mutex_lock(&g_watch_mtx);
    for (i = 0; i < count; i++) {
        if (n < MAX_BREAK_POINTS) {
            g_watch[n][0] = ranges[i][0];
            g_watch[n++][1] = ranges[i][1];
        } else {        /* KEGS's table is full: the last entry spans the rest */
            uint32_t *w = g_watch[n - 1];
            if (ranges[i][0] < w[0]) w[0] = ranges[i][0];
            if (ranges[i][1] > w[1]) w[1] = ranges[i][1];
        }
    }
    g_watch_count = n;
    g_watch_cb = cb;
    __atomic_store_n(&g_watch_dirty, 1, __ATOMIC_RELEASE);
    pthread_mutex_unlock(&g_watch_mtx);
}

void iigs_apply_watches(void)
{
    int i;
    if (!__atomic_load_n(&g_watch_dirty, __ATOMIC_ACQUIRE)) return;
    pthread_mutex_lock(&g_watch_mtx);
    g_watch_dirty = 0;
    g_num_breakpoints = g_watch_count;
    for (i = 0; i < g_watch_count; i++) {
        g_break_pts[i].start_addr = g_watch[i][0] & 0xffffff;
        g_break_pts[i].end_addr = g_watch[i][1] & 0xffffff;
        g_break_pts[i].acc_type = 3;
    }
    pthread_mutex_unlock(&g_watch_mtx);
    setup_pageinfo();
}

void iigs_kegs_access(unsigned addr, unsigned val, int write)
{
    if (g_iigs_in_cpu && !iigs_kegs_fetching && g_watch_cb)
        g_watch_cb(addr & 0xffffff, (uint8_t)val, write);
}

/* ---- memory ---- */

static int is_io(uint32_t addr)
{
    const uint32_t bank = addr >> 16, off = addr & 0xffff;
    if (bank != 0 && bank != 1 && bank != 0xe0 && bank != 0xe1) return 0;
    return (off >= 0xc000 && off < 0xc100) || off == 0xcfff;
}

static uint8_t peek(uint32_t addr)
{
    const byte *stat = GET_PAGE_INFO_RD(addr >> 8);
    const word32 flags = PTR2WORD(stat) & 0xff;
    const uint32_t bank = addr >> 16, off = addr & 0xffff;

    if (is_io(addr)) return 0;
    if (!(flags & BANK_IO2_TMP)) return stat[(int)(addr & 0xff) - (int)flags];
    /* Slot space KEGS wants to see being read: the ROM behind it. */
    if ((bank < 2 || (bank & 0xfe) == 0xe0) && off >= 0xc100 && off < 0xd000) {
        if (off < 0xc800 && !(g_c068_statereg & 1) &&
            (g_c02d_int_crom & (1u << ((off >> 8) & 0xf))))
            return g_rom_cards_ptr[off - 0xc000];
        return g_rom_fc_ff_ptr[0x30000 + off];
    }
    return 0;
}

void iigshost_read_mem(uint32_t addr, uint8_t *out, unsigned len)
{
    const int up = iigshost_rom_version() != 0;
    for (; len--; addr++) *out++ = up ? peek(addr & 0xffffff) : 0;
}

void iigshost_write_mem(uint32_t addr, const uint8_t *in, unsigned len)
{
    if (!iigshost_rom_version()) return;
    for (; len--; addr++, in++) {
        const uint32_t a = addr & 0xffffff;
        const word32 flags = PTR2WORD(GET_PAGE_INFO_WR(a >> 8)) & 0xff;
        if (!is_io(a) && !(flags & BANK_IO2_TMP)) set_memory_c(a, *in, 0);
    }
}

static byte *ram(int fast) { return fast ? g_memory_ptr : g_slow_memory_ptr; }

unsigned iigshost_read_ram(int fast, uint32_t off, uint8_t *out, unsigned len)
{
    if (!iigshost_rom_version() || off >= 0x20000 || len > 0x20000 - off) {
        memset(out, 0, len);
        return 0;
    }
    memcpy(out, ram(fast) + off, len);
    return len;
}

unsigned iigshost_write_ram(int fast, uint32_t off, const uint8_t *in, unsigned len)
{
    if (!iigshost_rom_version() || off >= 0x20000 || len > 0x20000 - off) return 0;
    memcpy(ram(fast) + off, in, len);
    return len;
}

unsigned iigshost_read_rom(uint32_t off, uint8_t *out, unsigned len)
{
    if (!iigshost_rom_version() || off >= 0x40000 || len > 0x40000 - off) {
        memset(out, 0, len);
        return 0;
    }
    memcpy(out, g_rom_fc_ff_ptr + off, len);
    return len;
}

/* ---- state ---- */

uint64_t iigshost_cycles(void) { return g_cur_dfcyc >> 16; }
unsigned iigshost_frame_count(void) { return (unsigned)g_vbl_count; }
unsigned iigshost_ram_banks(void) { return g_mem_size_total >> 16; }

void iigshost_get_beam(unsigned *line, unsigned *horz)
{
    const dword64 in = g_cur_dfcyc > g_last_vbl_dfcyc
                           ? (g_cur_dfcyc - g_last_vbl_dfcyc) >> 16 : 0;
    *line = (unsigned)(in / 65);
    *horz = (unsigned)(in % 65);
    if (*line > 261) *line = 261;
}

void iigshost_get_switches(iigshost_switches *s)
{
    const word32 st = (word32)g_cur_a2_stat;
    s->text = (st & ALL_STAT_TEXT) != 0;
    s->mixed = (st & ALL_STAT_MIX_T_GR) != 0;
    s->page2 = (st & ALL_STAT_PAGE2) != 0;
    s->hires = (st & ALL_STAT_HIRES) != 0;
    s->col80 = (st & ALL_STAT_VID80) != 0;
    s->store80 = (st & ALL_STAT_ST80) != 0;
    s->altcharset = (st & ALL_STAT_ALTCHARSET) != 0;
    s->an3 = (st & ALL_STAT_ANNUNC3) != 0;
    s->c022 = (uint8_t)(st >> BIT_ALL_STAT_BG_COLOR);
    s->c023 = (uint8_t)g_c023_val;
    s->c029 = (st & ALL_STAT_SUPER_HIRES ? 0x80 : 0) |
              (st & ALL_STAT_DIS_COLOR_DHIRES ? 0x20 : 0);
    s->c02d = (uint8_t)g_c02d_int_crom;
    s->c034 = (uint8_t)g_c034_val;
    s->c035 = (uint8_t)g_c035_shadow_reg;
    s->c036 = (uint8_t)g_c036_val_speed;
    s->c068 = (uint8_t)g_c068_statereg;
    s->lc_write = (g_c068_statereg & 0x200) != 0;
}
