/*
 * crt.frag on a real graphics device against apple2crt_shade(), its reference
 * in C. SKIPs (77) where there is no device.
 *
 *   crt_shader_test IN.png OUT.png WIDTH HEIGHT [SPOT_MM]
 * draws a IIgs frame with the shader instead.
 *
 * Copyright (C) 2026 Thomas Cherryhomes
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include <QFile>
#include <QGuiApplication>
#include <QImage>
#include <QOffscreenSurface>
#include <QVector4D>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <rhi/qrhi.h>

#include "apple2crt.h"

static QShader shader(const char *path)
{
    QFile f(QString::fromLatin1(path));
    return f.open(QIODevice::ReadOnly) ? QShader::fromSerialized(f.readAll()) : QShader();
}

static QImage draw(QRhi *rhi, const apple2crt *c, const uint32_t *beam, int bw, int bh, QSize size)
{
    std::unique_ptr<QRhiTexture> target(rhi->newTexture(
        QRhiTexture::RGBA8, size, 1, QRhiTexture::RenderTarget | QRhiTexture::UsedAsTransferSource));
    std::unique_ptr<QRhiTexture> tex(rhi->newTexture(QRhiTexture::BGRA8, QSize(bw, bh)));
    std::unique_ptr<QRhiSampler> smp(rhi->newSampler(QRhiSampler::Linear, QRhiSampler::Linear,
        QRhiSampler::None, QRhiSampler::ClampToEdge, QRhiSampler::ClampToEdge));
    std::unique_ptr<QRhiBuffer> ubuf(rhi->newBuffer(QRhiBuffer::Dynamic, QRhiBuffer::UniformBuffer, 48));
    if (!target->create() || !tex->create() || !smp->create() || !ubuf->create())
        return {};
    std::unique_ptr<QRhiTextureRenderTarget> rt(rhi->newTextureRenderTarget({ { target.get() } }));
    std::unique_ptr<QRhiRenderPassDescriptor> rp(rt->newCompatibleRenderPassDescriptor());
    rt->setRenderPassDescriptor(rp.get());
    std::unique_ptr<QRhiShaderResourceBindings> srb(rhi->newShaderResourceBindings());
    srb->setBindings({
        QRhiShaderResourceBinding::uniformBuffer(0, QRhiShaderResourceBinding::VertexStage |
                                                        QRhiShaderResourceBinding::FragmentStage, ubuf.get()),
        QRhiShaderResourceBinding::sampledTexture(1, QRhiShaderResourceBinding::FragmentStage, tex.get(), smp.get()),
    });
    std::unique_ptr<QRhiGraphicsPipeline> pipe(rhi->newGraphicsPipeline());
    pipe->setTopology(QRhiGraphicsPipeline::TriangleStrip);
    pipe->setShaderStages({ { QRhiShaderStage::Vertex, shader(":/shaders/display.vert.qsb") },
                            { QRhiShaderStage::Fragment, shader(":/shaders/crt.frag.qsb") } });
    pipe->setVertexInputLayout({});
    pipe->setShaderResourceBindings(srb.get());
    pipe->setRenderPassDescriptor(rp.get());
    if (!rt->create() || !srb->create() || !pipe->create())
        return {};

    QRhiResourceUpdateBatch *u = rhi->nextResourceUpdateBatch();
    QRhiTextureSubresourceUploadDescription sub(beam, quint32(bw * bh * 4));
    sub.setDataStride(quint32(bw * 4));
    u->uploadTexture(tex.get(), QRhiTextureUploadDescription({ QRhiTextureUploadEntry(0, 0, sub) }));
    const QVector4D tl = rhi->clipSpaceCorrMatrix() * QVector4D(-1, 1, 0, 1);
    const QVector4D br = rhi->clipSpaceCorrMatrix() * QVector4D(1, -1, 0, 1);
    const float rect[4] = { tl.x(), tl.y(), br.x(), br.y() };
    apple2crt_params p;
    apple2crt_get_params(c, size.width(), size.height(), &p);
    u->updateDynamicBuffer(ubuf.get(), 0, sizeof rect, rect);
    u->updateDynamicBuffer(ubuf.get(), sizeof rect, sizeof p, &p);

    QRhiCommandBuffer *cb = nullptr;
    QRhiReadbackResult result;
    if (rhi->beginOffscreenFrame(&cb) != QRhi::FrameOpSuccess)
        return {};
    cb->beginPass(rt.get(), Qt::black, { 1.0f, 0 }, u);
    cb->setGraphicsPipeline(pipe.get());
    cb->setViewport(QRhiViewport(0, 0, float(size.width()), float(size.height())));
    cb->setShaderResources(srb.get());
    cb->draw(4);
    u = rhi->nextResourceUpdateBatch();
    u->readBackTexture({ target.get() }, &result);
    cb->endPass(u);
    rhi->endOffscreenFrame();
    const QImage img(reinterpret_cast<const uchar *>(result.data.constData()), size.width(),
                     size.height(), size.width() * 4, QImage::Format_RGBX8888);
    return (rhi->isYUpInFramebuffer() ? img.flipped() : img).convertToFormat(QImage::Format_RGB32);
}

int main(int argc, char **argv)
{
    QGuiApplication app(argc, argv);
    std::unique_ptr<QOffscreenSurface> surface(QRhiGles2InitParams::newFallbackSurface());
    QRhiGles2InitParams params;
    params.fallbackSurface = surface.get();
    std::unique_ptr<QRhi> rhi(QRhi::create(QRhi::OpenGLES2, &params));
    if (!rhi) {
        puts("SKIP: no OpenGL");
        return 77;
    }
    printf("%s\n", rhi->driverInfo().deviceName.constData());

    std::unique_ptr<apple2crt, decltype(&apple2crt_free)> c(apple2crt_new(), apple2crt_free);
    int bw = 0, bh = 0;
    if (argc >= 5) {
        const QImage in = QImage(QString::fromLocal8Bit(argv[1])).convertToFormat(QImage::Format_RGB32);
        if (argc > 5)
            apple2crt_set_spot(c.get(), float(atof(argv[5])));
        const uint32_t *beam = apple2crt_beam(c.get(), reinterpret_cast<const uint32_t *>(in.constBits()),
                                              in.width(), in.height(), &bw, &bh);
        return !beam || !draw(rhi.get(), c.get(), beam, bw, bh, QSize(atoi(argv[3]), atoi(argv[4])))
                             .save(QString::fromLocal8Bit(argv[2]));
    }

    /* the desktop's columns, and blocks of every colour */
    std::vector<uint32_t> frame(640 * 400);
    for (int y = 0; y < 400; y++)
        for (int x = 0; x < 640; x++)
            frame[y * 640 + x] = y < 200 ? (x & 1 ? 0x0000ff : 0xffffff)
                                         : uint32_t((x / 10 * 97 + y / 8 * 41) & 0xfff) * 0x1001 & 0xf0f0f0;
    const uint32_t *beam = apple2crt_beam(c.get(), frame.data(), 640, 400, &bw, &bh);
    int bad = 0;
    for (const QSize size : { QSize(1000, 750), QSize(1440, 1080), QSize(2880, 2160) }) {
        std::vector<uint32_t> want(size_t(size.width()) * size.height());
        const QImage got = draw(rhi.get(), c.get(), beam, bw, bh, size);
        if (got.isNull()) {
            printf("FAIL: nothing drawn at %d\n", size.width());
            return 1;
        }
        apple2crt_shade(c.get(), want.data(), size.width(), size.height());
        int worst = 0;
        double sum = 0;
        for (int y = 0; y < size.height(); y++) {
            const auto *row = reinterpret_cast<const uint32_t *>(got.constScanLine(y));
            for (int x = 0; x < size.width(); x++)
                for (int s = 0; s < 24; s += 8) {
                    const int d = abs(int(row[x] >> s & 0xff) - int(want[size_t(y) * size.width() + x] >> s & 0xff));
                    worst = qMax(worst, d);
                    sum += d;
                }
        }
        sum /= 3.0 * size.width() * size.height();
        printf("%d x %d: worst %d, mean %.3f of 255\n", size.width(), size.height(), worst, sum);
        if (worst > 6 || sum > 0.5)
            bad = 1;
    }
    puts(bad ? "FAIL" : "ok");
    return bad;
}
