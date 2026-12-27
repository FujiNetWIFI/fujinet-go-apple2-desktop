/*
 * The AppleColor RGB Monitor's glass (apple2crt.h) drawn by OpenGL into
 * textures GTK can show, whichever renderer GTK itself uses.
 *
 * Copyright (C) 2026 Thomas Cherryhomes
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#pragma once

#include <gtk/gtk.h>

#include "apple2crt.h"

G_BEGIN_DECLS

typedef struct _CrtGl CrtGl;

/* NULL, with a warning, where there is no OpenGL for it. */
CrtGl *crt_gl_new(GdkDisplay *display);
/* Textures already handed out stay good. */
void crt_gl_free(CrtGl *gl);

/* The beam's picture as the monitor shows it, out_w x out_h screen pixels
 * large; NULL if OpenGL failed. beam NULL draws the last one again. */
GdkTexture *crt_gl_draw(CrtGl *gl, const uint32_t *beam, int beam_w, int beam_h,
                        const apple2crt_params *params, int out_w, int out_h);

G_END_DECLS
