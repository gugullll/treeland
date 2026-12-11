// Copyright (C) 2026 UnionTech Software Technology Co., Ltd.
// SPDX-License-Identifier: Apache-2.0 OR LGPL-3.0-only OR GPL-2.0-only OR GPL-3.0-only

#include "xwaylandgrabcontroller.h"
#include "inputcontext.h"
#include "surface/seatsurfacemanager.h"
#include "surface/surfacewrapper.h"

#include <wcursor.h>
#include <wsurfaceitem.h>
#include <wxwaylandkeyboardgrabmanagerv1.h>
#include <wlr_all.h>

#include <QMouseEvent>

XWaylandGrabController::XWaylandGrabController(InputContext *context, QObject *parent)
    : QObject(parent)
    , m_context(context)
{}

void XWaylandGrabController::releaseAll()
{
    for (auto *seat : m_seatStates.keys())
        releaseXWaylandGrab(seat);
}

void XWaylandGrabController::setEnabled(bool enabled)
{
    if (m_enabled == enabled)
        return;
    m_enabled = enabled;
    if (!enabled) {
        releaseAll();
        for (auto &state : m_seatStates)
            state.pressedButtons = Qt::NoButton;
        return;
    }
    // A client may already have requested a grab while the channel was inactive.
    auto *primary = m_context->primarySeat();
    if (primary)
        updateXWaylandGrab(primary);
    for (auto *seat : m_seatStates.keys()) {
        if (seat != primary)
            updateXWaylandGrab(seat);
    }
}

void XWaylandGrabController::setManager(WXWaylandKeyboardGrabManagerV1 *manager)
{
    if (m_xwaylandGrab == manager)
        return;
    if (m_xwaylandGrab)
        disconnect(m_xwaylandGrab, nullptr, this, nullptr);
    releaseAll();
    m_xwaylandGrab = manager;
    if (manager)
        connect(manager, &WXWaylandKeyboardGrabManagerV1::grabChanged,
                this, &XWaylandGrabController::updateXWaylandGrab);
}

XWaylandGrabController::SeatState &XWaylandGrabController::stateForSeat(WSeat *seat)
{
    auto it = m_seatStates.find(seat);
    if (it == m_seatStates.end()) {
        it = m_seatStates.insert(seat, {});
        connect(seat, &QObject::destroyed, this, [this, seat] {
            m_seatStates.remove(seat);
        });
    }
    return *it;
}

void XWaylandGrabController::ensureXWaylandGrabFocus(WSeat *seat, WSurface *surface)
{
    auto &state = stateForSeat(seat);
    state.grabSurface = surface;
    if (!state.redirectedKeyboard) {
        state.previousSurface = seat->keyboardFocusSurface();
        state.redirectedKeyboard = true;
    }
    seat->setKeyboardFocusSurface(surface);
}

WSurface *XWaylandGrabController::grabSurfaceForInput(WSeat *seat) const
{
    if (!m_enabled || !m_context->available() || !m_context->ownsSeat(seat) || !seat->handle())
        return nullptr;
    auto *surface = m_xwaylandGrab ? m_xwaylandGrab->grabSurface(seat) : nullptr;
    auto *wrapper = surface ? m_context->surface(surface) : nullptr;
    auto *container = m_context->seatContainer(seat);
    if (!wrapper || !wrapper->isVisible() || !m_context->normal()
        || m_context->isSelecting() || seat->handle()->drag
        || wlr_seat_pointer_has_grab(seat->handle())
        || wlr_seat_keyboard_has_grab(seat->handle())
        || (container && container->moveResizeState().surface))
        return nullptr;
    return surface;
}

void XWaylandGrabController::updateXWaylandGrab(WSeat *seat)
{
    releaseXWaylandGrab(seat);
    if (!seat->handle() || !m_context->ownsSeat(seat))
        return;
    // Remember owned seats even while disabled so activation can resynchronize
    // grabs requested by clients in an inactive session.
    stateForSeat(seat);
    if (auto *surface = grabSurfaceForInput(seat))
        ensureXWaylandGrabFocus(seat, surface);
}

void XWaylandGrabController::releaseXWaylandGrab(WSeat *seat)
{
    auto it = m_seatStates.find(seat);
    if (it == m_seatStates.end())
        return;
    if (!it->redirectedKeyboard)
        return;
    const auto state = *it;
    it->grabSurface.clear();
    it->previousSurface.clear();
    it->redirectedKeyboard = false;
    if (!seat->handle())
        return;
    if (seat->pointerFocusSurface() == state.grabSurface && !wlr_seat_pointer_has_grab(seat->handle()))
        seat->clearPointerFocus();
    if (state.redirectedKeyboard && seat->keyboardFocusSurface() == state.grabSurface
        && m_context->normal())
        seat->setKeyboardFocusSurface(state.previousSurface && state.previousSurface->mapped()
                                          ? state.previousSurface.data() : nullptr);
}

bool XWaylandGrabController::handleEvent(WSeat *seat, QInputEvent *event)
{
    if (!m_enabled || !m_context->available() || !m_context->ownsSeat(seat) || !seat->handle())
        return false;
    auto *surface = grabSurfaceForInput(seat);
    auto *container = m_context->seatContainer(seat);
    if (!surface) {
        releaseXWaylandGrab(seat);
        // The press closed the grab window. Balance wlroots' button state without
        // delivering its release to a newly focused, unrelated client.
        if (event->type() == QEvent::MouseButtonRelease) {
            const auto button = static_cast<QMouseEvent *>(event)->button();
            auto it = m_seatStates.find(seat);
            if (it != m_seatStates.end() && it->pressedButtons.testFlag(button)) {
                it->pressedButtons.setFlag(button, false);
                if (wlr_seat_pointer_has_grab(seat->handle()) || seat->handle()->drag)
                    return false;
                seat->clearPointerFocus();
                WSeat::sendEvent(nullptr, nullptr, nullptr, event);
                return true;
            }
        }
        return false;
    }

    switch (event->type()) {
    case QEvent::MouseMove:
    case QEvent::MouseButtonPress:
    case QEvent::MouseButtonRelease:
    case QEvent::Wheel:
        break;
    case QEvent::KeyPress:
    case QEvent::KeyRelease: {
        if (event->type() == QEvent::KeyRelease && container)
            container->setMetaKeyPressed(false);
        ensureXWaylandGrabFocus(seat, surface);
        return WSeat::sendEvent(nullptr, nullptr, nullptr, event);
    }
    default:
        return false;
    }
    if (event->type() != QEvent::Wheel
        && static_cast<QMouseEvent *>(event)->source() != Qt::MouseEventNotSynthesized)
        return false;
    auto *wrapper = m_context->surface(surface);
    auto *item = wrapper->surfaceItem();
    auto *content = item ? item->contentItem() : nullptr;
    if (!content)
        return false;
    ensureXWaylandGrabFocus(seat, surface);
    if (seat->cursor())
        seat->cursor()->setVisible(true);
    const auto position = static_cast<QSinglePointEvent *>(event)->position();
    const auto local = content->mapFromScene(position);
    if (!seat->redirectPointerEvent(surface, local, event))
        return false;
    if (event->type() == QEvent::MouseButtonPress)
        m_seatStates[seat].pressedButtons.setFlag(static_cast<QMouseEvent *>(event)->button());
    else if (event->type() == QEvent::MouseButtonRelease)
        m_seatStates[seat].pressedButtons.setFlag(static_cast<QMouseEvent *>(event)->button(), false);
    return true;
}

bool XWaylandGrabController::filterHoverEvent(WSeat *seat, QInputEvent *event) const
{
    if (event->type() != QEvent::HoverEnter && event->type() != QEvent::HoverMove
        && event->type() != QEvent::HoverLeave)
        return false;
    const auto it = m_seatStates.constFind(seat);
    // QtQuick also synthesizes hover during polishItems(), independently of
    // beforeDisposeEvent(). Explicit grab routing has no Qt event-item owner;
    // letting these events through would steal focus or violate WSeat's owner
    // invariant on the next frame. The real pointer event was already routed.
    return it != m_seatStates.cend() && it->grabSurface
        && it->grabSurface == grabSurfaceForInput(seat);
}
