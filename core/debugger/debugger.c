/*
 * debugger.c -- the apple2debug engine (core/include/apple2debug.h).
 *
 * The session loop (core/src/session.c) hands each frame to
 * apple2debug_session_frame() while the engine is engaged (a debugger window
 * holds it attached), instead of running the frame through retro_run(). That
 * function steps the CPU one instruction at a time on the EMULATOR thread
 * through the machine's table (dbgmach.h: AppleWin, or KEGS for the IIgs), and
 * between instructions decides whether to stop. KEGS runs whole frames at full
 * speed while nothing needs watching. Stopping PARKS the emulator thread inside that function on
 * a condition variable until a window resumes it, so "stopped" means parked:
 *   - at each instruction boundary it records the trace, then checks, in
 *     order, a stop request, a watchpoint hit by the previous instruction, an
 *     enabled execute breakpoint at the PC, and what the current action
 *     (step, over, out, run-to, scanline, frame) is waiting for. The first
 *     instruction after a stop always runs, whatever sits at the PC;
 *   - READ and WRITE breakpoints use a data-access hook patched into
 *     AppleWin's running CPU loops (tools/applewin/patch-staged-tree.py,
 *     patch 18), and KEGS's watched pages. It is installed only while an enabled read/write breakpoint
 *     exists and the engine is attached. The hook only RECORDS candidates
 *     (address, value, old byte) on the emulator thread; after the
 *     instruction completes the engine evaluates the range and condition and,
 *     on a hit, stops at the next boundary -- after the accessing
 *     instruction, as on the sibling engines. Immediate-operand fetches are
 *     ignored; opcode and operand fetches, stack pushes/pulls and
 *     indirect-pointer fetches never reach the hook (AppleWin reads them
 *     through other macros), so they are not watched.
 * Detached, nothing is installed and the session runs retro_run() at full
 * speed.
 *
 * Threading. UI threads call the public API under d->mtx; the emulator loop
 * takes the same mutex at each boundary and never holds it while the CPU
 * runs. `live` is true while the machine exists (apple2debug_core_started()
 * .. apple2debug_core_gone(), called by the session on the emulator thread),
 * so no UI call touches memory the core has freed. The engine, its
 * breakpoints and its attach state outlive any number of machines; an
 * attached engine stops each new machine at its first instruction.
 *
 * The FujiNet trace stands apart: the session's sptrace records from session
 * start, attached or not.
 *
 * Copyright (C) 2026 Thomas Cherryhomes
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include <ctype.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "apple2_host.h"
#include "compat.h"
#include "dbgmach.h"
#include "debugger_internal.h"
#include "expr.h"
#include "m6502dasm.h"
#include "machine.h"
#include "session_internal.h"
#include "sptrace.h"

#define MAX_BP     128
#define TRACE_N    65536
#define MAX_CAND   32
#define BP_MEM     (APPLE2DEBUG_BP_READ | APPLE2DEBUG_BP_WRITE)
#define MX_KNOWN   0x80u

enum { ACT_RUN = 0, ACT_STEP, ACT_OVER, ACT_OUT, ACT_RUNTO, ACT_SCANLINE,
       ACT_FRAME };

typedef dbg_regs regs_t;

typedef struct {
    uint32_t addr;
    uint8_t value, old;
    int write;
} cand_t;

struct apple2debug {
    apple2session *s;
    const dbg_machine *m;   /* the machine: the running one, else the last */

    pthread_mutex_t mtx;
    pthread_cond_t cv;      /* parks the emulation thread */
    pthread_cond_t evcv;    /* the machine parked */

    int live;               /* the machine exists */
    int releasing;          /* the session is stopping the machine */

    int attached;
    int stopped;            /* the emulation thread is parked */
    int stop_req;           /* park at the next boundary */
    int executed;           /* an instruction ran since the last boundary check */
    int act;                /* what the machine does once released */
    long count;             /* instructions / lines / frames still to go */
    uint32_t target;
    int sp_guard;
    int last_line;
    int last_op;            /* the opcode that just ran */

    char reason[128];
    int reason_addr;
    unsigned generation;
    uint64_t stop_serial;

    void (*stop_cb)(void *ud, int kind, uint32_t pc);
    void *stop_ud;

    /* The breakpoint table, and what the hook looks up. */
    apple2debug_breakpoint bp[MAX_BP];
    int nbp, next_id, nwatch, nenabled;
    uint8_t page_bp[65536];     /* the types of the enabled breakpoints in each
                                   256-byte page of the 24-bit space */
    /* The 65816's M and X flags where the code last ran, by a hash of the
     * address: address << 8 | MX_KNOWN | the two flags. */
    uint32_t mx[65536];

    /* Hook-private (emulator thread). */
    volatile int cur_imm;       /* the running instruction is immediate */
    int ncand;
    cand_t cand[MAX_CAND];
    int pending;                /* a watchpoint fired during the instruction */
    char pend_reason[128];

    /* The expression context (mtx held while evaluating). */
    regs_t rs;
    long acc_value, acc_addr, acc_old;
    int in_access;

    pthread_mutex_t trace_mtx;
    int trace_on;
    apple2debug_trace *ring;    /* TRACE_N entries, allocated on first enable */
    int ring_head, ring_count;

    sym_tables syms;
};

static apple2debug *g_hook_d;   /* the engine the access hook feeds */

/* ---- small helpers ------------------------------------------------------------ */

static void bump_locked(apple2debug *d)
{
    d->generation++;
}

void apple2debug_touch(apple2debug *d)
{
    if (!d) return;
    pthread_mutex_lock(&d->mtx);
    bump_locked(d);
    pthread_mutex_unlock(&d->mtx);
}

static void set_err(char *err, int errsz, const char *msg)
{
    if (err && errsz > 0)
        snprintf(err, (size_t)errsz, "%s", msg);
}

static int digits(const apple2debug *d) { return d->m->is816 ? 6 : 4; }

static uint8_t peek(apple2debug *d, uint32_t addr)
{
    uint8_t b = 0xFF;
    if (d->live)
        d->m->read(addr, &b, 1);
    return b;
}

static void get_regs(apple2debug *d, regs_t *r)
{
    if (d->live)
        d->m->get_regs(r);
    else
        memset(r, 0, sizeof *r);
}

/* 1 for 8-bit A (bit 5) / index registers (bit 4) */
static int mx_of(const dbg_machine *m, const regs_t *r)
{
    return !m->is816 || r->e ? 0x30 : r->p & 0x30;
}

/* ---- expressions ------------------------------------------------------------------ */

const char *const apple2debug_reg_names[] = {
    "a", "x", "y", "p", "sp", "pc", "cf", "zf", "if", "df", "bf", "vf", "nf",
    "line", "frame", "cycles", "value", "old", "addr", NULL,
};
const char *const apple2debug_reg_names816[] = {
    "d", "dbr", "mf", "xf", "ef", NULL,
};

static uint8_t expr_read(void *user, uint32_t addr)
{
    return peek(user, addr);
}

static int bank_read_locked(apple2debug *d, int bank, uint32_t addr,
                            uint8_t *dst, int n);

static uint8_t expr_read_bank(void *user, int bank, uint32_t addr)
{
    uint8_t b = 0xFF;
    bank_read_locked(user, bank, addr, &b, 1);
    return b;
}

static int expr_name(void *user, const char *name, long *out)
{
    apple2debug *d = user;
    const regs_t *r = &d->rs;
    char n[16];
    size_t i;
    uint32_t addr;

    for (i = 0; name[i] && i + 1 < sizeof n; i++)
        n[i] = (char)((name[i] >= 'A' && name[i] <= 'Z') ? name[i] + 32 : name[i]);
    n[i] = '\0';
    if (name[i]) n[0] = '\0'; /* too long to be a register */

    if (!strcmp(n, "value") || !strcmp(n, "addr") || !strcmp(n, "old")) {
        if (!d->in_access)
            return 0;
        *out = n[0] == 'v' ? d->acc_value : n[0] == 'o' ? d->acc_old
                                                         : d->acc_addr;
        return 1;
    }
#define REG(s, v) if (!strcmp(n, s)) { *out = (v); return 1; }
    REG("a", r->a) REG("x", r->x) REG("y", r->y) REG("p", r->p)
    REG("sp", r->sp) REG("pc", r->pc)
    REG("cf", r->p & 1) REG("zf", (r->p >> 1) & 1) REG("if", (r->p >> 2) & 1)
    REG("df", (r->p >> 3) & 1) REG("bf", (r->p >> 4) & 1)
    REG("vf", (r->p >> 6) & 1) REG("nf", (r->p >> 7) & 1)
    REG("line", r->line) REG("frame", (long)r->frame)
    REG("cycles", (long)r->cycles)
    if (d->m->is816) {
        const int mx = mx_of(d->m, r);
        REG("d", r->d) REG("dbr", r->dbr) REG("ef", r->e)
        REG("mf", (mx >> 5) & 1) REG("xf", (mx >> 4) & 1)
    }
#undef REG
    if (symtabs_find(&d->syms, name, &addr)) {
        *out = addr;
        return 1;
    }
    return 0;
}

static int eval_locked(apple2debug *d, const char *text, long *out, char *err,
                       int errsz)
{
    expr_ctx ctx;

    ctx.name = expr_name;
    ctx.read8 = expr_read;
    ctx.read8b = expr_read_bank;
    ctx.user = d;
    get_regs(d, &d->rs);
    return expr_eval(text, &ctx, out, err, errsz);
}

int apple2debug_eval(apple2debug *d, const char *text, long *value, char *err,
                     int errsz)
{
    int rc, used = 0;
    unsigned bank, off;
    if (!d) return -1;
    /* the monitor's way to write a 24-bit address */
    if (d->m->is816 && text &&
        sscanf(text, " %2x/%4x %n", &bank, &off, &used) == 2 && !text[used]) {
        *value = (long)(bank << 16 | off);
        return 0;
    }
    pthread_mutex_lock(&d->mtx);
    d->in_access = 0;
    rc = eval_locked(d, text, value, err, errsz);
    pthread_mutex_unlock(&d->mtx);
    return rc;
}

static int cond_true_locked(apple2debug *d, const apple2debug_breakpoint *b)
{
    long v = 0;
    char err[64];
    if (!b->condition[0])
        return 1;
    if (eval_locked(d, b->condition, &v, err, sizeof err) != 0)
        return 1; /* a condition that no longer evaluates stops, not hides */
    return v != 0;
}

/* ---- the access hook (emulator thread, inside the CPU loop) ----------------------- */

/* The IIgs shows the soft switches in banks 00, 01, E0 and E1; a breakpoint on
 * the bank 00 ones means all four. */
#define IO_PAGE 0xC0u
static uint32_t io_alias(const apple2debug *d, uint32_t addr)
{
    const uint32_t page = addr >> 8;
    return d->m->is816 && (page == 0x01C0 || page == 0xE0C0 || page == 0xE1C0)
               ? addr & 0xFFFF : addr;
}

static void access_hook(uint32_t addr, uint8_t value, int write)
{
    apple2debug *d = g_hook_d;
    cand_t *c;

    if (!d)
        return;
    if (!write && d->cur_imm)
        return; /* the operand of an immediate instruction is not a data read */
    if (!((d->page_bp[addr >> 8] | d->page_bp[io_alias(d, addr) >> 8]) &
          (write ? APPLE2DEBUG_BP_WRITE : APPLE2DEBUG_BP_READ)))
        return;
    if (d->ncand >= MAX_CAND)
        return;
    c = &d->cand[d->ncand++];
    c->addr = addr;
    c->value = value;
    c->write = write;
    c->old = value;
    if (write)
        d->m->read(addr, &c->old, 1); /* the hook runs before the store */
}

/* mtx held: the hook is installed exactly while it can matter. */
static void sync_hooks_locked(apple2debug *d)
{
    uint32_t ranges[MAX_BP + 3][2];
    int i, n = 0, io = 0;

    if (d->live && !d->releasing && d->attached)
        for (i = 0; i < d->nbp; i++)
            if (d->bp[i].enabled && (d->bp[i].type & BP_MEM)) {
                ranges[n][0] = d->bp[i].start;
                ranges[n++][1] = d->bp[i].end;
                io |= d->bp[i].start >> 8 <= IO_PAGE && d->bp[i].end >> 8 >= IO_PAGE;
            }
    if (io && d->m->is816)
        for (i = 0; i < 3; i++) {
            ranges[n][0] = (i == 0 ? 0x01u : i == 1 ? 0xE0u : 0xE1u) << 16 | IO_PAGE << 8;
            ranges[n][1] = ranges[n][0] | 0xFF;
            n++;
        }
    if (n)
        g_hook_d = d;
    d->m->watch((const uint32_t (*)[2])ranges, n, access_hook);
    if (!n && g_hook_d == d)
        g_hook_d = NULL;
}

static void rebuild_locked(apple2debug *d)
{
    int i;
    uint32_t a;

    memset(d->page_bp, 0, sizeof d->page_bp);
    d->nwatch = d->nenabled = 0;
    for (i = 0; i < d->nbp; i++) {
        const apple2debug_breakpoint *b = &d->bp[i];
        if (!b->enabled)
            continue;
        for (a = b->start >> 8; a <= b->end >> 8; a++)
            d->page_bp[a] |= (uint8_t)b->type;
        d->nenabled++;
        if (b->type & BP_MEM)
            d->nwatch++;
    }
    if (!d->nwatch)
        d->pending = 0;
    sync_hooks_locked(d);
}

/* mtx held, after an instruction: turn recorded candidates into a pending
 * stop when a breakpoint's range and condition accept one. */
static void eval_candidates_locked(apple2debug *d)
{
    int k, i;

    for (k = 0; k < d->ncand && !d->pending; k++) {
        const cand_t *c = &d->cand[k];
        const int type = c->write ? APPLE2DEBUG_BP_WRITE : APPLE2DEBUG_BP_READ;
        const uint32_t alias = io_alias(d, c->addr);

        d->acc_value = c->value;
        d->acc_addr = c->addr;
        d->acc_old = c->old;
        d->in_access = 1;
        for (i = 0; i < d->nbp; i++) {
            apple2debug_breakpoint *b = &d->bp[i];
            if (b->enabled && (b->type & type) &&
                ((c->addr >= b->start && c->addr <= b->end) ||
                 (alias >= b->start && alias <= b->end)) &&
                cond_true_locked(d, b)) {
                b->hits++;
                if (c->write)
                    snprintf(d->pend_reason, sizeof d->pend_reason,
                             "write $%0*X = $%02X", digits(d), c->addr, c->value);
                else
                    snprintf(d->pend_reason, sizeof d->pend_reason,
                             "read $%0*X", digits(d), c->addr);
                d->pending = 1;
                break;
            }
        }
        d->in_access = 0;
    }
    d->ncand = 0;
}

/* ---- the trace ring --------------------------------------------------------------- */

static void trace_record(apple2debug *d, const regs_t *r, const apple2dasm_line *ins)
{
    apple2debug_trace *t;

    if (!d->ring)
        return;
    pthread_mutex_lock(&d->trace_mtx);
    t = &d->ring[d->ring_head];
    t->pc = r->pc;
    t->sp = (uint16_t)r->sp;
    t->a = (uint16_t)r->a;
    t->x = (uint16_t)r->x;
    t->y = (uint16_t)r->y;
    t->d = (uint16_t)r->d;
    t->dbr = (uint8_t)r->dbr;
    t->p = (uint8_t)r->p;
    t->cpu = !d->m->is816 ? 0 : r->e ? 2 : 1;
    t->len = ins->len;
    memcpy(t->bytes, ins->bytes, sizeof t->bytes);
    t->cycles = r->cycles;
    t->line = (int16_t)r->line;
    d->ring_head = (d->ring_head + 1) % TRACE_N;
    if (d->ring_count < TRACE_N)
        d->ring_count++;
    pthread_mutex_unlock(&d->trace_mtx);
}

/* ---- decoding -------------------------------------------------------------------- */

static uint32_t *mx_slot(apple2debug *d, uint32_t addr)
{
    return &d->mx[(addr ^ (addr >> 16) * 0x3D7) & 0xFFFF];
}

/* Decode the instruction at addr of a bank. *mx is what its M and X flags are
 * believed to be (mx_of()'s bits; -1: no idea, take the CPU's), and moves on to
 * the next instruction's. What the code last ran with goes before belief. */
static int decode_bank(apple2debug *d, int bank, uint32_t addr, int *mx,
                       apple2dasm_line *ins)
{
    uint8_t code[4] = { 0xFF, 0xFF, 0xFF, 0xFF };

    if (d->live)
        bank_read_locked(d, bank, addr, code, d->m->is816 ? 4 : 3);
    if (!d->m->is816)
        return apple2dasm_decode((uint16_t)addr, code, ins);
    if (bank == APPLE2_BANK_CURRENT && *mx_slot(d, addr) >> 8 == addr &&
        *mx_slot(d, addr) & MX_KNOWN)
        *mx = (int)(*mx_slot(d, addr) & 0x30);
    if (*mx < 0) {
        regs_t r;
        get_regs(d, &r);
        *mx = mx_of(d->m, &r);
    }
    apple2dasm_decode816(addr, code, *mx & 0x20, *mx & 0x10, ins);
    if (code[0] == 0xC2) *mx &= ~(code[1] & 0x30);      /* REP */
    if (code[0] == 0xE2) *mx |= code[1] & 0x30;         /* SEP */
    return ins->len;
}

/* The instruction at the PC, with the flags it will run with. */
static void decode_pc(apple2debug *d, const regs_t *r, apple2dasm_line *ins)
{
    int mx = mx_of(d->m, r);
    if (d->m->is816)
        *mx_slot(d, r->pc) = r->pc << 8 | MX_KNOWN | (uint32_t)mx;
    decode_bank(d, APPLE2_BANK_CURRENT, r->pc, &mx, ins);
}

/* ---- parking ---------------------------------------------------------------------- */

/* mtx held; drops it around the picture and the callback. Returns with it
 * held, once released (or the session is stopping / the engine detached). */
static void park_locked(apple2debug *d, const char *reason, int kind, uint32_t pc)
{
    void (*cb)(void *, int, uint32_t);
    void *ud;

    snprintf(d->reason, sizeof d->reason, "%s", reason);
    d->reason_addr = (int)pc;
    d->stopped = 1;
    d->stop_req = 0;
    d->pending = 0;
    d->act = ACT_RUN;
    d->stop_serial++;
    bump_locked(d);
    pthread_cond_broadcast(&d->evcv);
    cb = d->stop_cb;
    ud = d->stop_ud;
    pthread_mutex_unlock(&d->mtx);
    d->m->park();       /* the picture as far as the machine has run */
    if (cb)
        cb(ud, kind, pc);
    pthread_mutex_lock(&d->mtx);
    while (d->stopped && d->attached && !d->releasing && d->live &&
           !d->s->stop_flag)
        apple2_cond_timedwait_ms(&d->cv, &d->mtx, 100);
    d->m->unpark();
}

/* How far the stack stands above the guard: negative, deeper. An 8-bit stack
 * wraps in its page. */
static int above_guard(const apple2debug *d, const regs_t *r)
{
    if (d->m->is816 && !r->e)
        return (int16_t)(uint16_t)(r->sp - d->sp_guard);
    return (int8_t)(uint8_t)(r->sp - d->sp_guard);
}

static int is_return(int op) { return op == 0x60 || op == 0x40 || op == 0x6B; }

/* mtx held, at an instruction boundary. Returns 1 and fills why/kind when the
 * machine should stop here. `executed` says an instruction ran since the last
 * boundary (so the action's progress and the watchpoints count). */
static int boundary_locked(apple2debug *d, const regs_t *r, int executed,
                           char *why, size_t whysz, int *kind)
{
    const uint32_t pc = r->pc;

    if (executed && r->jammed) {
        snprintf(why, whysz, "jammed");
        *kind = APPLE2DBG_STOP_JAMMED;
        return 1;
    }
    if (d->stop_req) {
        snprintf(why, whysz, "stopped");
        *kind = APPLE2DBG_STOP_PAUSE;
        return 1;
    }
    if (!executed)
        return 0;                       /* the first instruction always runs */
    if (d->pending) {
        snprintf(why, whysz, "%s", d->pend_reason);
        *kind = APPLE2DBG_STOP_WATCH;
        return 1;
    }
    if (d->page_bp[pc >> 8] & APPLE2DEBUG_BP_EXEC) {
        int i, hit = 0;
        d->acc_addr = (long)pc;
        d->acc_value = peek(d, pc);
        d->acc_old = d->acc_value;
        d->in_access = 1;
        for (i = 0; i < d->nbp; i++) {
            apple2debug_breakpoint *b = &d->bp[i];
            if (b->enabled && (b->type & APPLE2DEBUG_BP_EXEC) && pc >= b->start &&
                pc <= b->end && cond_true_locked(d, b)) {
                b->hits++;
                hit = 1;
            }
        }
        d->in_access = 0;
        if (hit) {
            snprintf(why, whysz, "breakpoint: exec $%0*X", digits(d), pc);
            *kind = APPLE2DBG_STOP_BREAKPOINT;
            return 1;
        }
    }
    switch (d->act) {
    case ACT_STEP:
        if (d->count <= 0) {
            snprintf(why, whysz, "step");
            *kind = APPLE2DBG_STOP_STEP;
            return 1;
        }
        break;
    case ACT_RUNTO:
        if (pc == d->target) {
            snprintf(why, whysz, "run to");
            *kind = APPLE2DBG_STOP_RUNTO;
            return 1;
        }
        break;
    case ACT_OVER:
        /* back at the instruction after the call, with the stack at (or
         * above) the level it was at; recursion and an interrupt on the way
         * leave it deeper. A return to that level elsewhere counts too: the
         * routine took its parameters from behind the call. */
        if ((pc == d->target || is_return(d->last_op)) && above_guard(d, r) >= 0) {
            snprintf(why, whysz, "step over");
            *kind = APPLE2DBG_STOP_STEP;
            return 1;
        }
        break;
    case ACT_OUT:
        if (is_return(d->last_op) && above_guard(d, r) >= 1) {
            snprintf(why, whysz, "step out");
            *kind = APPLE2DBG_STOP_STEP;
            return 1;
        }
        break;
    case ACT_SCANLINE:
        if (r->line != d->last_line) {
            d->last_line = r->line;
            if (--d->count <= 0) {
                snprintf(why, whysz, "scanline");
                *kind = APPLE2DBG_STOP_STEP;
                return 1;
            }
        }
        break;
    case ACT_FRAME:
        /* the beam wrapped: the first instruction of a new frame */
        if (r->line < d->last_line) {
            d->last_line = r->line;
            if (--d->count <= 0) {
                snprintf(why, whysz, "frame");
                *kind = APPLE2DBG_STOP_STEP;
                return 1;
            }
        }
        d->last_line = r->line;
        break;
    default:
        break;
    }
    return 0;
}

/* One frame's worth of debugger-controlled execution. Emulator thread, called
 * from session.c's loop while dbg_engaged. Returns 1 when a frame's worth of
 * cycles ran (the session paces and goes on), 0 if the session is stopping. */
int apple2debug_session_frame(apple2session *s)
{
    apple2debug *d = s->debugger;
    int result = 1, done = 0;

    if (!d) {
        s->mach->run_frame();
        return 1;
    }
    d->m->frame_begin();

    while (!done) {
        regs_t r;
        apple2dasm_line ins;
        char why[128];
        int kind = 0, stop, idle;
        unsigned cycles;

        pthread_mutex_lock(&d->mtx);
        if (s->stop_flag || d->releasing || !d->attached || !d->live) {
            pthread_mutex_unlock(&d->mtx);
            result = s->stop_flag ? 0 : 1;
            break;
        }
        if (d->executed) {
            eval_candidates_locked(d);
            if (d->act == ACT_STEP)
                d->count--;
        }
        get_regs(d, &r);
        /* After a release nothing ran yet, so the checks are skipped and the
         * first instruction runs whatever sits at the PC. */
        stop = boundary_locked(d, &r, d->executed, why, sizeof why, &kind);
        if (stop) {
            d->executed = 0;
            park_locked(d, why, kind, r.pc);
            pthread_mutex_unlock(&d->mtx);
            continue;
        }
        idle = d->m->run_out && d->act == ACT_RUN && !d->trace_on && !d->nenabled;
        if (!idle)
            decode_pc(d, &r, &ins);
        pthread_mutex_unlock(&d->mtx);

        d->ncand = 0;
        if (idle) {
            /* nothing to look for: the rest of the frame at full speed */
            d->last_op = -1;
            d->m->run_out(&done);
        } else {
            d->cur_imm = ins.imm;
            d->last_op = ins.bytes[0];
            cycles = d->m->step(&done);
            if (!cycles)
                d->last_op = -1;        /* an interrupt got in first */
            else if (d->trace_on)
                trace_record(d, &r, &ins);
        }
        d->executed = 1;
    }
    d->m->frame_end();
    return result;
}

/* ---- construction and the session's side (session_internal.h) ----------------------- */

static void choose_machine(apple2debug *d)
{
    d->m = d->s->mach == &machine_iigs ? &dbg_iigs : &dbg_applewin;
    d->syms.hide = d->m->is816 ? "applewin" : NULL;
    symtabs_load_text(&d->syms, d->m->is816 ? apple2debug_iigs_sym : "", "iigs");
    memset(d->mx, 0, sizeof d->mx);
}

apple2debug *apple2debug_create(apple2session *s)
{
    apple2debug *d = calloc(1, sizeof(*d));
    if (!d) return NULL;
    d->s = s;
    pthread_mutex_init(&d->mtx, NULL);
    pthread_mutex_init(&d->trace_mtx, NULL);
    apple2_cond_init_monotonic(&d->cv);
    apple2_cond_init_monotonic(&d->evcv);
    d->next_id = 1;
    d->reason_addr = -1;
    snprintf(d->reason, sizeof d->reason, "running");
    symtabs_load_text(&d->syms, apple2debug_builtin_sym, "builtin");
    choose_machine(d);
    /* The machine may already be up (the debugger is created lazily). */
    d->live = s->running && s->core_started == 1;
    return d;
}

void apple2debug_destroy(apple2debug *d)
{
    if (!d) return;
    pthread_mutex_lock(&d->mtx);
    d->live = 0;
    sync_hooks_locked(d);
    pthread_mutex_unlock(&d->mtx);
    pthread_mutex_destroy(&d->mtx);
    pthread_mutex_destroy(&d->trace_mtx);
    pthread_cond_destroy(&d->cv);
    pthread_cond_destroy(&d->evcv);
    symtabs_free(&d->syms);
    free(d->ring);
    free(d);
}

/* The machine came up (emulator thread, before its first frame). An attached
 * engine stops it at its first instruction. */
void apple2debug_core_started(apple2debug *d)
{
    if (!d) return;
    pthread_mutex_lock(&d->mtx);
    choose_machine(d);
    d->live = 1;
    d->releasing = 0;
    d->stopped = 0;
    d->pending = 0;
    d->ncand = 0;
    d->executed = 0;
    d->act = ACT_RUN;
    d->stop_req = d->attached;
    d->s->dbg_engaged = d->attached;
    snprintf(d->reason, sizeof d->reason, "running");
    d->reason_addr = -1;
    pthread_mutex_lock(&d->trace_mtx);
    d->ring_head = d->ring_count = 0;      /* a new machine, a new history */
    pthread_mutex_unlock(&d->trace_mtx);
    bump_locked(d);
    sync_hooks_locked(d);
    pthread_mutex_unlock(&d->mtx);
}

/* The session is stopping the machine: release a parked emulator thread so it
 * can exit (called before the thread is joined). */
void apple2debug_resume_for_stop(apple2debug *d)
{
    if (!d) return;
    pthread_mutex_lock(&d->mtx);
    d->releasing = 1;
    d->stopped = 0;
    d->stop_req = 0;
    d->pending = 0;
    d->act = ACT_RUN;
    sync_hooks_locked(d);
    snprintf(d->reason, sizeof d->reason, "running");
    d->reason_addr = -1;
    bump_locked(d);
    pthread_cond_broadcast(&d->cv);
    pthread_cond_broadcast(&d->evcv);
    pthread_mutex_unlock(&d->mtx);
}

/* The emulator thread is about to tear the core down: nothing may touch it
 * after this returns. */
void apple2debug_core_gone(apple2debug *d)
{
    if (!d) return;
    pthread_mutex_lock(&d->mtx);
    d->live = 0;
    d->stopped = 0;
    d->stop_req = 0;
    d->pending = 0;
    d->act = ACT_RUN;
    sync_hooks_locked(d);
    snprintf(d->reason, sizeof d->reason, "running");
    d->reason_addr = -1;
    bump_locked(d);
    pthread_cond_broadcast(&d->cv);
    pthread_cond_broadcast(&d->evcv);
    pthread_mutex_unlock(&d->mtx);
}

/* ---- attach / stop / go ------------------------------------------------------------- */

void apple2debug_attach(apple2debug *d)
{
    if (!d) return;
    pthread_mutex_lock(&d->mtx);
    if (!d->attached) {
        d->attached = 1;
        d->stop_req = d->live;
        d->executed = 0;
        d->s->dbg_engaged = 1;
        sync_hooks_locked(d);
    }
    bump_locked(d);
    pthread_mutex_unlock(&d->mtx);
}

void apple2debug_detach(apple2debug *d)
{
    if (!d) return;
    pthread_mutex_lock(&d->mtx);
    d->attached = 0;
    d->stop_req = 0;
    d->stopped = 0;
    d->pending = 0;
    d->executed = 0;
    d->act = ACT_RUN;
    d->s->dbg_engaged = 0;
    sync_hooks_locked(d);       /* nothing is installed in the CPU loop now */
    snprintf(d->reason, sizeof d->reason, "running");
    d->reason_addr = -1;
    pthread_cond_broadcast(&d->cv);
    bump_locked(d);
    pthread_mutex_unlock(&d->mtx);
}

int apple2debug_is_attached(apple2debug *d)
{
    int a;
    if (!d) return 0;
    pthread_mutex_lock(&d->mtx);
    a = d->attached;
    pthread_mutex_unlock(&d->mtx);
    return a;
}

int apple2debug_is_stopped(apple2debug *d)
{
    int s;
    if (!d) return 0;
    pthread_mutex_lock(&d->mtx);
    s = d->stopped;
    pthread_mutex_unlock(&d->mtx);
    return s;
}

void apple2debug_stop(apple2debug *d)
{
    if (!d) return;
    if (!apple2debug_is_attached(d)) {
        apple2debug_attach(d);
        return;
    }
    pthread_mutex_lock(&d->mtx);
    if (!d->stopped && d->live)
        d->stop_req = 1;
    pthread_mutex_unlock(&d->mtx);
}

/* Leave the parked state with an action (mtx held, stopped). The first
 * instruction after it runs unchecked: executed = 0. */
static void release_locked(apple2debug *d, int act)
{
    d->act = act;
    d->stopped = 0;
    d->stop_req = 0;
    d->executed = 0;
    d->ncand = 0;
    d->pending = 0;
    bump_locked(d);
    pthread_cond_broadcast(&d->cv);
}

void apple2debug_resume(apple2debug *d)
{
    if (!d) return;
    pthread_mutex_lock(&d->mtx);
    if (d->stopped)
        release_locked(d, ACT_RUN);
    else if (d->stop_req) /* asked to stop, not parked yet: never mind */
        d->stop_req = 0;
    pthread_mutex_unlock(&d->mtx);
}

int apple2debug_stop_reason(apple2debug *d, char *dst, int dstsz, int *address)
{
    int n;
    if (!d || !dst || dstsz <= 0) return 0;
    pthread_mutex_lock(&d->mtx);
    n = snprintf(dst, (size_t)dstsz, "%s", d->stopped ? d->reason : "running");
    if (address)
        *address = d->stopped ? d->reason_addr : -1;
    pthread_mutex_unlock(&d->mtx);
    return n < dstsz ? n : dstsz - 1;
}

unsigned apple2debug_generation(apple2debug *d)
{
    unsigned g;
    if (!d) return 0;
    pthread_mutex_lock(&d->mtx);
    g = d->generation;
    pthread_mutex_unlock(&d->mtx);
    return g;
}

uint64_t apple2debug_stop_serial(apple2debug *d)
{
    uint64_t v;
    if (!d) return 0;
    pthread_mutex_lock(&d->mtx);
    v = d->stop_serial;
    pthread_mutex_unlock(&d->mtx);
    return v;
}

int apple2debug_wait_stop(apple2debug *d, unsigned gen, int ms)
{
    int waited = 0, ok = 0;
    pthread_mutex_lock(&d->mtx);
    while (waited < ms) {
        if (d->stopped && d->generation != gen) {
            ok = 1;
            break;
        }
        apple2_cond_timedwait_ms(&d->evcv, &d->mtx, 5);
        waited += 5;
    }
    pthread_mutex_unlock(&d->mtx);
    return ok;
}

void apple2debug_set_stop_callback(apple2debug *d,
                                   void (*cb)(void *, int, uint32_t), void *ud)
{
    if (!d) return;
    pthread_mutex_lock(&d->mtx);
    d->stop_cb = cb;
    d->stop_ud = ud;
    pthread_mutex_unlock(&d->mtx);
}

/* ---- stepping ------------------------------------------------------------------------ */

void apple2debug_step_count(apple2debug *d, long n)
{
    if (!d) return;
    pthread_mutex_lock(&d->mtx);
    if (d->stopped && d->attached) {
        d->count = n > 0 ? n : 1;
        release_locked(d, ACT_STEP);
    }
    pthread_mutex_unlock(&d->mtx);
}

void apple2debug_step(apple2debug *d)
{
    apple2debug_step_count(d, 1);
}

/* n bytes on: the PC does not carry into its bank */
static uint32_t in_bank(uint32_t pc, int n)
{
    return (pc & 0xFF0000) | ((pc + (uint32_t)n) & 0xFFFF);
}

void apple2debug_step_over(apple2debug *d)
{
    apple2dasm_line ins;
    regs_t r;

    if (!d) return;
    pthread_mutex_lock(&d->mtx);
    if (!d->live || !d->stopped || !d->attached) {
        pthread_mutex_unlock(&d->mtx);
        return;
    }
    get_regs(d, &r);
    decode_pc(d, &r, &ins);
    if (ins.flags & APPLE2DASM_CALL) {
        d->target = in_bank(r.pc, ins.len);
        d->sp_guard = r.sp;
        release_locked(d, ACT_OVER);
    } else if (ins.bytes[0] == 0x00 || (d->m->is816 && ins.bytes[0] == 0x02)) {
        /* BRK (and COP) push PC+2 and RTI comes back there */
        d->target = in_bank(r.pc, 2);
        d->sp_guard = r.sp;
        release_locked(d, ACT_OVER);
    } else {
        d->count = 1;
        release_locked(d, ACT_STEP);
    }
    pthread_mutex_unlock(&d->mtx);
}

void apple2debug_step_out(apple2debug *d)
{
    regs_t r;

    if (!d) return;
    pthread_mutex_lock(&d->mtx);
    if (d->live && d->stopped && d->attached) {
        /* until an RTS/RTL/RTI leaves the stack above where it is now (modulo the
         * page wrap); a routine that juggles its own return address is not
         * recognised, and the machine then runs on rather than stopping
         * wrong */
        get_regs(d, &r);
        d->sp_guard = r.sp;
        release_locked(d, ACT_OUT);
    }
    pthread_mutex_unlock(&d->mtx);
}

void apple2debug_scanline(apple2debug *d, int n)
{
    if (!d) return;
    pthread_mutex_lock(&d->mtx);
    if (d->live && d->stopped && d->attached) {
        regs_t r;
        get_regs(d, &r);
        d->last_line = r.line;
        d->count = n > 0 ? n : 1;
        release_locked(d, ACT_SCANLINE);
    }
    pthread_mutex_unlock(&d->mtx);
}

void apple2debug_frame(apple2debug *d, int n)
{
    if (!d) return;
    pthread_mutex_lock(&d->mtx);
    if (d->live && d->stopped && d->attached) {
        regs_t r;
        get_regs(d, &r);
        d->last_line = r.line;
        d->count = n > 0 ? n : 1;
        release_locked(d, ACT_FRAME);
    }
    pthread_mutex_unlock(&d->mtx);
}

void apple2debug_run_to(apple2debug *d, uint32_t addr)
{
    if (!d) return;
    pthread_mutex_lock(&d->mtx);
    if (d->stopped && d->attached) {
        d->target = addr & d->m->mask;
        release_locked(d, ACT_RUNTO);
    }
    pthread_mutex_unlock(&d->mtx);
}

/* ---- CPU ------------------------------------------------------------------------------ */

void apple2debug_cpu_get(apple2debug *d, apple2debug_cpu *o)
{
    regs_t r;
    int mx;

    memset(o, 0, sizeof *o);
    if (!d) return;
    pthread_mutex_lock(&d->mtx);
    get_regs(d, &r);
    o->is_65c02 = d->live ? d->m->is_65c02() : 0;
    o->is_65816 = d->m->is816;
    mx = mx_of(d->m, &r);
    pthread_mutex_unlock(&d->mtx);
    o->pc = (int)r.pc;
    o->sp = r.sp ? r.sp : 0x1FF;
    o->a = r.a; o->x = r.x; o->y = r.y; o->p = r.p;
    o->nf = (r.p >> 7) & 1;
    o->vf = (r.p >> 6) & 1;
    o->bf = (r.p >> 4) & 1;
    o->df = (r.p >> 3) & 1;
    o->if_ = (r.p >> 2) & 1;
    o->zf = (r.p >> 1) & 1;
    o->cf = r.p & 1;
    o->d = r.d;
    o->dbr = r.dbr;
    o->ef = r.e;
    o->mf = (mx >> 5) & 1;
    o->xf = (mx >> 4) & 1;
    o->jammed = r.jammed;
    o->cycles = r.cycles;
    o->line = r.line;
    o->horz = r.horz;
    o->frame = r.frame;
}

uint32_t apple2debug_addr_mask(apple2debug *d) { return d ? d->m->mask : 0xFFFF; }
int apple2debug_addr_digits(apple2debug *d) { return d ? digits(d) : 4; }

static int put_reg(apple2debug_regval *out, const char *name, int reg, int ndigits,
                   int value)
{
    out->name = name;
    out->reg = reg;
    out->digits = ndigits;
    out->value = value;
    return 1;
}

int apple2debug_registers(apple2debug *d, apple2debug_regval out[APPLE2DEBUG_REGS_MAX])
{
    apple2debug_cpu c;
    const int w = d && d->m->is816 ? 4 : 2;
    int n = 0;

    apple2debug_cpu_get(d, &c);
    n += put_reg(out + n, "PC", APPLE2_REG_PC, apple2debug_addr_digits(d), c.pc);
    n += put_reg(out + n, "SP", APPLE2_REG_SP, 4, c.sp);
    n += put_reg(out + n, "A", APPLE2_REG_A, w, c.a);
    n += put_reg(out + n, "X", APPLE2_REG_X, w, c.x);
    n += put_reg(out + n, "Y", APPLE2_REG_Y, w, c.y);
    n += put_reg(out + n, "P", APPLE2_REG_P, 2, c.p);
    if (c.is_65816) {
        n += put_reg(out + n, "D", APPLE2_REG_D, 4, c.d);
        n += put_reg(out + n, "DBR", APPLE2_REG_DBR, 2, c.dbr);
    }
    return n;
}

int apple2debug_flags(apple2debug *d, apple2debug_regval out[APPLE2DEBUG_FLAGS_MAX])
{
    apple2debug_cpu c;
    int n = 0;

    apple2debug_cpu_get(d, &c);
    n += put_reg(out + n, "N", APPLE2_FLAG_N, 1, c.nf);
    n += put_reg(out + n, "V", APPLE2_FLAG_V, 1, c.vf);
    if (c.is_65816) {
        n += put_reg(out + n, "M", APPLE2_FLAG_M, 1, c.mf);
        n += put_reg(out + n, "X", APPLE2_FLAG_X, 1, c.xf);
    } else {
        n += put_reg(out + n, "B", APPLE2_FLAG_B, 1, c.bf);
    }
    n += put_reg(out + n, "D", APPLE2_FLAG_D, 1, c.df);
    n += put_reg(out + n, "I", APPLE2_FLAG_I, 1, c.if_);
    n += put_reg(out + n, "Z", APPLE2_FLAG_Z, 1, c.zf);
    n += put_reg(out + n, "C", APPLE2_FLAG_C, 1, c.cf);
    if (c.is_65816)
        n += put_reg(out + n, "E", APPLE2_FLAG_E, 1, c.ef);
    return n;
}

static void set_bit(int *p, int bit, int on)
{
    if (on)
        *p |= 1 << bit;
    else
        *p &= ~(1 << bit);
}

void apple2debug_cpu_set(apple2debug *d, int reg, int v)
{
    regs_t r;
    int wide;

    if (!d) return;
    pthread_mutex_lock(&d->mtx);
    wide = d->m->is816;
    if (!d->live || !d->stopped || (!wide && reg >= APPLE2_REG_D)) {
        pthread_mutex_unlock(&d->mtx);
        return;
    }
    get_regs(d, &r);
    switch (reg) {
    case APPLE2_REG_PC:
        r.pc = (uint32_t)v & d->m->mask;
        r.jammed = 0;               /* redirecting a jammed CPU un-jams it */
        d->reason_addr = (int)r.pc;
        break;
    case APPLE2_REG_SP: r.sp = v & 0xFFFF; break;
    case APPLE2_REG_A:  r.a = v & (wide ? 0xFFFF : 0xFF); break;
    case APPLE2_REG_X:  r.x = v & (wide ? 0xFFFF : 0xFF); break;
    case APPLE2_REG_Y:  r.y = v & (wide ? 0xFFFF : 0xFF); break;
    case APPLE2_REG_P:  r.p = v & 0xFF; break;
    case APPLE2_REG_D:  r.d = v & 0xFFFF; break;
    case APPLE2_REG_DBR: r.dbr = v & 0xFF; break;
    case APPLE2_FLAG_N: set_bit(&r.p, 7, v); break;
    case APPLE2_FLAG_V: set_bit(&r.p, 6, v); break;
    case APPLE2_FLAG_M: set_bit(&r.p, 5, v); break;
    case APPLE2_FLAG_B: case APPLE2_FLAG_X: set_bit(&r.p, 4, v); break;
    case APPLE2_FLAG_D: set_bit(&r.p, 3, v); break;
    case APPLE2_FLAG_I: set_bit(&r.p, 2, v); break;
    case APPLE2_FLAG_Z: set_bit(&r.p, 1, v); break;
    case APPLE2_FLAG_C: set_bit(&r.p, 0, v); break;
    case APPLE2_FLAG_E: r.e = v != 0; break;
    default:
        pthread_mutex_unlock(&d->mtx);
        return;
    }
    d->m->set_regs(&r);
    bump_locked(d);
    pthread_mutex_unlock(&d->mtx);
}

/* ---- memory ----------------------------------------------------------------------------- */

int apple2debug_read(apple2debug *d, uint32_t addr, uint8_t *dst, int n)
{
    if (!d || !dst || n <= 0) return 0;
    pthread_mutex_lock(&d->mtx);
    if (!d->live) {
        pthread_mutex_unlock(&d->mtx);
        memset(dst, 0, (size_t)n);
        return 0;
    }
    d->m->read(addr, dst, (unsigned)n);
    pthread_mutex_unlock(&d->mtx);
    return n;
}

void apple2debug_write(apple2debug *d, uint32_t addr, uint8_t value)
{
    if (!d) return;
    pthread_mutex_lock(&d->mtx);
    if (d->live) {
        d->m->write(addr, &value, 1);
        bump_locked(d);
    }
    pthread_mutex_unlock(&d->mtx);
}

/* One entry per 256-byte page of what the CPU sees now. */
typedef struct {
    char name[48];
    int r, w;
} page_t;

static void page_set(page_t *pg, int first, int last, const char *name, int r,
                     int w)
{
    int i;
    for (i = first; i <= last; i++) {
        snprintf(pg[i].name, sizeof pg[i].name, "%s", name);
        pg[i].r = r;
        pg[i].w = w;
    }
}

static void build_pages(page_t *pg, uint32_t mm, int has_aux)
{
    const int altzp = (mm & APPLE2HOST_MF_ALTZP) != 0;
    const int rd = (mm & APPLE2HOST_MF_RAMRD) != 0;
    const int wr = (mm & APPLE2HOST_MF_RAMWRT) != 0;
    const int store = (mm & APPLE2HOST_MF_80STORE) != 0;
    const int p2 = (mm & APPLE2HOST_MF_PAGE2) != 0;
    const int hires = (mm & APPLE2HOST_MF_HIRES) != 0;
    char nm[48];
    int a;

    memset(pg, 0, 256 * sizeof *pg);
    /* RAM: read and write banks are chosen separately by RAMRD / RAMWRT */
    for (a = 0; a < 256; a++) {
        int auxr = rd, auxw = wr;
        if (a < 2)                       /* zero page and stack */
            auxr = auxw = altzp;
        else if (store && ((a >= 0x04 && a <= 0x07) ||
                           (hires && a >= 0x20 && a <= 0x3F)))
            auxr = auxw = p2;            /* 80STORE: PAGE2 picks the bank */
        if (a >= 0xC0)
            continue;
        if (!has_aux)
            auxr = auxw = 0;
        if (auxr == auxw)
            snprintf(nm, sizeof nm, "%s RAM", auxr ? "Aux" : "Main");
        else
            snprintf(nm, sizeof nm, "%s RAM (writes to %s)", auxr ? "Aux" : "Main",
                     auxw ? "Aux" : "Main");
        page_set(pg, a, a, nm, 1, 1);
    }
    page_set(pg, 0xC0, 0xC0, "I/O soft switches", 1, 1);
    if (!has_aux || !(mm & APPLE2HOST_MF_INTCXROM)) {
        page_set(pg, 0xC1, 0xC2, "Slot 1-2 ROM", 1, 0);
        if (has_aux && !(mm & APPLE2HOST_MF_SLOTC3ROM))
            page_set(pg, 0xC3, 0xC3, "Internal ROM (80-column firmware)", 1, 0);
        else
            page_set(pg, 0xC3, 0xC3, "Slot 3 ROM", 1, 0);
        page_set(pg, 0xC4, 0xC7, "Slot 4-7 ROM", 1, 0);
        page_set(pg, 0xC8, 0xCF, "Slot expansion ROM", 1, 0);
    } else {
        page_set(pg, 0xC1, 0xCF, "Internal ROM", 1, 0);
    }
    /* $D000-$FFFF: the language card over the ROM */
    {
        const int high = (mm & APPLE2HOST_MF_HIGHRAM) != 0;
        const int wram = (mm & APPLE2HOST_MF_WRITERAM) != 0;
        const char *aux = (has_aux && altzp) ? "Aux " : "";
        const char *rom = wram ? "ROM (writes to Language Card RAM)" : "ROM";

        if (high) {
            snprintf(nm, sizeof nm, "%sLanguage Card RAM bank %d", aux,
                     (mm & APPLE2HOST_MF_BANK2) ? 2 : 1);
            page_set(pg, 0xD0, 0xDF, nm, 1, wram);
            snprintf(nm, sizeof nm, "%sLanguage Card RAM", aux);
            page_set(pg, 0xE0, 0xFF, nm, 1, wram);
        } else {
            page_set(pg, 0xD0, 0xFF, rom, 1, wram);
        }
    }
}

/* Add the pages of one 64K as regions. */
static int put_pages(const page_t *pg, uint32_t bank, const char *prefix,
                     apple2debug_region *out, int n, int max)
{
    int a = 0;
    while (a < 256 && n < max) {
        int b = a;
        while (b + 1 < 256 && !strcmp(pg[b + 1].name, pg[a].name) &&
               pg[b + 1].r == pg[a].r && pg[b + 1].w == pg[a].w)
            b++;
        out[n].lo = bank << 16 | (uint32_t)a << 8;
        out[n].hi = bank << 16 | (uint32_t)b << 8 | 0xFF;
        out[n].readable = pg[a].r;
        out[n].writable = pg[a].w;
        snprintf(out[n].name, sizeof out[n].name, "%s%s", prefix, pg[a].name);
        n++;
        a = b + 1;
    }
    return n;
}

static int put_banks(uint32_t first, uint32_t last, const char *name, int w,
                     apple2debug_region *out, int n, int max)
{
    if (n >= max || first > last) return n;
    out[n].lo = first << 16;
    out[n].hi = last << 16 | 0xFFFF;
    out[n].readable = name[0] != 'N';
    out[n].writable = w;
    snprintf(out[n].name, sizeof out[n].name, "%s", name);
    return n + 1;
}

int apple2debug_memory_map(apple2debug *d, apple2debug_region *out, int max)
{
    page_t pg[256];
    int n = 0, aux, wide;
    uint32_t mm, ram = 0;

    if (!d || !out || max <= 0) return 0;
    pthread_mutex_lock(&d->mtx);
    if (!d->live) {
        pthread_mutex_unlock(&d->mtx);
        return 0;
    }
    mm = d->m->mem_mode();
    aux = d->m->has_aux();
    wide = d->m->is816;
    if (wide) ram = d->m->ram_banks();
    pthread_mutex_unlock(&d->mtx);

    build_pages(pg, mm, aux);
    n = put_pages(pg, 0, "", out, n, max);
    if (!wide) return n;
    /* Bank 01 and the slow pair have bank 00's top, on their own RAM below. */
    mm &= ~(uint32_t)(APPLE2HOST_MF_RAMRD | APPLE2HOST_MF_RAMWRT |
                      APPLE2HOST_MF_80STORE | APPLE2HOST_MF_ALTZP);
    build_pages(pg, mm | APPLE2HOST_MF_ALTZP, 1);
    page_set(pg, 0x00, 0xBF, "Aux RAM", 1, 1);
    n = put_pages(pg, 1, "", out, n, max);
    n = put_banks(2, ram - 1, "Expansion RAM", 1, out, n, max);
    n = put_banks(ram, 0xDF, "Nothing", 0, out, n, max);
    build_pages(pg, mm, 1);
    n = put_pages(pg, 0xE0, "Slow ", out, n, max);
    build_pages(pg, mm | APPLE2HOST_MF_ALTZP, 1);
    page_set(pg, 0x00, 0xBF, "Aux RAM", 1, 1);
    n = put_pages(pg, 0xE1, "Slow ", out, n, max);
    n = put_banks(0xE2, 0xFB, "Nothing", 0, out, n, max);
    return put_banks(0xFC, 0xFF, "ROM", 0, out, n, max);
}

/* The //e's auxiliary slot is the ninth. */
static int slot_count(const apple2debug *d)
{
    return d->m->has_aux() && !d->m->is816 ? 9 : 8;
}

int apple2debug_slots(apple2debug *d, apple2debug_slot *out, int max)
{
    int n = 0, i, total;

    if (!d || !out || max <= 0) return 0;
    pthread_mutex_lock(&d->mtx);
    if (!d->live) {
        pthread_mutex_unlock(&d->mtx);
        return 0;
    }
    total = slot_count(d);
    for (i = 0; i < total && n < max; i++) {
        memset(&out[n], 0, sizeof out[n]);
        out[n].slot = i;
        out[n].fujinet = d->m->slot_card(i, out[n].card, sizeof out[n].card);
        n++;
    }
    pthread_mutex_unlock(&d->mtx);
    return n;
}

static int video_text(char *dst, int dstsz, uint32_t vm, int alt)
{
    return snprintf(dst, (size_t)dstsz,
                    "TEXT %s  MIXED %s  PAGE2 %s  HIRES %s  80COL %s  DHIRES %s\n"
                    "80STORE %s  ALTCHAR %s\n",
                    (vm & APPLE2HOST_VF_TEXT) ? "on" : "off",
                    (vm & APPLE2HOST_VF_MIXED) ? "on" : "off",
                    (vm & APPLE2HOST_VF_PAGE2) ? "on" : "off",
                    (vm & APPLE2HOST_VF_HIRES) ? "on" : "off",
                    (vm & APPLE2HOST_VF_80COL) ? "on" : "off",
                    (vm & APPLE2HOST_VF_DHIRES) ? "on" : "off",
                    (vm & APPLE2HOST_VF_80STORE) ? "on" : "off",
                    alt ? "on" : "off");
}

int apple2debug_with_machine(apple2debug *d,
                             void (*fn)(const dbg_machine *m, void *user), void *user)
{
    int live;
    if (!d) return 0;
    pthread_mutex_lock(&d->mtx);
    live = d->live;
    if (live) fn(d->m, user);
    pthread_mutex_unlock(&d->mtx);
    return live;
}

int apple2debug_video_state(apple2debug *d, char *dst, int dstsz)
{
    int live;
    if (!dst || dstsz <= 0) return 0;
    dst[0] = '\0';
    if (!d) return 0;
    pthread_mutex_lock(&d->mtx);
    live = d->live;
    if (live)
        video_text(dst, dstsz, d->m->video_mode(), d->m->altcharset());
    pthread_mutex_unlock(&d->mtx);
    if (!live)
        snprintf(dst, (size_t)dstsz, "The machine is not running.\n");
    return (int)strlen(dst);
}

int apple2debug_io_state(apple2debug *d, char *dst, int dstsz)
{
    int n = 0, i, total;
    uint32_t mm, vm;
    int alt;
    char cards[9][48];
    int fuji[9];
    char model[48], extra[512] = "";
    int c65;

    if (!dst || dstsz <= 0) return 0;
    dst[0] = '\0';
    if (!d) return 0;
    pthread_mutex_lock(&d->mtx);
    if (!d->live) {
        pthread_mutex_unlock(&d->mtx);
        return snprintf(dst, (size_t)dstsz, "The machine is not running.\n");
    }
    mm = d->m->mem_mode();
    vm = d->m->video_mode();
    alt = d->m->altcharset();
    c65 = d->m->is_65c02();
    snprintf(model, sizeof model, "%s", d->m->model());
    total = slot_count(d);
    if (d->m->extra_text)
        d->m->extra_text(extra, sizeof extra);
    for (i = 0; i < total; i++)
        fuji[i] = d->m->slot_card(i, cards[i], sizeof cards[i]);
    pthread_mutex_unlock(&d->mtx);

#define PUT(...) do { if (n < dstsz - 1) { \
        int w_ = snprintf(dst + n, (size_t)(dstsz - n), __VA_ARGS__); \
        if (w_ > 0) n += w_ < dstsz - n ? w_ : dstsz - n - 1; } } while (0)

    PUT("Machine   %s (%s)\n\n", model,
        d->m->is816 ? "65816" : c65 ? "65C02" : "6502");
    PUT("Soft switches\n");
    PUT("  TEXT    %-3s  MIXED   %-3s  PAGE2   %-3s  HIRES   %-3s\n",
        (vm & APPLE2HOST_VF_TEXT) ? "on" : "off",
        (vm & APPLE2HOST_VF_MIXED) ? "on" : "off",
        (mm & APPLE2HOST_MF_PAGE2) ? "on" : "off",
        (mm & APPLE2HOST_MF_HIRES) ? "on" : "off");
    PUT("  80COL   %-3s  80STORE %-3s  ALTCHAR %-3s\n",
        (vm & APPLE2HOST_VF_80COL) ? "on" : "off",
        (mm & APPLE2HOST_MF_80STORE) ? "on" : "off", alt ? "on" : "off");
    PUT("  RAMRD   %-3s  RAMWRT  %-3s  ALTZP   %-3s\n",
        (mm & APPLE2HOST_MF_RAMRD) ? "on" : "off",
        (mm & APPLE2HOST_MF_RAMWRT) ? "on" : "off",
        (mm & APPLE2HOST_MF_ALTZP) ? "on" : "off");
    PUT("  LC      bank %d, read %s, write %s\n",
        (mm & APPLE2HOST_MF_BANK2) ? 2 : 1,
        (mm & APPLE2HOST_MF_HIGHRAM) ? "RAM" : "ROM",
        (mm & APPLE2HOST_MF_WRITERAM) ? "RAM" : "protected");
    PUT("  INTCXROM %-3s  SLOTC3ROM %-3s\n",
        (mm & APPLE2HOST_MF_INTCXROM) ? "on" : "off",
        (mm & APPLE2HOST_MF_SLOTC3ROM) ? "on" : "off");
    PUT("\nSlots\n");
    for (i = 0; i < total; i++) {
        if (i == 8)
            PUT("  Aux   %s%s\n", cards[i][0] ? cards[i] : "(empty)",
                fuji[i] ? "  <- FujiNet" : "");
        else
            PUT("  %d     %s%s\n", i, cards[i][0] ? cards[i] : "(empty)",
                fuji[i] ? "  <- FujiNet" : "");
    }
    PUT("%s", extra);
#undef PUT
    return n;
}

/* ---- disassembly ------------------------------------------------------------------------ */

/* The 16-bit address whose name also holds at a 24-bit one: the soft switches
 * show in four banks, and the monitor is in bank $FF. */
static uint32_t alias_of(uint32_t addr)
{
    const uint32_t bank = addr >> 16, off = addr & 0xFFFF;
    if (((bank == 1 || bank == 0xE0 || bank == 0xE1) && off >= 0xC000 &&
         off < 0xC100) || (bank == 0xFF && off >= 0xC100))
        return off;
    return addr;
}

static void label_for_locked(apple2debug *d, uint32_t addr, char *dst, int dstsz,
                             int with_offset)
{
    const char *l = symtabs_exact(&d->syms, addr);
    if (!l) {
        addr = alias_of(addr);
        l = symtabs_exact(&d->syms, addr);
    }
    dst[0] = '\0';
    if (l) {
        snprintf(dst, (size_t)dstsz, "%s", l);
    } else if (with_offset) {
        uint32_t off = 0;
        l = symtabs_at(&d->syms, addr, &off);
        if (l && off > 0 && off <= 16)
            snprintf(dst, (size_t)dstsz, "%s+$%X", l, off);
    }
}

static void fill_line_bank_locked(apple2debug *d, int bank, uint32_t addr,
                                  apple2debug_line *l, const regs_t *r, int *mx)
{
    apple2dasm_line ins;
    int i, o = 0;

    memset(l, 0, sizeof *l);
    if (bank == APPLE2_BANK_CURRENT && addr == r->pc)
        *mx = mx_of(d->m, r);
    decode_bank(d, bank, addr, mx, &ins);
    l->address = addr;
    l->length = ins.len;
    l->is_pc = bank == APPLE2_BANK_CURRENT && addr == r->pc;
    l->target = ins.target;
    l->flags = ins.flags;
    for (i = 0; bank == APPLE2_BANK_CURRENT && i < d->nbp; i++) {
        const apple2debug_breakpoint *b = &d->bp[i];
        if ((b->type & APPLE2DEBUG_BP_EXEC) && addr >= b->start &&
            addr <= b->end) {
            l->has_breakpoint = 1;
            if (b->enabled)
                l->breakpoint_enabled = 1;
        }
    }
    for (i = 0; i < ins.len && o < (int)sizeof l->bytes - 3; i++)
        o += snprintf(l->bytes + o, sizeof l->bytes - (size_t)o, "%s%02X",
                      i ? " " : "", ins.bytes[i]);
    label_for_locked(d, addr, l->label, sizeof l->label, 0);
    snprintf(l->disasm, sizeof l->disasm, "%s", ins.text);

    if (ins.flags & (APPLE2DASM_JUMP | APPLE2DASM_CALL)) {
        label_for_locked(d, ins.target, l->comment, sizeof l->comment, 1);
    } else {
        /* an absolute operand that names a place: a soft switch, a monitor
         * variable, a routine's address */
        const char *p = strchr(ins.text, '$');
        const size_t n = p && !ins.imm ? strspn(p + 1, "0123456789ABCDEF") : 0;
        if (n == 4 || n == 6) {
            uint32_t v = (uint32_t)strtoul(p + 1, NULL, 16);
            if (n == 4 && d->m->is816 && bank == APPLE2_BANK_CURRENT)
                v |= (uint32_t)r->dbr << 16;
            label_for_locked(d, v, l->comment, sizeof l->comment, 0);
        }
    }
}

/* Lines down from addr in a bank; the session's lock is held. */
static int disassemble_locked(apple2debug *d, int bank, uint32_t addr,
                              apple2debug_line *out, int max, int *pc_line)
{
    const uint32_t mask = bank == APPLE2_BANK_CURRENT ? d->m->mask : 0xFFFF;
    regs_t r;
    int n, mx = -1;

    get_regs(d, &r);
    for (n = 0; n < max; n++) {
        addr &= mask;
        fill_line_bank_locked(d, bank, addr, &out[n], &r, &mx);
        if (out[n].is_pc && pc_line && *pc_line < 0)
            *pc_line = n;
        addr += (uint32_t)out[n].length;
    }
    return n;
}

int apple2debug_disassemble(apple2debug *d, uint32_t addr, apple2debug_line *out,
                            int max, int *pc_line)
{
    return apple2debug_disassemble_bank(d, APPLE2_BANK_CURRENT, addr, out, max, pc_line);
}

static uint32_t row_address_locked(apple2debug *d, uint32_t addr, int rows)
{
    const uint32_t mask = d->m->mask;
    apple2dasm_line ins;
    int back, mx = -1;

    if (!d->live || rows == 0)
        return addr;
    if (rows > 0) {
        while (rows--)
            addr = (addr + (uint32_t)decode_bank(d, 0, addr, &mx, &ins)) & mask;
        return addr;
    }
    /* Backwards: the longest run of instructions that lands exactly on addr,
     * from as far back as the rows could take. */
    rows = -rows;
    for (back = rows * (d->m->is816 ? 4 : 3); back >= 1; back--) {
        uint32_t starts[256];
        int count = 0;
        uint32_t a = (addr - (uint32_t)back) & mask;
        mx = -1;
        while (count < 256) {
            const uint32_t dist = (addr - a) & mask;
            if (dist == 0 || dist > (uint32_t)back)
                break;
            starts[count++] = a;
            a = (a + (uint32_t)decode_bank(d, 0, a, &mx, &ins)) & mask;
        }
        if (a == addr && count >= rows)
            return starts[count - rows];
    }
    return (addr - (uint32_t)rows) & mask;
}

int apple2debug_row_address(apple2debug *d, uint32_t addr, int rows)
{
    uint32_t a;
    if (!d) return (int)addr;
    pthread_mutex_lock(&d->mtx);
    a = row_address_locked(d, addr & d->m->mask, rows);
    pthread_mutex_unlock(&d->mtx);
    return (int)a;
}

/* ---- symbols and labels ---------------------------------------------------------- */

int apple2debug_symbols_load(apple2debug *d, const char *path, const char *table)
{
    int rc;
    pthread_mutex_lock(&d->mtx);
    rc = symtabs_load_file(&d->syms, path, table);
    bump_locked(d);
    pthread_mutex_unlock(&d->mtx);
    return rc;
}

const char *apple2debug_symbol_at(apple2debug *d, uint32_t addr, uint32_t *offset)
{
    return symtabs_at(&d->syms, addr, offset);
}

int apple2debug_symbol_find(apple2debug *d, const char *name, uint32_t *addr)
{
    return symtabs_find(&d->syms, name, addr);
}

int apple2debug_load_symbols(apple2debug *d, const char *path, char *msg,
                             int msgsz)
{
    int n;

    if (!d) return -1;
    if (msg && msgsz > 0) msg[0] = '\0';
    if (!path || !*path) {
        if (msg && msgsz > 0)
            snprintf(msg, (size_t)msgsz, "Choose a symbol file.");
        return -1;
    }
    pthread_mutex_lock(&d->mtx);
    n = symtabs_load_file(&d->syms, path, "file");
    bump_locked(d);
    pthread_mutex_unlock(&d->mtx);
    if (msg && msgsz > 0) {
        if (n < 0)
            snprintf(msg, (size_t)msgsz, "Cannot read %s", path);
        else
            snprintf(msg, (size_t)msgsz, "%d label%s from %s", n,
                     n == 1 ? "" : "s", path);
    }
    return n;
}

int apple2debug_label_address(apple2debug *d, const char *label)
{
    uint32_t a;
    int rc;
    if (!d || !label) return -1;
    pthread_mutex_lock(&d->mtx);
    rc = symtabs_find(&d->syms, label, &a) ? (int)a : -1;
    pthread_mutex_unlock(&d->mtx);
    return rc;
}

int apple2debug_address_label(apple2debug *d, uint32_t addr, char *dst, int dstsz)
{
    if (!d || !dst || dstsz <= 0) return 0;
    pthread_mutex_lock(&d->mtx);
    label_for_locked(d, addr, dst, dstsz, 0);
    pthread_mutex_unlock(&d->mtx);
    return (int)strlen(dst);
}

int apple2debug_set_label(apple2debug *d, uint32_t addr, const char *label)
{
    if (!d) return -1;
    pthread_mutex_lock(&d->mtx);
    symtabs_set_user(&d->syms, addr, label);
    bump_locked(d);
    pthread_mutex_unlock(&d->mtx);
    return 0;
}

int apple2debug_label_completions(apple2debug *d, const char *word, char *dst,
                                 int dstsz, int maxn)
{
    size_t wl = strlen(word);
    const char *name;
    int i, count = 0, n = 0;

    if (!wl || dstsz <= 0) return 0;
    dst[0] = '\0';
    pthread_mutex_lock(&d->mtx);
    for (i = 0; (name = symtabs_name_at(&d->syms, i)) != NULL && count < maxn;
         i++) {
        size_t k;
        for (k = 0; k < wl && name[k]; k++) {
            char a = name[k], b = word[k];
            if (a >= 'A' && a <= 'Z') a = (char)(a + 32);
            if (b >= 'A' && b <= 'Z') b = (char)(b + 32);
            if (a != b) break;
        }
        if (k == wl) {
            int w = snprintf(dst + n, (size_t)(dstsz - n), "%s\n", name);
            if (w < 0 || w >= dstsz - n) break;
            n += w;
            count++;
        }
    }
    pthread_mutex_unlock(&d->mtx);
    return count;
}

/* ---- breakpoints ----------------------------------------------------------------- */

int apple2debug_breakpoint_add(apple2debug *d, int type, uint32_t start,
                              uint32_t end, const char *cond, char *err,
                              int errsz)
{
    apple2debug_breakpoint *b;
    int id;

    if (err && errsz > 0) err[0] = '\0';
    if (!d) return -1;
    if (!(type & 7) || (type & ~7)) {
        set_err(err, errsz, "no such breakpoint type");
        return -1;
    }
    start &= d->m->mask;
    end &= d->m->mask;
    if (end < start) {
        uint32_t t = start;
        start = end;
        end = t;
    }
    pthread_mutex_lock(&d->mtx);
    if (cond && *cond) {
        long v;
        char why[96];
        d->in_access = 1;
        d->acc_value = d->acc_addr = 0;
        if (eval_locked(d, cond, &v, why, sizeof why) != 0 &&
            strcmp(why, "division by zero") != 0) {
            d->in_access = 0;
            pthread_mutex_unlock(&d->mtx);
            set_err(err, errsz, why);
            return -1;
        }
        d->in_access = 0;
    }
    if (d->nbp >= MAX_BP) {
        pthread_mutex_unlock(&d->mtx);
        set_err(err, errsz, "too many breakpoints");
        return -1;
    }
    b = &d->bp[d->nbp++];
    memset(b, 0, sizeof *b);
    b->id = id = d->next_id++;
    b->type = type;
    b->start = start;
    b->end = end;
    b->enabled = 1;
    snprintf(b->condition, sizeof b->condition, "%s", cond ? cond : "");
    rebuild_locked(d);
    bump_locked(d);
    pthread_mutex_unlock(&d->mtx);
    return id;
}

void apple2debug_breakpoint_remove(apple2debug *d, int id)
{
    int i;
    if (!d) return;
    pthread_mutex_lock(&d->mtx);
    for (i = 0; i < d->nbp; i++) {
        if (d->bp[i].id == id) {
            memmove(&d->bp[i], &d->bp[i + 1],
                    (size_t)(d->nbp - i - 1) * sizeof d->bp[0]);
            d->nbp--;
            break;
        }
    }
    rebuild_locked(d);
    bump_locked(d);
    pthread_mutex_unlock(&d->mtx);
}

void apple2debug_breakpoint_enable(apple2debug *d, int id, int enabled)
{
    int i;
    if (!d) return;
    pthread_mutex_lock(&d->mtx);
    for (i = 0; i < d->nbp; i++)
        if (d->bp[i].id == id)
            d->bp[i].enabled = enabled != 0;
    rebuild_locked(d);
    bump_locked(d);
    pthread_mutex_unlock(&d->mtx);
}

int apple2debug_breakpoint_list(apple2debug *d, apple2debug_breakpoint *out, int max)
{
    int n;
    if (!d) return 0;
    pthread_mutex_lock(&d->mtx);
    n = d->nbp < max ? d->nbp : max;
    memcpy(out, d->bp, (size_t)n * sizeof *out);
    pthread_mutex_unlock(&d->mtx);
    return n;
}

void apple2debug_breakpoint_clear_hits(apple2debug *d)
{
    int i;
    if (!d) return;
    pthread_mutex_lock(&d->mtx);
    for (i = 0; i < d->nbp; i++)
        d->bp[i].hits = 0;
    bump_locked(d);
    pthread_mutex_unlock(&d->mtx);
}

void apple2debug_breakpoint_clear(apple2debug *d)
{
    if (!d) return;
    pthread_mutex_lock(&d->mtx);
    d->nbp = 0;
    rebuild_locked(d);
    bump_locked(d);
    pthread_mutex_unlock(&d->mtx);
}

int apple2debug_breakpoint_check(apple2debug *d, uint32_t addr)
{
    int i, found = 0;
    if (!d) return 0;
    pthread_mutex_lock(&d->mtx);
    for (i = 0; i < d->nbp; i++)
        if ((d->bp[i].type & APPLE2DEBUG_BP_EXEC) && addr >= d->bp[i].start &&
            addr <= d->bp[i].end)
            found = 1;
    pthread_mutex_unlock(&d->mtx);
    return found;
}

int apple2debug_breakpoint_toggle(apple2debug *d, uint32_t addr)
{
    int i, found = -1;
    if (!d) return 0;
    pthread_mutex_lock(&d->mtx);
    for (i = 0; i < d->nbp; i++)
        if (d->bp[i].type == APPLE2DEBUG_BP_EXEC && d->bp[i].start == addr &&
            d->bp[i].end == addr) {
            found = d->bp[i].id;
            break;
        }
    pthread_mutex_unlock(&d->mtx);
    if (found >= 0) {
        apple2debug_breakpoint_remove(d, found);
        return 0;
    }
    return apple2debug_breakpoint_add(d, APPLE2DEBUG_BP_EXEC, addr, addr, NULL,
                                     NULL, 0) >= 0;
}

/* ---- trace ------------------------------------------------------------------------ */

void apple2debug_trace_enable(apple2debug *d, int on)
{
    if (!d) return;
    if (on) {
        pthread_mutex_lock(&d->trace_mtx);
        if (!d->ring)
            d->ring = calloc(TRACE_N, sizeof *d->ring);
        if (!d->ring)
            on = 0;
        pthread_mutex_unlock(&d->trace_mtx);
    }
    pthread_mutex_lock(&d->mtx);
    d->trace_on = on != 0;
    bump_locked(d);
    pthread_mutex_unlock(&d->mtx);
}

int apple2debug_trace_enabled(apple2debug *d)
{
    return d && d->trace_on;
}

int apple2debug_trace_read(apple2debug *d, apple2debug_trace *out, int max)
{
    int n, i;
    if (!d || !out) return 0;
    pthread_mutex_lock(&d->trace_mtx);
    n = !d->ring ? 0 : d->ring_count < max ? d->ring_count : max;
    for (i = 0; i < n; i++)
        out[i] = d->ring[(d->ring_head - 1 - i + TRACE_N) % TRACE_N];
    pthread_mutex_unlock(&d->trace_mtx);
    return n;
}

int apple2debug_trace_count(apple2debug *d)
{
    int n;
    if (!d) return 0;
    pthread_mutex_lock(&d->trace_mtx);
    n = d->ring_count;
    pthread_mutex_unlock(&d->trace_mtx);
    return n;
}

void apple2debug_trace_clear(apple2debug *d)
{
    if (!d) return;
    pthread_mutex_lock(&d->trace_mtx);
    d->ring_head = d->ring_count = 0;
    pthread_mutex_unlock(&d->trace_mtx);
    apple2debug_touch(d);
}

static void trace_decode(const apple2debug_trace *t, apple2dasm_line *ins)
{
    if (t->cpu)
        apple2dasm_decode816(t->pc, t->bytes, t->cpu == 2 || t->p & 0x20,
                             t->cpu == 2 || t->p & 0x10, ins);
    else
        apple2dasm_decode((uint16_t)t->pc, t->bytes, ins);
}

int apple2debug_trace_format(const apple2debug_trace *t, char *dst, int dstsz)
{
    apple2dasm_line ins;

    if (!t || !dst || dstsz <= 0) return 0;
    trace_decode(t, &ins);
    if (t->cpu)
        return snprintf(dst, (size_t)dstsz,
                        "%06X  %-14s A=%04X X=%04X Y=%04X P=%02X%s SP=%04X D=%04X B=%02X",
                        t->pc, ins.text, t->a, t->x, t->y, t->p,
                        t->cpu == 2 ? "e" : " ", t->sp, t->d, t->dbr);
    return snprintf(dst, (size_t)dstsz,
                    "%04X  %-14s A=%02X X=%02X Y=%02X P=%02X SP=%02X",
                    t->pc, ins.text, t->a, t->x, t->y, t->p, t->sp & 0xFF);
}

int apple2debug_trace_match(const apple2debug_trace *t, int filter, uint32_t lo,
                            uint32_t hi)
{
    apple2dasm_line ins;

    if (!t) return 0;
    if (filter == APPLE2DEBUG_TRACE_RANGE) {
        if (lo > hi) { uint32_t x = lo; lo = hi; hi = x; }
        return t->pc >= lo && t->pc <= hi;
    }
    if (filter == APPLE2DEBUG_TRACE_BRANCHES) {
        trace_decode(t, &ins);
        return (ins.flags & (APPLE2DASM_JUMP | APPLE2DASM_CALL |
                             APPLE2DASM_RET)) != 0;
    }
    return 1;
}

/* ---- memory banks ---------------------------------------------------------------- */

static const struct { const char *name, *prefix; } bank_info[APPLE2_BANK_COUNT] = {
    { "As the CPU sees it", "" },
    { "Main RAM", "main" },
    { "Aux RAM", "aux" },
    { "Language card RAM bank 1 ($D000)", "lc1" },
    { "Language card RAM bank 2 ($D000)", "lc2" },
    { "Language card RAM ($E000)", "lchi" },
    { "System ROM", "rom" },
    { "Aux language card RAM bank 1 ($D000)", "alc1" },
    { "Aux language card RAM bank 2 ($D000)", "alc2" },
    { "Aux language card RAM ($E000)", "alchi" },
};

const char *apple2debug_bank_name(int bank)
{
    return bank >= 0 && bank < APPLE2_BANK_COUNT ? bank_info[bank].name : NULL;
}

const char *apple2debug_bank_prefix(int bank)
{
    return bank >= 0 && bank < APPLE2_BANK_COUNT ? bank_info[bank].prefix : NULL;
}

int apple2debug_bank_parse(const char *text, int *consumed)
{
    int b;
    size_t n;

    if (!text) return -1;
    while (*text == ' ' || *text == '\t') text++;
    for (b = APPLE2_BANK_MAIN; b < APPLE2_BANK_COUNT; b++) {
        size_t k;
        n = strlen(bank_info[b].prefix);
        for (k = 0; k < n && tolower((unsigned char)text[k]) == bank_info[b].prefix[k]; k++) ;
        if (k == n && text[n] == ':') {
            if (consumed) *consumed = (int)n + 1;
            return b;
        }
    }
    return -1;
}

/* The host store and offset behind (bank, addr); 0 when the bank does not
 * cover addr. */
static int bank_map(const apple2debug *d, int bank, uint32_t addr, int *store,
                    unsigned *off)
{
    switch (bank) {
    case APPLE2_BANK_MAIN: case APPLE2_BANK_AUX:
        if (addr >= 0xC000) return 0;
        *store = bank == APPLE2_BANK_MAIN ? APPLE2HOST_BANKSTORE_MAIN
                                          : APPLE2HOST_BANKSTORE_AUX;
        *off = addr;
        return 1;
    case APPLE2_BANK_LC1: case APPLE2_BANK_LC2: case APPLE2_BANK_LCHI:
    case APPLE2_BANK_AUXLC1: case APPLE2_BANK_AUXLC2: case APPLE2_BANK_AUXLCHI: {
        int hi = bank == APPLE2_BANK_LCHI || bank == APPLE2_BANK_AUXLCHI;
        int two = bank == APPLE2_BANK_LC2 || bank == APPLE2_BANK_AUXLC2;
        if (hi ? addr < 0xE000 : (addr < 0xD000 || addr >= 0xE000)) return 0;
        *store = bank >= APPLE2_BANK_AUXLC1 ? APPLE2HOST_BANKSTORE_LCAUX
                                            : APPLE2HOST_BANKSTORE_LCMAIN;
        *off = hi ? 0x2000u + (addr - 0xE000u)
                  : (two ? 0x1000u : 0u) + (addr - 0xD000u);
        return 1;
    }
    case APPLE2_BANK_ROM:
        if (addr < (d->m->has_aux() ? 0xC100u : 0xD000u)) return 0;
        *store = APPLE2HOST_BANKSTORE_ROM;
        *off = addr - 0xC000u;
        return 1;
    default:
        return 0;
    }
}

static int bank_present_locked(apple2debug *d, int bank)
{
    if (bank == APPLE2_BANK_CURRENT) return 1;
    if (!d->live) return 0;
    switch (bank) {
    case APPLE2_BANK_MAIN: return d->m->bank_present(APPLE2HOST_BANKSTORE_MAIN);
    case APPLE2_BANK_AUX: return d->m->bank_present(APPLE2HOST_BANKSTORE_AUX);
    case APPLE2_BANK_LC1: case APPLE2_BANK_LC2: case APPLE2_BANK_LCHI:
        return d->m->bank_present(APPLE2HOST_BANKSTORE_LCMAIN);
    case APPLE2_BANK_AUXLC1: case APPLE2_BANK_AUXLC2: case APPLE2_BANK_AUXLCHI:
        return d->m->bank_present(APPLE2HOST_BANKSTORE_LCAUX);
    case APPLE2_BANK_ROM: return d->m->bank_present(APPLE2HOST_BANKSTORE_ROM);
    default: return 0;
    }
}

static int bank_read_locked(apple2debug *d, int bank, uint32_t addr,
                            uint8_t *dst, int n)
{
    int i, covered = 0;

    if (bank == APPLE2_BANK_CURRENT) {
        if (d->live) d->m->read(addr, dst, (unsigned)n);
        else memset(dst, 0xFF, (size_t)n);
        return n;
    }
    memset(dst, 0xFF, (size_t)n);
    if (!bank_present_locked(d, bank)) return 0;
    for (i = 0; i < n; i++) {
        int store;
        unsigned off;
        if (bank_map(d, bank, (addr + (uint32_t)i) & 0xFFFF, &store, &off) &&
            d->m->bank_read(store, off, &dst[i], 1) == 1)
            covered++;
    }
    return covered ? n : 0;
}

int apple2debug_bank_valid(apple2debug *d, int bank)
{
    int v;
    if (!d || bank < 0 || bank >= APPLE2_BANK_COUNT) return 0;
    pthread_mutex_lock(&d->mtx);
    v = bank_present_locked(d, bank);
    pthread_mutex_unlock(&d->mtx);
    return v;
}

int apple2debug_bank_range(apple2debug *d, int bank, uint32_t *lo, uint32_t *hi)
{
    uint32_t l = 0, h = 0xFFFF;
    if (!d || bank < 0 || bank >= APPLE2_BANK_COUNT) return 0;
    switch (bank) {
    case APPLE2_BANK_CURRENT: h = d->m->mask; break;
    case APPLE2_BANK_MAIN: case APPLE2_BANK_AUX: h = 0xBFFF; break;
    case APPLE2_BANK_LC1: case APPLE2_BANK_LC2:
    case APPLE2_BANK_AUXLC1: case APPLE2_BANK_AUXLC2: l = 0xD000; h = 0xDFFF; break;
    case APPLE2_BANK_LCHI: case APPLE2_BANK_AUXLCHI: l = 0xE000; break;
    case APPLE2_BANK_ROM: l = d->m->has_aux() ? 0xC100 : 0xD000; break;
    default: break;
    }
    if (lo) *lo = l;
    if (hi) *hi = h;
    return apple2debug_bank_valid(d, bank);
}

int apple2debug_read_bank(apple2debug *d, int bank, uint32_t addr, uint8_t *dst, int n)
{
    int r;
    if (!d || !dst || n <= 0 || bank < 0 || bank >= APPLE2_BANK_COUNT) return 0;
    pthread_mutex_lock(&d->mtx);
    if (!d->live) {
        memset(dst, 0, (size_t)n);
        r = 0;
    } else {
        r = bank_read_locked(d, bank, addr, dst, n);
    }
    pthread_mutex_unlock(&d->mtx);
    return r;
}

void apple2debug_write_bank(apple2debug *d, int bank, uint32_t addr, uint8_t value)
{
    int store;
    unsigned off;

    if (!d || bank < 0 || bank >= APPLE2_BANK_COUNT) return;
    if (bank == APPLE2_BANK_CURRENT) {
        apple2debug_write(d, addr, value);
        return;
    }
    if (bank == APPLE2_BANK_ROM) return;
    pthread_mutex_lock(&d->mtx);
    if (d->live && bank_present_locked(d, bank) &&
        bank_map(d, bank, addr & 0xFFFF, &store, &off)) {
        d->m->bank_write(store, off, &value, 1);
        bump_locked(d);
    }
    pthread_mutex_unlock(&d->mtx);
}

static uint8_t fold(uint8_t b) { return b >= 'a' && b <= 'z' ? (uint8_t)(b - 32) : b; }

/* Matches lying whole in lo..hi, going up or down. mtx held. */
static int search_locked(apple2debug *d, int bank, const uint8_t *pat, int n,
                         uint8_t mask, int flags, uint32_t lo, uint32_t hi,
                         int down, uint32_t *out, int max)
{
    enum { BLOCK = 0x4000 };
    const int nocase = flags & APPLE2DEBUG_SEARCH_NOCASE;
    uint8_t *buf;
    uint32_t left;      /* start addresses still to try */
    int found = 0;

    if (hi < lo || hi - lo + 1 < (uint32_t)n) return 0;
    buf = malloc(BLOCK + (size_t)n);
    if (!buf) return -1;
    left = hi - lo + 2 - (uint32_t)n;
    while (left && found < max) {
        const uint32_t size = left < BLOCK ? left : BLOCK;
        const uint32_t base = down ? lo + left - size : hi + 2 - (uint32_t)n - left;
        uint32_t i;
        bank_read_locked(d, bank, base, buf, (int)size + n - 1);
        for (i = 0; i < size && found < max; i++) {
            const uint32_t at = down ? size - 1 - i : i;
            int k;
            for (k = 0; k < n; k++) {
                uint8_t b = buf[at + (uint32_t)k], p = pat[k];
                if (nocase) { b = fold(b); p = fold(p); }
                if ((b ^ p) & mask) break;
            }
            if (k == n) out[found++] = base + at;
        }
        left -= size;
    }
    free(buf);
    return found;
}

int apple2debug_search_bank(apple2debug *d, int bank, const uint8_t *pat, int n,
                            uint8_t mask, int flags, uint32_t from, uint32_t to,
                            uint32_t *out, int max)
{
    uint32_t lo, hi;
    int found = -1;

    if (!d || !pat || n <= 0 || !out || max <= 0 || bank < 0 ||
        bank >= APPLE2_BANK_COUNT) return -1;
    apple2debug_bank_range(d, bank, &lo, &hi);
    if (from > to) { uint32_t x = from; from = to; to = x; }
    if (from < lo) from = lo;
    if (to > hi) to = hi;
    pthread_mutex_lock(&d->mtx);
    if (d->live && d->stopped)
        found = bank_present_locked(d, bank)
                    ? search_locked(d, bank, pat, n, mask, flags, from, to, 0, out, max)
                    : 0;
    pthread_mutex_unlock(&d->mtx);
    return found;
}

int apple2debug_disassemble_bank(apple2debug *d, int bank, uint32_t addr,
                                 apple2debug_line *out, int max, int *pc_line)
{
    int n = 0;

    if (pc_line) *pc_line = -1;
    if (!d || !out || bank < 0 || bank >= APPLE2_BANK_COUNT) return 0;
    pthread_mutex_lock(&d->mtx);
    if (d->live && bank_present_locked(d, bank))
        n = disassemble_locked(d, bank, addr, out, max, pc_line);
    pthread_mutex_unlock(&d->mtx);
    return n;
}

/* ---- memory search ------------------------------------------------------------ */

int apple2debug_search(apple2debug *d, const uint8_t *pat, int n, uint8_t mask,
                      int flags, uint32_t from, uint32_t to, uint32_t *out,
                      int max)
{
    return apple2debug_search_bank(d, APPLE2_BANK_CURRENT, pat, n, mask, flags,
                                   from, to, out, max);
}

int apple2debug_search_next(apple2debug *d, const uint8_t *pat, int n,
                           uint8_t mask, int flags, uint32_t from,
                           int backward, uint32_t *found)
{
    return apple2debug_search_next_bank(d, APPLE2_BANK_CURRENT, pat, n, mask,
                                        flags, from, backward, found);
}

int apple2debug_search_next_bank(apple2debug *d, int bank, const uint8_t *pat,
                                 int n, uint8_t mask, int flags, uint32_t from,
                                 int backward, uint32_t *found)
{
    const uint32_t tail = (uint32_t)n - 1;
    uint32_t lo, hi;
    int r = -1;

    if (!d || !pat || n <= 0 || !found || bank < 0 || bank >= APPLE2_BANK_COUNT)
        return -1;
    apple2debug_bank_range(d, bank, &lo, &hi);
    pthread_mutex_lock(&d->mtx);
    if (d->live && d->stopped) {
        /* Past `from`, then round; a match may run over `from` itself. */
        const uint32_t over = from + tail < hi ? from + tail : hi;
        r = 0;
        if (!bank_present_locked(d, bank)) {
            /* nothing there */
        } else if (backward) {
            if (from > lo)
                r = search_locked(d, bank, pat, n, mask, flags, lo,
                                  over - (from + tail <= hi), 1, found, 1);
            if (!r)
                r = search_locked(d, bank, pat, n, mask, flags,
                                  from > lo ? from : lo, hi, 1, found, 1);
        } else {
            if (from < hi)
                r = search_locked(d, bank, pat, n, mask, flags,
                                  from + 1 > lo ? from + 1 : lo, hi, 0, found, 1);
            if (!r)
                r = search_locked(d, bank, pat, n, mask, flags, lo, over, 0, found, 1);
        }
    }
    pthread_mutex_unlock(&d->mtx);
    return r;
}

/* ---- files ------------------------------------------------------------------------ */

static int write_bytes(const char *path, const uint8_t *data, size_t n,
                       char *msg, int msgsz)
{
    FILE *f = fopen(path, "wb");
    if (!f || fwrite(data, 1, n, f) != n) {
        if (f) fclose(f);
        if (msg && msgsz > 0)
            snprintf(msg, (size_t)msgsz, "Cannot write %s", path);
        return -1;
    }
    fclose(f);
    if (msg && msgsz > 0)
        snprintf(msg, (size_t)msgsz, "Saved %zu bytes to %s", n, path);
    return 0;
}

static void not_running(char *msg, int msgsz)
{
    if (msg && msgsz > 0)
        snprintf(msg, (size_t)msgsz, "The machine is not running.");
}

int apple2debug_save(apple2debug *d, const char *kind, const char *path,
                     char *msg, int msgsz)
{
    FILE *f;
    int live;

    if (!d || !kind || !path) {
        not_running(msg, msgsz);
        return -1;
    }
    if (!strcmp(kind, "mem")) {
        const uint32_t size = d->m->mask + 1;
        uint8_t *buf = malloc(size);
        int rc;

        if (!buf) return -1;
        pthread_mutex_lock(&d->mtx);
        live = d->live;
        if (live)
            d->m->read(0, buf, size);
        pthread_mutex_unlock(&d->mtx);
        if (!live) {
            free(buf);
            not_running(msg, msgsz);
            return -1;
        }
        rc = write_bytes(path, buf, size, msg, msgsz);
        free(buf);
        return rc;
    }
    if (!strcmp(kind, "dis")) {
        uint32_t a = 0;

        pthread_mutex_lock(&d->mtx);
        live = d->live;
        f = live ? fopen(path, "w") : NULL;
        if (f) {
            regs_t r;
            uint32_t end;
            int mx = -1;
            get_regs(d, &r);
            a = r.pc & 0xFF0000;        /* the bank the PC is in */
            end = a + 0x10000;
            while (a < end) {
                apple2debug_line l;
                fill_line_bank_locked(d, 0, a, &l, &r, &mx);
                if (l.label[0])
                    fprintf(f, "%s:\n", l.label);
                fprintf(f, "  %0*X  %-*s %-18s%s%s\n", digits(d), l.address,
                        d->m->is816 ? 11 : 9, l.bytes,
                        l.disasm, l.comment[0] ? "; " : "", l.comment);
                a += (uint32_t)l.length;
            }
            fclose(f);
        }
        pthread_mutex_unlock(&d->mtx);
        if (!live) {
            not_running(msg, msgsz);
            return -1;
        }
        if (!f) {
            if (msg && msgsz > 0)
                snprintf(msg, (size_t)msgsz, "Cannot write %s", path);
            return -1;
        }
        if (msg && msgsz > 0)
            snprintf(msg, (size_t)msgsz, "Saved %s", path);
        return 0;
    }
    if (!strcmp(kind, "regs")) {
        apple2debug_cpu cp;
        apple2debug_regval regs[APPLE2DEBUG_REGS_MAX];
        char text[2560];
        int i, n;

        apple2debug_cpu_get(d, &cp);
        pthread_mutex_lock(&d->mtx);
        live = d->live;
        pthread_mutex_unlock(&d->mtx);
        if (!live) {
            not_running(msg, msgsz);
            return -1;
        }
        f = fopen(path, "w");
        if (!f) {
            if (msg && msgsz > 0)
                snprintf(msg, (size_t)msgsz, "Cannot write %s", path);
            return -1;
        }
        n = apple2debug_registers(d, regs);
        for (i = 0; i < n; i++)
            fprintf(f, "%s=%0*X ", regs[i].name, regs[i].digits, regs[i].value);
        fprintf(f, "(%s)\n", cp.is_65816 ? (cp.ef ? "65816, emulation mode" : "65816")
                              : cp.is_65c02 ? "65C02" : "6502");
        fprintf(f, "cycles=%llu frame=%u line=%d horz=%d%s\n",
                (unsigned long long)cp.cycles, cp.frame, cp.line, cp.horz,
                cp.jammed ? " JAMMED" : "");
        apple2debug_io_state(d, text, sizeof text);
        fprintf(f, "\n%s", text);
        fclose(f);
        if (msg && msgsz > 0)
            snprintf(msg, (size_t)msgsz, "Saved %s", path);
        return 0;
    }
    if (msg && msgsz > 0)
        snprintf(msg, (size_t)msgsz, "Unknown save kind %s (dis, mem, regs)",
                 kind);
    return -1;
}

/* ---- FujiNet ----------------------------------------------------------------
 * The trace belongs to the session (it runs from session start); these read
 * it. The rest of the state is the card's slot and the Listener's count. */

int apple2debug_fujinet_trace(apple2debug *d, apple2_fuji_packet *out, int max)
{
    return d ? sptrace_copy(d->s->sptrace, out, max) : 0;
}

void apple2debug_fujinet_trace_clear(apple2debug *d)
{
    if (d) sptrace_clear(d->s->sptrace);
}

int apple2debug_fujinet_state(apple2debug *d, char *dst, int dstsz)
{
    apple2session *s;
    int slot, len;

    if (!dst || dstsz <= 0) return 0;
    dst[0] = '\0';
    if (!d) return 0;
    s = d->s;
    slot = apple2session_fujinet_slot(s);
    if (slot)
        len = snprintf(dst, (size_t)dstsz,
                       "Card       slot %d\n"
                       "Listener   %s (SLIP)\n",
                       slot, apple2session_slip_endpoint(s));
    else
        len = snprintf(dst, (size_t)dstsz, "Card       none\n");
    if (len < 0 || len >= dstsz) return (int)strlen(dst);
    len += snprintf(dst + len, (size_t)(dstsz - len),
                    "FujiNet    %s\n"
                    "Devices    %d registered\n"
                    "Link       %s\n\n",
                    apple2session_fujinet_external(s) ? "external"
                    : apple2session_fujinet_running(s) ? "running"
                                                       : "not running",
                    s->running ? s->mach->fujinet_devices() : 0,
                    apple2session_fujinet_link(s) ? "connected"
                                                  : "not connected");
    if (len < 0 || len >= dstsz) return (int)strlen(dst);
    return len + sptrace_describe(s->sptrace, dst + len, dstsz - len);
}
