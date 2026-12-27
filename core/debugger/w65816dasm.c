/*
 * 65816 disassembler, for the IIgs. The same shape as m6502dasm.c, from the
 * WDC opcode matrix. Every opcode is defined on this CPU.
 *
 * Copyright (C) 2026 Thomas Cherryhomes
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "m6502dasm.h"

#include <stdio.h>
#include <string.h>

enum {
    IMP, ACC,
    IM8,        /* always one byte: REP, SEP, BRK, COP, WDM */
    IMM, IMX,   /* sized by M, by X */
    DP, DPX, DPY, DPIX, DPIY, DPI, DPL, DPLY,   /* direct page */
    SR, SRIY,                                   /* stack relative */
    ABS, ABX, ABY, ABI, ABIX, ABIL,
    LNG, LNX,
    REL, RLL,
    MOV,        /* MVN, MVP: the source bank comes second in memory */
    N_MODES
};

/* `after`: the text after "$nn", "$nnnn" or "$nnnnnn". */
static const struct { uint8_t len, digits; const char *before, *after; } k_mode[N_MODES] = {
    [IMP] = {1, 0, "", ""},          [ACC] = {1, 0, "A", ""},
    [IM8] = {2, 2, "#$", ""},        [IMM] = {2, 2, "#$", ""},
    [IMX] = {2, 2, "#$", ""},        [DP] = {2, 2, "$", ""},
    [DPX] = {2, 2, "$", ",X"},       [DPY] = {2, 2, "$", ",Y"},
    [DPIX] = {2, 2, "($", ",X)"},    [DPIY] = {2, 2, "($", "),Y"},
    [DPI] = {2, 2, "($", ")"},       [DPL] = {2, 2, "[$", "]"},
    [DPLY] = {2, 2, "[$", "],Y"},    [SR] = {2, 2, "$", ",S"},
    [SRIY] = {2, 2, "($", ",S),Y"},  [ABS] = {3, 4, "$", ""},
    [ABX] = {3, 4, "$", ",X"},       [ABY] = {3, 4, "$", ",Y"},
    [ABI] = {3, 4, "($", ")"},       [ABIX] = {3, 4, "($", ",X)"},
    [ABIL] = {3, 4, "[$", "]"},      [LNG] = {4, 6, "$", ""},
    [LNX] = {4, 6, "$", ",X"},       [REL] = {2, 4, "$", ""},
    [RLL] = {3, 4, "$", ""},         [MOV] = {3, 0, "", ""},
};

static const struct { char mn[4]; uint8_t mode; } k_ops[256] = {
/* 00 */ {"BRK",IM8},{"ORA",DPIX},{"COP",IM8},{"ORA",SR},{"TSB",DP},{"ORA",DP},{"ASL",DP},{"ORA",DPL},
         {"PHP",IMP},{"ORA",IMM},{"ASL",ACC},{"PHD",IMP},{"TSB",ABS},{"ORA",ABS},{"ASL",ABS},{"ORA",LNG},
/* 10 */ {"BPL",REL},{"ORA",DPIY},{"ORA",DPI},{"ORA",SRIY},{"TRB",DP},{"ORA",DPX},{"ASL",DPX},{"ORA",DPLY},
         {"CLC",IMP},{"ORA",ABY},{"INC",ACC},{"TCS",IMP},{"TRB",ABS},{"ORA",ABX},{"ASL",ABX},{"ORA",LNX},
/* 20 */ {"JSR",ABS},{"AND",DPIX},{"JSL",LNG},{"AND",SR},{"BIT",DP},{"AND",DP},{"ROL",DP},{"AND",DPL},
         {"PLP",IMP},{"AND",IMM},{"ROL",ACC},{"PLD",IMP},{"BIT",ABS},{"AND",ABS},{"ROL",ABS},{"AND",LNG},
/* 30 */ {"BMI",REL},{"AND",DPIY},{"AND",DPI},{"AND",SRIY},{"BIT",DPX},{"AND",DPX},{"ROL",DPX},{"AND",DPLY},
         {"SEC",IMP},{"AND",ABY},{"DEC",ACC},{"TSC",IMP},{"BIT",ABX},{"AND",ABX},{"ROL",ABX},{"AND",LNX},
/* 40 */ {"RTI",IMP},{"EOR",DPIX},{"WDM",IM8},{"EOR",SR},{"MVP",MOV},{"EOR",DP},{"LSR",DP},{"EOR",DPL},
         {"PHA",IMP},{"EOR",IMM},{"LSR",ACC},{"PHK",IMP},{"JMP",ABS},{"EOR",ABS},{"LSR",ABS},{"EOR",LNG},
/* 50 */ {"BVC",REL},{"EOR",DPIY},{"EOR",DPI},{"EOR",SRIY},{"MVN",MOV},{"EOR",DPX},{"LSR",DPX},{"EOR",DPLY},
         {"CLI",IMP},{"EOR",ABY},{"PHY",IMP},{"TCD",IMP},{"JML",LNG},{"EOR",ABX},{"LSR",ABX},{"EOR",LNX},
/* 60 */ {"RTS",IMP},{"ADC",DPIX},{"PER",RLL},{"ADC",SR},{"STZ",DP},{"ADC",DP},{"ROR",DP},{"ADC",DPL},
         {"PLA",IMP},{"ADC",IMM},{"ROR",ACC},{"RTL",IMP},{"JMP",ABI},{"ADC",ABS},{"ROR",ABS},{"ADC",LNG},
/* 70 */ {"BVS",REL},{"ADC",DPIY},{"ADC",DPI},{"ADC",SRIY},{"STZ",DPX},{"ADC",DPX},{"ROR",DPX},{"ADC",DPLY},
         {"SEI",IMP},{"ADC",ABY},{"PLY",IMP},{"TDC",IMP},{"JMP",ABIX},{"ADC",ABX},{"ROR",ABX},{"ADC",LNX},
/* 80 */ {"BRA",REL},{"STA",DPIX},{"BRL",RLL},{"STA",SR},{"STY",DP},{"STA",DP},{"STX",DP},{"STA",DPL},
         {"DEY",IMP},{"BIT",IMM},{"TXA",IMP},{"PHB",IMP},{"STY",ABS},{"STA",ABS},{"STX",ABS},{"STA",LNG},
/* 90 */ {"BCC",REL},{"STA",DPIY},{"STA",DPI},{"STA",SRIY},{"STY",DPX},{"STA",DPX},{"STX",DPY},{"STA",DPLY},
         {"TYA",IMP},{"STA",ABY},{"TXS",IMP},{"TXY",IMP},{"STZ",ABS},{"STA",ABX},{"STZ",ABX},{"STA",LNX},
/* A0 */ {"LDY",IMX},{"LDA",DPIX},{"LDX",IMX},{"LDA",SR},{"LDY",DP},{"LDA",DP},{"LDX",DP},{"LDA",DPL},
         {"TAY",IMP},{"LDA",IMM},{"TAX",IMP},{"PLB",IMP},{"LDY",ABS},{"LDA",ABS},{"LDX",ABS},{"LDA",LNG},
/* B0 */ {"BCS",REL},{"LDA",DPIY},{"LDA",DPI},{"LDA",SRIY},{"LDY",DPX},{"LDA",DPX},{"LDX",DPY},{"LDA",DPLY},
         {"CLV",IMP},{"LDA",ABY},{"TSX",IMP},{"TYX",IMP},{"LDY",ABX},{"LDA",ABX},{"LDX",ABY},{"LDA",LNX},
/* C0 */ {"CPY",IMX},{"CMP",DPIX},{"REP",IM8},{"CMP",SR},{"CPY",DP},{"CMP",DP},{"DEC",DP},{"CMP",DPL},
         {"INY",IMP},{"CMP",IMM},{"DEX",IMP},{"WAI",IMP},{"CPY",ABS},{"CMP",ABS},{"DEC",ABS},{"CMP",LNG},
/* D0 */ {"BNE",REL},{"CMP",DPIY},{"CMP",DPI},{"CMP",SRIY},{"PEI",DPI},{"CMP",DPX},{"DEC",DPX},{"CMP",DPLY},
         {"CLD",IMP},{"CMP",ABY},{"PHX",IMP},{"STP",IMP},{"JML",ABIL},{"CMP",ABX},{"DEC",ABX},{"CMP",LNX},
/* E0 */ {"CPX",IMX},{"SBC",DPIX},{"SEP",IM8},{"SBC",SR},{"CPX",DP},{"SBC",DP},{"INC",DP},{"SBC",DPL},
         {"INX",IMP},{"SBC",IMM},{"NOP",IMP},{"XBA",IMP},{"CPX",ABS},{"SBC",ABS},{"INC",ABS},{"SBC",LNG},
/* F0 */ {"BEQ",REL},{"SBC",DPIY},{"SBC",DPI},{"SBC",SRIY},{"PEA",ABS},{"SBC",DPX},{"INC",DPX},{"SBC",DPLY},
         {"SED",IMP},{"SBC",ABY},{"PLX",IMP},{"XCE",IMP},{"JSR",ABIX},{"SBC",ABX},{"INC",ABX},{"SBC",LNX},
};

static uint8_t flags_for(uint8_t op, int mode)
{
    if (mode == REL)
        return APPLE2DASM_RELATIVE | APPLE2DASM_JUMP | (op == 0x80 ? 0 : APPLE2DASM_COND);
    switch (op) {
    case 0x82: return APPLE2DASM_RELATIVE | APPLE2DASM_JUMP;                 /* BRL */
    case 0x20: case 0x22: case 0xFC: return APPLE2DASM_CALL;                 /* JSR JSL */
    case 0x4C: case 0x5C: case 0x6C: case 0x7C: case 0xDC: return APPLE2DASM_JUMP;
    case 0x40: case 0x60: case 0x6B: return APPLE2DASM_RET;                  /* RTI RTS RTL */
    case 0x00: case 0xDB: return APPLE2DASM_HALT;                            /* BRK STP */
    default: return 0;
    }
}

int apple2dasm_decode816(uint32_t addr, const uint8_t *b, int m8, int x8,
                         apple2dasm_line *out)
{
    const uint8_t op = b[0];
    const int mode = k_ops[op].mode;
    const uint32_t bank = addr & 0xFF0000;
    int len = k_mode[mode].len, digits = k_mode[mode].digits;
    uint32_t v;

    if ((mode == IMM && !m8) || (mode == IMX && !x8)) {
        len = 3;
        digits = 4;
    }
    memset(out, 0, sizeof *out);
    out->addr = addr;
    out->len = (uint8_t)len;
    memcpy(out->bytes, b, (size_t)len);
    out->flags = flags_for(op, mode);
    out->imm = mode == IMM || mode == IMX || mode == IM8;

    v = len > 1 ? b[1] : 0;
    if (len > 2) v |= (uint32_t)b[2] << 8;
    if (len > 3) v |= (uint32_t)b[3] << 16;
    if (mode == REL) v = (addr + 2 + (uint32_t)(int8_t)b[1]) & 0xFFFF;
    if (mode == RLL) v = (addr + 3 + v) & 0xFFFF;

    if (mode == MOV)
        snprintf(out->text, sizeof out->text, "%s $%02X,$%02X", k_ops[op].mn, b[2], b[1]);
    else if (digits)
        snprintf(out->text, sizeof out->text, "%s %s%0*X%s", k_ops[op].mn,
                 k_mode[mode].before, digits, (unsigned)v, k_mode[mode].after);
    else
        snprintf(out->text, sizeof out->text, "%s%s%s", k_ops[op].mn,
                 mode == ACC ? " " : "", k_mode[mode].before);

    if (out->flags & (APPLE2DASM_JUMP | APPLE2DASM_CALL))
        /* JMP (a) and JML [a] go through a pointer in bank 0, the indexed ones
         * in the program's */
        out->target = mode == LNG ? v : (mode == ABI || mode == ABIL) ? v : bank | v;
    return len;
}
