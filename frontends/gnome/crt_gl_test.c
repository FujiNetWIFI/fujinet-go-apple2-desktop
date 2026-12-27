/*
 * crt_gl.c's shader against apple2crt_shade(), its reference in C, at three
 * sizes and from more pictures than it has textures. SKIPs (77) without a
 * display or OpenGL.
 *
 * Copyright (C) 2026 Thomas Cherryhomes
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include <stdio.h>
#include <stdlib.h>

#include "crt_gl.h"

int main(void)
{
    static const int widths[] = { 1000, 1440, 2880 };
    static uint32_t frame[640 * 400];
    apple2crt *crt = apple2crt_new();
    const uint32_t *beam;
    GdkTexture *kept = NULL;
    CrtGl *gl;
    int bw, bh, x, y, i, bad = 0;

    if (!gtk_init_check()) { puts("SKIP: no display"); return 77; }
    gl = crt_gl_new(gdk_display_get_default());
    if (!gl) { puts("SKIP: no OpenGL"); return 77; }

    for (y = 0; y < 400; y++)
        for (x = 0; x < 640; x++)
            frame[y * 640 + x] = y < 200 ? (x & 1 ? 0x0000ff : 0xffffff)
                                         : (((x / 10 * 97 + y / 8 * 41) & 0xfff) * 0x1001u & 0xf0f0f0);
    beam = apple2crt_beam(crt, frame, 640, 400, &bw, &bh);

    for (i = 0; i < 9; i++) {
        const int w = widths[i % 3], h = w * 3 / 4;
        uint32_t *want = malloc((size_t)w * h * 4), *got = malloc((size_t)w * h * 4);
        apple2crt_params p;
        GdkTexture *t;
        double sum = 0;
        int worst = 0, k, s;

        apple2crt_get_params(crt, w, h, &p);
        t = crt_gl_draw(gl, i ? NULL : beam, bw, bh, &p, w, h);
        if (!t) { printf("FAIL: nothing drawn at %d\n", w); return 1; }
        gdk_texture_download(t, (guchar *)got, (gsize)w * 4);   /* 0xAARRGGBB */
        apple2crt_shade(crt, want, w, h);
        for (k = 0; k < w * h; k++) {
            if (got[k] >> 24 != 0xff) worst = 255;
            for (s = 0; s < 24; s += 8) {
                const int d = abs((int)(got[k] >> s & 0xff) - (int)(want[k] >> s & 0xff));
                if (d > worst) worst = d;
                sum += d;
            }
        }
        sum /= 3.0 * w * h;
        if (i < 3) printf("%d x %d: worst %d, mean %.3f of 255\n", w, h, worst, sum);
        if (worst > 6 || sum > 0.5) bad = 1;
        g_clear_object(&kept);
        kept = t;               /* as GTK does: the last goes when the next is in */
        free(want);
        free(got);
    }
    crt_gl_free(gl);
    g_clear_object(&kept);      /* outlives the drawer */
    apple2crt_free(crt);
    puts(bad ? "FAIL" : "ok");
    return bad;
}
