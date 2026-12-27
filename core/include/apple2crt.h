/*
 * The picture of an AppleColor RGB Monitor (A2M6014), the Apple IIgs's.
 *
 * GS/OS makes most of its 640-mode colours from one-dot columns of two others
 * and leaves the mixing to the monitor. Two stages do that:
 *
 *   apple2crt_beam()    the signal: the video amplifier's bandwidth, the tube's
 *                       gamma and the width of the beam's spot. Its picture has
 *                       two samples to a dot and one row to a scan line.
 *   the shader          the glass: the height of the spot and the dot triads.
 *                       Each frontend has it in its own language;
 *                       apple2crt_shade() is the reference they must match.
 *
 * Copyright (C) 2026 Thomas Cherryhomes
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#ifndef APPLE2CRT_H
#define APPLE2CRT_H

#include <stdint.h>

#include "apple2session.h"

#ifdef __cplusplus
extern "C" {
#endif

#define APPLE2CRT_MAX_WIDTH  (APPLE2SESSION_FB_MAX_WIDTH * 2)
#define APPLE2CRT_MAX_LINES  (APPLE2SESSION_FB_MAX_HEIGHT / 2)

typedef struct apple2crt apple2crt;

apple2crt *apple2crt_new(void);
void       apple2crt_free(apple2crt *c);

/* The spot's diameter at half brightness, in millimetres. */
void       apple2crt_set_spot(apple2crt *c, float mm);

/* Turns a IIgs frame (XRGB8888, every line twice) into the beam's picture:
 * XRGB8888, sRGB, 2w x h/2, tightly packed, valid until the next call. Only
 * lines that differ from the last frame's are worked out again. NULL for a
 * frame that is not a IIgs's size. */
const uint32_t *apple2crt_beam(apple2crt *c, const uint32_t *frame, int w, int h,
                               int *beam_w, int *beam_h);

/* What the shader needs for the last beam picture, drawn out_w x out_h screen
 * pixels large. Laid out as two vec4s. */
typedef struct {
    float lines;        /* rows in the beam picture */
    float k;            /* -1 / (2 sigma^2) of the spot's height, in lines */
    float gain;         /* what makes full white peak at 1 */
    float mask;         /* strength of the dot triads, 0 where too small to draw */
    float mask_x;       /* the picture's size in periods of the triads: across, */
    float mask_y;       /* and down */
    float pad[2];
} apple2crt_params;

void apple2crt_get_params(const apple2crt *c, int out_w, int out_h,
                          apple2crt_params *p);

/* The shader, in C: the whole picture at out_w x out_h. */
void apple2crt_shade(const apple2crt *c, uint32_t *out, int out_w, int out_h);

#ifdef __cplusplus
}
#endif
#endif
