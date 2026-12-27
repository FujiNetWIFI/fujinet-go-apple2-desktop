/*
 * See crt_gl.h.
 *
 * A context of our own rather than a GtkGLArea: that draws at whole display
 * scales only, and at 150% the resampling after it would beat with the scan
 * lines.
 *
 * Copyright (C) 2026 Thomas Cherryhomes
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "crt_gl.h"

#include <epoxy/gl.h>

/* GTK holds a texture until it has drawn the next, so a few take turns. The
 * pool, like the frame buffers' in display.c, lives until the last comes back. */
#define TARGETS 4

typedef struct {
    CrtGl *gl;
    GLuint tex;
    GLsync sync;
    int w, h;
    gboolean busy;
} Target;

struct _CrtGl {
    int refs;
    GdkGLContext *context;
    GLuint program, vao, fbo, beam;
    GLint u_spot, u_triads;
    int beam_w, beam_h;
    Target target[TARGETS];
};

/* Row 0 of a GdkTexture is its top, so v runs with y. */
static const char k_vertex[] =
    "out vec2 vUv;\n"
    "void main()\n"
    "{\n"
    "    vec2 p = vec2(float(gl_VertexID & 1), float((gl_VertexID >> 1) & 1));\n"
    "    vUv = p;\n"
    "    gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);\n"
    "}\n";

/* apple2crt_shade() in core/src/crt.c has the explanations, and must stay the
 * same as this. The beam's XRGB8888 is uploaded as RGBA bytes, which OpenGL ES
 * takes too, and put in order here. */
static const char k_fragment[] =
    "in vec2 vUv;\n"
    "out vec4 fragColor;\n"
    "uniform vec4 spot;    /* lines, k, gain, mask */\n"
    "uniform vec4 triads;  /* periods across, down */\n"
    "uniform sampler2D tex;\n"
    "vec3 toLinear(vec3 v)\n"
    "{\n"
    "    return mix(v / 12.92, pow((v + 0.055) / 1.055, vec3(2.4)), step(0.04045, v));\n"
    "}\n"
    "vec3 toSrgb(vec3 l)\n"
    "{\n"
    "    return mix(l * 12.92, 1.055 * pow(l, vec3(1.0 / 2.4)) - 0.055, step(0.0031308, l));\n"
    "}\n"
    "void main()\n"
    "{\n"
    "    float line = vUv.y * spot.x;\n"
    "    float first = floor(line - 0.5) - 1.0;\n"
    "    vec3 l = vec3(0.0);\n"
    "    for (int i = 0; i < 4; i++) {\n"
    "        float centre = first + float(i) + 0.5;\n"
    "        float d = centre - line;\n"
    "        l += toLinear(texture(tex, vec2(vUv.x, centre / spot.x)).ORDER) * exp(spot.y * d * d);\n"
    "    }\n"
    "    l *= spot.z;\n"
    "    vec3 a = 6.2831853 * (vUv.x * triads.x + vec3(0.0, 1.0, 2.0) / 3.0);\n"
    "    float b = 6.2831853 * vUv.y * triads.y * 0.8660254;\n"
    "    vec3 m = (cos(a) + 2.0 * cos(a / 2.0) * cos(b)) / 1.5;\n"
    "    vec3 amp = clamp((1.0 - l) / max(2.0 * l, vec3(1e-6)), vec3(0.0), vec3(spot.w));\n"
    "    fragColor = vec4(toSrgb(clamp(l * (1.0 + amp * m), 0.0, 1.0)), 1.0);\n"
    "}\n";

static GLuint compile(GLenum type, gboolean es, const char *body)
{
    const char *src[] = {
        es ? "#version 300 es\nprecision highp float;\n" : "#version 330 core\n",
        G_BYTE_ORDER == G_BIG_ENDIAN ? "#define ORDER gba\n" : "#define ORDER bgr\n",
        body,
    };
    GLuint shader = glCreateShader(type);
    GLint ok = 0;

    glShaderSource(shader, G_N_ELEMENTS(src), src, NULL);
    glCompileShader(shader);
    glGetShaderiv(shader, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[1024] = "";
        glGetShaderInfoLog(shader, sizeof log, NULL, log);
        g_warning("the monitor's shader: %s", log);
        glDeleteShader(shader);
        return 0;
    }
    return shader;
}

static GLuint link_program(gboolean es)
{
    const GLuint vs = compile(GL_VERTEX_SHADER, es, k_vertex);
    const GLuint fs = compile(GL_FRAGMENT_SHADER, es, k_fragment);
    GLuint program = 0;
    GLint ok = 0;

    if (vs && fs) {
        program = glCreateProgram();
        glAttachShader(program, vs);
        glAttachShader(program, fs);
        glLinkProgram(program);
        glGetProgramiv(program, GL_LINK_STATUS, &ok);
        if (!ok) {
            g_warning("the monitor's shader does not link");
            glDeleteProgram(program);
            program = 0;
        }
    }
    if (vs) glDeleteShader(vs);
    if (fs) glDeleteShader(fs);
    return program;
}

/* ES would otherwise want mipmaps. */
static GLuint new_texture(void)
{
    GLuint tex;
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_2D, tex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    return tex;
}

CrtGl *crt_gl_new(GdkDisplay *display)
{
    GError *error = NULL;
    GdkGLContext *context = gdk_display_create_gl_context(display, &error);
    CrtGl *gl;
    int i;

    if (!context || !gdk_gl_context_realize(context, &error)) {
        g_warning("no OpenGL for the monitor's picture; plain pixels instead: %s", error->message);
        g_clear_error(&error);
        g_clear_object(&context);
        return NULL;
    }
    gl = g_new0(CrtGl, 1);
    gl->refs = 1;
    gl->context = context;
    for (i = 0; i < TARGETS; i++) gl->target[i].gl = gl;

    gdk_gl_context_make_current(context);
    gl->program = link_program(gdk_gl_context_get_api(context) == GDK_GL_API_GLES);
    if (gl->program) {
        gl->u_spot = glGetUniformLocation(gl->program, "spot");
        gl->u_triads = glGetUniformLocation(gl->program, "triads");
        glGenVertexArrays(1, &gl->vao);
        glGenFramebuffers(1, &gl->fbo);
        gl->beam = new_texture();
    }
    gdk_gl_context_clear_current();
    if (!gl->program) g_clear_pointer(&gl, crt_gl_free);
    return gl;
}

static void crt_gl_unref(CrtGl *gl)
{
    int i;
    if (--gl->refs) return;
    gdk_gl_context_make_current(gl->context);
    for (i = 0; i < TARGETS; i++) {
        if (gl->target[i].sync) glDeleteSync(gl->target[i].sync);
        if (gl->target[i].tex) glDeleteTextures(1, &gl->target[i].tex);
    }
    if (gl->program) {
        glDeleteTextures(1, &gl->beam);
        glDeleteFramebuffers(1, &gl->fbo);
        glDeleteVertexArrays(1, &gl->vao);
        glDeleteProgram(gl->program);
    }
    gdk_gl_context_clear_current();
    g_object_unref(gl->context);
    g_free(gl);
}

void crt_gl_free(CrtGl *gl)
{
    if (gl) crt_gl_unref(gl);
}

static void target_released(gpointer data)
{
    Target *t = data;
    t->busy = FALSE;
    crt_gl_unref(t->gl);
}

GdkTexture *crt_gl_draw(CrtGl *gl, const uint32_t *beam, int beam_w, int beam_h,
                        const apple2crt_params *params, int out_w, int out_h)
{
    GdkGLTextureBuilder *b;
    GdkTexture *texture;
    Target *t = NULL;
    gboolean complete;
    int i;

    for (i = 0; i < TARGETS && !t; i++)
        if (!gl->target[i].busy) t = &gl->target[i];
    if (!t || out_w < 1 || out_h < 1) return NULL;

    gdk_gl_context_make_current(gl->context);
    glActiveTexture(GL_TEXTURE0);
    if (!t->tex) t->tex = new_texture();
    if (t->w != out_w || t->h != out_h) {
        glBindTexture(GL_TEXTURE_2D, t->tex);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, out_w, out_h, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
        t->w = out_w;
        t->h = out_h;
    }
    glBindTexture(GL_TEXTURE_2D, gl->beam);
    if (beam && (beam_w != gl->beam_w || beam_h != gl->beam_h)) {
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, beam_w, beam_h, 0, GL_RGBA, GL_UNSIGNED_BYTE, beam);
        gl->beam_w = beam_w;
        gl->beam_h = beam_h;
    } else if (beam) {
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, beam_w, beam_h, GL_RGBA, GL_UNSIGNED_BYTE, beam);
    }

    glBindFramebuffer(GL_FRAMEBUFFER, gl->fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, t->tex, 0);
    complete = glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
    if (complete) {
        glViewport(0, 0, out_w, out_h);
        glDisable(GL_BLEND);
        glUseProgram(gl->program);
        glUniform4f(gl->u_spot, params->lines, params->k, params->gain, params->mask);
        glUniform4f(gl->u_triads, params->mask_x, params->mask_y, 0, 0);
        glBindVertexArray(gl->vao);
        glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
        if (t->sync) glDeleteSync(t->sync);
        t->sync = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
        glFlush();
    }
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    gdk_gl_context_clear_current();
    if (!complete) return NULL;

    t->busy = TRUE;
    gl->refs++;
    b = gdk_gl_texture_builder_new();
    gdk_gl_texture_builder_set_context(b, gl->context);
    gdk_gl_texture_builder_set_id(b, t->tex);
    gdk_gl_texture_builder_set_width(b, out_w);
    gdk_gl_texture_builder_set_height(b, out_h);
    gdk_gl_texture_builder_set_sync(b, t->sync);
    texture = gdk_gl_texture_builder_build(b, target_released, t);
    g_object_unref(b);
    return texture;
}
