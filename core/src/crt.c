/*
 * See apple2crt.h.
 *
 * From Apple's data sheet (A9F0005/A, April 1989): a 200 x 150 mm picture, dots
 * in 0.37 mm triads, video 1.5 dB down at 6.5 MHz and under 3 dB at 8 MHz. Not
 * published, so chosen by eye: the size of the spot and the gamma.
 *
 * Copyright (C) 2026 Thomas Cherryhomes
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "apple2crt.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#define PICTURE_MM   200.0      /* 640 dots, or a //e mode's 560 */
#define LINE_MM      0.75
#define TRIAD_MM     0.37
#define SPOT_MM      0.55f
#define GAMMA        2.4
#define FWHM         2.35482    /* of a Gaussian, in sigmas */
/* The low-pass as a Gaussian in time: 1.5 dB down at 6.5 MHz, 2.3 dB at 8. */
#define VIDEO_SIGMA_US 0.01439
#define CLOCK_560_MHZ  14.31818 /* the 640 dots take the same time */

#define MASK_STRENGTH 0.25f

#define SUB          2          /* samples to a dot */
#define MAX_RADIUS   8
#define FINE         8          /* steps to a sample, for its mean light */
#define SRGB_STEPS   16384

struct apple2crt {
    float spot;
    int w, h;                   /* the last frame's, 0 for none */
    float kernel[2 * MAX_RADIUS + 1];
    int radius;
    /* A dot's samples, from its level and its neighbours' (4 bits each, all a
     * IIgs has): left << 8 | dot << 4 | right. */
    float light[4096][SUB];
    uint8_t srgb[SRGB_STEPS + 1];
    uint32_t seen[APPLE2CRT_MAX_LINES][APPLE2SESSION_FB_MAX_WIDTH];
    uint32_t beam[APPLE2CRT_MAX_WIDTH * APPLE2CRT_MAX_LINES];
    float row[APPLE2CRT_MAX_WIDTH + 2 * MAX_RADIUS];
};

static double to_srgb(double l)
{
    if (l <= 0) return 0;
    if (l >= 1) return 1;
    return l <= 0.0031308 ? 12.92 * l : 1.055 * pow(l, 1 / 2.4) - 0.055;
}

static float from_srgb(float v)
{
    return v <= 0.04045f ? v / 12.92f : powf((v + 0.055f) / 1.055f, 2.4f);
}

apple2crt *apple2crt_new(void)
{
    apple2crt *c = calloc(1, sizeof *c);
    int i;
    if (!c) return NULL;
    c->spot = SPOT_MM;
    for (i = 0; i <= SRGB_STEPS; i++)
        c->srgb[i] = (uint8_t)(to_srgb((double)i / SRGB_STEPS) * 255 + 0.5);
    return c;
}

void apple2crt_free(apple2crt *c) { free(c); }

void apple2crt_set_spot(apple2crt *c, float mm)
{
    c->spot = mm;
    c->w = c->h = 0;
}

static int dots_across(int w)
{
    return w == 640 || w == 704 ? 640 : w == 560 || w == 616 ? 560 : 0;
}

static double gauss_cdf(double x) { return 0.5 * (1 + erf(x / sqrt(2.0))); }

static void set_geometry(apple2crt *c, int w, int h)
{
    const int dots = dots_across(w);
    const double video = VIDEO_SIGMA_US * CLOCK_560_MHZ * dots / 560.0;
    const double spot = c->spot / FWHM / (PICTURE_MM / dots) * SUB;
    double sum = 0;
    int i, k;

    memset(c->light, 0, sizeof c->light);
    for (i = 0; i < SUB * FINE; i++) {
        const double x = (i + 0.5) / (SUB * FINE);      /* inside the dot */
        const double left = gauss_cdf(-x / video);
        const double right = 1 - gauss_cdf((1 - x) / video);
        for (k = 0; k < 4096; k++) {
            const double v = (k >> 8) * left + (k >> 4 & 15) * (1 - left - right) +
                             (k & 15) * right;
            c->light[k][i / FINE] += (float)(pow(v / 15, GAMMA) / FINE);
        }
    }
    c->radius = (int)ceil(3 * spot);
    if (c->radius > MAX_RADIUS) c->radius = MAX_RADIUS;
    for (sum = 0, i = 0; i <= 2 * c->radius; i++) {
        const double d = (i - c->radius) / spot;
        c->kernel[i] = (float)exp(-0.5 * d * d);
        sum += c->kernel[i];
    }
    for (i = 0; i <= 2 * c->radius; i++) c->kernel[i] /= (float)sum;
    c->w = w;
    c->h = h;
}

/* Past either end the line is mirrored, so columns go on as columns. */
static void beam_line(apple2crt *c, const uint32_t *dots, uint32_t *out)
{
    const int w = c->w, n = w * SUB, r = c->radius;
    float sum[APPLE2CRT_MAX_WIDTH];
    int ch, i, s, k;

    memset(out, 0, (size_t)n * sizeof *out);
    for (ch = 0; ch < 3; ch++) {
        const int shift = 16 - 8 * ch;
        float *const light = c->row + r;
        for (i = 0; i < w; i++) {
            const unsigned a = dots[i ? i - 1 : 1] >> shift & 0xf0;
            const unsigned b = dots[i] >> shift & 0xf0;
            const unsigned d = dots[i < w - 1 ? i + 1 : w - 2] >> shift & 0xf0;
            const float *l = c->light[a << 4 | b | d >> 4];
            for (s = 0; s < SUB; s++) light[i * SUB + s] = l[s];
        }
        for (i = 0; i < r; i++) {
            light[-1 - i] = light[SUB + i];
            light[n + i] = light[n - 1 - SUB - i];
        }
        memset(sum, 0, sizeof sum);
        for (k = 0; k <= 2 * r; k++) {
            const float *p = light + k - r;
            const float f = c->kernel[k];
            for (i = 0; i < n; i++) sum[i] += p[i] * f;
        }
        for (i = 0; i < n; i++)
            out[i] |= (uint32_t)c->srgb[(int)(sum[i] * SRGB_STEPS + 0.5f)] << shift;
    }
}

const uint32_t *apple2crt_beam(apple2crt *c, const uint32_t *frame, int w, int h,
                               int *beam_w, int *beam_h)
{
    uint32_t mixed[APPLE2SESSION_FB_MAX_WIDTH];
    const size_t bytes = (size_t)w * sizeof *frame;
    int y, i, all;

    if (!dots_across(w) || (h != 400 && h != APPLE2SESSION_FB_MAX_HEIGHT)) return NULL;
    all = w != c->w || h != c->h;
    if (all) set_geometry(c, w, h);
    for (y = 0; y < h / 2; y++) {
        const uint32_t *line = frame + 2 * y * w;
        if (memcmp(line, line + w, bytes) != 0) {   /* interlaced: both fields */
            for (i = 0; i < w; i++)
                mixed[i] = (line[i] >> 1 & 0x7f7f7f) + (line[w + i] >> 1 & 0x7f7f7f) +
                           (line[i] & line[w + i] & 0x010101);
            line = mixed;
        }
        if (!all && memcmp(line, c->seen[y], bytes) == 0) continue;
        memcpy(c->seen[y], line, bytes);
        beam_line(c, line, c->beam + y * w * 2);
    }
    *beam_w = w * 2;
    *beam_h = h / 2;
    return c->beam;
}

/* ---- the glass ----------------------------------------------------------- */

void apple2crt_get_params(const apple2crt *c, int out_w, int out_h,
                          apple2crt_params *p)
{
    const double period = TRIAD_MM * 0.8660254; /* between rows of like dots */
    const int lines = c->h / 2;
    double wide, sigma2, peak = 0, px, t;
    int i;

    memset(p, 0, sizeof *p);
    if (!c->w || out_w < 1 || out_h < 1) return;
    wide = PICTURE_MM * c->w / dots_across(c->w);
    /* The spot, and the height of a screen pixel, which averages over it. */
    sigma2 = c->spot / FWHM / LINE_MM;
    px = (double)lines / out_h;
    sigma2 = sigma2 * sigma2 + px * px / 12;
    for (i = -4; i <= 4; i++) peak += exp(-0.5 * i * i / sigma2);
    p->lines = (float)lines;
    p->k = (float)(-0.5 / sigma2);
    p->gain = (float)(1 / peak);
    /* Triads need about four screen pixels each, or they beat with them. */
    t = (out_w * period / wide - 3.2) / (4.2 - 3.2);
    p->mask = MASK_STRENGTH * (float)(t < 0 ? 0 : t > 1 ? 1 : t);
    p->mask_x = (float)(wide / period);
    p->mask_y = (float)(lines * LINE_MM / period);
}

void apple2crt_shade(const apple2crt *c, uint32_t *out, int out_w, int out_h)
{
    const int bw = c->w * 2, lines = c->h / 2;
    apple2crt_params p;
    int x, y, ch, i;

    apple2crt_get_params(c, out_w, out_h, &p);
    for (y = 0; y < out_h; y++) {
        const float v = (y + 0.5f) / out_h, line = v * lines;
        const float first = floorf(line - 0.5f) - 1;
        for (x = 0; x < out_w; x++) {
            const float u = (x + 0.5f) / out_w;
            float bx = u * bw - 0.5f, frac;
            int x0, x1;
            uint32_t px = 0;
            if (bx < 0) bx = 0;
            if (bx > bw - 1) bx = (float)(bw - 1);
            x0 = (int)bx;
            x1 = x0 < bw - 1 ? x0 + 1 : x0;
            frac = bx - x0;
            for (ch = 0; ch < 3; ch++) {
                const int shift = 16 - 8 * ch;
                float l = 0, m, amp, a, b;
                for (i = 0; i < 4; i++) {
                    const float row = first + i, d = row + 0.5f - line;
                    const int yy = row < 0 ? 0 : row > lines - 1 ? lines - 1 : (int)row;
                    const uint32_t *q = c->beam + yy * bw;
                    const float s = ((q[x0] >> shift & 0xff) * (1 - frac) +
                                     (q[x1] >> shift & 0xff) * frac) / 255.0f;
                    l += from_srgb(s) * expf(p.k * d * d);
                }
                l *= p.gain;
                /* Like dots make a triangular lattice; so do these three waves,
                 * whose mean is 0. Near full brightness they shrink to fit. */
                a = 6.2831853f * (u * p.mask_x + ch / 3.0f);
                b = 6.2831853f * v * p.mask_y * 0.8660254f;
                m = (cosf(a) + 2 * cosf(a / 2) * cosf(b)) / 1.5f;
                amp = l > 0 ? (1 - l) / (2 * l) : 0;
                if (amp > p.mask) amp = p.mask;
                if (amp < 0) amp = 0;
                l *= 1 + amp * m;
                px |= (uint32_t)(to_srgb(l) * 255 + 0.5) << shift;
            }
            out[y * out_w + x] = px;
        }
    }
}
