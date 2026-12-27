/*
 * The captured mouse, shared by the GPU and the software display: the Apple
 * IIgs's, the only machine here that has one.
 *
 * Copyright (C) 2026 Thomas Cherryhomes
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#pragma once

#include <QMouseEvent>
#include <QPointF>
#include <QWidget>
#include <functional>

#include "apple2session.h"

class MouseGrab {
public:
    MouseGrab(apple2session *session, QWidget *over) : m_session(session), m_over(over) {}

    bool captured() const { return m_captured; }
    std::function<void(bool)> changed;   /* the new state */

    void setCaptured(bool on)
    {
        on = on && apple2session_is_iigs(m_session);
        if (on == m_captured)
            return;
        m_captured = on;
        m_haveLast = false;
        if (!on && m_button) {
            m_button = 0;
            apple2session_mouse(m_session, 0, 0, 0);
        }
        if (on) {
            m_over->setCursor(Qt::BlankCursor);
            m_over->setMouseTracking(true);
        } else {
            m_over->unsetCursor();
            m_over->setMouseTracking(false);
        }
        if (changed)
            changed(on);
    }

    /* Movement while captured, as the host pointer's: it stops where the host
     * pointer meets the window's edge. */
    void move(QMouseEvent *e)
    {
        if (!m_captured)
            return;
        QPointF at = e->position();
        if (m_haveLast) {
            const int dx = (int)(at.x() - m_last.x()), dy = (int)(at.y() - m_last.y());
            if (dx || dy)
                apple2session_mouse(m_session, dx, dy, m_button);
            /* less than a step is kept for the next event */
            if (!dx) at.setX(m_last.x());
            if (!dy) at.setY(m_last.y());
        }
        m_last = at;
        m_haveLast = true;
    }

    void press(QMouseEvent *e)
    {
        if (!m_captured) {
            if (e->button() == Qt::LeftButton)
                setCaptured(true);
        } else if (e->button() == Qt::MiddleButton) {
            setCaptured(false);
        } else if (e->button() == Qt::LeftButton) {
            m_button = 1;
            apple2session_mouse(m_session, 0, 0, 1);
        }
    }

    void release(QMouseEvent *e)
    {
        if (!m_button || e->button() != Qt::LeftButton)
            return;
        m_button = 0;
        apple2session_mouse(m_session, 0, 0, 0);
    }

    void leave() { m_haveLast = false; }

private:
    apple2session *m_session;
    QWidget *m_over;
    bool m_captured = false;
    QPointF m_last;
    bool m_haveLast = false;
    int m_button = 0;
};
