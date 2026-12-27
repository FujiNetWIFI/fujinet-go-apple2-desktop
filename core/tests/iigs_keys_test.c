/*
 * Desktop keys to ADB codes.
 *
 * Copyright (C) 2026 Thomas Cherryhomes
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include <stdio.h>
#include <string.h>

#include "iigs_host.h"
#include "machine.h"

static int g_fail;

static void expect(const char *what, int down, uint32_t keysym, uint32_t uni, int ctrl, int shift,
                   int want, int code, uint32_t ch, int mods)
{
    int c = -2, m = -1;
    uint32_t u = 1;
    int got = iigs_key_from_event(down, keysym, uni, ctrl, shift, &c, &u, &m);
    if (got != want || (want && (c != code || u != ch || m != mods))) {
        printf("FAIL %s: %d code %02x char %02x mods %d\n", what, got, c, u, m);
        g_fail = 1;
    }
}

int main(void)
{
    const char *all = "abcdefghijklmnopqrstuvwxyz0123456789=-][';\\,/. `";
    char seen[128] = { 0 };
    const char *p;

    expect("a", 1, 'a', 'a', 0, 0, 1, 0x00, 'a', 0);
    expect("A", 1, 'A', 'A', 0, 1, 1, 0x00, 'A', IIGSHOST_MOD_SHIFT);
    expect("!", 1, '!', '!', 0, 1, 1, 0x12, '!', IIGSHOST_MOD_SHIFT);
    expect("Ctrl-C", 1, 'c', 3, 1, 0, 1, 0x08, 0, IIGSHOST_MOD_CTRL);
    expect("Return", 1, APPLE2SESSION_KEYSYM_RETURN, 13, 0, 0, 1, 0x24, 0, 0);
    expect("keypad 5", 1, APPLE2SESSION_KEYSYM_KP_5, '5', 0, 0, 1, 0x57, 0, 0);
    expect("Command", 1, APPLE2SESSION_KEYSYM_LALT, 0, 0, 0, 1, 0x37, 0, 0);
    expect("Option", 1, APPLE2SESSION_KEYSYM_RALT, 0, 0, 0, 1, 0x3a, 0, 0);
    expect("Shift down", 1, APPLE2SESSION_KEYSYM_LSHIFT, 0, 0, 0, 1, -1, 0, IIGSHOST_MOD_SHIFT);
    expect("Shift up", 0, APPLE2SESSION_KEYSYM_LSHIFT, 0, 0, 1, 1, -1, 0, 0);
    expect("F5", 1, APPLE2SESSION_KEYSYM_F5, 0, 0, 0, 0, 0, 0, 0);
    expect("e acute", 1, 0xe9, 0xe9, 0, 0, 0, 0, 0, 0);

    /* No two characters share a key */
    for (p = all; *p; p++) {
        int c, m;
        uint32_t u;
        if (!iigs_key_from_event(1, (unsigned char)*p, (unsigned char)*p, 0, 0, &c, &u, &m) ||
            c < 0 || seen[c]++) {
            printf("FAIL key '%c'\n", *p);
            g_fail = 1;
        }
    }
    puts(g_fail ? "FAILED" : "ok");
    return g_fail;
}
