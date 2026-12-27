/*
 * What the IIgs has on top of symbols_builtin.c: its soft switches and the
 * system entry points in bank $E1, by their Apple names (Apple IIGS Hardware
 * and Firmware References). Loaded only while the machine is an IIgs.
 *
 * Copyright (C) 2026 Thomas Cherryhomes
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "symbols.h"

const char apple2debug_iigs_sym[] =
    "C022 TBCOLOR\n"
    "C023 VGCINT\n"
    "C024 MOUSEDATA\n"
    "C025 KEYMODREG\n"
    "C026 DATAREG\n"
    "C027 KMSTATUS\n"
    "C028 ROMBANK\n"
    "C029 NEWVIDEO\n"
    "C02B LANGSEL\n"
    "C02C CHARROM\n"
    "C02D SLTROMSEL\n"
    "C02E VERTCNT\n"
    "C02F HORIZCNT\n"
    "C031 DISKREG\n"
    "C032 SCANINT\n"
    "C033 CLOCKDATA\n"
    "C034 CLOCKCTL\n"
    "C035 SHADOW\n"
    "C036 CYAREG\n"
    "C037 DMAREG\n"
    "C038 SCCBREG\n"
    "C039 SCCAREG\n"
    "C03A SCCBDATA\n"
    "C03B SCCADATA\n"
    "C03C SOUNDCTL\n"
    "C03D SOUNDDATA\n"
    "C03E SOUNDADRL\n"
    "C03F SOUNDADRH\n"
    "C041 INTEN\n"
    "C046 DIAGTYPE\n"
    "C047 CLRVBLINT\n"
    "C068 STATEREG\n"
    "E1/0000 TOOL_DISPATCH\n"
    "E1/0004 TOOL_DISPATCH2\n"
    "E1/0008 USER_TOOL_DISPATCH\n"
    "E1/000C USER_TOOL_DISPATCH2\n"
    "E1/0010 IRQ_MANAGER\n"
    "E1/0014 COP_MANAGER\n"
    "E1/0018 ABORT_MANAGER\n"
    "E1/001C SYSTEM_DEATH\n"
    "E1/00A8 GSOS\n"
    "E1/00B0 GSOS_STACK\n"
    "E1/9D00 SHR_SCBS\n"
    "E1/9E00 SHR_PALETTES\n"
    "E1/2000 SHR_SCREEN\n";
