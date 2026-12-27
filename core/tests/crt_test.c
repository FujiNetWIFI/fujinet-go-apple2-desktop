/*
 * The AppleColor RGB picture (apple2crt.h) on what it is for: GS/OS's desktop,
 * one-dot columns of white and blue, must come out an even light blue, with
 * black and white still black and white and no beats at any size.
 *
 * Copyright (C) 2026 Thomas Cherryhomes
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "apple2crt.h"

static int failures;
#define CHECK(cond, ...) \
    do { if (!(cond)) { printf("FAIL %d: ", __LINE__); printf(__VA_ARGS__); \
                        putchar('\n'); failures++; } } while (0)

static uint32_t frame[APPLE2SESSION_FB_MAX_WIDTH * APPLE2SESSION_FB_MAX_HEIGHT];

static void columns(int w, int h, uint32_t even, uint32_t odd)
{
    int i;
    for (i = 0; i < w * h; i++) frame[i] = i % w & 1 ? odd : even;
}

static double linear(int v)
{
    const double s = v / 255.0;
    return s <= 0.04045 ? s / 12.92 : pow((s + 0.055) / 1.055, 2.4);
}

/* Red's mean light over a rectangle. */
static double mean(const uint32_t *px, int stride, int x0, int y0, int w, int h)
{
    double sum = 0;
    int x, y;
    for (y = y0; y < y0 + h; y++)
        for (x = x0; x < x0 + w; x++) sum += linear(px[y * stride + x] >> 16 & 0xff);
    return sum / w / h;
}

int main(void)
{
    static const int widths[] = { 533, 640, 1000, 1120, 1440, 1707, 1920, 2133,
                                  2300, 2560, 2880 };
    apple2crt *c = apple2crt_new();
    const uint32_t *beam;
    uint32_t *out = malloc((size_t)2880 * 2160 * 4), *copy;
    apple2crt_params p;
    int bw = 0, bh = 0, i, x, lo = 255, hi = 0;
    double stripe;

    CHECK(!apple2crt_beam(c, frame, 600, 400, &bw, &bh), "600 wide is no IIgs frame");

    columns(640, 400, 0xffffff, 0x0000ff);
    beam = apple2crt_beam(c, frame, 640, 400, &bw, &bh);
    CHECK(beam && bw == 1280 && bh == 200, "beam %dx%d", bw, bh);
    if (!beam) return 1;
    for (x = 0; x < bw; x++) {      /* to the very edges */
        const int r = beam[100 * bw + x] >> 16 & 0xff;
        CHECK((beam[100 * bw + x] & 0xff) == 0xff, "blue is steady");
        if (r < lo) lo = r;
        if (r > hi) hi = r;
    }
    stripe = (linear(hi) - linear(lo)) / (linear(hi) + linear(lo));
    x = (int)(255 * (1.055 * pow(mean(beam, bw, 40, 100, 1200, 1), 1 / 2.4) - 0.055) + 0.5);
    printf("desktop #%02x%02xff, red %d..%d, %.1f%% of the stripe left\n",
           x, x, lo, hi, stripe * 100);
    CHECK(x >= 0x98 && x <= 0xa4, "desktop colour");
    CHECK(stripe < 0.12, "stripe left");

    for (i = 0; i < (int)(sizeof widths / sizeof widths[0]); i++) {
        const int w = widths[i], h = w * 3 / 4, n = 16;
        double a = 9, b = 0, whole;
        int k;
        apple2crt_shade(c, out, w, h);
        whole = mean(out, w, w / 8, h / 8, w * 3 / 4, h * 3 / 4);
        /* Beats: patches of some 25 dots by 9 lines against the whole. */
        for (k = 0; k < n * n; k++) {
            const double m = mean(out, w, w / 8 + k % n * w * 3 / 4 / n,
                                  h / 8 + k / n * h * 3 / 4 / n, w / 24, h * 9 / 200);
            if (m < a) a = m;
            if (m > b) b = m;
        }
        apple2crt_get_params(c, w, h, &p);
        printf("%4d wide: gain %.2f mask %.2f mean %.3f patches %+.1f%% %+.1f%%\n", w,
               p.gain, p.mask, whole, (a / whole - 1) * 100, (b / whole - 1) * 100);
        CHECK((b - a) / whole < 0.05, "%d wide beats", w);
    }

    columns(640, 400, 0xffffff, 0xffffff);
    apple2crt_beam(c, frame, 640, 400, &bw, &bh);
    apple2crt_shade(c, out, 1440, 1080);
    for (hi = 0, i = 0; i < 1440 * 1080; i++)
        if ((int)(out[i] & 0xff) > hi) hi = out[i] & 0xff;
    CHECK(hi >= 250, "white peaks at %d", hi);
    columns(640, 400, 0, 0);
    apple2crt_beam(c, frame, 640, 400, &bw, &bh);
    apple2crt_shade(c, out, 1440, 1080);
    for (hi = 0, i = 0; i < 1440 * 1080; i++) if (out[i]) hi = 1;
    CHECK(!hi, "black is black");

    /* One changed line gives what a fresh start gives, at every frame size. */
    for (i = 0; i < 4; i++) {
        static const int size[4][2] = { { 640, 400 }, { 704, 462 }, { 560, 400 }, { 616, 462 } };
        const int w = size[i][0], h = size[i][1];
        apple2crt *fresh = apple2crt_new();
        columns(w, h, 0x334455, 0xeecc00);
        apple2crt_beam(c, frame, w, h, &bw, &bh);
        for (x = 0; x < 2 * w; x++) frame[60 * w + x] = 0xff0000;
        beam = apple2crt_beam(c, frame, w, h, &bw, &bh);
        CHECK(beam && bw == 2 * w && bh == h / 2, "%dx%d", w, h);
        copy = malloc((size_t)bw * bh * 4);
        memcpy(copy, beam, (size_t)bw * bh * 4);
        beam = apple2crt_beam(fresh, frame, w, h, &bw, &bh);
        CHECK(!memcmp(copy, beam, (size_t)bw * bh * 4), "%dx%d kept a stale line", w, h);
        free(copy);
        apple2crt_free(fresh);
    }

    free(out);
    apple2crt_free(c);
    if (!failures) puts("ok");
    return failures != 0;
}
