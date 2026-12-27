/*
 * Force-included ahead of every staged KEGS source (core/CMakeLists.txt). It
 * makes a program into a library without touching the sources: output goes to
 * our log, and exit() returns to the host instead of ending the app.
 *
 * The system headers come first, so the macros only ever see KEGS's own code.
 *
 * Copyright (C) 2026 Thomas Cherryhomes
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#ifndef IIGS_KEGS_PREFIX_H
#define IIGS_KEGS_PREFIX_H

#ifdef _WIN32
#include <winsock2.h>
#include <windows.h>
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(__GNUC__)
#define IIGS_NORETURN __attribute__((noreturn))
#else
#define IIGS_NORETURN
#endif

int  iigs_kegs_log(const char *fmt, ...);
void iigs_kegs_exit(int code) IIGS_NORETURN;
int  iigs_kegs_load_rom(unsigned char *rom_fc_ff);
void iigs_sp_boot(unsigned arg);
void iigs_sp_call(unsigned arg);
void iigs_sp_prodos(unsigned arg);
/* An access to a watched page (iigs_debug.c), which skips those made while
 * fetching an instruction. */
extern int iigs_kegs_fetching;
void iigs_kegs_access(unsigned addr, unsigned val, int write);

#ifndef IIGS_HOST_SOURCE
#define printf(...) iigs_kegs_log(__VA_ARGS__)
#define exit(code)  iigs_kegs_exit(code)
#endif

#ifdef _WIN32
#define lstat(path, st) stat(path, st)      /* no symbolic links to tell apart */
#endif

#endif
