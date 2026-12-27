/*
 * The IIgs core's way to FujiNet: AppleWin's SmartPort-over-SLIP listener,
 * which is a process-wide singleton both cores share. C callable.
 *
 * Copyright (C) 2026 Thomas Cherryhomes
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#ifndef IIGS_SLIP_H
#define IIGS_SLIP_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum {
    IIGS_SP_STATUS = 0, IIGS_SP_READBLOCK = 1, IIGS_SP_WRITEBLOCK = 2,
    IIGS_SP_FORMAT = 3, IIGS_SP_CONTROL = 4, IIGS_SP_INIT = 5,
    IIGS_SP_OPEN = 6, IIGS_SP_CLOSE = 7, IIGS_SP_READ = 8, IIGS_SP_WRITE = 9
};

#define IIGS_SLIP_NO_DEVICE (-1)
#define IIGS_SLIP_NO_REPLY  (-2)

/* Binds the listener and starts it (restarting one that already runs). */
void iigs_slip_start(const char *host, int port);
void iigs_slip_stop(void);
int  iigs_slip_device_count(void);

/* One SmartPort call to `unit` (1-based, as the guest numbers them). `hdr` is
 * the five parameter bytes that follow the unit and buffer pointer. Returns the
 * device's status byte with the reply data in out/outlen, or a negative
 * IIGS_SLIP_ code. Blocks until the reply comes or the listener times out. */
int iigs_slip_call(int unit, int cmd, int param_count, const uint8_t hdr[5],
                   const uint8_t *payload, int payload_len,
                   uint8_t *out, int out_max, int *out_len);

#ifdef __cplusplus
}
#endif
#endif
