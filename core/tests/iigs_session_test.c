/*
 * The IIgs through the session: switching between it and the //e in one
 * process, live settings, ROM lookup.
 *
 * Copyright (C) 2026 Thomas Cherryhomes
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "apple2_keyboard.h"
#include "apple2session.h"

static int g_fail;
#define CHECK(c, ...) do { if (!(c)) { g_fail = 1; printf("FAIL %d: ", __LINE__); \
                           printf(__VA_ARGS__); putchar('\n'); } } while (0)

static void ms(int n)
{
    struct timespec t = { n / 1000, (n % 1000) * 1000000L };
    nanosleep(&t, NULL);
}

/* ---- the on-screen keyboard ---- */

static char g_typed[512];

static void sink(apple2session *s, int down, uint32_t keysym, uint32_t unicode, int ctrl, int shift)
{
    const size_t at = strlen(g_typed);
    (void)s;
    snprintf(g_typed + at, sizeof g_typed - at, "%c%x/%x/%d%d ", down ? '+' : '-',
             (unsigned)keysym, (unsigned)unicode, ctrl, shift);
}

static const apple2_keycap *g_caps;
static int g_count;

static int cap(const char *legend)
{
    int i;
    for (i = 0; i < g_count; i++)
        if (strcmp(g_caps[i].legend, legend) == 0) return i;
    CHECK(0, "no %s cap", legend);
    return 0;
}

static void click(apple2session *s, const char *legend)
{
    const int i = cap(legend);
    apple2session_keyboard_press(s, i, 1);
    apple2session_keyboard_press(s, i, 0);
}

static void expect_typed(const char *what, const char *want)
{
    CHECK(strcmp(g_typed, want) == 0, "%s: sent %s", what, g_typed);
    g_typed[0] = '\0';
}

static void keyboard(apple2session *s)
{
    float wide, high;
    int i, k, blanks = 0;
    const apple2_keycap *e = apple2session_keyboard_layout(NULL, NULL, NULL, NULL);

    g_caps = apple2session_keyboard_layout(s, &g_count, &wide, &high);
    CHECK(g_caps != e, "the IIgs has its own keyboard");
    for (i = 0; i < g_count; i++) {
        const apple2_keycap *c = &g_caps[i];
        const int hit = apple2session_keyboard_hit(s, c->xpos + c->width - 0.1f, c->ypos + c->height - 0.1f);
        CHECK(c->xpos >= 0 && c->ypos >= 0 && c->xpos + c->width < wide + 0.01f &&
              c->ypos + c->height < high + 0.01f, "cap %d is off the keyboard", i);
        if (c->kind == APPLE2_KEYCAP_BLANK) { blanks++; CHECK(hit < 0, "a blank is pressable"); }
        else CHECK(hit == i, "cap %d: hit %d", i, hit);
        for (k = 0; k < i; k++) {
            const apple2_keycap *o = &g_caps[k];
            const int over = c->xpos < o->xpos + o->width - 0.01f && o->xpos < c->xpos + c->width - 0.01f &&
                             c->ypos < o->ypos + o->height - 0.01f && o->ypos < c->ypos + c->height - 0.01f;
            CHECK(!over || c->notch_w > 0, "caps %d and %d overlap", k, i);
        }
    }
    CHECK(g_count - blanks == 81 && blanks == 5, "%d caps, %d blanks", g_count, blanks);
    i = cap("return");
    CHECK(apple2session_keyboard_hit(s, g_caps[i].xpos + 0.1f, g_caps[i].ypos + 0.1f) == cap("]"),
          "] is not in the notch of return");

    apple2_keyboard_set_sink(sink);
    apple2session_set_caps_lock(s, 0);
    click(s, "Q");
    expect_typed("Q", "+0/71/00 -0/71/00 ");
    click(s, "command");
    expect_typed("command alone", "+ffe9/0/00 ");
    CHECK(apple2session_keyboard_held(s, cap("command")) & 2, "command does not show its latch");
    click(s, "Q");
    expect_typed("command Q", "+0/71/00 -0/71/00 -ffe9/0/00 ");
    CHECK(!(apple2session_keyboard_held(s, cap("command")) & 2), "the latch is not spent");
    click(s, "control");
    click(s, "command");
    click(s, "esc");
    expect_typed("control command esc", "+ffe3/0/00 +ffe9/0/10 +ff1b/0/10 -ff1b/0/10 -ffe3/0/10 -ffe9/0/00 ");
    click(s, "option");
    click(s, "option");
    expect_typed("option twice", "+ffea/0/00 -ffea/0/00 ");
    click(s, "shift");
    click(s, "1");
    expect_typed("shift 1", "+ffe1/0/00 +0/21/01 -0/21/01 -ffe1/0/01 ");
    click(s, "shift");
    apple2session_keyboard_release(s);
    expect_typed("let go", "+ffe1/0/00 -ffe1/0/01 ");
    click(s, "clear");
    click(s, "enter");
    expect_typed("keypad", "+ff0b/0/00 -ff0b/0/00 +ff8d/0/00 -ff8d/0/00 ");
    apple2_keyboard_set_sink(NULL);
    click(s, "command");            /* still down when the machine stops */
}

int main(void)
{
    static uint32_t fb[APPLE2SESSION_FB_MAX_WIDTH * APPLE2SESSION_FB_MAX_HEIGHT];
    apple2session_paths paths = { "iigs-test-config", "iigs-test-data", "", NULL };
    apple2session *s = apple2session_new(&paths);
    apple2session_start_opts o;
    int i, w = 0, h = 0;

    if (!s) return 1;
    CHECK(apple2session_iigs_memory_size(6) == 8, "memory table");
    CHECK(strcmp(apple2session_iigs_speed_name(APPLE2_IIGS_SPEED_UNLIMITED), "Unlimited") == 0, "speeds");
    if (!apple2session_iigs_has_rom(s, 1)) {
        apple2session_default_opts(s, &o);
        o.machine = APPLE2_MACHINE_IIGS;
        CHECK(apple2session_start(s, &o) != 0 && strstr(apple2session_last_error(s), "ROM"),
              "no ROM: %s", apple2session_last_error(s));
        apple2session_free(s);
        puts("SKIP: no IIgs ROM in this build");
        return g_fail ? 1 : 77;
    }

    for (i = 0; i < 8 && !g_fail; i++) {
        const int gs = i & 1;
        uint64_t serial = 0;
        uint64_t count;
        int k;
        apple2session_set_str(s, "machine", gs ? APPLE2_MACHINE_IIGS : "Enhanced Apple //e");
        apple2session_set_int(s, "iigs_border", i == 3);
        apple2session_default_opts(s, &o);
        o.enable_fujinet = o.enable_audio = o.enable_gamepad = 0;
        CHECK(apple2session_start(s, &o) == 0, "start %d: %s", i, apple2session_last_error(s));
        CHECK(apple2session_is_iigs(s) == gs, "machine %d", i);
        for (k = 0; k < 100 && !apple2session_copy_frame(s, fb, &serial, &w, &h); k++) ms(20);
        CHECK(w == (gs && i == 3 ? 616 : 560) && h == (gs ? (i == 3 ? 462 : 400) : 384),
              "start %d: %dx%d", i, w, h);
        count = apple2session_frame_count(s);
        ms(500);
        count = apple2session_frame_count(s) - count;
        CHECK(count > 15 && count < 45, "start %d: %d frames in 0.5 s", i, (int)count);
        if (i == 5) {
            apple2session_iigs_set_speed(s, 4);
            /* once the ROM is done looking in the 5.25" drive, which slows it */
            for (k = 0; k < 100 && apple2session_iigs_mhz(s) <= 20; k++) ms(100);
            CHECK(apple2session_iigs_mhz(s) > 20, "live speed: %.1f MHz", apple2session_iigs_mhz(s));
            CHECK(apple2session_get_int(s, "iigs_speed", 0) == 4, "speed not remembered");
            CHECK(apple2session_iigs_set_disk(s, 0, "no-such-file") != 0, "a missing image was taken");
            apple2session_reset(s, 1);
            apple2session_key(s, 1, 'a', 'a', 0, 0);
            apple2session_key(s, 0, 'a', 'a', 0, 0);
            apple2session_mouse(s, 5, 5, 1);
            ms(100);
            keyboard(s);
        }
        apple2session_stop(s);
        CHECK(apple2session_keyboard_layout(s, NULL, NULL, NULL) ==
              apple2session_keyboard_layout(NULL, NULL, NULL, NULL), "the //e's keyboard is back");
        CHECK(!apple2session_is_iigs(s), "still a IIgs after the stop");
    }
    apple2session_free(s);
    puts(g_fail ? "FAILED" : "ok");
    return g_fail;
}
