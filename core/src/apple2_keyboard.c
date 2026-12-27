/*
 * keyboard -- the on-screen keyboard: the Platinum Apple //e's caps as they
 * are printed (see DESIGN-apple2.md: the layout read off photographs of the
 * real keyboard, a 15-unit main block of five rows, the small Reset cap above
 * Esc).
 *
 * A cap types what the host keyboard would: the same events apple2session_key
 * takes, a press on the click and a release on the release (the //e's keyboard
 * is edge-based, unlike the ADAM's code stream). A printing key sends its
 * character as `unicode` (the shifted character with Shift, the capital with
 * Caps Lock, the base letter with Control and ctrl_down set: the core resolves
 * a Control chord from the keycode); a named key sends its keysym.
 *
 * SHIFT (both keys) and CONTROL are latches here, as there is no way to hold a
 * cap while clicking another with one mouse: they are spent by the next
 * ordinary key. CAPS LOCK toggles, and is ON at power-up as on the real //e.
 * The Open Apple and Option (Closed Apple) caps are held with the mouse and
 * press button 0 or 1 of the controller that is plugged in (the pointer
 * source, so they OR cleanly with the Alt keys and the pads).
 *
 * The IIgs has its own keyboard, measured off a photograph taken from straight
 * above. Its modifiers are keys the machine sees by themselves, so there the
 * latches (Apple and option too) also send the modifier's own key: down when it
 * latches, up after the key that spent it.
 *
 * Geometry: units are key caps (a key is 1.0 x 1.0, the gap between caps 0.1
 * already in the coordinates, so the pitch is 1.1). The key set and what each
 * key sends are exact; the widths of Caps Lock, Option and the arrow cluster
 * follow the photographs and are approximate.
 *
 * Copyright (C) 2026 Thomas Cherryhomes
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include <pthread.h>
#include <stddef.h>
#include <string.h>
#include <time.h>

#include "apple2_keyboard.h"
#include "session_internal.h"

#define GAP   0.1f
#define PITCH (1.0f + GAP)
#define FLASH_NS 120000000LL
#define ROW0 0.9f                  /* the Reset cap sits above the first row */

#define K_ESC   0xFF1B
#define K_TAB   0xFF09
#define K_DEL   0xFFFF
#define K_RET   0xFF0D
#define K_LEFT  0xFF51
#define K_UP    0xFF52
#define K_RIGHT 0xFF53
#define K_DOWN  0xFF54

#define CAP(lbl, shf, col, row, wid, kind, chr, shchr, sym) \
    { lbl, shf, (col) * PITCH, ROW0 + (row) * PITCH, (wid) * PITCH - GAP, 1.0f, \
      kind, chr, shchr, sym, 0, 0 }
/* A character key: the legend, the shifted legend, the two characters. */
#define CH(lbl, shf, col, row, chr, shchr) \
    CAP(lbl, shf, col, row, 1, APPLE2_KEYCAP_CHAR, chr, shchr, 0)
/* A letter: the legend is the capital, the character lower case unshifted. */
#define LET(lbl, chr, col, row) CH(lbl, NULL, col, row, (chr) + 32, (chr))
#define SPECIAL(lbl, col, row, wid, sym) \
    CAP(lbl, NULL, col, row, wid, APPLE2_KEYCAP_SPECIAL, 0, 0, sym)
#define ARROW(glyph, col, row, sym) SPECIAL(glyph, col, row, 1, sym)

static const apple2_keycap k_caps[] = {
    /* the Reset cap, small, above Esc */
    { "Reset", NULL, 0.0f, 0.0f, 1.0f * PITCH - GAP, 0.7f, APPLE2_KEYCAP_RESET, 0, 0, 0, 0, 0 },

    /* row 0 */
    SPECIAL("Esc", 0, 0, 1, K_ESC),
    CH("1", "!", 1, 0, '1', '!'), CH("2", "@", 2, 0, '2', '@'), CH("3", "#", 3, 0, '3', '#'),
    CH("4", "$", 4, 0, '4', '$'), CH("5", "%", 5, 0, '5', '%'), CH("6", "^", 6, 0, '6', '^'),
    CH("7", "&", 7, 0, '7', '&'), CH("8", "*", 8, 0, '8', '*'), CH("9", "(", 9, 0, '9', '('),
    CH("0", ")", 10, 0, '0', ')'), CH("-", "_", 11, 0, '-', '_'), CH("=", "+", 12, 0, '=', '+'),
    SPECIAL("Delete", 13, 0, 2, K_DEL),

    /* row 1 */
    SPECIAL("Tab", 0, 1, 1.5f, K_TAB),
    LET("Q", 'Q', 1.5f, 1), LET("W", 'W', 2.5f, 1), LET("E", 'E', 3.5f, 1), LET("R", 'R', 4.5f, 1),
    LET("T", 'T', 5.5f, 1), LET("Y", 'Y', 6.5f, 1), LET("U", 'U', 7.5f, 1), LET("I", 'I', 8.5f, 1),
    LET("O", 'O', 9.5f, 1), LET("P", 'P', 10.5f, 1),
    CH("[", "{", 11.5f, 1, '[', '{'), CH("]", "}", 12.5f, 1, ']', '}'),
    CAP("\\", "|", 13.5f, 1, 1.5f, APPLE2_KEYCAP_CHAR, '\\', '|', 0),

    /* row 2 */
    CAP("Control", NULL, 0, 2, 1.75f, APPLE2_KEYCAP_MODIFIER, 0, 0, APPLE2_MOD_CONTROL),
    LET("A", 'A', 1.75f, 2), LET("S", 'S', 2.75f, 2), LET("D", 'D', 3.75f, 2), LET("F", 'F', 4.75f, 2),
    LET("G", 'G', 5.75f, 2), LET("H", 'H', 6.75f, 2), LET("J", 'J', 7.75f, 2), LET("K", 'K', 8.75f, 2),
    LET("L", 'L', 9.75f, 2),
    CH(";", ":", 10.75f, 2, ';', ':'), CH("'", "\"", 11.75f, 2, '\'', '"'),
    SPECIAL("Return", 12.75f, 2, 2.25f, K_RET),

    /* row 3 */
    CAP("Shift", NULL, 0, 3, 2.25f, APPLE2_KEYCAP_MODIFIER, 0, 0, APPLE2_MOD_SHIFT),
    LET("Z", 'Z', 2.25f, 3), LET("X", 'X', 3.25f, 3), LET("C", 'C', 4.25f, 3), LET("V", 'V', 5.25f, 3),
    LET("B", 'B', 6.25f, 3), LET("N", 'N', 7.25f, 3), LET("M", 'M', 8.25f, 3),
    CH(",", "<", 9.25f, 3, ',', '<'), CH(".", ">", 10.25f, 3, '.', '>'), CH("/", "?", 11.25f, 3, '/', '?'),
    CAP("Shift", NULL, 12.25f, 3, 2.75f, APPLE2_KEYCAP_MODIFIER, 0, 0, APPLE2_MOD_SHIFT),

    /* row 4 */
    CAP("Caps Lock", NULL, 0, 4, 1.5f, APPLE2_KEYCAP_LOCK, 0, 0, 0),
    CH("`", "~", 1.5f, 4, '`', '~'),
    CAP("Option", NULL, 2.5f, 4, 1.25f, APPLE2_KEYCAP_APPLE, 0, 0, 1),     /* Closed (Solid) Apple: button 1 */
    CAP("", NULL, 3.75f, 4, 6, APPLE2_KEYCAP_SPACE, ' ', ' ', 0),
    CAP("Open", NULL, 9.75f, 4, 1.25f, APPLE2_KEYCAP_APPLE, 0, 0, 0),      /* Open Apple: button 0 */
    ARROW("\xE2\x86\x90", 11, 4, K_LEFT), ARROW("\xE2\x86\x92", 12, 4, K_RIGHT),
    ARROW("\xE2\x86\x93", 13, 4, K_DOWN), ARROW("\xE2\x86\x91", 14, 4, K_UP),
};

#define BLANK(col, row) CAP("", NULL, col, row, 1, APPLE2_KEYCAP_BLANK, 0, 0, 0)
#define MODIFIER(lbl, col, row, wid, mod) \
    CAP(lbl, NULL, col, row, wid, APPLE2_KEYCAP_MODIFIER, 0, 0, mod)
#define KP(lbl, col, row, sym) SPECIAL(lbl, col, row, 1, sym)
#define KP_DIGIT(num, col, row) KP(#num, col, row, APPLE2SESSION_KEYSYM_KP_0 + num)

static const apple2_keycap k_gs_caps[] = {
    /* the reset key, in the strip above the digits */
    { "reset", NULL, 5 * PITCH, 0.0f, 2 * PITCH - GAP, 0.7f, APPLE2_KEYCAP_RESET, 0, 0, 0, 0, 0 },

    /* row 0 */
    SPECIAL("esc", 0, 0, 1, K_ESC),
    CH("1", "!", 1, 0, '1', '!'), CH("2", "@", 2, 0, '2', '@'), CH("3", "#", 3, 0, '3', '#'),
    CH("4", "$", 4, 0, '4', '$'), CH("5", "%", 5, 0, '5', '%'), CH("6", "^", 6, 0, '6', '^'),
    CH("7", "&", 7, 0, '7', '&'), CH("8", "*", 8, 0, '8', '*'), CH("9", "(", 9, 0, '9', '('),
    CH("0", ")", 10, 0, '0', ')'), CH("-", "_", 11, 0, '-', '_'), CH("=", "+", 12, 0, '=', '+'),
    SPECIAL("delete", 13, 0, 1.5f, K_DEL),

    /* row 1 */
    SPECIAL("tab", 0, 1, 1.5f, K_TAB),
    LET("Q", 'Q', 1.5f, 1), LET("W", 'W', 2.5f, 1), LET("E", 'E', 3.5f, 1), LET("R", 'R', 4.5f, 1),
    LET("T", 'T', 5.5f, 1), LET("Y", 'Y', 6.5f, 1), LET("U", 'U', 7.5f, 1), LET("I", 'I', 8.5f, 1),
    LET("O", 'O', 9.5f, 1), LET("P", 'P', 10.5f, 1),
    CH("[", "{", 11.5f, 1, '[', '{'), CH("]", "}", 12.5f, 1, ']', '}'),

    /* row 2 */
    MODIFIER("control", 0, 2, 1.75f, APPLE2_MOD_CONTROL),
    LET("A", 'A', 1.75f, 2), LET("S", 'S', 2.75f, 2), LET("D", 'D', 3.75f, 2), LET("F", 'F', 4.75f, 2),
    LET("G", 'G', 5.75f, 2), LET("H", 'H', 6.75f, 2), LET("J", 'J', 7.75f, 2), LET("K", 'K', 8.75f, 2),
    LET("L", 'L', 9.75f, 2),
    CH(";", ":", 10.75f, 2, ';', ':'), CH("'", "\"", 11.75f, 2, '\'', '"'),
    /* return stands on this row and reaches up past ] */
    { "return", NULL, 12.75f * PITCH, ROW0 + PITCH, 1.75f * PITCH - GAP, 2 * PITCH - GAP,
      APPLE2_KEYCAP_SPECIAL, 0, 0, K_RET, 0.75f * PITCH, PITCH },

    /* row 3 */
    MODIFIER("shift", 0, 3, 2.25f, APPLE2_MOD_SHIFT),
    LET("Z", 'Z', 2.25f, 3), LET("X", 'X', 3.25f, 3), LET("C", 'C', 4.25f, 3), LET("V", 'V', 5.25f, 3),
    LET("B", 'B', 6.25f, 3), LET("N", 'N', 7.25f, 3), LET("M", 'M', 8.25f, 3),
    CH(",", "<", 9.25f, 3, ',', '<'), CH(".", ">", 10.25f, 3, '.', '>'), CH("/", "?", 11.25f, 3, '/', '?'),
    MODIFIER("shift", 12.25f, 3, 2.25f, APPLE2_MOD_SHIFT),

    /* row 4 */
    CAP("caps lock", NULL, 0, 4, 1, APPLE2_KEYCAP_LOCK, 0, 0, 0),
    MODIFIER("option", 1, 4, 1, APPLE2_MOD_OPTION),
    MODIFIER("command", 2, 4, 1.5f, APPLE2_MOD_COMMAND),
    CH("`", "~", 3.5f, 4, '`', '~'),
    CAP("", NULL, 4.5f, 4, 5, APPLE2_KEYCAP_SPACE, ' ', ' ', 0),
    CH("\\", "|", 9.5f, 4, '\\', '|'),
    ARROW("\xE2\x86\x90", 10.5f, 4, K_LEFT), ARROW("\xE2\x86\x92", 11.5f, 4, K_RIGHT),
    ARROW("\xE2\x86\x93", 12.5f, 4, K_DOWN), ARROW("\xE2\x86\x91", 13.5f, 4, K_UP),

    BLANK(14.5f, 0), BLANK(14.5f, 1), BLANK(14.5f, 2), BLANK(14.5f, 3), BLANK(14.5f, 4),

    /* the keypad */
    KP("clear", 15.5f, 0, 0xFF0B), KP("=", 16.5f, 0, 0xFFBD),
    KP("/", 17.5f, 0, APPLE2SESSION_KEYSYM_KP_DIVIDE), KP("*", 18.5f, 0, APPLE2SESSION_KEYSYM_KP_MULTIPLY),
    KP_DIGIT(7, 15.5f, 1), KP_DIGIT(8, 16.5f, 1), KP_DIGIT(9, 17.5f, 1), KP("+", 18.5f, 1, 0xFFAB),
    KP_DIGIT(4, 15.5f, 2), KP_DIGIT(5, 16.5f, 2), KP_DIGIT(6, 17.5f, 2), KP("-", 18.5f, 2, 0xFFAD),
    KP_DIGIT(1, 15.5f, 3), KP_DIGIT(2, 16.5f, 3), KP_DIGIT(3, 17.5f, 3),
    { "enter", NULL, 18.5f * PITCH, ROW0 + 3 * PITCH, 1.0f, 2 * PITCH - GAP,
      APPLE2_KEYCAP_SPECIAL, 0, 0, APPLE2SESSION_KEYSYM_KP_ENTER, 0, 0 },
    SPECIAL("0", 15.5f, 4, 2, APPLE2SESSION_KEYSYM_KP_0),
    KP(".", 17.5f, 4, APPLE2SESSION_KEYSYM_KP_PERIOD),
};

#define E_COUNT  ((int)(sizeof k_caps / sizeof k_caps[0]))
#define GS_COUNT ((int)(sizeof k_gs_caps / sizeof k_gs_caps[0]))
#define CAP_MAX  96
_Static_assert(sizeof k_caps / sizeof k_caps[0] <= CAP_MAX &&
               sizeof k_gs_caps / sizeof k_gs_caps[0] <= CAP_MAX, "CAP_MAX");
#define KBD_HEIGHT (ROW0 + 4 * PITCH + 1.0f)

static const apple2_keycap *caps_of(const apple2session *s, int *count)
{
    const int gs = s && apple2session_is_iigs(s);
    *count = gs ? GS_COUNT : E_COUNT;
    return gs ? k_gs_caps : k_caps;
}

const apple2_keycap *apple2session_keyboard_layout(const apple2session *s, int *count,
                                                   float *width, float *height)
{
    int num;
    const apple2_keycap *caps = caps_of(s, &num);
    if (count) *count = num;
    if (width) *width = (caps == k_gs_caps ? 19.5f : 15.0f) * PITCH - GAP;
    if (height) *height = KBD_HEIGHT;
    return caps;
}

int apple2session_keyboard_hit(const apple2session *s, float xpos, float ypos)
{
    int num;
    const apple2_keycap *caps = caps_of(s, &num);
    for (int idx = 0; idx < num; idx++) {
        const apple2_keycap *cap = &caps[idx];
        const float dx = xpos - cap->xpos, dy = ypos - cap->ypos;
        if (dx < 0 || dy < 0 || dx >= cap->width || dy >= cap->height) continue;
        if (dx < cap->notch_w && dy < cap->notch_h) continue;
        return cap->kind == APPLE2_KEYCAP_BLANK ? -1 : idx;
    }
    return -1;
}

/* ---- state ---------------------------------------------------------------------- */

typedef struct {
    uint32_t keysym, unicode;
    int ctrl, shift;
    uint8_t active;                 /* a key-down went out and its key-up is owed */
} pending_key;

static pthread_mutex_t g_mtx = PTHREAD_MUTEX_INITIALIZER;
static uint8_t g_down[CAP_MAX];
static int64_t g_flash_ns[CAP_MAX];
static pending_key g_pending[CAP_MAX];
static unsigned g_latch;            /* APPLE2_MOD_* */
static unsigned g_wire;             /* IIgs: the modifier keys the machine has down */
static unsigned g_spent;            /* ...of those, the ones to let go of with the key */

static void default_sink(apple2session *s, int down, uint32_t keysym, uint32_t unicode,
                         int ctrl, int shift)
{
    apple2session_key(s, down, keysym, unicode, ctrl, shift);
}
static apple2_key_sink g_sink = default_sink;

void apple2_keyboard_set_sink(apple2_key_sink sink)
{
    pthread_mutex_lock(&g_mtx);
    g_sink = sink ? sink : default_sink;
    pthread_mutex_unlock(&g_mtx);
}

static int64_t now_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000000LL + ts.tv_nsec;
}

int apple2session_caps_lock(apple2session *s)
{
    return apple2session_get_int(s, "caps_lock", 1) != 0;
}

void apple2session_set_caps_lock(apple2session *s, int on)
{
    apple2session_set_int(s, "caps_lock", on ? 1 : 0);
}

/* The target the Open (0) or Option (1) cap holds in the current mode: PB0 or
 * PB1 of whatever is plugged in. */
static int apple_target(apple2session *s, int button)
{
    return apple2session_controller_mode(s) == APPLE2_MODE_PADDLES
               ? APPLE2_TARGET_PADDLE(button, APPLE2_PACT_BUTTON)
               : APPLE2_TARGET_JOY(button == 0 ? APPLE2_ACT_BTN0 : APPLE2_ACT_BTN1);
}

/* IIgs: makes the modifier keys the machine has down the ones in `want`. */
static void wire_modifiers(apple2session *s, apple2_key_sink sink, unsigned want)
{
    static const struct { unsigned mod; uint32_t keysym; } keys[] = {
        { APPLE2_MOD_SHIFT, APPLE2SESSION_KEYSYM_LSHIFT },
        { APPLE2_MOD_CONTROL, APPLE2SESSION_KEYSYM_LCTRL },
        { APPLE2_MOD_COMMAND, APPLE2SESSION_KEYSYM_LALT },
        { APPLE2_MOD_OPTION, APPLE2SESSION_KEYSYM_RALT },
    };
    for (size_t idx = 0; idx < sizeof keys / sizeof keys[0]; idx++) {
        unsigned was;
        pthread_mutex_lock(&g_mtx);
        was = g_wire;
        g_wire = (g_wire & ~keys[idx].mod) | (want & keys[idx].mod);
        pthread_mutex_unlock(&g_mtx);
        if ((was ^ want) & keys[idx].mod)
            sink(s, (want & keys[idx].mod) != 0, keys[idx].keysym, 0,
                 (was & APPLE2_MOD_CONTROL) != 0, (was & APPLE2_MOD_SHIFT) != 0);
    }
}

static int is_lower_letter(uint32_t chr)
{
    return chr >= 'a' && chr <= 'z';
}

/* ---- public ------------------------------------------------------------------------ */

void apple2session_keyboard_press(apple2session *s, int index, int down)
{
    const apple2_keycap *cap;
    apple2_key_sink sink;
    pending_key out = { 0, 0, 0, 0, 0 };
    int send = 0;                       /* 1: a key-down, -1: a key-up */
    int apple_down = -1;                /* the Apple cap's hold to apply */
    int post_reset = 0;
    int caps, count, gs, wire = 0;
    unsigned want = 0;
    const apple2_keycap *layout;

    if (!s) return;
    layout = caps_of(s, &count);
    if (index < 0 || index >= count || layout[index].kind == APPLE2_KEYCAP_BLANK)
        return;
    cap = &layout[index];
    gs = layout == k_gs_caps;
    down = down != 0;
    caps = apple2session_caps_lock(s);

    pthread_mutex_lock(&g_mtx);
    sink = g_sink;
    g_down[index] = (uint8_t)down;
    if (down)
        g_flash_ns[index] = now_ns();

    switch (cap->kind) {
    case APPLE2_KEYCAP_MODIFIER:
        if (down) {
            g_latch ^= cap->keysym;
            wire = gs;
            want = g_latch;
        }
        break;
    case APPLE2_KEYCAP_LOCK:
        break;                          /* toggled below, outside the lock */
    case APPLE2_KEYCAP_APPLE:
        apple_down = down;
        break;
    case APPLE2_KEYCAP_RESET:
        post_reset = down;
        break;
    default:                            /* CHAR, SPACE, SPECIAL */
        if (down) {
            const int ctrl = (g_latch & APPLE2_MOD_CONTROL) != 0, shift = (g_latch & APPLE2_MOD_SHIFT) != 0;
            uint32_t uni = 0, sym = 0;
            if (cap->kind == APPLE2_KEYCAP_SPECIAL) {
                sym = cap->keysym;
            } else {
                uni = cap->ch;
                if (shift && !ctrl && cap->shifted_ch)
                    uni = cap->shifted_ch;
                else if (caps && !ctrl && is_lower_letter(cap->ch))
                    uni = cap->ch - 32;               /* the capital */
            }
            out.keysym = sym;
            out.unicode = uni;
            out.ctrl = ctrl;
            out.shift = shift;
            out.active = 1;
            g_pending[index] = out;
            g_spent = g_latch;
            g_latch = 0;                              /* spent by the key; Caps Lock stays */
            send = 1;
        } else if (g_pending[index].active) {
            out = g_pending[index];
            g_pending[index].active = 0;
            send = -1;
            wire = gs && g_spent;
            g_spent = 0;
            want = g_latch;
        }
        break;
    }
    pthread_mutex_unlock(&g_mtx);

    if (send)
        sink(s, send > 0, out.keysym, out.unicode, out.ctrl, out.shift);
    if (wire)
        wire_modifiers(s, sink, want);
    if (cap->kind == APPLE2_KEYCAP_LOCK && down)
        apple2session_set_caps_lock(s, !caps);
    if (apple_down >= 0)
        apple2session_press(s, apple_target(s, (int)cap->keysym), apple_down);
    if (post_reset)
        apple2session_sysaction_post(s, APPLE2SESSION_SYSACT_RESET);
}

int apple2session_keyboard_held(apple2session *s, int index)
{
    const apple2_keycap *cap;
    int held = 0, count;
    if (!s) return 0;
    cap = caps_of(s, &count);
    if (index < 0 || index >= count) return 0;
    cap += index;
    pthread_mutex_lock(&g_mtx);
    if (g_down[index] || (g_flash_ns[index] && now_ns() - g_flash_ns[index] < FLASH_NS))
        held |= 1;
    if (cap->kind == APPLE2_KEYCAP_MODIFIER && (g_latch & cap->keysym))
        held |= 2;
    pthread_mutex_unlock(&g_mtx);
    if (cap->kind == APPLE2_KEYCAP_LOCK && apple2session_caps_lock(s))
        held |= 2;
    if (cap->kind == APPLE2_KEYCAP_APPLE &&
        apple2session_target_held(s, apple_target(s, (int)cap->keysym)))
        held |= 1;
    return held;
}

void apple2session_keyboard_release(apple2session *s)
{
    apple2_key_sink sink;
    pending_key owed[CAP_MAX];
    int apple_down[2] = { 0, 0 }, count;
    const apple2_keycap *caps;
    if (!s) return;
    caps = caps_of(s, &count);
    pthread_mutex_lock(&g_mtx);
    sink = g_sink;
    memcpy(owed, g_pending, sizeof owed);
    for (int idx = 0; idx < count; idx++) {
        if (caps[idx].kind == APPLE2_KEYCAP_APPLE && g_down[idx])
            apple_down[caps[idx].keysym ? 1 : 0] = 1;
    }
    memset(g_pending, 0, sizeof g_pending);
    memset(g_down, 0, sizeof g_down);
    memset(g_flash_ns, 0, sizeof g_flash_ns);
    g_latch = g_spent = 0;
    pthread_mutex_unlock(&g_mtx);

    for (int idx = 0; idx < CAP_MAX; idx++)
        if (owed[idx].active)
            sink(s, 0, owed[idx].keysym, owed[idx].unicode, owed[idx].ctrl, owed[idx].shift);
    wire_modifiers(s, sink, 0);
    for (int btn = 0; btn < 2; btn++)
        if (apple_down[btn])
            apple2session_press(s, apple_target(s, btn), 0);
}
