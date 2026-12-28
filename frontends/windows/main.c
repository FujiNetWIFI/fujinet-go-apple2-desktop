/*
 * FujiNet Go Apple II -- native Win32 frontend.
 *
 * Mirrors the GTK/Qt/AppKit frontends over the shared apple2session API: a
 * Direct3D 11 display (GDI as the fallback) letterboxed to the chosen aspect,
 * whose render thread feeds the session's vsync phase-lock (the Windows
 * analog of the GTK frame clock / CVDisplayLink), full keyboard mapping, menus for the
 * machine and slot options, media and ROM import, and the FujiNet
 * configuration (default browser) and console-log windows, and the
 * Controllers window (F9) and Input settings. Gamepads are handled inside the
 * core's SDL thread.
 *
 * Two things differ from the ADAM frontend this is modelled on:
 *
 *  - the frame needs no conversion. The session hands out XRGB8888, which is
 *    what display.c uploads to its texture as it is. (ADAM's core produces
 *    RGB565 and its frontend expands every pixel by hand.)
 *  - the geometry is not fixed. A VidHD card in slot 3 switches the core from
 *    560x384 to 640x400 at runtime, so the frame's own dimensions drive the
 *    letterbox rather than a compile-time constant.
 *
 * Copyright (C) 2026 Thomas Cherryhomes
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include <windows.h>
#include <commdlg.h>
#include <shellapi.h>

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "apple2session.h"
#include "controllers/controllers_window.h"
#include "debugger/dbg_window.h"
#include "display.h"
#include "help/help_window.h"
#include "keys.h"
#include "prefs.h"
#include "resource.h"

#define APP_TITLE "FujiNet Go Apple II"

enum { ASPECT_TV43 = 0, ASPECT_SQUARE, ASPECT_INTEGER };

static apple2session *g_session;
static HWND g_hwnd;
static HWND g_log_window;
static HWND g_log_edit;
static HMENU g_menu;
static HMENU g_machine_menu, g_media_menu, g_disks_menu;
static int g_combo_count;           /* the combinations atop the Machine menu */

/* the IIgs's mouse */
static int g_captured, g_button, g_abs_have;
static LONG g_abs_x, g_abs_y;
static void set_captured(int on);
static void clip_to_picture(void);

#define IDT_MAIN   10   /* 50 ms: system actions from the pads and keys, hot-plug notices */
#define NOTICE_MS  4000
static unsigned g_pad_generation;   /* the last gamepad generation shown */
static DWORD g_notice_until;        /* GetTickCount() when the title notice ends, 0 none */

static HWND g_display;
static int g_aspect_mode;
static int g_smooth;
static int g_scanlines;
static int g_fullscreen;
/* .length is filled in at startup rather than in the initializer: only the
 * first field would be named, and -Wextra rightly complains about the rest. */
static WINDOWPLACEMENT g_prev_placement;

/* ---- display ------------------------------------------------------------- */

/* The picture fills the client. */
static void layout_display(void)
{
    RECT rc;
    if (!g_display)
        return;
    GetClientRect(g_hwnd, &rc);
    MoveWindow(g_display, 0, 0, rc.right, rc.bottom, TRUE);
    if (g_captured) clip_to_picture();
}

/* ---- keyboard ------------------------------------------------------------
 * Everything is driven from WM_KEYDOWN/WM_KEYUP (keys.c): a bound key drives a
 * controller target, every other key types on the Apple II, and Alt / the right
 * Alt are the held Open and Closed Apple keys. */

static void toggle_fullscreen(HWND hwnd);
static void open_debugger(void);
static void open_controllers(void);
static void show_input_settings(void);

/* F9 / F11 / F12 are the app's own and never reach the controller bindings
 * (Map mode refuses them); F10 stays with the system menu. */
static int on_key(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    const int press =
        (msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN) && !(lp & (1 << 30));

    switch (wp) {
    case VK_F10:
        return 0; /* let the system open the menu */
    case VK_F9:
        if (press) open_controllers();
        return 1;
    case VK_F11:
        if (press) toggle_fullscreen(hwnd);
        return 1;
    case VK_F12:
        if (press) open_debugger();
        return 1;
    case VK_END:
        /* Ctrl+End lets the IIgs's mouse go */
        if (press && g_captured && GetKeyState(VK_CONTROL) < 0) {
            set_captured(0);
            return 1;
        }
        /* fall through */
    default:
        /* Map mode, when armed, takes the key before the machine does */
        if (apple2_controllers_map_key(msg, wp, lp))
            return 1;
        return apple2_win_key_msg(g_session, msg, wp, lp);
    }
}

/* ---- settings ------------------------------------------------------------ */

static void apply_display_settings(void)
{
    g_aspect_mode = apple2session_get_int(g_session, "aspect_mode",
                                          ASPECT_TV43);
    g_smooth = apple2session_get_int(g_session, "smooth_scaling", 0);
    g_scanlines = apple2session_get_int(g_session, "scanlines", 1);
    apple2_display_set_options(g_aspect_mode, g_smooth,
                               apple2session_get_int(g_session, "iigs_monitor", 1));
}

static void restart_session(void)
{
    apple2session_start_opts opts;
    set_captured(0);
    apple2session_stop(g_session);
    apple2session_default_opts(g_session, &opts);
    if (apple2session_start(g_session, &opts) != 0)
        MessageBoxA(g_hwnd, apple2session_last_error(g_session), APP_TITLE,
                    MB_ICONWARNING);
}

/* A short notice in the title bar (there is no status bar): a gamepad
 * hot-plug, a reset. */
static void notice(const char *text)
{
    char title[400];
    snprintf(title, sizeof(title), APP_TITLE " - %s", text);
    apple2_set_text_utf8(g_hwnd, title);
    g_notice_until = GetTickCount() + NOTICE_MS;
    if (!g_notice_until) g_notice_until = 1;
}

static void notice_tick(void)
{
    if (!g_notice_until || (LONG)(GetTickCount() - g_notice_until) < 0) return;
    g_notice_until = 0;
    SetWindowTextA(g_hwnd, APP_TITLE);
}

/* Run the system actions the pads and bound keys posted: the UI thread only
 * (a power cycle restarts FujiNet). Stop in Debugger shows the debugger first. */
static void drain_sysactions(void)
{
    const unsigned posted = apple2session_sysaction_take(g_session);
    int act;
    for (act = 0; act < APPLE2SESSION_SYSACT_COUNT; act++) {
        if (!(posted & (1u << act))) continue;
        if (act == APPLE2SESSION_SYSACT_DEBUG_STOP)
            apple2_debugger_show(g_hwnd, g_session);
        apple2session_sysaction_fire(g_session, (apple2session_sysaction)act);
        if (act == APPLE2SESSION_SYSACT_RESET) notice("Reset");
        else if (act == APPLE2SESSION_SYSACT_POWER) notice("Power cycle");
    }
}

/* Gamepad hot-plug: the session bumps a generation on every add/remove and
 * keeps the last event as text; show it for a few seconds. */
static void poll_gamepads(void)
{
    const unsigned gen = apple2session_gamepad_generation(g_session);
    char text[160];
    if (gen == g_pad_generation) return;
    g_pad_generation = gen;
    if (apple2session_gamepad_last_event(g_session, text, sizeof text) > 0)
        notice(text);
    apple2_controllers_window_refresh();
    apple2_prefs_gamepads_changed();
}

/* ---- the Apple IIgs's mouse -----------------------------------------------
 * A click on the picture captures it: the pointer is hidden and kept inside
 * the picture, and its movement comes from raw input. */

static void clip_to_picture(void)
{
    RECT r = apple2_display_shown_rect();
    if (r.right <= r.left || r.bottom <= r.top) GetClientRect(g_hwnd, &r);
    MapWindowPoints(g_hwnd, NULL, (POINT *)&r, 2);
    ClipCursor(&r);
}

static void set_captured(int on)
{
    RAWINPUTDEVICE rid;
    on = on && apple2session_is_iigs(g_session);
    if (on == g_captured) return;
    g_captured = on;
    g_abs_have = 0;
    memset(&rid, 0, sizeof(rid));
    rid.usUsagePage = 0x01;     /* generic desktop */
    rid.usUsage = 0x02;         /* mouse */
    if (on) {
        rid.hwndTarget = g_hwnd;
        RegisterRawInputDevices(&rid, 1, sizeof(rid));
        clip_to_picture();
        SetCursor(NULL);
        notice("Mouse captured: Ctrl+End or the middle button lets it go");
    } else {
        rid.dwFlags = RIDEV_REMOVE;
        RegisterRawInputDevices(&rid, 1, sizeof(rid));
        ClipCursor(NULL);
        if (g_button) {
            g_button = 0;
            apple2session_mouse(g_session, 0, 0, 0);
        }
        SetCursor(LoadCursor(NULL, IDC_ARROW));
    }
}

static void raw_input(HRAWINPUT h)
{
    RAWINPUT ri;
    UINT sz = sizeof(ri);
    const RAWMOUSE *m;
    if (GetRawInputData(h, RID_INPUT, &ri, &sz, sizeof(RAWINPUTHEADER)) == (UINT)-1) return;
    if (ri.header.dwType != RIM_TYPEMOUSE) return;
    m = &ri.data.mouse;
    if (m->usFlags & MOUSE_MOVE_ABSOLUTE) {
        /* a tablet or a remote desktop: positions on the (virtual) screen */
        const int virt = (m->usFlags & MOUSE_VIRTUAL_DESKTOP) != 0;
        const LONG x = MulDiv(m->lLastX, GetSystemMetrics(virt ? SM_CXVIRTUALSCREEN : SM_CXSCREEN), 65535);
        const LONG y = MulDiv(m->lLastY, GetSystemMetrics(virt ? SM_CYVIRTUALSCREEN : SM_CYSCREEN), 65535);
        if (g_abs_have && (x != g_abs_x || y != g_abs_y))
            apple2session_mouse(g_session, (int)(x - g_abs_x), (int)(y - g_abs_y), g_button);
        g_abs_x = x;
        g_abs_y = y;
        g_abs_have = 1;
    } else if (m->lLastX || m->lLastY) {
        apple2session_mouse(g_session, (int)m->lLastX, (int)m->lLastY, g_button);
    }
}

static void mouse_button(UINT msg, LPARAM lp)
{
    POINT p;
    p.x = (short)LOWORD(lp);
    p.y = (short)HIWORD(lp);
    if (!g_captured) {
        const RECT shown = apple2_display_shown_rect();
        if (msg == WM_LBUTTONDOWN && PtInRect(&shown, p)) set_captured(1);
        return;
    }
    if (msg == WM_MBUTTONDOWN) { set_captured(0); return; }
    if (msg != WM_LBUTTONDOWN && msg != WM_LBUTTONUP) return;
    g_button = msg == WM_LBUTTONDOWN;
    apple2session_mouse(g_session, 0, 0, g_button);
}

/* ---- menus ---------------------------------------------------------------
 * The machine, video and slot menus are generated from the option names the
 * core registers, so adding a card upstream shows up here with no edit. */

typedef struct {
    const char *label;   /* menu title */
    const char *key;     /* settings key */
    const char *(*name_at)(int);
    UINT base;           /* first command id */
} option_menu;

static const option_menu g_option_menus[] = {
    {"&Model",  "machine",    apple2session_machine_name,    IDM_MACHINE_BASE},
    {"&Video",  "video_mode", apple2session_video_mode_name, IDM_VIDEO_BASE},
    {"Slot &3", "slot3",      apple2session_slot3_name,      IDM_SLOT3_BASE},
    {"Slot &4", "slot4",      apple2session_slot4_name,      IDM_SLOT4_BASE},
    {"Slot &5", "slot5",      apple2session_slot5_name,      IDM_SLOT5_BASE},
    {"Slot &6", "slot6",      apple2session_slot6_name,      IDM_SLOT6_BASE},
    {"Slot &7", "slot7",      apple2session_slot7_name,      IDM_SLOT7_BASE},
};
#define OPTION_MENU_COUNT \
    ((int)(sizeof(g_option_menus) / sizeof(g_option_menus[0])))

/* The option menu owning cmd, or NULL. */
static const option_menu *option_menu_for(UINT cmd, int *idx_out)
{
    int i;
    for (i = 0; i < OPTION_MENU_COUNT; i++) {
        const option_menu *m = &g_option_menus[i];
        if (cmd >= m->base && cmd < m->base + IDM_OPT_SPAN) {
            *idx_out = (int)(cmd - m->base);
            return m;
        }
    }
    return NULL;
}

/* Which entry of m is currently selected. Defaults to the first, which is
 * also what apple2session_default_opts falls back to. */
static int option_current_index(const option_menu *m)
{
    const char *current = apple2session_get_str(g_session, m->key, NULL);
    int i;
    if (!current)
        return 0;
    for (i = 0; i < IDM_OPT_SPAN; i++) {
        const char *name = m->name_at(i);
        if (!name)
            break;
        if (strcmp(name, current) == 0)
            return i;
    }
    return 0;
}

/* What the IIgs has of its own: the first entry of the Machine menu after the
 * model, in place of the video mode and the slots. */
static HMENU build_iigs_menu(void)
{
    HMENU menu = CreatePopupMenu(), sub;
    const char *name;
    int i;
    sub = CreatePopupMenu();
    for (i = 0; (name = apple2session_iigs_speed_name(i)); i++)
        AppendMenuA(sub, MF_STRING, IDM_IIGS_SPEED_BASE + (UINT)i, name);
    AppendMenuA(menu, MF_POPUP, (UINT_PTR)sub, "&Speed");
    sub = CreatePopupMenu();
    for (i = 0; (name = apple2session_iigs_memory_name(i)); i++)
        AppendMenuA(sub, MF_STRING, IDM_IIGS_MEM_BASE + (UINT)i, name);
    AppendMenuA(menu, MF_POPUP, (UINT_PTR)sub, "Expansion &Memory");
    sub = CreatePopupMenu();
    for (i = 0; (name = apple2session_iigs_rom_name(g_session, i)); i++)
        AppendMenuA(sub, MF_STRING, IDM_IIGS_ROM_BASE + (UINT)i, name);
    AppendMenuA(menu, MF_POPUP, (UINT_PTR)sub, "&ROM Version");
    sub = CreatePopupMenu();
    AppendMenuA(sub, MF_STRING, IDM_IIGS_BOOT_BASE, "&FujiNet");
    AppendMenuA(sub, MF_STRING, IDM_IIGS_BOOT_BASE + 1, "&Hard disk image");
    AppendMenuA(menu, MF_POPUP, (UINT_PTR)sub, "Start &From");
    sub = CreatePopupMenu();
    AppendMenuA(sub, MF_STRING, IDM_IIGS_MONITOR, "&AppleColor RGB");
    AppendMenuA(sub, MF_STRING, IDM_IIGS_MONITOR + 1, "Sharp &pixels");
    AppendMenuA(menu, MF_POPUP, (UINT_PTR)sub, "Mo&nitor");
    AppendMenuA(menu, MF_STRING, IDM_IIGS_BORDER, "&Border");
    return menu;
}

/* The IIgs's drives and what is in them, as the Media menu opens. */
static void fill_disks_menu(void)
{
    int i;
    while (DeleteMenu(g_disks_menu, 0, MF_BYPOSITION)) { }
    for (i = 0; i < APPLE2_IIGS_DRIVES; i++) {
        const char *disk = apple2session_iigs_disk(g_session, i);
        const char *base = strrchr(disk, '\\');
        HMENU drive = CreatePopupMenu();
        char title[MAX_PATH + 40];
        wchar_t *wide;
        AppendMenuA(drive, MF_STRING, IDM_IIGS_INSERT + (UINT)i, "&Insert...");
        AppendMenuA(drive, *disk ? MF_STRING : MF_STRING | MF_GRAYED,
                    IDM_IIGS_EJECT + (UINT)i, "&Eject");
        snprintf(title, sizeof(title), "%s: %s", apple2session_iigs_drive_name(i),
                 !*disk ? "empty" : base ? base + 1 : disk);
        wide = apple2_wide_dup(title);
        AppendMenuW(g_disks_menu, MF_POPUP, (UINT_PTR)drive, wide ? wide : L"?");
        free(wide);
    }
}

/* The running machine's key combinations, first in the Machine menu. */
static void fill_combos(HMENU menu)
{
    const apple2session_combo *combo;
    char label[80];
    for (; g_combo_count > 0; g_combo_count--) DeleteMenu(menu, 0, MF_BYPOSITION);
    for (; (combo = apple2session_combo_at(g_session, g_combo_count)); g_combo_count++) {
        snprintf(label, sizeof(label), "%s%s", g_combo_count ? "" : "&", combo->label);
        InsertMenuA(menu, (UINT)g_combo_count, MF_BYPOSITION | MF_STRING,
                    IDM_COMBO_BASE + (UINT)combo->id, label);
    }
}

static void sync_iigs_menus(void)
{
    const UINT on = apple2session_machine_is_iigs(apple2session_get_str(g_session, "machine", ""))
                        ? MF_ENABLED : MF_GRAYED;
    const UINT off = on == MF_ENABLED ? MF_GRAYED : MF_ENABLED;
    const int model = g_combo_count + 2;
    int i, n = 0, sel = 0;

    /* Machine: combinations, Power Cycle, -, Model, Video, slots 3-7, Apple IIgs */
    for (i = 1; i < OPTION_MENU_COUNT; i++)
        EnableMenuItem(g_machine_menu, (UINT)(model + i), MF_BYPOSITION | off);
    EnableMenuItem(g_machine_menu, (UINT)(model + OPTION_MENU_COUNT), MF_BYPOSITION | on);
    EnableMenuItem(g_media_menu, 2, MF_BYPOSITION | on);

    CheckMenuRadioItem(g_menu, IDM_IIGS_SPEED_BASE, IDM_IIGS_SPEED_BASE + APPLE2_IIGS_SPEED_UNLIMITED,
                       IDM_IIGS_SPEED_BASE + (UINT)apple2session_iigs_speed(g_session), MF_BYCOMMAND);
    for (; apple2session_iigs_memory_size(n) >= 0; n++)
        if (apple2session_iigs_memory_size(n) == apple2session_get_int(g_session, "iigs_memory", 8))
            sel = n;
    CheckMenuRadioItem(g_menu, IDM_IIGS_MEM_BASE, IDM_IIGS_MEM_BASE + (UINT)n - 1,
                       IDM_IIGS_MEM_BASE + (UINT)sel, MF_BYCOMMAND);
    CheckMenuRadioItem(g_menu, IDM_IIGS_ROM_BASE, IDM_IIGS_ROM_BASE + 1,
                       IDM_IIGS_ROM_BASE + (apple2session_get_int(g_session, "iigs_rom", 1) == 3), MF_BYCOMMAND);
    CheckMenuRadioItem(g_menu, IDM_IIGS_BOOT_BASE, IDM_IIGS_BOOT_BASE + 1,
                       IDM_IIGS_BOOT_BASE + (apple2session_get_int(g_session, "iigs_hd_first", 0) != 0), MF_BYCOMMAND);
    CheckMenuRadioItem(g_menu, IDM_IIGS_MONITOR, IDM_IIGS_MONITOR + 1,
                       IDM_IIGS_MONITOR + (apple2session_get_int(g_session, "iigs_monitor", 1) == 0), MF_BYCOMMAND);
    CheckMenuItem(g_menu, IDM_IIGS_BORDER, MF_BYCOMMAND |
                  (apple2session_get_int(g_session, "iigs_border", 0) ? MF_CHECKED : MF_UNCHECKED));
}

static void sync_menu_checks(void)
{
    int i;
    sync_iigs_menus();
    for (i = 0; i < OPTION_MENU_COUNT; i++) {
        const option_menu *m = &g_option_menus[i];
        int count = 0, sel;
        while (m->name_at(count))
            count++;
        if (count == 0)
            continue;
        sel = option_current_index(m);
        CheckMenuRadioItem(g_menu, m->base, m->base + (UINT)count - 1,
                           m->base + (UINT)sel, MF_BYCOMMAND);
    }
    CheckMenuRadioItem(g_menu, IDM_ASPECT_BASE, IDM_ASPECT_BASE + 2,
                       IDM_ASPECT_BASE + (UINT)g_aspect_mode, MF_BYCOMMAND);
    CheckMenuItem(g_menu, IDM_SCANLINES,
                  MF_BYCOMMAND | (g_scanlines ? MF_CHECKED : MF_UNCHECKED));
}

static HMENU build_option_menu(const option_menu *m)
{
    HMENU menu = CreatePopupMenu();
    int i;
    for (i = 0; i < IDM_OPT_SPAN; i++) {
        const char *name = m->name_at(i);
        if (!name)
            break;
        AppendMenuA(menu, MF_STRING, m->base + (UINT)i, name);
    }
    return menu;
}

static HMENU build_menu(void)
{
    HMENU bar = CreateMenu();
    HMENU machine = CreatePopupMenu();
    HMENU media = CreatePopupMenu();
    HMENU fujinet = CreatePopupMenu();
    HMENU view = CreatePopupMenu();
    HMENU aspect = CreatePopupMenu();
    HMENU help = CreatePopupMenu();
    int i;

    fill_combos(machine);
    AppendMenuA(machine, MF_STRING, IDM_POWER_CYCLE, "&Power Cycle");
    AppendMenuA(machine, MF_SEPARATOR, 0, NULL);
    for (i = 0; i < OPTION_MENU_COUNT; i++)
        AppendMenuA(machine, MF_POPUP,
                    (UINT_PTR)build_option_menu(&g_option_menus[i]),
                    g_option_menus[i].label);
    AppendMenuA(machine, MF_POPUP, (UINT_PTR)build_iigs_menu(), "Apple &IIgs");
    AppendMenuA(machine, MF_SEPARATOR, 0, NULL);
    AppendMenuA(machine, MF_STRING, IDM_EXIT, "E&xit");
    AppendMenuA(bar, MF_POPUP, (UINT_PTR)machine, "&Machine");

    AppendMenuA(media, MF_STRING, IDM_IMPORT_MEDIA, "Import &Disk Image...");
    AppendMenuA(media, MF_STRING, IDM_IMPORT_ROMS, "Import System &ROMs...");
    g_disks_menu = CreatePopupMenu();
    AppendMenuA(media, MF_POPUP, (UINT_PTR)g_disks_menu, "Apple &IIgs Drives");
    g_machine_menu = machine;
    g_media_menu = media;
    AppendMenuA(bar, MF_POPUP, (UINT_PTR)media, "Me&dia");

    AppendMenuA(fujinet, MF_STRING, IDM_FUJINET_CONN, "Con&nection...");
    AppendMenuA(fujinet, MF_STRING, IDM_FUJINET_CONFIG, "&Configuration...");
    AppendMenuA(fujinet, MF_STRING, IDM_FUJINET_LOG, "Console &Log...");
    AppendMenuA(bar, MF_POPUP, (UINT_PTR)fujinet, "&FujiNet");

    AppendMenuA(aspect, MF_STRING, IDM_ASPECT_BASE + 0, "&TV (4:3)");
    AppendMenuA(aspect, MF_STRING, IDM_ASPECT_BASE + 1, "&Square pixels");
    AppendMenuA(aspect, MF_STRING, IDM_ASPECT_BASE + 2, "&Integer scale");
    AppendMenuA(view, MF_POPUP, (UINT_PTR)aspect, "&Aspect Ratio");
    AppendMenuA(view, MF_STRING, IDM_SCANLINES, "Scan&lines");
    AppendMenuA(view, MF_SEPARATOR, 0, NULL);
    AppendMenuA(view, MF_STRING, IDM_FULLSCREEN, "&Fullscreen\tF11");
    AppendMenuA(view, MF_STRING, IDM_CONTROLLERS, "&Controllers\tF9");
    AppendMenuA(view, MF_STRING, IDM_INPUT_SETTINGS, "&Input Settings...");
    AppendMenuA(view, MF_STRING, IDM_DEBUGGER, "&Debugger\tF12");
    AppendMenuA(bar, MF_POPUP, (UINT_PTR)view, "&View");

    AppendMenuA(help, MF_STRING, IDM_HELP, APP_TITLE " &Help\tCtrl+Shift+H");
    AppendMenuA(help, MF_SEPARATOR, 0, NULL);
    AppendMenuA(help, MF_STRING, IDM_ABOUT, "&About " APP_TITLE);
    AppendMenuA(bar, MF_POPUP, (UINT_PTR)help, "&Help");
    return bar;
}

/* ---- menu actions -------------------------------------------------------- */

static int open_file(HWND hwnd, const char *filter, char *out, int outsz,
                     DWORD extra_flags)
{
    OPENFILENAMEA ofn;
    memset(&ofn, 0, sizeof(ofn));
    out[0] = '\0';
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = hwnd;
    ofn.lpstrFilter = filter;
    ofn.lpstrFile = out;
    ofn.nMaxFile = (DWORD)outsz;
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_EXPLORER |
                extra_flags;
    return GetOpenFileNameA(&ofn) ? 1 : 0;
}

static void import_media(HWND hwnd)
{
    char src[MAX_PATH], dest[1024];
    if (!open_file(hwnd,
                   "Apple II disk images "
                   "(*.dsk;*.do;*.po;*.2mg;*.nib;*.woz;*.hdv)\0"
                   "*.dsk;*.do;*.po;*.2mg;*.nib;*.woz;*.hdv\0"
                   "All files (*.*)\0*.*\0",
                   src, sizeof(src), 0))
        return;
    if (apple2session_import_media(g_session, src, dest, sizeof(dest)) != 0) {
        MessageBoxA(hwnd, apple2session_last_error(g_session), APP_TITLE,
                    MB_ICONWARNING);
        return;
    }
    MessageBoxA(hwnd,
                "Copied to the FujiNet SD folder.\n\n"
                "Mount it from FujiNet > Configuration.",
                APP_TITLE, MB_ICONINFORMATION);
}

static void insert_disk(HWND hwnd, int drive)
{
    char src[MAX_PATH];
    if (!open_file(hwnd,
                   "Disk images (*.2mg;*.po;*.dsk;*.do;*.nib;*.woz;*.hdv;*.img)\0"
                   "*.2mg;*.po;*.dsk;*.do;*.nib;*.woz;*.hdv;*.img\0"
                   "All files (*.*)\0*.*\0",
                   src, sizeof(src), 0))
        return;
    if (apple2session_iigs_set_disk(g_session, drive, src) != 0)
        MessageBoxA(hwnd, apple2session_last_error(g_session), APP_TITLE, MB_ICONWARNING);
    else if (apple2session_iigs_drive_is_hd(drive))
        notice("Power cycle to use the hard disk");
}

/* A IIgs menu entry; 0 when cmd is not one. The speed, the monitor and the border
 * apply at once, the rest across a restart. */
static int iigs_command(HWND hwnd, UINT cmd)
{
    const char *key = NULL;
    int value = 0, def = 0;

    if (cmd >= IDM_IIGS_SPEED_BASE && cmd <= IDM_IIGS_SPEED_BASE + APPLE2_IIGS_SPEED_UNLIMITED) {
        apple2session_iigs_set_speed(g_session, (int)(cmd - IDM_IIGS_SPEED_BASE));
    } else if (cmd == IDM_IIGS_BORDER) {
        apple2session_iigs_set_border(g_session, !apple2session_get_int(g_session, "iigs_border", 0));
    } else if (cmd == IDM_IIGS_MONITOR || cmd == IDM_IIGS_MONITOR + 1) {
        apple2session_set_int(g_session, "iigs_monitor", cmd == IDM_IIGS_MONITOR);
        apply_display_settings();
    } else if (cmd >= IDM_IIGS_INSERT && cmd < IDM_IIGS_INSERT + APPLE2_IIGS_DRIVES) {
        insert_disk(hwnd, (int)(cmd - IDM_IIGS_INSERT));
    } else if (cmd >= IDM_IIGS_EJECT && cmd < IDM_IIGS_EJECT + APPLE2_IIGS_DRIVES) {
        apple2session_iigs_set_disk(g_session, (int)(cmd - IDM_IIGS_EJECT), "");
    } else if (cmd >= IDM_IIGS_MEM_BASE &&
               apple2session_iigs_memory_size((int)(cmd - IDM_IIGS_MEM_BASE)) >= 0) {
        key = "iigs_memory";
        def = 8;
        value = apple2session_iigs_memory_size((int)(cmd - IDM_IIGS_MEM_BASE));
    } else if (cmd == IDM_IIGS_ROM_BASE || cmd == IDM_IIGS_ROM_BASE + 1) {
        key = "iigs_rom";
        def = 1;
        value = cmd == IDM_IIGS_ROM_BASE ? 1 : 3;
    } else if (cmd == IDM_IIGS_BOOT_BASE || cmd == IDM_IIGS_BOOT_BASE + 1) {
        key = "iigs_hd_first";
        value = (int)(cmd - IDM_IIGS_BOOT_BASE);
    } else {
        return 0;
    }
    if (key && apple2session_get_int(g_session, key, def) != value) {
        apple2session_set_int(g_session, key, value);
        restart_session();
    }
    sync_menu_checks();
    return 1;
}

/* GetOpenFileName with OFN_ALLOWMULTISELECT returns the directory followed by
 * NUL-separated file names, all in one buffer; a single selection is returned
 * as a plain path with no separator. Walk both shapes. */
static void import_roms(HWND hwnd)
{
    char buf[8192], msg[128];
    const char *dir;
    const char *p;
    int ok = 0;

    if (!open_file(hwnd,
                   "Apple II system ROMs (*.rom;*.bin)\0*.rom;*.bin\0"
                   "All files (*.*)\0*.*\0",
                   buf, sizeof(buf), OFN_ALLOWMULTISELECT))
        return;

    dir = buf;
    p = dir + strlen(dir) + 1;
    if (*p == '\0') {
        /* Single selection: buf is the whole path. */
        char dest[1024];
        if (apple2session_import_rom(g_session, buf, dest, sizeof(dest)) == 0)
            ok = 1;
    } else {
        for (; *p; p += strlen(p) + 1) {
            char path[MAX_PATH * 2], dest[1024];
            snprintf(path, sizeof(path), "%s\\%s", dir, p);
            if (apple2session_import_rom(g_session, path, dest,
                                         sizeof(dest)) == 0)
                ok++;
        }
    }

    if (ok == 0) {
        MessageBoxA(hwnd, apple2session_last_error(g_session), APP_TITLE,
                    MB_ICONWARNING);
        return;
    }
    restart_session();
    snprintf(msg, sizeof(msg), "Imported %d ROM file%s (session restarted).",
             ok, ok == 1 ? "" : "s");
    MessageBoxA(hwnd, msg, APP_TITLE, MB_ICONINFORMATION);
}

static void show_fujinet_config(void)
{
    if (apple2session_fujinet_external(g_session)) {
        MessageBoxA(g_hwnd, "FujiNet is external: use the web UI of the "
                    "instance that connects to this app.", APP_TITLE,
                    MB_ICONINFORMATION);
        return;
    }
    ShellExecuteA(NULL, "open", apple2session_fujinet_webui_url(g_session),
                  NULL, NULL, SW_SHOWNORMAL);
}

/* ---- FujiNet connection window ------------------------------------------- */

#define IDC_CONN_EXTERNAL 301
#define IDC_CONN_ADDR     302
#define IDC_CONN_OK       303
#define IDC_CONN_CANCEL   304
#define IDC_CONN_HELP     305
#ifndef EM_SETCUEBANNER
#define EM_SETCUEBANNER 0x1501
#endif

static HWND g_conn_window;

static HWND conn_child(HWND parent, const char *cls, const char *text,
                       DWORD style, int x, int y, int cx, int cy, int id)
{
    HWND h = CreateWindowExA(
        0, cls, text, WS_CHILD | WS_VISIBLE | style, x, y, cx, cy, parent,
        (HMENU)(UINT_PTR)id,
        (HINSTANCE)GetWindowLongPtr(parent, GWLP_HINSTANCE), NULL);
    SendMessageA(h, WM_SETFONT, (WPARAM)GetStockObject(DEFAULT_GUI_FONT),
                 TRUE);
    return h;
}

static void conn_close(HWND hwnd)
{
    EnableWindow(g_hwnd, TRUE);
    DestroyWindow(hwnd);
    SetForegroundWindow(g_hwnd);
}

static void conn_apply(HWND hwnd)
{
    char addr[96], host[64];
    int port, external, changed;
    const char *old;

    external = SendDlgItemMessageA(hwnd, IDC_CONN_EXTERNAL, BM_GETCHECK, 0,
                                   0) == BST_CHECKED;
    GetDlgItemTextA(hwnd, IDC_CONN_ADDR, addr, sizeof(addr));
    /* trim */
    {
        char *s = addr, *e;
        while (*s == ' ' || *s == '\t') s++;
        memmove(addr, s, strlen(s) + 1);
        e = addr + strlen(addr);
        while (e > addr && (e[-1] == ' ' || e[-1] == '\t')) *--e = '\0';
    }
    if (external &&
        apple2session_parse_hostport(addr, host, sizeof(host), &port) != 0) {
        MessageBoxA(hwnd, "That is not an address:port.\n\nExample: "
                    "0.0.0.0:1985", "External FujiNet", MB_ICONWARNING);
        SetFocus(GetDlgItem(hwnd, IDC_CONN_ADDR));
        return;
    }
    old = apple2session_get_str(g_session, "fujinet_external_addr", "");
    changed = apple2session_get_int(g_session, "fujinet_external", 0) !=
                  external ||
              strcmp(old, addr) != 0;
    apple2session_set_int(g_session, "fujinet_external", external);
    apple2session_set_str(g_session, "fujinet_external_addr", addr);
    conn_close(hwnd);
    if (changed)
        restart_session();
}

static LRESULT CALLBACK conn_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_COMMAND:
        switch (LOWORD(wp)) {
        case IDC_CONN_EXTERNAL:
            EnableWindow(GetDlgItem(hwnd, IDC_CONN_ADDR),
                         SendDlgItemMessageA(hwnd, IDC_CONN_EXTERNAL,
                                             BM_GETCHECK, 0, 0) ==
                             BST_CHECKED);
            return 0;
        case IDC_CONN_OK:
            conn_apply(hwnd);
            return 0;
        case IDC_CONN_CANCEL:
            conn_close(hwnd);
            return 0;
        case IDC_CONN_HELP:
            apple2_help_for(hwnd);
            return 0;
        }
        break;
    case WM_CLOSE:
        conn_close(hwnd);
        return 0;
    case WM_DESTROY:
        g_conn_window = NULL;
        return 0;
    }
    return DefWindowProcA(hwnd, msg, wp, lp);
}

/* FujiNet > Connection: use the built-in FujiNet, or wait for another
 * instance to dial in to an address:port. The machine restarts on OK. */
static void show_fujinet_connection(HINSTANCE inst)
{
    static int registered;
    HWND w;
    RECT rc;
    int x, y;

    if (g_conn_window) {
        SetForegroundWindow(g_conn_window);
        return;
    }
    if (!registered) {
        WNDCLASSA wc;
        memset(&wc, 0, sizeof(wc));
        wc.lpfnWndProc = conn_proc;
        wc.hInstance = inst;
        wc.hCursor = LoadCursor(NULL, IDC_ARROW);
        wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
        wc.lpszClassName = "Apple2ConnWindow";
        RegisterClassA(&wc);
        registered = 1;
    }
    GetWindowRect(g_hwnd, &rc);
    x = rc.left + 60;
    y = rc.top + 80;
    g_conn_window = CreateWindowExA(
        WS_EX_DLGMODALFRAME, "Apple2ConnWindow", "FujiNet Connection",
        WS_POPUP | WS_CAPTION | WS_SYSMENU, x, y, 460, 250, g_hwnd, NULL, inst,
        NULL);
    w = g_conn_window;
    conn_child(w, "BUTTON", "Use external FujiNet",
               BS_AUTOCHECKBOX | WS_TABSTOP, 16, 14, 420, 22,
               IDC_CONN_EXTERNAL);
    conn_child(w, "STATIC", "Listen address:port", 0, 16, 48, 140, 20, 0);
    {
        HWND edit = conn_child(w, "EDIT",
                               apple2session_get_str(g_session,
                                                   "fujinet_external_addr",
                                                   ""),
                               WS_BORDER | WS_TABSTOP | ES_AUTOHSCROLL, 160,
                               44, 276, 24, IDC_CONN_ADDR);
        SendMessageA(edit, EM_SETCUEBANNER, FALSE,
                     (LPARAM)L"0.0.0.0:1985");
    }
    conn_child(w, "STATIC",
               "Skips the built-in FujiNet. Point the other instance's "
               "SmartPort-over-SLIP client at this address. 0.0.0.0 "
               "accepts connections from the network; 127.0.0.1 only from "
               "this computer.",
               0, 16, 82, 420, 64, 0);
    conn_child(w, "BUTTON", "Help", BS_PUSHBUTTON | WS_TABSTOP, 16, 166, 80, 26, IDC_CONN_HELP);
    apple2_help_set_context(w, "prefs/Connection", 1);
    conn_child(w, "BUTTON", "OK", BS_DEFPUSHBUTTON | WS_TABSTOP, 270, 166, 80,
               26, IDC_CONN_OK);
    conn_child(w, "BUTTON", "Cancel", BS_PUSHBUTTON | WS_TABSTOP, 356, 166,
               80, 26, IDC_CONN_CANCEL);
    {
        int ext = apple2session_get_int(g_session, "fujinet_external", 0);
        SendDlgItemMessageA(w, IDC_CONN_EXTERNAL, BM_SETCHECK,
                            ext ? BST_CHECKED : BST_UNCHECKED, 0);
        EnableWindow(GetDlgItem(w, IDC_CONN_ADDR), ext);
    }
    EnableWindow(g_hwnd, FALSE);
    ShowWindow(w, SW_SHOW);
}

/* ---- console log window -------------------------------------------------- */

#define LOG_TIMER_ID 1
#define LOG_BAR 34
#define IDC_LOG_HELP 310
static HWND g_log_help;

static LRESULT CALLBACK log_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_SIZE:
        MoveWindow(g_log_edit, 0, LOG_BAR, LOWORD(lp), HIWORD(lp) > LOG_BAR ? HIWORD(lp) - LOG_BAR : 0, TRUE);
        if (g_log_help) MoveWindow(g_log_help, LOWORD(lp) - 84, 4, 76, LOG_BAR - 8, TRUE);
        return 0;
    case WM_COMMAND:
        if (LOWORD(wp) == IDC_LOG_HELP) { apple2_help_for(hwnd); return 0; }
        break;
    case WM_TIMER: {
        static char buf[128 * 1024];
        static char shown[128 * 1024];
        int n = apple2session_fujinet_copy_log(g_session, buf, sizeof(buf));
        const char *text = n > 0 ? buf : "(no FujiNet output yet)";
        LRESULT first, lines;
        RECT rc;
        HDC dc;
        int visible = 1, at_end;

        /* Unchanged: leave the control alone (keeps the scroll position and
         * any selection). */
        if (strcmp(text, shown) == 0)
            return 0;
        snprintf(shown, sizeof(shown), "%s", text);

        /* Follow the tail only while the reader is already at the bottom;
         * otherwise put them back on the line they were reading. */
        first = SendMessageA(g_log_edit, EM_GETFIRSTVISIBLELINE, 0, 0);
        lines = SendMessageA(g_log_edit, EM_GETLINECOUNT, 0, 0);
        GetClientRect(g_log_edit, &rc);
        dc = GetDC(g_log_edit);
        if (dc) {
            HGDIOBJ old = SelectObject(
                dc, (HGDIOBJ)SendMessageA(g_log_edit, WM_GETFONT, 0, 0));
            TEXTMETRICA tm;
            if (GetTextMetricsA(dc, &tm) && tm.tmHeight > 0)
                visible = (rc.bottom - rc.top) / tm.tmHeight;
            SelectObject(dc, old);
            ReleaseDC(g_log_edit, dc);
        }
        at_end = first + (visible > 0 ? visible : 1) >= lines;

        SendMessageA(g_log_edit, WM_SETREDRAW, FALSE, 0);
        SetWindowTextA(g_log_edit, text);
        if (at_end) {
            SendMessageA(g_log_edit, EM_SETSEL, (WPARAM)-1, (LPARAM)-1);
            SendMessageA(g_log_edit, EM_SCROLLCARET, 0, 0);
        } else {
            LRESULT now = SendMessageA(g_log_edit, EM_GETFIRSTVISIBLELINE, 0, 0);
            SendMessageA(g_log_edit, EM_LINESCROLL, 0, (LPARAM)(first - now));
        }
        SendMessageA(g_log_edit, WM_SETREDRAW, TRUE, 0);
        InvalidateRect(g_log_edit, NULL, TRUE);
        return 0;
    }
    case WM_CLOSE:
        KillTimer(hwnd, LOG_TIMER_ID);
        DestroyWindow(hwnd);
        g_log_window = NULL;
        g_log_edit = NULL;
        g_log_help = NULL;
        return 0;
    }
    return DefWindowProcA(hwnd, msg, wp, lp);
}

static void show_fujinet_log(HINSTANCE inst)
{
    static int registered;
    if (apple2session_fujinet_external(g_session)) {
        MessageBoxA(g_hwnd, "FujiNet is external: its console output is in "
                    "the process that is running it.", APP_TITLE,
                    MB_ICONINFORMATION);
        return;
    }
    if (g_log_window) {
        SetForegroundWindow(g_log_window);
        return;
    }
    if (!registered) {
        WNDCLASSA wc;
        memset(&wc, 0, sizeof(wc));
        wc.lpfnWndProc = log_proc;
        wc.hInstance = inst;
        wc.hCursor = LoadCursor(NULL, IDC_ARROW);
        wc.lpszClassName = "Apple2LogWindow";
        RegisterClassA(&wc);
        registered = 1;
    }
    g_log_window = CreateWindowA(
        "Apple2LogWindow", "FujiNet Console Log", WS_OVERLAPPEDWINDOW,
        CW_USEDEFAULT, CW_USEDEFAULT, 820, 560, NULL, NULL, inst, NULL);
    g_log_edit = CreateWindowA(
        "EDIT", "",
        WS_CHILD | WS_VISIBLE | WS_VSCROLL | ES_MULTILINE | ES_READONLY |
            ES_AUTOVSCROLL,
        0, 0, 0, 0, g_log_window, NULL, inst, NULL);
    SendMessageA(g_log_edit, WM_SETFONT,
                 (WPARAM)GetStockObject(ANSI_FIXED_FONT), TRUE);
    g_log_help = CreateWindowExA(0, "BUTTON", "Help", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON, 0, 0, 10, 10,
                                 g_log_window, (HMENU)(INT_PTR)IDC_LOG_HELP, inst, NULL);
    SendMessageA(g_log_help, WM_SETFONT, (WPARAM)GetStockObject(DEFAULT_GUI_FONT), TRUE);
    apple2_help_set_context(g_log_window, "fujilog", 1);
    {
        RECT crc;
        GetClientRect(g_log_window, &crc);
        SendMessageA(g_log_window, WM_SIZE, 0, MAKELPARAM(crc.right, crc.bottom));
    }
    SetTimer(g_log_window, LOG_TIMER_ID, 1000, NULL);
    ShowWindow(g_log_window, SW_SHOW);
}

static void open_debugger(void)
{
    apple2_debugger_show(g_hwnd, g_session);
}

static void open_controllers(void)
{
    apple2_controllers_window_toggle(g_hwnd, g_session);
}

/* The settings that need the machine restarted wait for the window to close. */
static void prefs_closed(int dirty)
{
    if (!dirty) return;
    restart_session();
    apple2_controllers_window_refresh();
}

static void show_input_settings(void)
{
    static const apple2_prefs_hooks hooks = { prefs_closed };
    apple2_prefs_show(g_hwnd, g_session, &hooks);
}

/* ---- fullscreen ---------------------------------------------------------- */

static void toggle_fullscreen(HWND hwnd)
{
    DWORD style = (DWORD)GetWindowLongPtr(hwnd, GWL_STYLE);
    if (!g_fullscreen) {
        MONITORINFO mi;
        mi.cbSize = sizeof(mi);
        if (GetWindowPlacement(hwnd, &g_prev_placement) &&
            GetMonitorInfo(MonitorFromWindow(hwnd, MONITOR_DEFAULTTOPRIMARY),
                           &mi)) {
            SetWindowLongPtr(hwnd, GWL_STYLE, style & ~WS_OVERLAPPEDWINDOW);
            SetMenu(hwnd, NULL);
            SetWindowPos(hwnd, HWND_TOP, mi.rcMonitor.left, mi.rcMonitor.top,
                         mi.rcMonitor.right - mi.rcMonitor.left,
                         mi.rcMonitor.bottom - mi.rcMonitor.top,
                         SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
            g_fullscreen = 1;
        }
    } else {
        SetWindowLongPtr(hwnd, GWL_STYLE, style | WS_OVERLAPPEDWINDOW);
        SetMenu(hwnd, g_menu);
        SetWindowPlacement(hwnd, &g_prev_placement);
        SetWindowPos(hwnd, NULL, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER |
                         SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
        g_fullscreen = 0;
    }
}

/* ---- window -------------------------------------------------------------- */

static void on_command(HWND hwnd, UINT cmd)
{
    const option_menu *m;
    int idx;

    m = option_menu_for(cmd, &idx);
    if (m) {
        const char *name = m->name_at(idx);
        if (name && strcmp(name, apple2session_get_str(g_session, m->key,
                                                       "")) != 0) {
            apple2session_set_str(g_session, m->key, name);
            /* Every one of these is a libretro core option, read when the
             * core loads: they only take effect across a restart. */
            restart_session();
            sync_menu_checks();
        }
        return;
    }
    if (iigs_command(hwnd, cmd))
        return;
    if (cmd >= IDM_COMBO_BASE && cmd <= IDM_COMBO_LAST) {
        const apple2session_combo *combo =
            apple2session_combo_run(g_session, (apple2session_combo_id)(cmd - IDM_COMBO_BASE));
        if (combo) notice(combo->name);
        return;
    }
    if (cmd >= IDM_ASPECT_BASE && cmd <= IDM_ASPECT_BASE + 2) {
        g_aspect_mode = (int)(cmd - IDM_ASPECT_BASE);
        apple2session_set_int(g_session, "aspect_mode", g_aspect_mode);
        sync_menu_checks();
        apple2_display_set_options(g_aspect_mode, g_smooth,
                               apple2session_get_int(g_session, "iigs_monitor", 1));
        return;
    }

    switch (cmd) {
    case IDM_POWER_CYCLE: apple2session_reset(g_session, 1); break;
    case IDM_IMPORT_MEDIA: import_media(hwnd); break;
    case IDM_IMPORT_ROMS:  import_roms(hwnd); break;
    case IDM_FUJINET_CONN:
        show_fujinet_connection(
            (HINSTANCE)GetWindowLongPtr(hwnd, GWLP_HINSTANCE));
        break;
    case IDM_FUJINET_CONFIG: show_fujinet_config(); break;
    case IDM_FUJINET_LOG:
        show_fujinet_log((HINSTANCE)GetWindowLongPtr(hwnd, GWLP_HINSTANCE));
        break;
    case IDM_SCANLINES:
        g_scanlines = !g_scanlines;
        g_smooth = g_scanlines;
        apple2session_set_int(g_session, "scanlines", g_scanlines);
        /* Smoothing is no longer its own option; it just follows scanlines,
         * which is a libretro core option and needs a restart. */
        apple2session_set_int(g_session, "smooth_scaling", g_smooth);
        restart_session();
        sync_menu_checks();
        apple2_display_set_options(g_aspect_mode, g_smooth,
                               apple2session_get_int(g_session, "iigs_monitor", 1));
        break;
    case IDM_FULLSCREEN: toggle_fullscreen(hwnd); break;
    case IDM_CONTROLLERS: open_controllers(); break;
    case IDM_INPUT_SETTINGS: show_input_settings(); break;
    case IDM_DEBUGGER:   open_debugger(); break;
    case IDM_HELP: apple2_help_for(hwnd); break;
    case IDM_ABOUT: {
        /* MB_USERICON with the app's own icon, not a stock Windows one. */
        MSGBOXPARAMSA mb;
        char text[640];
        snprintf(text, sizeof(text),
                 APP_TITLE " " APPLE2_VERSION_STRING "\n\n"
                 "Self-contained Apple II with built-in FujiNet.\n"
                 "Emulation by AppleWin and KEGS; FujiNet runs in-process\n"
                 "over SmartPort-over-SLIP.\n\n"
                 "Copyright (C) 2026 Thomas Cherryhomes\n"
                 "GPL-3.0-or-later -- https://fujinet.online/\n\n"
                 "Display: %s",
                 apple2_display_renderer());
        memset(&mb, 0, sizeof(mb));
        mb.cbSize = sizeof(mb);
        mb.hwndOwner = hwnd;
        mb.hInstance = (HINSTANCE)GetWindowLongPtr(hwnd, GWLP_HINSTANCE);
        mb.lpszText = text;
        mb.lpszCaption = "About " APP_TITLE;
        mb.dwStyle = MB_OK | MB_USERICON;
        mb.lpszIcon = MAKEINTRESOURCEA(IDI_APPICON);
        MessageBoxIndirectA(&mb);
        break;
    }
    case IDM_EXIT: DestroyWindow(hwnd); break;
    }
}

static LRESULT CALLBACK wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_ERASEBKGND:
        return 1; /* the display child covers the client */
    case WM_SIZE:
        layout_display();
        return 0;
    case WM_KEYDOWN:
    case WM_SYSKEYDOWN:
    case WM_KEYUP:
    case WM_SYSKEYUP:
        if (on_key(hwnd, msg, wp, lp))
            return 0;
        break;
    case WM_SYSCHAR:
        /* Alt is Open/Closed Apple, not a menu accelerator: swallow the
         * synthesised WM_SYSCHAR so Alt+key does not ding and does not
         * activate the menu bar. F10 still opens it (see on_key). */
        return 0;
    case WM_KILLFOCUS:
        /* Releases are delivered to the focused window, so a chord that
         * loses focus mid-press (Alt+Tab, in particular) would leave Open
         * Apple stuck down. Lift both Apple keys on the way out, and every
         * key a controller binding holds. */
        apple2session_release_all(g_session);
        apple2session_key(g_session, 0, 0xFFE9, 0, 0, 0);
        apple2session_key(g_session, 0, 0xFFEA, 0, 0, 0);
        set_captured(0);
        return 0;
    case WM_INITMENUPOPUP:
        if ((HMENU)wp == g_media_menu) fill_disks_menu();
        if ((HMENU)wp == g_machine_menu) fill_combos(g_machine_menu);
        break;
    case WM_ENTERMENULOOP:
    case WM_CANCELMODE:
        set_captured(0);
        break;
    case WM_SETCURSOR:
        if (g_captured && LOWORD(lp) == HTCLIENT) {
            SetCursor(NULL);
            return TRUE;
        }
        break;
    case WM_INPUT:
        if (g_captured) raw_input((HRAWINPUT)lp);
        break;                  /* DefWindowProc cleans up */
    case WM_LBUTTONDOWN: case WM_LBUTTONUP: case WM_MBUTTONDOWN:
        mouse_button(msg, lp);
        return 0;
    case WM_TIMER:
        if (wp == IDT_MAIN) {
            drain_sysactions();
            poll_gamepads();
            notice_tick();
        }
        return 0;
    case WM_COMMAND:
        on_command(hwnd, LOWORD(wp));
        return 0;
    case WM_DESTROY:
        apple2_prefs_abandon();
        KillTimer(hwnd, IDT_MAIN);
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcA(hwnd, msg, wp, lp);
}

int WINAPI WinMain(HINSTANCE inst, HINSTANCE prev, LPSTR cmd, int show)
{
    WNDCLASSEXA wc;
    MSG msg;
    apple2session_start_opts opts;
    (void)prev;
    (void)cmd;

    SetProcessDPIAware();
    g_prev_placement.length = sizeof(g_prev_placement);

    g_session = apple2session_new(NULL);
    if (!g_session) {
        MessageBoxA(NULL, "Could not create the session.", APP_TITLE,
                    MB_ICONERROR);
        return 1;
    }
    apple2session_default_opts(g_session, &opts);
    if (apple2session_start(g_session, &opts) != 0)
        MessageBoxA(NULL, apple2session_last_error(g_session), APP_TITLE,
                    MB_ICONWARNING);
    apply_display_settings();

    memset(&wc, 0, sizeof(wc));
    wc.cbSize = sizeof(wc);
    /* Redraw the whole client area on any size change; the display is
     * stretched to fit, so a partial repaint leaves stale pixels. */
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = wnd_proc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursor(NULL, IDC_ARROW);
    wc.hbrBackground = (HBRUSH)GetStockObject(BLACK_BRUSH);
    wc.lpszClassName = "Apple2MainWindow";
    wc.hIcon = LoadIconA(inst, MAKEINTRESOURCEA(IDI_APPICON));
    wc.hIconSm = wc.hIcon;
    RegisterClassExA(&wc);

    g_menu = build_menu();
    g_hwnd = CreateWindowExA(0, "Apple2MainWindow", APP_TITLE,
                             WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT,
                             1120, 900, NULL, g_menu, inst, NULL);
    if (!g_hwnd)
        return 1;
    sync_menu_checks();
    apple2_display_set_options(g_aspect_mode, g_smooth,
                               apple2session_get_int(g_session, "iigs_monitor", 1));
    /* F1 is not bound by the machine here; Help opens the window's topic */
    apple2_help_set_context(g_hwnd, "main", 0);
    g_display = apple2_display_create(g_hwnd, g_session);
    layout_display();
    ShowWindow(g_hwnd, show);

    /* Developer affordance, matching the other frontends: open the debugger
     * alongside the main window, which is what you want when the app dies
     * before you can reach a menu. */
    g_pad_generation = apple2session_gamepad_generation(g_session);
    SetTimer(g_hwnd, IDT_MAIN, 50, NULL);
    if (getenv("APPLE2_OPEN_CONTROLLERS"))
        open_controllers();
    if (getenv("APPLE2_OPEN_INPUT_SETTINGS"))
        show_input_settings();
    if (getenv("APPLE2_OPEN_DEBUGGER"))
        open_debugger();

    while (GetMessageA(&msg, NULL, 0, 0) > 0) {
        /* The Input settings are a dialog: its Tab and arrow keys come first. */
        if (apple2_prefs_pretranslate(&msg))
            continue;
        /* The debugger's F5/F7/F8 accelerators get first refusal while its
         * window (or one of its fields) has the focus. */
        if (apple2_debugger_pretranslate(&msg))
            continue;
        if (apple2_help_pretranslate(&msg))
            continue;
        TranslateMessage(&msg);
        DispatchMessageA(&msg);
    }

    apple2_display_destroy();
    apple2session_free(g_session);
    return (int)msg.wParam;
}
