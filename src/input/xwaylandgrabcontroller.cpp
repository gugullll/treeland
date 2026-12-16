// Copyright (C) 2026 UnionTech Software Technology Co., Ltd.
// SPDX-License-Identifier: Apache-2.0 OR LGPL-3.0-only OR GPL-2.0-only OR GPL-3.0-only

#include "xwaylandgrabcontroller.h"
#include "inputcontext.h"
#include "surface/seatsurfacemanager.h"
#include "surface/surfacewrapper.h"

#include <wcursor.h>
#include <wsurfaceitem.h>
#include <wtoplevelsurface.h>
#include <wxwaylandkeyboardgrabmanagerv1.h>
#include <wlr_all.h>

#include <QMouseEvent>
#include <utility>

XWaylandGrabController::XWaylandGrabController(InputContext *context, QObject *parent)
    : QObject(parent)
    , m_context(context)
{}

XWaylandGrabController::~XWaylandGrabController()
{
    setEnabled(false);
}

void XWaylandGrabController::releaseAll()
{
    for (auto *seat : m_seatStates.keys())
        releaseGrab(seat);
}

void XWaylandGrabController::setEnabled(bool enabled)
{
    if (m_enabled == enabled)
        return;
    m_enabled = enabled;
    syncPolicy();
}

void XWaylandGrabController::syncPolicy()
{
    // Modal input must not inherit the previous click or wait for physical input.
    if (!m_enabled || !m_context->normal() || m_context->isSelecting()) {
        releaseAll();
        for (auto &state : m_seatStates)
            state.pressedButtons = Qt::NoButton;
        return;
    }
    auto seats = m_seatStates.keys();
    if (auto *primary = m_context->primarySeat(); primary && !seats.contains(primary))
        seats.prepend(primary);
    for (auto *seat : std::as_const(seats))
        updateGrab(seat);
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
                this, &XWaylandGrabController::updateGrab);
}

XWaylandGrabController::SeatState &XWaylandGrabController::seatState(WSeat *seat)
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

bool XWaylandGrabController::ensureKeyboardFocus(WSeat *seat, WSurface *surface, SeatState &state)
{
    state.active = true;
    state.keyboardTarget = surface;
    if (seat->grabKeyboardForSurface(surface))
        return true;
    releaseGrab(seat);
    return false;
}

bool XWaylandGrabController::acceptsSeat(WSeat *seat) const
{
    return m_enabled && seat && seat->handle() && m_context->available() && m_context->ownsSeat(seat);
}

XWaylandGrabController::GrabTarget XWaylandGrabController::grabTarget(WSeat *seat) const
{
    auto *surface = m_xwaylandGrab ? m_xwaylandGrab->grabSurface(seat) : nullptr;
    if (!surface || !m_context->normal() || m_context->isSelecting())
        return {};
    auto *wrapper = m_context->surface(surface);
    if (!wrapper || !wrapper->isVisible() || hasNativePointerOperation(seat)
        || seat->hasForeignKeyboardGrab())
        return {};
    auto *container = m_context->seatContainer(seat);
    auto *focus = container ? container->keyboardFocusSurface() : nullptr;
    if (focus && focus != wrapper && focus->shellSurface()) {
        const int priority = wrapper->shellSurface() ? wrapper->shellSurface()->keyboardFocusPriority() : 0;
        if (focus->shellSurface()->keyboardFocusPriority() > priority)
            return {};
    }
    return {surface, wrapper};
}

bool XWaylandGrabController::hasNativePointerOperation(WSeat *seat) const
{
    auto *container = m_context->seatContainer(seat);
    return seat->handle()->drag || seat->hasForeignPointerGrab()
        || (container && container->moveResizeState().surface);
}

void XWaylandGrabController::updateGrab(WSeat *seat)
{
    if (!seat->handle() || !m_context->ownsSeat(seat)) {
        releaseGrab(seat);
        return;
    }
    // Remember inactive seats so activation can replay pending requests.
    auto &state = seatState(seat);
    auto *surface = m_enabled && m_context->available() ? grabTarget(seat).surface : nullptr;
    if (!surface) {
        releaseGrab(seat);
        return;
    }
    // A nested grab changes keyboard focus immediately. Keep a held click
    // on its original surface and restore the pre-grab focus only once.
    if (state.pointerTarget && state.pointerTarget != surface
        && state.pressedButtons == Qt::NoButton) {
        const bool ownsFocus = seat->pointerFocusSurface() == state.pointerTarget;
        state.pointerTarget.clear();
        if (ownsFocus)
            seat->clearPointerFocus();
    }
    ensureKeyboardFocus(seat, surface, state);
}

void XWaylandGrabController::releaseGrab(WSeat *seat)
{
    auto it = m_seatStates.find(seat);
    if (it == m_seatStates.end() || !it->active)
        return;
    it->active = false;
    it->keyboardTarget.clear();
    it->pointerTarget.clear();
    const bool restore = m_enabled && m_context->normal() && m_context->ownsSeat(seat);
    auto *container = restore ? m_context->seatContainer(seat) : nullptr;
    auto *focus = container ? container->keyboardFocusSurface() : nullptr;
    seat->endSurfaceGrabs(restore && (!focus || focus->isVisible()));
}

bool XWaylandGrabController::handleEvent(WSeat *seat, QInputEvent *event)
{
    if (!m_xwaylandGrab || !m_xwaylandGrab->hasGrabResources()) {
        // A dismissal press may outlive the last protocol resource.
        const auto it = m_seatStates.constFind(seat);
        if (it == m_seatStates.cend() || (!it->active && !it->pressedButtons))
            return false;
    }
    if (!acceptsSeat(seat))
        return false;
    switch (event->type()) {
    case QEvent::KeyPress:
    case QEvent::KeyRelease:
        return handleKeyboardEvent(seat, event);
    case QEvent::MouseMove:
    case QEvent::MouseButtonPress:
    case QEvent::MouseButtonRelease:
        if (static_cast<QMouseEvent *>(event)->source() != Qt::MouseEventNotSynthesized)
            return false;
        [[fallthrough]];
    case QEvent::Wheel:
        return handlePointerEvent(seat, event);
    default:
        return false;
    }
}

bool XWaylandGrabController::handleKeyboardEvent(WSeat *seat, QInputEvent *event)
{
    auto *surface = grabTarget(seat).surface;
    if (!surface) {
        releaseGrab(seat);
        return false;
    }
    if (event->type() == QEvent::KeyRelease) {
        if (auto *container = m_context->seatContainer(seat))
            container->setMetaKeyPressed(false);
    }
    return ensureKeyboardFocus(seat, surface, seatState(seat))
        && WSeat::sendEvent(nullptr, nullptr, nullptr, event);
}

bool XWaylandGrabController::handlePendingClick(WSeat *seat, QInputEvent *event)
{
    auto it = m_seatStates.find(seat);
    if (it == m_seatStates.end() || !it->pressedButtons)
        return false;
    if (hasNativePointerOperation(seat)) {
        it->pressedButtons = Qt::NoButton;
        return false;
    }

    // Suppress hover and balance the dismissal click without leaking its release.
    if (event->type() == QEvent::MouseMove && seat->cursor())
        seat->cursor()->setVisible(true);
    if (event->type() == QEvent::MouseButtonRelease) {
        const auto button = static_cast<QMouseEvent *>(event)->button();
        if (!it->pressedButtons.testFlag(button))
            return true;
        it->pressedButtons.setFlag(button, false);
        auto *focus = seat->pointerFocusSurface();
        if (!focus || focus == it->pointerTarget) {
            seat->clearPointerFocus();
            WSeat::sendEvent(nullptr, nullptr, nullptr, event);
        }
    }
    return true;
}

bool XWaylandGrabController::handlePointerEvent(WSeat *seat, QInputEvent *event)
{
    auto [surface, wrapper] = grabTarget(seat);
    if (!surface) {
        releaseGrab(seat);
        return handlePendingClick(seat, event);
    }

    auto *pointerTarget = surface;
    auto &current = seatState(seat);
    if (current.pressedButtons) {
        pointerTarget = current.pointerTarget.data();
        if (!pointerTarget || !pointerTarget->mapped() || seat->pointerFocusSurface() != pointerTarget)
            return handlePendingClick(seat, event);
        if (pointerTarget != surface) {
            wrapper = m_context->surface(pointerTarget);
            if (!wrapper || !wrapper->isVisible())
                return handlePendingClick(seat, event);
        }
    } else if (seat->handle()->pointer_state.button_count) {
        return false; // A click started before the grab.
    }

    auto *item = wrapper->surfaceItem();
    auto *content = item ? item->contentItem() : nullptr;
    if (!content)
        return false;
    if (!ensureKeyboardFocus(seat, surface, current))
        return false;
    if (seat->cursor())
        seat->cursor()->setVisible(true);
    const auto position = static_cast<QSinglePointEvent *>(event)->position();
    const auto local = content->mapFromScene(position);
    if (!seat->sendGrabbedPointerEvent(pointerTarget, local, event))
        return false;
    // Focus changes and event delivery can re-enter the controller.
    auto &state = seatState(seat);
    state.pointerTarget = pointerTarget;
    if (event->type() == QEvent::MouseButtonPress)
        state.pressedButtons.setFlag(static_cast<QMouseEvent *>(event)->button());
    else if (event->type() == QEvent::MouseButtonRelease) {
        state.pressedButtons.setFlag(static_cast<QMouseEvent *>(event)->button(), false);
        if (state.pressedButtons == Qt::NoButton && pointerTarget != surface)
            updateGrab(seat);
    }
    return true;
}

bool XWaylandGrabController::filterHoverEvent(WSeat *seat, QInputEvent *event) const
{
    if (event->type() != QEvent::HoverEnter && event->type() != QEvent::HoverMove
        && event->type() != QEvent::HoverLeave)
        return false;
    const auto it = m_seatStates.constFind(seat);
    if (it == m_seatStates.cend() || (!it->keyboardTarget && !it->pressedButtons)
        || !acceptsSeat(seat))
        return false;
    if (it->pressedButtons)
        return !hasNativePointerOperation(seat);
    // QtQuick synthesizes hover independently of physical input during polish.
    return !seat->handle()->pointer_state.button_count && it->keyboardTarget
        && it->keyboardTarget == grabTarget(seat).surface;
}
