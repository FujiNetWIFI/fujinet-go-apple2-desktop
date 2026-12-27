/*
 * Desktop keys -> the IIgs's ADB keyboard. See machine.h.
 *
 * Copyright (C) 2026 Thomas Cherryhomes
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "iigs_host.h"
#include "machine.h"

/* The ADB code of each unshifted US character. */
static int char_code(uint32_t ch)
{
    static const signed char letters[26] = {
        0x00, 0x0b, 0x08, 0x02, 0x0e, 0x03, 0x05, 0x04, 0x22, 0x26, 0x28, 0x25, 0x2e,
        0x2d, 0x1f, 0x23, 0x0c, 0x0f, 0x01, 0x11, 0x20, 0x09, 0x0d, 0x07, 0x10, 0x06
    };
    static const signed char digits[10] = {
        0x1d, 0x12, 0x13, 0x14, 0x15, 0x17, 0x16, 0x1a, 0x1c, 0x19
    };
    if (ch >= 'a' && ch <= 'z') return letters[ch - 'a'];
    if (ch >= '0' && ch <= '9') return digits[ch - '0'];
    switch (ch) {
    case '=':  return 0x18;
    case '-':  return 0x1b;
    case ']':  return 0x1e;
    case '[':  return 0x21;
    case '\'': return 0x27;
    case ';':  return 0x29;
    case '\\': return 0x2a;
    case ',':  return 0x2b;
    case '/':  return 0x2c;
    case '.':  return 0x2f;
    case ' ':  return 0x31;
    case '`':  return 0x32;
    default:   return -1;
    }
}

static int special_code(uint32_t keysym)
{
    static const signed char keypad[10] = {
        0x52, 0x53, 0x54, 0x55, 0x56, 0x57, 0x58, 0x59, 0x5b, 0x5c
    };
    if (keysym >= APPLE2SESSION_KEYSYM_KP_0 && keysym <= APPLE2SESSION_KEYSYM_KP_9)
        return keypad[keysym - APPLE2SESSION_KEYSYM_KP_0];
    switch (keysym) {
    case APPLE2SESSION_KEYSYM_RETURN:      return 0x24;
    case APPLE2SESSION_KEYSYM_TAB:         return 0x30;
    case 0xffff: /* Delete */
    case APPLE2SESSION_KEYSYM_BACKSPACE:   return 0x33;
    case APPLE2SESSION_KEYSYM_ESCAPE:      return 0x35;
    case APPLE2SESSION_KEYSYM_LEFT:        return 0x3b;
    case APPLE2SESSION_KEYSYM_RIGHT:       return 0x3c;
    case APPLE2SESSION_KEYSYM_DOWN:        return 0x3d;
    case APPLE2SESSION_KEYSYM_UP:          return 0x3e;
    case APPLE2SESSION_KEYSYM_KP_PERIOD:   return 0x41;
    case APPLE2SESSION_KEYSYM_KP_MULTIPLY: return 0x43;
    case 0xffab: /* KP_Add */              return 0x45;
    case 0xff0b: /* Clear */               return 0x47;
    case APPLE2SESSION_KEYSYM_KP_DIVIDE:   return 0x4b;
    case APPLE2SESSION_KEYSYM_KP_ENTER:    return 0x4c;
    case 0xffad: /* KP_Subtract */         return 0x4e;
    case 0xffbd: /* KP_Equal */            return 0x51;
    /* The Apple key where the //e's Open Apple is, Option at Closed Apple's */
    case APPLE2SESSION_KEYSYM_LALT:
    case APPLE2SESSION_KEYSYM_LMETA:
    case APPLE2SESSION_KEYSYM_LSUPER:      return IIGSHOST_KEY_COMMAND;
    case APPLE2SESSION_KEYSYM_RALT:
    case APPLE2SESSION_KEYSYM_RMETA:
    case APPLE2SESSION_KEYSYM_RSUPER:      return IIGSHOST_KEY_OPTION;
    default:                               return -1;
    }
}

int iigs_key_from_event(int down, uint32_t keysym, uint32_t unicode, int ctrl,
                        int shift, int *code, uint32_t *unicode_out, int *mods)
{
    int c;
    uint32_t ch;

    *unicode_out = 0;
    *code = -1;
    /* A modifier's own event reports the state from before it. */
    if (keysym == APPLE2SESSION_KEYSYM_LSHIFT || keysym == APPLE2SESSION_KEYSYM_RSHIFT) {
        *mods = (down ? IIGSHOST_MOD_SHIFT : 0) | (ctrl ? IIGSHOST_MOD_CTRL : 0);
        return 1;
    }
    if (keysym == APPLE2SESSION_KEYSYM_LCTRL || keysym == APPLE2SESSION_KEYSYM_RCTRL) {
        *mods = (shift ? IIGSHOST_MOD_SHIFT : 0) | (down ? IIGSHOST_MOD_CTRL : 0);
        return 1;
    }
    *mods = (shift ? IIGSHOST_MOD_SHIFT : 0) | (ctrl ? IIGSHOST_MOD_CTRL : 0);

    if ((c = special_code(keysym)) >= 0) {
        *code = c;
        return 1;
    }
    /* The keysym names the key; the character is only a fallback, as Ctrl may
     * have turned it into a control code. */
    ch = keysym >= 0x20 && keysym < 0x7f ? keysym : unicode;
    c = char_code(apple2_unshift_us(ch));
    if (c < 0) return 0;
    *code = c;
    /* With no Ctrl, what the user's layout typed wins over the US key cap. */
    if (!ctrl && unicode >= 0x20 && unicode < 0x7f) *unicode_out = unicode;
    return 1;
}
