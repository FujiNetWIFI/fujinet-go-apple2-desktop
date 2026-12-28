/*
 * The Machine menu's key combinations, on the real ROMs: which machine has
 * which, what each puts on the screen, and that no key stays down. The argument
 * picks a part: lists, iie, enhanced or iigs.
 *
 * Copyright (C) 2026 Thomas Cherryhomes
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "apple2debug.h"
#include "apple2session.h"

static int g_fail;
#define CHECK(c, ...) do { if (!(c)) { g_fail = 1; printf("FAIL %d: ", __LINE__); \
                           printf(__VA_ARGS__); putchar('\n'); } } while (0)

static apple2session *g_s;

static void ms(int n)
{
    struct timespec t = { n / 1000, (n % 1000) * 1000000L };
    nanosleep(&t, NULL);
}

/* The 40-column text page, main memory. */
static void screen(char rows[24][41])
{
    apple2debug *d = apple2session_debugger(g_s);
    int r, c;
    for (r = 0; r < 24; r++) {
        uint8_t b[40] = { 0 };
        apple2debug_read(d, 0x400 + (r & 7) * 0x80 + (r >> 3) * 0x28, b, 40);
        for (c = 0; c < 40; c++) {
            const int ch = b[c] & 0x7f;
            rows[r][c] = (char)(ch < 32 ? ch + 64 : ch);
        }
        rows[r][40] = 0;
    }
}

static int has(const char *want)
{
    char rows[24][41];
    int r;
    screen(rows);
    for (r = 0; r < 24; r++)
        if (strstr(rows[r], want)) return 1;
    return 0;
}

static void expect(const char *what, const char *want, int seconds)
{
    char rows[24][41];
    int i;
    for (i = 0; i < seconds * 20 && !has(want); i++) ms(50);
    if (has(want)) return;
    CHECK(0, "%s: no \"%s\"", what, want);
    screen(rows);
    for (i = 0; i < 24; i++) printf("  |%s|\n", rows[i]);
}

static void run(apple2session_combo_id id)
{
    const apple2session_combo *c = apple2session_combo_run(g_s, id);
    CHECK(c && c->id == id, "combination %d is missing", (int)id);
}

/* A mark on the screen outlives Control-Reset alone: with an Apple key still
 * down the ROM would have started over, or put up a menu or a test. */
#define MARK_ADDR 0x628             /* row 12 */
static void mark(void)
{
    static const uint8_t text[] = { 0xcd, 0xc1, 0xd2, 0xcb, 0xc5, 0xc4 };
    size_t i;
    for (i = 0; i < sizeof text; i++)
        apple2debug_write(apple2session_debugger(g_s), MARK_ADDR + (uint32_t)i, text[i]);
    ms(100);
    CHECK(has("MARKED"), "the mark did not take");
}

static void keys_are_up(const char *after)
{
    ms(1000);                       /* past the hold */
    mark();
    run(APPLE2SESSION_COMBO_RESET);
    ms(1500);
    CHECK(has("MARKED"), "a key stayed down after %s", after);
}

/* Reboot wipes the screen, then starts as at power-on. */
static void reboot(const char *title)
{
    int i;
    mark();
    run(APPLE2SESSION_COMBO_REBOOT);
    for (i = 0; i < 200 && has("MARKED"); i++) ms(50);
    CHECK(!has("MARKED"), "Reboot kept the screen");
    expect("Reboot", title, 20);
    keys_are_up("Reboot");
}

static void start(const char *machine)
{
    apple2session_start_opts o;
    apple2session_default_opts(g_s, &o);
    o.machine = machine;
    o.enable_fujinet = o.enable_audio = o.enable_gamepad = 0;
    o.slot6 = o.slot7 = "Empty";
    if (apple2session_start(g_s, &o) != 0) {
        printf("SKIP: %s: %s\n", machine, apple2session_last_error(g_s));
        apple2session_free(g_s);
        exit(77);
    }
}

static void expect_list(const char *machine, const char *want)
{
    const apple2session_combo *c;
    char got[16] = "";
    int i;
    for (i = 0; (c = apple2session_combo_at(g_s, i)); i++) {
        got[i] = (char)('0' + c->id);
        got[i + 1] = 0;
        CHECK(strncmp(c->label, c->name, strlen(c->name)) == 0, "label \"%s\"", c->label);
    }
    CHECK(strcmp(got, want) == 0, "%s has %s, not %s", machine, got, want);
}

static void test_lists(void)
{
    static const char *const list[][2] = {
        { "Apple ][+", "0" }, { "Pravets 82", "0" }, { "TK3000 //e", "01" },
        { "Enhanced Apple //e", "013" },
    };
    size_t i;
    expect_list("nothing running", "0");
    CHECK(!apple2session_combo_run(g_s, APPLE2SESSION_COMBO_RESET), "ran with no machine");
    for (i = 0; i < sizeof list / sizeof list[0]; i++) {
        start(list[i][0]);
        expect_list(list[i][0], list[i][1]);
        CHECK(!apple2session_combo_run(g_s, APPLE2SESSION_COMBO_DESK_ACC), "a //e has no desk accessories");
        apple2session_stop(g_s);
    }
}

static void test_iie(const char *machine, const char *title, const char *passed)
{
    start(machine);
    expect(machine, title, 10);
    keys_are_up("the start");
    reboot(title);
    run(APPLE2SESSION_COMBO_SELF_TEST);
    expect("Self-Test", passed, 100);
    run(APPLE2SESSION_COMBO_REBOOT);
    expect("Reboot after Self-Test", title, 10);
    keys_are_up("Self-Test");
    apple2session_stop(g_s);
}

static void test_iigs(void)
{
    start(APPLE2_MACHINE_IIGS);
    expect_list("the IIgs", "0124");
    CHECK(!apple2session_combo_run(g_s, APPLE2SESSION_COMBO_SELF_TEST), "the IIgs self-test is offered");
    expect("start", "Check startup device!", 20);
    keys_are_up("the start");
    run(APPLE2SESSION_COMBO_DESK_ACC);
    expect("Desk Accessories", "Control Panel", 10);
    keys_are_up("Desk Accessories");
    run(APPLE2SESSION_COMBO_STARTUP);
    expect("Startup Options", "1=Enter the Control Panel", 10);
    ms(1000);                       /* past the hold */
    apple2session_key(g_s, 1, '1', '1', 0, 0);
    ms(100);
    apple2session_key(g_s, 0, '1', '1', 0, 0);
    expect("option 1", "Control Panel", 10);
    CHECK(!has("1=Enter"), "option 1 did nothing");
    /* the machine had not started yet, so Control-Reset starts it */
    run(APPLE2SESSION_COMBO_RESET);
    expect("Reset after Startup Options", "Check startup device!", 20);
    keys_are_up("Startup Options");
    reboot("Check startup device!");

    /* stopped with the keys down: KEGS keeps them, the next start must not */
    run(APPLE2SESSION_COMBO_STARTUP);
    ms(150);
    apple2session_stop(g_s);
    start(APPLE2_MACHINE_IIGS);
    expect("start after a stop", "Check startup device!", 20);
    keys_are_up("a stop");
    apple2session_stop(g_s);
}

int main(int argc, char **argv)
{
    const char *part = argc > 1 ? argv[1] : "lists";
    char config[64], data[64];
    apple2session_paths paths = { config, data, "", NULL };
    snprintf(config, sizeof config, "combo-test-%s-config", part);
    snprintf(data, sizeof data, "combo-test-%s-data", part);
    g_s = apple2session_new(&paths);
    if (!g_s) return 1;
    if (strcmp(part, "iigs") == 0) test_iigs();
    else if (strcmp(part, "iie") == 0) test_iie("Apple //e", "Apple ][", "KERNEL OK");
    else if (strcmp(part, "enhanced") == 0) test_iie("Enhanced Apple //e", "Apple //e", "System OK");
    else test_lists();
    apple2session_free(g_s);
    puts(g_fail ? "FAILED" : "ok");
    return g_fail;
}
