/*
 * The software display: the fallback for a machine with no usable GPU
 * device (or QT_QUICK_BACKEND=software style setups). A QWidget that scales
 * with QPainter, fed by FrameFeed like the GPU one.
 *
 * Copyright (C) 2026 Thomas Cherryhomes
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#pragma once

#include <QImage>
#include <QWidget>
#include <cstdint>
#include <vector>

#include "DisplayView.h"
#include "FrameFeed.h"
#include "MouseGrab.h"
#include "apple2session.h"

class SoftDisplayWidget : public QWidget, public DisplayView {
    Q_OBJECT
public:
    explicit SoftDisplayWidget(apple2session *session, QWidget *parent = nullptr);
    ~SoftDisplayWidget() override;

    QWidget *widget() override { return this; }
    void setAspectMode(int mode) override;
    void setSmooth(bool smooth) override;
    void setMonitor(bool) override { }      /* too slow without a GPU */
    MouseGrab &mouse() override { return m_mouse; }

protected:
    void paintEvent(QPaintEvent *) override;
    void showEvent(QShowEvent *) override;
    void hideEvent(QHideEvent *) override;
    bool eventFilter(QObject *watched, QEvent *e) override;
    bool event(QEvent *e) override;
    void keyPressEvent(QKeyEvent *event) override;
    void keyReleaseEvent(QKeyEvent *event) override;
    void mouseMoveEvent(QMouseEvent *e) override { m_mouse.move(e); }
    void mousePressEvent(QMouseEvent *e) override { setFocus(); m_mouse.press(e); }
    void mouseReleaseEvent(QMouseEvent *e) override { m_mouse.release(e); }
    void leaveEvent(QEvent *) override { m_mouse.leave(); }
    bool focusNextPrevChild(bool) override { return false; }

private:
    void onFrame();
    void updateActive();

    apple2session *m_session;
    FrameFeed *m_feed;
    MouseGrab m_mouse{ m_session, this };
    std::vector<uint32_t> m_frame;   /* straight from copy_frame, largest geometry */
    uint64_t m_serial = 0;
    int m_fbW = 0;
    int m_fbH = 0;
    int m_aspectMode = AspectTv43;
    bool m_smooth = false;
};
