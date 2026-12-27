/*
 * Slot 7 of the IIgs: a SmartPort holding FujiNet's devices and the local hard
 * disk images. Replaces KEGS's do_c700 / do_c70a / do_c70d (smartport.c), whose
 * traps the staging patch points here; the images still go through its
 * do_read_c7 and friends.
 *
 * FujiNet only speaks the standard calls, so GS/OS's extended ones (command
 * $40 set, 24-bit buffers, 32-bit block numbers) are translated.
 *
 * Copyright (C) 2026 Thomas Cherryhomes
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "defc.h"
#include "iigs_internal.h"
#include "iigs_slip.h"

extern int g_rom_version;
extern int g_vbl_count;
extern Engine_reg engine;
extern Iwm g_iwm;

/* SmartPort error codes */
#define SP_OK        0x00
#define SP_BADCMD    0x01
#define SP_BADPCNT   0x04
#define SP_BADCTL    0x21
#define SP_IOERROR   0x27
#define SP_NODRIVE   0x28
#define SP_NOWRITE   0x2b
#define SP_BADBLOCK  0x2d
#define SP_DISKSW    0x2e
#define SP_OFFLINE   0x2f

#define ST_ONLINE    0x10
#define ST_BLOCK     0x80

/* How long the boot waits for a FujiNet that has not connected, and how often
 * it looks for a disk once one has. In frames. */
#define BOOT_WAIT    (15 * 60)
#define BOOT_RESCAN  20

#define MAX_FUJI     64
#define MAX_PRODOS   4

static int g_fuji, g_local_first, g_local_count;

/* The DIB type of each FujiNet unit, read once per change of the count. */
static int  g_known_count = -1;
static byte g_is_disk[MAX_FUJI + 1];

/* ProDOS drives: > 0 a FujiNet unit, < 0 a local image (-1 is the first). */
static int g_prodos[MAX_PRODOS];
static int g_prodos_n = -1;

static int g_boot_since = -1, g_boot_look;

static byte g_buf[0x10000 + 2];

void
iigs_sp_configure(int fuji, int local_first, int local_count)
{
	g_fuji = fuji;
	g_local_first = local_first;
	g_local_count = local_count;
	g_known_count = -1;
	g_prodos_n = -1;
	g_boot_since = -1;
}

static int
fuji_count(void)
{
	int	n;

	n = g_fuji ? iigs_slip_device_count() : 0;
	return (n > MAX_FUJI) ? MAX_FUJI : n;
}

/* What the guest's unit number stands for, as in g_prodos; 0 is nothing. */
static int
unit_target(int unit)
{
	int	nf;

	nf = fuji_count();
	if(g_local_first) {
		if(unit >= 1 && unit <= g_local_count) {
			return -unit;
		}
		unit -= g_local_count;
		return (unit >= 1 && unit <= nf) ? unit : 0;
	}
	if(unit >= 1 && unit <= nf) {
		return unit;
	}
	unit -= nf;
	return (unit >= 1 && unit <= g_local_count) ? -unit : 0;
}

static int
link_error(int ret)
{
	if(ret == IIGS_SLIP_NO_DEVICE) {
		return SP_NODRIVE;
	}
	return (ret < 0) ? SP_IOERROR : ret;
}

static int
fuji_status(int unit, int code, byte *out, int max, int *len)
{
	byte	hdr[5] = { 0, 0, 0, 0, 0 };

	hdr[0] = code;
	return link_error(iigs_slip_call(unit, IIGS_SP_STATUS, 3, hdr, 0, 0,
							out, max, len));
}

static void
scan_disks(void)
{
	byte	dib[64];
	int	n, unit, len, nf;

	nf = fuji_count();
	n = 0;
	if(g_local_first) {
		for(unit = 1; unit <= g_local_count && n < MAX_PRODOS; unit++) {
			g_prodos[n++] = -unit;
		}
	}
	if(nf != g_known_count) {
		for(unit = 1; unit <= nf; unit++) {
			g_is_disk[unit] = 0;
			if(!fuji_status(unit, 3, dib, sizeof(dib), &len) &&
							(len >= 22)) {
				g_is_disk[unit] = (dib[21] == 0x01) ||
					(dib[21] == 0x02) || (dib[21] == 0x0a);
			}
		}
		g_known_count = nf;
	}
	for(unit = 1; unit <= nf && n < MAX_PRODOS; unit++) {
		if(g_is_disk[unit] &&
				!fuji_status(unit, 0, dib, sizeof(dib), &len) &&
				(len >= 4) && (dib[0] & ST_ONLINE)) {
			g_prodos[n++] = unit;
		}
	}
	if(!g_local_first) {
		for(unit = 1; unit <= g_local_count && n < MAX_PRODOS; unit++) {
			g_prodos[n++] = -unit;
		}
	}
	g_prodos_n = n;
}

static void
put_bytes(word32 addr, const byte *src, int len)
{
	int	i;

	if(addr >= 0xfc0000) {
		return;			/* ROM */
	}
	for(i = 0; i < len; i++) {
		set_memory_c((addr + i) & 0xffffff, src[i], 1);
	}
}

static void
get_bytes(word32 addr, byte *dst, int len)
{
	int	i;

	for(i = 0; i < len; i++) {
		dst[i] = get_memory_c((addr + i) & 0xffffff);
	}
}

static int
read_block(int target, word32 buf, word32 blk)
{
	byte	hdr[5] = { 0, 0, 0, 0, 0 };
	int	ret, len;

	if(target < 0) {
		Disk *dsk = &g_iwm.smartport[-target - 1];
		if(dsk->fd >= 0 && (blk + 1ULL) * 512 > dsk->dimage_size) {
			return SP_BADBLOCK;
		}
		return do_read_c7(-target - 1, buf, blk);
	}
	if(target == 0) {
		return SP_NODRIVE;
	}
	if(blk > 0xffffff) {
		return SP_BADBLOCK;
	}
	hdr[0] = blk;
	hdr[1] = blk >> 8;
	hdr[2] = blk >> 16;
	ret = link_error(iigs_slip_call(target, IIGS_SP_READBLOCK, 3, hdr, 0, 0,
						g_buf, 512, &len));
	if(ret == 0 && len < 512) {
		ret = SP_IOERROR;
	}
	if(ret == 0) {
		put_bytes(buf, g_buf, 512);
	}
	return ret;
}

static int
write_block(int target, word32 buf, word32 blk)
{
	byte	hdr[5] = { 0, 0, 0, 0, 0 };

	if(target < 0) {
		Disk *dsk = &g_iwm.smartport[-target - 1];
		if(dsk->fd >= 0 && (blk + 1ULL) * 512 > dsk->dimage_size) {
			return SP_BADBLOCK;
		}
		return do_write_c7(-target - 1, buf, blk);
	}
	if(target == 0) {
		return SP_NODRIVE;
	}
	if(blk > 0xffffff) {
		return SP_BADBLOCK;
	}
	hdr[0] = blk;
	hdr[1] = blk >> 8;
	hdr[2] = blk >> 16;
	get_bytes(buf, g_buf, 512);
	return link_error(iigs_slip_call(target, IIGS_SP_WRITEBLOCK, 3, hdr,
						g_buf, 512, 0, 0, 0));
}

static int
format_unit(int target)
{
	byte	hdr[5] = { 0, 0, 0, 0, 0 };

	if(target < 0) {
		return do_format_c7(-target - 1);
	}
	if(target == 0) {
		return SP_NODRIVE;
	}
	return link_error(iigs_slip_call(target, IIGS_SP_FORMAT, 1, hdr,
							0, 0, 0, 0, 0));
}

/* A local image's status (code 0) or DIB (code 3), in the standard form. */
static int
local_status(int idx, int code, byte *out, int *len)
{
	static const char name[] = "HARD DISK";
	Disk	*dsk;
	dword64	blocks;
	int	i;

	dsk = &g_iwm.smartport[idx];
	blocks = 0;
	out[0] = ST_BLOCK | 0x68;		/* block device, r/w, format */
	if(dsk->fd >= 0) {
		blocks = (dsk->dimage_size + 511) / 512;
		out[0] |= ST_ONLINE;
		if(dsk->write_prot) {
			out[0] |= 4;
		}
	}
	out[1] = blocks;
	out[2] = blocks >> 8;
	out[3] = blocks >> 16;
	*len = 4;
	if(code == 0) {
		return SP_OK;
	}
	if(code != 3) {
		return SP_BADCTL;
	}
	out[4] = (int)sizeof(name) - 1;
	for(i = 0; i < 16; i++) {
		out[5 + i] = (i < out[4]) ? name[i] : ' ';
	}
	out[21] = 0x02;				/* hard disk */
	out[22] = 0xc0;				/* extended calls, disk switch */
	out[23] = 0x00;
	out[24] = 0x10;
	*len = 25;
	return SP_OK;
}

static int
status_call(int unit, int code, int net_unit, int param_cnt, int ext,
							word32 list, int *size)
{
	byte	hdr[5] = { 0, 0, 0, 0, 0 };
	int	target, ret, len, count;

	*size = 0;
	if(unit == 0) {
		if(code != 0) {
			return SP_BADCTL;
		}
		count = fuji_count() + g_local_count;
		memset(g_buf, 0, 8);
		g_buf[0] = count;
		g_buf[1] = 0x40;		/* no interrupt */
		g_buf[2] = 0x4d;		/* vendor, as on the //e card */
		g_buf[3] = 0x46;
		g_buf[4] = 0x0a;
		g_buf[5] = 0x10;
		put_bytes(list, g_buf, 8);
		*size = 8;
		return SP_OK;
	}
	target = unit_target(unit);
	if(target == 0) {
		return SP_NODRIVE;
	}
	len = 0;
	if(target < 0) {
		ret = local_status(-target - 1, code, g_buf, &len);
	} else {
		hdr[0] = code;
		hdr[1] = net_unit;
		ret = link_error(iigs_slip_call(target, IIGS_SP_STATUS,
			param_cnt, hdr, 0, 0, g_buf, sizeof(g_buf) - 2, &len));
		if(ret == 0 && code == 3 && len >= 23) {
			g_buf[22] |= 0x80;	/* we do extended calls */
		}
	}
	if(ret) {
		return ret;
	}
	if(ext && ((code == 0 && len == 4) || (code == 3 && len >= 25))) {
		/* the block count is 32 bits in the extended forms */
		memmove(&g_buf[5], &g_buf[4], len - 4);
		g_buf[4] = 0;
		len++;
	}
	put_bytes(list, g_buf, len);
	*size = len;
	return SP_OK;
}

/* $C70D: the call number and parameter list follow the guest's JSR. */
void
iigs_sp_call(unsigned arg)
{
	byte	hdr[5] = { 0, 0, 0, 0, 0 };
	word32	rts, list, mask, p, buf, blk;
	int	cmd, ext, cnt, unit, code, net_unit, target, ret, len, i;

	(void)arg;
	set_memory_c(0x7f8, 0xc7, 1);

	engine.stack = ((engine.stack + 1) & 0xff) + 0x100;
	rts = get_memory_c(engine.stack);
	engine.stack = ((engine.stack + 1) & 0xff) + 0x100;
	rts |= get_memory_c(engine.stack) << 8;
	rts = (rts + 1) & 0xffff;

	cmd = get_memory_c(rts);
	list = get_memory_c((rts + 1) & 0xffff) |
				(get_memory_c((rts + 2) & 0xffff) << 8);
	ext = 0;
	mask = 0xffff;
	if(cmd & 0x40) {
		ext = 2;
		mask = 0xffffff;
		list |= get_memory_c((rts + 3) & 0xffff) << 16;
	}
#define PARM(n)	get_memory_c((list + (n)) & mask)

	cnt = PARM(0);
	unit = PARM(1);
	buf = PARM(2) | (PARM(3) << 8);
	if(ext) {
		buf |= PARM(4) << 16;
	}
	p = 4 + ext;				/* what follows the pointer */
	len = 0;
	ret = SP_OK;
	target = unit_target(unit);

	switch(cmd & 0x3f) {
	case IIGS_SP_STATUS:
		if(cnt < 3) {
			ret = SP_BADPCNT;
			break;
		}
		code = PARM(p);
		net_unit = (cnt > 3) ? PARM(p + 1) : 0;
		ret = status_call(unit, code, net_unit, cnt, ext, buf, &len);
		break;
	case IIGS_SP_READBLOCK:
	case IIGS_SP_WRITEBLOCK:
		if(cnt != 3) {
			ret = SP_BADPCNT;
			break;
		}
		blk = PARM(p) | (PARM(p + 1) << 8) | (PARM(p + 2) << 16);
		if(ext) {
			blk |= PARM(p + 3) << 24;
		}
		if((cmd & 0x3f) == IIGS_SP_READBLOCK) {
			ret = read_block(target, buf, blk);
		} else {
			ret = write_block(target, buf, blk);
		}
		len = 512;
		break;
	case IIGS_SP_FORMAT:
		ret = (cnt == 1) ? format_unit(target) : SP_BADPCNT;
		break;
	case IIGS_SP_CONTROL:
		if(cnt < 3) {
			ret = SP_BADPCNT;
			break;
		}
		hdr[0] = PARM(p);
		hdr[1] = (cnt > 3) ? PARM(p + 1) : 0;
		if(target < 0) {
			ret = (hdr[0] == 0) ? SP_OK : SP_BADCTL;
			break;
		}
		i = get_memory_c(buf) | (get_memory_c(buf + 1) << 8);
		i = MY_MIN(i + 2, (int)sizeof(g_buf));
		get_bytes(buf, g_buf, i);
		ret = link_error(iigs_slip_call(target, IIGS_SP_CONTROL, cnt,
						hdr, g_buf, i, 0, 0, 0));
		break;
	case IIGS_SP_INIT:
		if(target <= 0) {
			break;			/* ours have nothing to do */
		}
		ret = link_error(iigs_slip_call(target, IIGS_SP_INIT, cnt, hdr,
							0, 0, 0, 0, 0));
		break;
	case IIGS_SP_OPEN:
	case IIGS_SP_CLOSE:
	case IIGS_SP_READ:
	case IIGS_SP_WRITE:
		if(target < 0) {
			ret = SP_BADCMD;	/* character devices only */
			break;
		}
		if((cmd & 0x3f) < IIGS_SP_READ) {
			ret = link_error(iigs_slip_call(target, cmd & 0x3f, cnt,
						hdr, 0, 0, 0, 0, 0));
			break;
		}
		for(i = 0; i < 5; i++) {	/* count, 24-bit address */
			hdr[i] = PARM(p + i);
		}
		if((cmd & 0x3f) == IIGS_SP_READ) {
			ret = link_error(iigs_slip_call(target, IIGS_SP_READ,
				cnt, hdr, 0, 0, g_buf, 0x10000, &len));
			if(ret == 0) {
				put_bytes(buf, g_buf, len);
			}
		} else {
			i = hdr[0] | (hdr[1] << 8);
			get_bytes(buf, g_buf, i);
			ret = link_error(iigs_slip_call(target, IIGS_SP_WRITE,
					cnt, hdr, g_buf, i, 0, 0, 0));
		}
		break;
	default:
		ret = SP_BADCMD;
	}
#undef PARM
	if(ret) {
		len = 0;
	}
	engine.acc = (engine.acc & 0xff00) | (ret & 0xff);
	engine.xreg = len & 0xff;
	engine.yreg = (len >> 8) & 0xff;
	engine.psr = (engine.psr & ~1) | (ret != 0);
	engine.kpc = (rts + 3 + ext) & 0xffff;
}

/* $C70A: the ProDOS block driver, parameters at $42-$47. */
void
iigs_sp_prodos(unsigned arg)
{
	byte	st[8];
	word32	d, buf, blk;
	int	cmd, unit, drive, target, ret, len;

	(void)arg;
	set_memory_c(0x7f8, 0xc7, 1);
	d = engine.direct;
	cmd = get_memory_c((d + 0x42) & 0xffff);
	unit = get_memory_c((d + 0x43) & 0xffff);
	buf = get_memory_c((d + 0x44) & 0xffff) |
				(get_memory_c((d + 0x45) & 0xffff) << 8);
	blk = get_memory_c((d + 0x46) & 0xffff) |
				(get_memory_c((d + 0x47) & 0xffff) << 8);

	/* Drives 3 and 4 are mirrored into another slot */
	drive = (unit >> 7) + (((unit & 0x70) != 0x70) ? 2 : 0);
	if(cmd == 0 || g_prodos_n < 0 || drive >= g_prodos_n ||
			(g_known_count >= 0 && g_known_count != fuji_count())) {
		scan_disks();
	}
	target = (drive < g_prodos_n) ? g_prodos[drive] : 0;

	ret = SP_IOERROR;
	if(target == 0) {
		ret = SP_NODRIVE;
	} else if(cmd == 0) {
		if(target < 0) {
			ret = local_status(-target - 1, 0, st, &len);
		} else {
			ret = fuji_status(target, 0, st, sizeof(st), &len);
			if(ret == 0 && len < 4) {
				ret = SP_IOERROR;
			}
		}
		if(ret == 0) {
			if(!(st[0] & ST_ONLINE)) {
				ret = SP_OFFLINE;
			} else {
				/* ProDOS cannot count past 65535 */
				engine.xreg = st[3] ? 0xff : st[1];
				engine.yreg = st[3] ? 0xff : st[2];
				if(st[0] & 4) {
					ret = SP_NOWRITE;
				}
			}
		}
	} else if(cmd == 1) {
		ret = read_block(target, buf, blk);
	} else if(cmd == 2) {
		ret = write_block(target, buf, blk);
	} else if(cmd == 3) {
		ret = format_unit(target);
	}
	engine.acc = (engine.acc & 0xff00) | (ret & 0xff);
	engine.psr = (engine.psr & ~1) | (ret != 0);
}

/* $C700: boot. Until FujiNet has connected and has a disk this runs the trap
 * again, so the machine idles here instead of giving up on the slot. */
void
iigs_sp_boot(unsigned arg)
{
	int	ret, waited;

	(void)arg;
	if(g_boot_since < 0 || g_vbl_count < g_boot_since) {
		g_boot_since = g_vbl_count;
		g_boot_look = g_vbl_count;
	}
	waited = g_vbl_count - g_boot_since;
	ret = SP_NODRIVE;
	if(g_vbl_count >= g_boot_look) {
		g_boot_look = g_vbl_count + BOOT_RESCAN;
		if(fuji_count() || !g_fuji || g_local_first ||
							waited >= BOOT_WAIT) {
			scan_disks();
			if(g_prodos_n > 0) {
				ret = read_block(g_prodos[0], 0x800, 0);
			}
		}
	}
	if(ret && g_fuji && waited < BOOT_WAIT) {
		engine.kpc = 0xc700;
		return;
	}
	g_boot_since = -1;

	set_memory_c(0x7f8, 7, 1);
	set_memory16_c(0x42, (7 << 12) | 1, 1);
	set_memory16_c(0x44, 0x0800, 1);
	set_memory16_c(0x46, 0x0000, 1);
	engine.xreg = 0x70;
	engine.kpc = 0x801;
	if(ret) {
		/* No disk. The ROM looking through the slots ($00-$01 point
		 *  here) goes on to 6 and 5; PR#7 goes to 5. */
		engine.kpc = 0xc500;
		if(get_memory_c(0) == 0 && get_memory_c(1) == 0xc7) {
			engine.kpc = 0xfaba;
		}
	}
}
