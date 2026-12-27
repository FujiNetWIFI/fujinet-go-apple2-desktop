/*
 * The debugger on the IIgs: 24-bit addresses, 16-bit registers, M/X-aware
 * disassembly, stepping, watched addresses and the Video tab's super hi-res.
 *
 * Copyright (C) 2026 Thomas Cherryhomes
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "apple2debug.h"
#include "apple2session.h"
#include "apple2vidtab.h"
#include "m6502dasm.h"

static int g_fail;
#define CHECK(c, ...) do { if (!(c)) { g_fail++; printf("FAIL %d: ", __LINE__); \
                           printf(__VA_ARGS__); putchar('\n'); } } while (0)

static void ms(int n)
{
    struct timespec t = { n / 1000, (n % 1000) * 1000000L };
    nanosleep(&t, NULL);
}

static apple2debug *d;
static char g_out[16384];

/* One console command; its output, with the final newline gone. */
static const char *cmd(const char *fmt, ...)
{
    char line[256];
    size_t n;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    apple2debug_command(d, line, g_out, sizeof g_out);
    n = strlen(g_out);
    if (n && g_out[n - 1] == '\n') g_out[n - 1] = '\0';
    return g_out;
}

static int wait_stop(uint64_t serial, int limit)
{
    for (; limit > 0; limit -= 2) {
        if (apple2debug_is_stopped(d) && apple2debug_stop_serial(d) != serial) return 1;
        ms(2);
    }
    return 0;
}

static const char *why(void)
{
    static char text[128];
    apple2debug_stop_reason(d, text, sizeof text, NULL);
    return text;
}

static int pc(void)
{
    apple2debug_cpu c;
    apple2debug_cpu_get(d, &c);
    return c.pc;
}

static void go(void)
{
    const uint64_t at = apple2debug_stop_serial(d);
    apple2debug_resume(d);
    if (!wait_stop(at, 3000)) { apple2debug_stop(d); wait_stop(at, 1000); }
}

static void dasm(const char *text, int len, int m8, int x8, const uint8_t *b, uint32_t target)
{
    apple2dasm_line l;
    int n = apple2dasm_decode816(0x021000, b, m8, x8, &l);
    CHECK(n == len && !strcmp(l.text, text) && l.target == target,
          "want %s (%d) %06X, got %s (%d) %06X", text, len, target, l.text, n, l.target);
}
#define B(...) (const uint8_t[]){ __VA_ARGS__, 0, 0, 0 }

static void disassembler(void)
{
    int op;
    dasm("LDA #$34", 2, 1, 1, B(0xA9, 0x34, 0x12), 0);
    dasm("LDA #$1234", 3, 0, 1, B(0xA9, 0x34, 0x12), 0);
    dasm("LDX #$34", 2, 0, 1, B(0xA2, 0x34, 0x12), 0);
    dasm("LDX #$1234", 3, 1, 0, B(0xA2, 0x34, 0x12), 0);
    dasm("SEP #$30", 2, 0, 0, B(0xE2, 0x30), 0);
    dasm("LDA $E12000,X", 4, 0, 0, B(0xBF, 0x00, 0x20, 0xE1), 0);
    dasm("LDA [$12],Y", 2, 0, 0, B(0xB7, 0x12), 0);
    dasm("LDA ($03,S),Y", 2, 0, 0, B(0xB3, 0x03), 0);
    dasm("JSL $E100A8", 4, 0, 0, B(0x22, 0xA8, 0x00, 0xE1), 0xE100A8);
    dasm("JSR $3000", 3, 0, 0, B(0x20, 0x00, 0x30), 0x023000);
    dasm("JMP ($3000,X)", 3, 0, 0, B(0x7C, 0x00, 0x30), 0x023000);
    dasm("JML [$3000]", 3, 0, 0, B(0xDC, 0x00, 0x30), 0x003000);
    dasm("BRA $0FFE", 2, 0, 0, B(0x80, 0xFC), 0x020FFE);
    dasm("BRL $1103", 3, 0, 0, B(0x82, 0x00, 0x01), 0x021103);
    dasm("MVN $01,$E1", 3, 0, 0, B(0x54, 0xE1, 0x01), 0);
    dasm("PEI ($12)", 2, 0, 0, B(0xD4, 0x12), 0);
    dasm("RTL", 1, 0, 0, B(0x6B), 0);
    for (op = 0; op < 256; op++) {
        apple2dasm_line l;
        const uint8_t b[4] = { (uint8_t)op, 1, 2, 3 };
        int wide = apple2dasm_decode816(0, b, 0, 0, &l);
        CHECK(l.text[0] && !(l.flags & APPLE2DASM_ILLEGAL), "opcode %02X", op);
        CHECK(wide - apple2dasm_decode816(0, b, 1, 1, &l) ==
                  ((op & 0x1F) == 0x09 || op == 0xA0 || op == 0xA2 || op == 0xC0 || op == 0xE0),
              "opcode %02X: its length should %sfollow M/X", op, "");
    }
}

/* 02/1000. The JSL at 101D is followed by two bytes the routine steps past. */
static const uint8_t k_main[] = {
    0x18, 0xFB, 0xC2, 0x30, 0xA9, 0x34, 0x12, 0xA2, 0x10, 0x00,
    0x8D, 0x00, 0x20, 0x9F, 0x00, 0x20, 0xE1, 0x22, 0x00, 0x30, 0x02,
    0xE2, 0x20, 0xA9, 0x56, 0xAF, 0x29, 0xC0, 0xE0, 0x22, 0x00, 0x32, 0x02,
    0xAA, 0xBB, 0x80, 0xDD };
static const uint8_t k_3000[] = { 0x20, 0x00, 0x31, 0x6B };                 /* JSR, RTL */
static const uint8_t k_3100[] = { 0xE8, 0xCA, 0x60 };                       /* INX DEX RTS */
static const uint8_t k_3200[] = { 0xC2, 0x20, 0xA3, 0x01, 0x1A, 0x1A, 0x83, 0x01,
                                  0xE2, 0x20, 0x6B };

static void put(uint32_t at, const uint8_t *b, size_t n)
{
    size_t i;
    for (i = 0; i < n; i++) apple2debug_write(d, at + (uint32_t)i, b[i]);
}

static void registers(void)
{
    apple2debug_regval r[APPLE2DEBUG_REGS_MAX], f[APPLE2DEBUG_FLAGS_MAX];
    apple2debug_cpu c;

    CHECK(apple2debug_registers(d, r) == 8 && r[0].digits == 6 && !strcmp(r[7].name, "DBR"), "registers");
    CHECK(apple2debug_flags(d, f) == 9 && !strcmp(f[2].name, "M") && !strcmp(f[8].name, "E"), "flags");
    cmd("set if 1"); cmd("set ef 1"); cmd("set sp $01E0"); cmd("set d 0"); cmd("set dbr 2");
    cmd("set pc 02/1000");
    apple2debug_cpu_get(d, &c);
    CHECK(c.is_65816 && c.ef && c.mf && c.xf && c.pc == 0x021000 && c.dbr == 2 && c.sp == 0x1E0,
          "%s", cmd("regs"));
    CHECK(strstr(cmd("print E1/2000"), "$E12000"), "print E1/2000: %s", g_out);
    CHECK(strstr(cmd("print dbr"), "$0002"), "dbr: %s", g_out);
}

static void stepping(void)
{
    apple2debug_line l[16];
    apple2debug_cpu c;
    uint64_t at;
    int n, i, pcl;

    /* never run: REP and SEP say how long the immediates are */
    n = apple2debug_disassemble(d, 0x021000, l, 16, &pcl);
    CHECK(n == 16 && pcl == 0 && !strcmp(l[3].disasm, "LDA #$1234") &&
              !strcmp(l[4].disasm, "LDX #$0010") && !strcmp(l[9].disasm, "LDA #$56"),
          "listing: %s / %s / %s", l[3].disasm, l[4].disasm, l[9].disasm);
    CHECK(!strcmp(l[10].comment, "NEWVIDEO"), "comment '%s'", l[10].comment);
    CHECK(l[7].target == 0x023000 && l[7].length == 4, "JSL target %06X", l[7].target);

    CHECK(strstr(cmd("step 3"), "$021004  LDA #$1234"), "step 3: %s", g_out);
    apple2debug_cpu_get(d, &c);
    CHECK(!c.ef && !c.mf && !c.xf, "native 16-bit: %s", cmd("regs"));
    cmd("step 4");
    apple2debug_cpu_get(d, &c);
    CHECK(c.a == 0x1234 && c.x == 0x10 && c.pc == 0x021011, "%s", cmd("regs"));
    CHECK(strstr(cmd("mem $E12010 2"), "E12010  34 12"), "STA long,X: %s", g_out);
    CHECK(strstr(cmd("mem 02/2000 2"), "022000  34 12"), "STA abs: %s", g_out);

    CHECK(strstr(cmd("over"), "step over  $021015"), "over a JSL: %s", g_out);
    /* started past the REP the listing still knows the flags it ran with */
    apple2debug_disassemble(d, 0x021004, l, 1, NULL);
    CHECK(!strcmp(l[0].disasm, "LDA #$1234"), "remembered flags: %s", l[0].disasm);
    i = apple2debug_row_address(d, 0x021015, -5);
    CHECK(i == 0x021004, "five rows up: %06X", i);

    cmd("step 2");
    apple2debug_cpu_get(d, &c);
    CHECK(c.a == 0x1256 && c.mf, "8-bit A keeps its high byte: %04X", c.a);
    CHECK(strstr(cmd("step"), "$02101D"), "LDA $E0C029: %s", g_out);
    /* past the inline bytes, not where the target says */
    CHECK(strstr(cmd("over"), "step over  $021023"), "over an inline-parameter call: %s", g_out);

    CHECK(strstr(cmd("runto $023100"), "run to  $023100"), "runto: %s", g_out);
    CHECK(strstr(cmd("out"), "step out  $023003"), "out by RTS: %s", g_out);
    CHECK(strstr(cmd("out"), "step out  $021015"), "out by RTL: %s", g_out);

    at = apple2debug_stop_serial(d);
    CHECK(strstr(cmd("scanline 3"), "scanline"), "scanline: %s", g_out);
    apple2debug_cpu_get(d, &c);
    i = c.line;
    cmd("scanline");
    apple2debug_cpu_get(d, &c);
    CHECK(c.line == (i + 1) % 262, "line %d after %d", c.line, i);
    n = (int)c.frame;
    CHECK(strstr(cmd("frame 2"), "frame"), "frame: %s", g_out);
    apple2debug_cpu_get(d, &c);
    CHECK((int)c.frame == n + 2 && c.line == 0, "frame %d line %d after frame %d", c.frame, c.line, n);
    CHECK(apple2debug_stop_serial(d) == at + 3, "stops");
}

static void breakpoints(void)
{
    apple2debug_breakpoint bp[4];

    cmd("bpw $022000 value==$34 && old==0");
    apple2debug_write(d, 0x022000, 0);
    go();
    CHECK(!strcmp(why(), "write $022000 = $34") && pc() == 0x02100D, "%s at %06X", why(), pc());
    cmd("clear");
    cmd("bpw $E12011");
    go();
    CHECK(!strcmp(why(), "write $E12011 = $12") && pc() == 0x021011, "%s at %06X", why(), pc());
    cmd("clear");
    /* bank 00's soft switches stand for all four banks' */
    cmd("bpr $C029");
    go();
    CHECK(!strcmp(why(), "read $E0C029") && pc() == 0x02101D, "%s at %06X", why(), pc());
    cmd("clear");
    /* code fetches are not data */
    cmd("bpr $021000-$0210FF");
    go();
    CHECK(!strcmp(why(), "stopped"), "a fetch counted as a read: %s", why());
    cmd("clear");
    cmd("break $023101 x==$11");
    go();
    CHECK(!strcmp(why(), "breakpoint: exec $023101") && pc() == 0x023101, "%s at %06X", why(), pc());
    CHECK(apple2debug_breakpoint_list(d, bp, 4) == 1 && bp[0].hits == 1 && bp[0].start == 0x023101, "list");
    CHECK(strstr(cmd("breaks"), "$023101 if x==$11"), "%s", g_out);
    cmd("clear");
}

static void trace(void)
{
    apple2debug_trace t[8];
    char line[128];

    cmd("runto $021004");
    apple2debug_trace_enable(d, 1);
    cmd("step 3");
    CHECK(apple2debug_trace_read(d, t, 8) == 3, "trace count");
    apple2debug_trace_format(&t[1], line, sizeof line);
    CHECK(!strncmp(line, "021007  LDX #$0010", 18) && strstr(line, "A=1234") && strstr(line, "B=02"),
          "trace: %s", line);
    apple2debug_trace_enable(d, 0);
}

static void memory(void)
{
    static const uint8_t pat[] = { 0x9F, 0x00, 0x20, 0xE1 };
    static apple2debug_region r[128];
    char text[4096];
    uint32_t hit[4], next = 0;
    uint8_t b[4];
    int n, i;

    n = apple2debug_search(d, pat, 4, 0xFF, 0, 0x010000, 0xFFFFFF, hit, 4);
    CHECK(n == 1 && hit[0] == 0x02100D, "search: %d, %06X", n, n > 0 ? hit[0] : 0);
    n = apple2debug_search_next(d, pat, 4, 0xFF, 0, 0x100000, 1, &hit[0]);
    CHECK(n == 1 && hit[0] == 0x02100D, "search back: %d %06X", n, hit[0]);
    n = apple2debug_search_next(d, pat, 4, 0xFF, 0, 0x100000, 0, &hit[0]);
    CHECK(n == 1 && hit[0] == 0x02100D, "search round: %d %06X", n, hit[0]);

    n = apple2debug_memory_map(d, r, 128);
    for (i = 0; i < n; i++) {
        CHECK(r[i].lo == next && r[i].hi >= r[i].lo, "map hole at %06X", next);
        next = r[i].hi + 1;
    }
    CHECK(next == 0x1000000, "the map ends at %06X", next);

    apple2debug_io_state(d, text, sizeof text);
    CHECK(strstr(text, "65816") && strstr(text, "C036") && strstr(text, "SmartPort"), "io:\n%s", text);
    CHECK(apple2debug_slots(d, (apple2debug_slot[9]){ { 0 } }, 9) == 8, "slots");
    CHECK(apple2debug_label_address(d, "GSOS") == 0xE100A8, "GSOS");
    CHECK(apple2debug_label_address(d, "ERR3") == -1, "a name from the //e's ROM");
    apple2debug_address_label(d, 0xE1C035, text, sizeof text);
    CHECK(!strcmp(text, "SHADOW"), "label '%s'", text);

    /* the language card and ROM by their own names, whatever is mapped */
    apple2debug_write_bank(d, APPLE2_BANK_AUXLC1, 0xD123, 0x5A);
    CHECK(apple2debug_read_bank(d, APPLE2_BANK_AUXLC1, 0xD123, b, 1) == 1 && b[0] == 0x5A, "alc1");
    apple2debug_read(d, 0xFFFFFC, b, 2);
    apple2debug_read_bank(d, APPLE2_BANK_ROM, 0xFFFC, b + 2, 2);
    CHECK(b[0] == b[2] && b[1] == b[3] && b[1] >= 0xC0, "reset vector %02X%02X", b[1], b[0]);
}

static void video(apple2session *s)
{
    /* SEP #$30 / LDA #$C1 / STA $E0C029 / STP-less loop: super hi-res on */
    static const uint8_t code[] = { 0xE2, 0x30, 0xA9, 0xC1, 0x8F, 0x29, 0xC0, 0xE0, 0x80, 0xFE };
    static const uint8_t red[] = { 0x00, 0x0F }, blue[] = { 0x0F, 0x00 };
    apple2vid_tab *t;
    const apple2vid_switch *sw;
    const apple2vid_pixel *p;
    const uint32_t *px;
    int w = 0, h = 0, i;

    put(0x021800, code, sizeof code);
    cmd("set pc 02/1800");
    cmd("step 3");
    CHECK(pc() == 0x021808, "SHR on: %s", cmd("regs"));
    /* line 0: 320 pixels, palette 1; line 1: 640 pixels, palette 1 */
    apple2debug_write(d, 0xE19D00, 0x01);
    apple2debug_write(d, 0xE19D01, 0x81);
    put(0xE19E20 + 3 * 2, red, 2);
    put(0xE19E20 + 9 * 2, blue, 2);
    apple2debug_write(d, 0xE12000, 0x39);           /* pixels 3, 9 */
    apple2debug_write(d, 0xE12000 + 160, 0x40);     /* 01 00 00 00: color 9 */

    t = apple2vid_tab_new(s);
    apple2vid_tab_set_view(t, APPLE2VID_V_DECODED);
    apple2vid_tab_set_overlays(t, 0);
    apple2vid_tab_set_zoom(t, 1);
    apple2vid_tab_refresh(t, 1);
    CHECK(apple2vid_tab_mode(t) == APPLE2VID_M_SHR, "follows super hi-res");
    px = apple2vid_tab_picture(t, &w, &h);
    CHECK(px && w == 640 && h == 200, "picture %dx%d", w, h);
    if (px && w == 640) {
        CHECK(px[0] == 0xFFFF0000 && px[1] == 0xFFFF0000 && px[2] == 0xFF0000FF, "320: %08X %08X", px[0], px[2]);
        CHECK(px[640] == 0xFF0000FF, "640: %08X", px[640]);
    }
    CHECK(apple2vid_tab_switches(t, &sw) == APPLE2VID_SW_MAX && sw[8].on, "SUPERHIRES switch");
    apple2vid_tab_hover(t, 2, 0);
    p = apple2vid_tab_pixel(t);
    CHECK(p && p->aux_addr == 0x2000 && p->main_addr == -1 && strstr(p->text, "$E12000 = $39") &&
              strstr(p->text, "color 9, $E19E32"), "inspector: %s", p ? p->text : "-");
    i = apple2vid_tab_break_on_pixel(t);
    CHECK(i >= 0 && strstr(cmd("breaks"), "$E12000") && strstr(g_out, "$012000"), "%s", g_out);
    cmd("clear");
    apple2vid_tab_free(t);
}

int main(void)
{
    apple2session_paths paths = { "iigs-debug-config", "iigs-debug-data", "", NULL };
    apple2session *s = apple2session_new(&paths);
    apple2session_start_opts o;
    uint64_t at;
    int64_t frames;
    int i;

    if (!s) return 1;
    disassembler();
    if (!apple2session_iigs_has_rom(s, 1)) {
        apple2session_free(s);
        puts("SKIP: no IIgs ROM in this build");
        return g_fail ? 1 : 77;
    }
    apple2session_default_opts(s, &o);
    o.machine = APPLE2_MACHINE_IIGS;
    o.enable_fujinet = o.enable_audio = o.enable_gamepad = 0;
    CHECK(apple2session_start(s, &o) == 0, "%s", apple2session_last_error(s));
    d = apple2session_debugger(s);
    ms(1500);
    apple2debug_attach(d);
    CHECK(wait_stop(0, 2000), "attach did not stop");
    CHECK(apple2debug_addr_mask(d) == 0xFFFFFF && apple2debug_addr_digits(d) == 6, "24 bits");
    put(0x021000, k_main, sizeof k_main);
    put(0x023000, k_3000, sizeof k_3000);
    put(0x023100, k_3100, sizeof k_3100);
    put(0x023200, k_3200, sizeof k_3200);
    for (i = 0; i < 2; i++) {       /* 2.8 MHz, then as fast as it goes */
        apple2session_iigs_set_speed(s, i ? APPLE2_IIGS_SPEED_UNLIMITED : 1);
        if (i) go();                /* the speed is taken up between frames */
        registers();
        stepping();
        breakpoints();
    }
    apple2session_iigs_set_speed(s, 1);
    trace();
    memory();
    video(s);

    /* parked time is no emulated time; nothing to watch is full speed */
    ms(300);
    apple2debug_resume(d);
    frames = (int64_t)apple2session_frame_count(s);
    ms(1000);
    frames = (int64_t)apple2session_frame_count(s) - frames;
    CHECK(frames > 40 && frames < 75, "%d frames in a second", (int)frames);
    /* detaching while parked mid-frame lets it run on */
    at = apple2debug_stop_serial(d);
    apple2debug_stop(d);
    CHECK(wait_stop(at, 1000), "stop");
    apple2debug_detach(d);
    frames = (int64_t)apple2session_frame_count(s);
    ms(300);
    CHECK((int64_t)apple2session_frame_count(s) > frames + 5, "runs after the detach");

    /* the engine follows the session to the other machine and back */
    apple2debug_attach(d);
    for (i = 0; i < 2; i++) {
        at = apple2debug_stop_serial(d);
        apple2session_stop(s);
        o.machine = i ? APPLE2_MACHINE_IIGS : "Enhanced Apple //e";
        CHECK(apple2session_start(s, &o) == 0, "%s", apple2session_last_error(s));
        CHECK(wait_stop(at, 2000), "attached: stops the new machine");
        CHECK(apple2debug_addr_digits(d) == (i ? 6 : 4), "machine %d", i);
        CHECK(apple2debug_label_address(d, "GSOS") == (i ? 0xE100A8 : -1), "IIgs names");
        cmd("step 20");
        CHECK(apple2debug_is_stopped(d), "steps on machine %d", i);
    }
    apple2session_stop(s);
    apple2session_free(s);
    printf(g_fail ? "FAILED (%d)\n" : "ok\n", g_fail);
    return g_fail ? 1 : 0;
}
