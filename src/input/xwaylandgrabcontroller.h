// Copyright (C) 2026 UnionTech Software Technology Co., Ltd.
// SPDX-License-Identifier: Apache-2.0 OR LGPL-3.0-only OR GPL-2.0-only OR GPL-3.0-only

#pragma once

#include <wseat.h>

#include <QHash>
#include <QPointer>

class InputContext;

WAYLIB_SERVER_BEGIN_NAMESPACE
class WXWaylandKeyboardGrabManagerV1;
WAYLIB_SERVER_END_NAMESPACE

WAYLIB_SERVER_USE_NAMESPACE

// Compositor policy for XWayland grabs. Protocol resources remain in waylib;
// the input filter delegates both physical input and frame-generated hover here.
class XWaylandGrabController : public QObject
{
    Q_OBJECT
public:
    XWaylandGrabController(InputContext *context, QObject *parent);

    void setManager(WXWaylandKeyboardGrabManagerV1 *manager);
    void setEnabled(bool enabled);
    bool handleEvent(WSeat *seat, QInputEvent *event);
    bool filterHoverEvent(WSeat *seat, QInputEvent *event) const;

private:
    WSurface *grabSurfaceForInput(WSeat *seat) const;
    void releaseXWaylandGrab(WSeat *seat);
    void updateXWaylandGrab(WSeat *seat);
    void ensureXWaylandGrabFocus(WSeat *seat, WSurface *surface);
    void releaseAll();

    struct SeatState {
        QPointer<WSurface> grabSurface;
        QPointer<WSurface> previousSurface;
        bool redirectedKeyboard = false;
        Qt::MouseButtons pressedButtons = Qt::NoButton;
    };
    SeatState &stateForSeat(WSeat *seat);

    InputContext *const m_context;
    bool m_enabled = false;
    QPointer<WXWaylandKeyboardGrabManagerV1> m_xwaylandGrab;
    QHash<WSeat *, SeatState> m_seatStates;
};
