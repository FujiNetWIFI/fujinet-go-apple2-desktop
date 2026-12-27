#!/usr/bin/env python3
"""Turn the staged KEGS sources into a library.

Invoked by cmake/StageKegs.cmake on a fresh copy in core/kegs-generated. Every
edit is anchored to exact text that must occur once; a miss fails the
configure, because a silently skipped edit links and misbehaves at run time.

What cannot be done with the macros in core/iigs/kegs_prefix.h is done here:
the ROM comes from memory, no config file, no wall clock, and slot 7's traps
go to core/iigs/iigs_smartport.c.
"""

import sys
from pathlib import Path

ROOT = Path(sys.argv[1])


def fail(msg):
    sys.exit(f"patch-staged-kegs.py: {msg}")


def load(rel):
    with open(ROOT / rel, encoding="utf-8", errors="surrogateescape",
              newline="") as fh:
        return fh.read()


def store(rel, text):
    with open(ROOT / rel, "w", encoding="utf-8", errors="surrogateescape",
              newline="") as fh:
        fh.write(text)


def once(rel, text, old):
    if text.count(old) != 1:
        fail(f"{rel}: anchor found {text.count(old)} times:\n{old}")


def replace(rel, old, new):
    text = load(rel)
    once(rel, text, old)
    store(rel, text.replace(old, new))


def cut(rel, start, end, new):
    """Replace everything from `start` up to (not including) `end`."""
    text = load(rel)
    once(rel, text, start)
    a = text.index(start)
    b = text.find(end, a)
    if b < 0:
        fail(f"{rel}: end anchor not found after start:\n{end}")
    store(rel, text[:a] + new + text[b:])


# -- the ROM image comes from memory, and no slot ROM files are searched for --
cut("config.c",
    "\t/* set first entry of g_kegs_rom_names[] to g_cfg_rom_path so that */\n",
    "\tmemset(&g_rom_cards_ptr[0], 0, 256*16);\n",
    "\t(void)stat_buf; (void)len; (void)fd; (void)ret; (void)names_ptr;\n"
    "\tif(!iigs_kegs_load_rom(g_rom_fc_ff_ptr)) {\n"
    "\t\tg_config_control_panel = 1;\n"
    "\t\treturn;\n"
    "\t}\n")
cut("config.c",
    "\tfor(i = 1; i < 8; i++) {\n\t\tnames_ptr = g_kegs_rom_card_list[i];\n",
    "\tmore_than_8mb = (g_mem_size_exp > 0x800000);\n",
    "")

# -- no config.kegs: the session owns the settings, the host the battery RAM --
cut("config.c",
    "\t// Find the config.kegs file\n\tif(g_config_kegs_name[0] == 0) {\n",
    "}\n\nvoid\ncfg_find_config_kegs_file()",
    "\tg_config_kegs_auto_update = 0;\n"
    "\tg_highest_smartport_unit = -1;\n")

# -- time: the host's clock leaves out the time it sleeps between frames ------
replace("clock.c", "\nget_dtime()\n{", "\nkegs_wall_dtime()\n{")

# -- slot 7 -------------------------------------------------------------------
# windows.h has a LONG of its own.
replace("debugger.c", '#include "disas.h"\n',
        '#define LONG KEGS_LONG\n#include "disas.h"\n')
replace("sim65816.c", "\t\t\tdo_c700(arg);\n", "\t\t\tiigs_sp_boot(arg);\n")
replace("sim65816.c", "\t\t\tdo_c70d(arg);\n", "\t\t\tiigs_sp_call(arg);\n")
replace("sim65816.c", "\t\t\tdo_c70a(arg);\n", "\t\t\tiigs_sp_prodos(arg);\n")

# -- the debugger (core/iigs/iigs_debug.c) ------------------------------------
# Watched pages report their data accesses with the value, instead of halting.
replace("engine_c.c",
    "\tif(wstat & BANK_BREAK) {\n"
    "\t\tcheck_breakpoints(addr, dfcyc, 0, 1);\n"
    "\t}\n"
    "\tif(wstat & BANK_IO2_TMP) {\n"
    "\t\tFCYCLES_ROUND;\n"
    "\t\t*dcycs_ptr = dfcyc;\n"
    "\t\treturn get_memory_io((addr), dcycs_ptr);\n"
    "\t} else {\n"
    "\t\tptr = stat - wstat + (addr & 0xff);\n"
    "\t\treturn *ptr;\n"
    "\t}\n",
    "\tif(wstat & BANK_IO2_TMP) {\n"
    "\t\tword32\tval;\n"
    "\t\tFCYCLES_ROUND;\n"
    "\t\t*dcycs_ptr = dfcyc;\n"
    "\t\tval = get_memory_io((addr), dcycs_ptr);\n"
    "\t\tif(wstat & BANK_BREAK) {\n"
    "\t\t\tiigs_kegs_access(addr, val, 0);\n"
    "\t\t}\n"
    "\t\treturn val;\n"
    "\t} else {\n"
    "\t\tptr = stat - wstat + (addr & 0xff);\n"
    "\t\tif(wstat & BANK_BREAK) {\n"
    "\t\t\tiigs_kegs_access(addr, *ptr, 0);\n"
    "\t\t}\n"
    "\t\treturn *ptr;\n"
    "\t}\n")
replace("engine_c.c", "\t\tcheck_breakpoints(addr, dfcyc, 0, 2);\n",
        "\t\tiigs_kegs_access(addr, val, 1);\n")
replace("engine_c.c", "\tsize = size_tab[opcode];\n",
        "\tsize = size_tab[opcode];\n\tiigs_kegs_fetching = 1;\n")
replace("engine_c.c", "\t*dcyc_ptr = dfcyc;\n\n\treturn arg;\n",
        "\t*dcyc_ptr = dfcyc;\n\tiigs_kegs_fetching = 0;\n\n\treturn arg;\n")
# Stepping: an interrupt's entry is a step of its own, so the handler's first
# instruction is seen; and the time spent adds up over the frame's steps.
replace("sim65816.c",
        "\t\t\ttake_irq();\n\t\t\t/* Interrupt! */\n",
        "\t\t\ttake_irq();\n\t\t\tif(g_stepping) {\n\t\t\t\treturn 0;\n\t\t\t}\n")
replace("sim65816.c", "\tfflush(stdout);\n\n\tg_cur_sim_dtime = 0.0;\n",
        "\tif(!g_stepping) {\n\t\tg_cur_sim_dtime = 0.0;\n\t}\n")
replace("sim65816.c", "\twhile(1) {\n\t\tfflush(stdout);\n\n\t\tif(g_irq_pending",
        "\twhile(1) {\n\t\tif(g_irq_pending")
replace("sim65816.c", "\tprintf(\"leaving run_prog, g_halt_sim:%d\\n\", g_halt_sim);\n", "")
# Nothing halts the machine but the debugger.
replace("engine_c.c", "\t\tg_halt_sim |= val;\n", "")
