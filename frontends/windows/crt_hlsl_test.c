/*
 * display.c's monitor shader against apple2crt_shade(), its reference in C.
 * display.c is included, so that what is tested is what draws the picture.
 * SKIPs (77) without Direct3D 11.
 *
 * Copyright (C) 2026 Thomas Cherryhomes
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "display.c"

static uint32_t frame[640 * 400];

/* The picture at w by h, drawn to a texture and read back; 0 if it was. */
static int shoot(int w, int h, uint32_t *out)
{
    D3D11_TEXTURE2D_DESC td;
    D3D11_MAPPED_SUBRESOURCE m;
    ID3D11Texture2D *target = NULL, *copy = NULL;
    int y, rc = -1;

    memset(&td, 0, sizeof td);
    td.Width = (UINT)w;
    td.Height = (UINT)h;
    td.MipLevels = td.ArraySize = td.SampleDesc.Count = 1;
    td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    td.BindFlags = D3D11_BIND_RENDER_TARGET;
    RELEASE(g_rtv);
    if (SUCCEEDED(ID3D11Device_CreateTexture2D(g_dev, &td, NULL, &target)) &&
        SUCCEEDED(ID3D11Device_CreateRenderTargetView(g_dev, (ID3D11Resource *)target, NULL, &g_rtv))) {
        g_bb_w = w;
        g_bb_h = h;
        d3d_draw(640, 400);
        td.BindFlags = 0;
        td.Usage = D3D11_USAGE_STAGING;
        td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        if (SUCCEEDED(ID3D11Device_CreateTexture2D(g_dev, &td, NULL, &copy))) {
            ID3D11DeviceContext_CopyResource(g_ctx, (ID3D11Resource *)copy, (ID3D11Resource *)target);
            if (SUCCEEDED(ID3D11DeviceContext_Map(g_ctx, (ID3D11Resource *)copy, 0, D3D11_MAP_READ, 0, &m))) {
                for (y = 0; y < h; y++)
                    memcpy(out + (size_t)y * w, (uint8_t *)m.pData + (size_t)y * m.RowPitch, (size_t)w * 4);
                ID3D11DeviceContext_Unmap(g_ctx, (ID3D11Resource *)copy, 0);
                rc = 0;
            }
        }
    }
    RELEASE(copy);
    RELEASE(target);
    return rc;
}

int main(void)
{
    static const int widths[] = { 1000, 1440, 2880 };
    const uint32_t *beam;
    int x, y, i, bad = 0;

    g_hwnd = CreateWindowA("STATIC", "", WS_POPUP, 0, 0, 640, 480, NULL, NULL, NULL, NULL);
    g_width = 640;
    g_height = 480;
    if (!g_hwnd || (d3d_init(0) != 0 && d3d_init(1) != 0)) { puts("SKIP: no Direct3D 11"); return 77; }
    if (!g_crt_ps) { puts("FAIL: the monitor's shader does not compile"); return 1; }

    for (y = 0; y < 400; y++)
        for (x = 0; x < 640; x++)
            frame[y * 640 + x] = y < 200 ? (x & 1 ? 0x0000ff : 0xffffff)
                                         : (((x / 10 * 97 + y / 8 * 41) & 0xfff) * 0x1001u & 0xf0f0f0);
    g_crt = apple2crt_new();
    beam = apple2crt_beam(g_crt, frame, 640, 400, &g_beam_w, &g_beam_h);
    upload(g_beam_tex, beam, g_beam_w, g_beam_h);

    for (i = 0; i < 3; i++) {
        const int w = widths[i], h = w * 3 / 4;
        uint32_t *want = malloc((size_t)w * h * 4), *got = malloc((size_t)w * h * 4);
        apple2crt_params p;
        double sum = 0;
        int worst = 0, k, s;

        if (shoot(w, h, got) != 0) { printf("FAIL: nothing drawn at %d\n", w); return 1; }
        apple2crt_get_params(g_crt, w, h, &p);
        apple2crt_shade(g_crt, want, w, h);
        for (k = 0; k < w * h; k++)
            for (s = 0; s < 24; s += 8) {
                const int d = abs((int)(got[k] >> s & 0xff) - (int)(want[k] >> s & 0xff));
                if (d > worst) worst = d;
                sum += d;
            }
        sum /= 3.0 * w * h;
        printf("%s, %d x %d: worst %d, mean %.3f of 255\n", g_warp ? "WARP" : "hardware", w, h, worst, sum);
        if (worst > 6 || sum > 0.5) bad = 1;
        free(want);
        free(got);
    }
    d3d_release();
    apple2crt_free(g_crt);
    puts(bad ? "FAIL" : "ok");
    return bad;
}
