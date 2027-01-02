/*
* ========================================================================== *
*                                                                            *
*    This file is part of the Openterface Mini KVM App QT version            *
*                                                                            *
*    Copyright (C) 2024   <info@openterface.com>                             *
*                                                                            *
*    This program is free software: you can redistribute it and/or modify    *
*    it under the terms of the GNU General Public License as published by    *
*    the Free Software Foundation version 3.                                 *
*                                                                            *
*    This program is distributed in the hope that it will be useful, but     *
*    WITHOUT ANY WARRANTY; without even the implied warranty of             *
*    MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the GNU       *
*    General Public License for more details.                               *
*                                                                           *
*    You should have received a copy of the GNU General Public License       *
*    along with this program. If not, see <http://www.gnu.org/licenses/>.    *
*                                                                           *
* ========================================================================== *
*/

#include "MouseManager.h"
#include "log/opflogging.h"
#include "../server/client/remoteclientmanager.h"
#include <QThread>
#include <algorithm>

OPF_LOGGING_CATEGORY(log_mouse_abs, "opf.host.mouse.absolute")
OPF_LOGGING_CATEGORY(log_mouse_rel, "opf.host.mouse.relative")
OPF_LOGGING_CATEGORY(log_mouse_scroll, "opf.host.mouse.scroll")

namespace {
constexpr int kMaxAxisStep = 127;
int clampDelta(int delta)
{
    return qBound(-60000, delta, 60000);
}
} // namespace

MouseManager::MouseManager(QObject *parent) : QObject(parent), mouseMoverThread(nullptr) {
    qCDebug(log_mouse_abs) << "MouseManager created";
}

MouseManager::~MouseManager() {
    stopAutoMoveMouse();
}

void MouseManager::setEventCallback(StatusEventCallback* callback) {
    statusEventCallback = callback;
}

uint8_t MouseManager::mapQtButtonMask(Qt::MouseButtons buttons)
{
    uint8_t mask = 0;
    if (buttons & Qt::LeftButton)   mask |= BTN_LEFT;
    if (buttons & Qt::RightButton)  mask |= BTN_RIGHT;
    if (buttons & Qt::MiddleButton) mask |= BTN_MIDDLE;
    if (buttons & Qt::BackButton)   mask |= BTN_BACK;
    if (buttons & Qt::ForwardButton) mask |= BTN_FORWARD;
    return mask;
}

int8_t MouseManager::mapScrollDelta(int delta)
{
    if (delta == 0) {
        return 0;
    }
    return static_cast<int8_t>(qBound(-kMaxAxisStep, delta / WHEEL_DELTA_PER_LINE, kMaxAxisStep));
}

QVector<int8_t> MouseManager::splitSignedAxis(int value)
{
    QVector<int8_t> chunks;
    while (value != 0) {
        const int step = qBound(-kMaxAxisStep, value, kMaxAxisStep);
        chunks.append(static_cast<int8_t>(step));
        value -= step;
    }
    return chunks;
}

QString MouseManager::buttonStateString(uint8_t buttons)
{
    QString result;
    if (buttons & BTN_LEFT)    result += QLatin1Char('L');
    if (buttons & BTN_RIGHT)   result += QLatin1Char('R');
    if (buttons & BTN_MIDDLE)  result += QLatin1Char('M');
    if (buttons & BTN_BACK)    result += QLatin1Char('B');
    if (buttons & BTN_FORWARD) result += QLatin1Char('F');
    return result;
}

void MouseManager::sendCommand(const QByteArray &body, bool waitForAck)
{
    if (body.isEmpty()) {
        return;
    }
    if (m_commandSender) {
        m_commandSender(body, waitForAck);
    } else {
        emit commandReady(body, waitForAck);
    }
}

int MouseManager::takeWheelLines(int delta)
{
    // Cap at MAX_PACKETS_PER_FLUSH * 127 lines (matching Rust's flush budget)
    // and split into i8 chunks in flushAbsolute/flushRelative.
    const int maxDelta = MAX_PACKETS_PER_FLUSH * kMaxAxisStep * WHEEL_DELTA_PER_LINE;
    pendingWheelDelta = qBound(-maxDelta, pendingWheelDelta + clampDelta(delta), maxDelta);
    const int lines = pendingWheelDelta / WHEEL_DELTA_PER_LINE;
    pendingWheelDelta -= lines * WHEEL_DELTA_PER_LINE;
    return lines;
}

int MouseManager::takeHpanLines(int delta)
{
    if (!mouseExt) {
        pendingHpanDelta = 0;
        return 0;
    }
    const int maxDelta = MAX_PACKETS_PER_FLUSH * kMaxAxisStep * WHEEL_DELTA_PER_LINE;
    pendingHpanDelta = qBound(-maxDelta, pendingHpanDelta + clampDelta(delta), maxDelta);
    const int lines = pendingHpanDelta / WHEEL_DELTA_PER_LINE;
    pendingHpanDelta -= lines * WHEEL_DELTA_PER_LINE;
    return lines;
}

void MouseManager::flushAbsolute(int x, int y, uint8_t buttons, int wheelLines, int hpanLines)
{
    const uint16_t ax = static_cast<uint16_t>(qBound(0, x, 4096));
    const uint16_t ay = static_cast<uint16_t>(qBound(0, y, 4096));
    const QVector<int8_t> ws = splitSignedAxis(wheelLines);
    const QVector<int8_t> hs = mouseExt ? splitSignedAxis(hpanLines) : QVector<int8_t>();
    int count = qMax(ws.size(), hs.size());
    if (count == 0) count = 1;
    count = qMin(count, MAX_PACKETS_PER_FLUSH);

    for (int i = 0; i < count; ++i) {
        const int8_t wheel = i < ws.size() ? ws.at(i) : 0;
        const int8_t hpan = i < hs.size() ? hs.at(i) : 0;
        // New firmware treats data[0] as hpan on 0x04 frames: always use the
        // extended builder (hpan=0 when idle) once CAP_MOUSE_EXT is set.
        const QByteArray body = mouseExt
            ? InputAdapter::buildMouseAbsExtBody(buttons, ax, ay, wheel, hpan)
            : InputAdapter::buildMouseAbsBody(buttons, ax, ay, wheel);
        sendCommand(body);
    }
}

void MouseManager::flushRelative(int dx, int dy, uint8_t buttons, int wheelLines, int hpanLines)
{
    const QVector<int8_t> xs = splitSignedAxis(dx);
    const QVector<int8_t> ys = splitSignedAxis(dy);
    const QVector<int8_t> ws = splitSignedAxis(wheelLines);
    const QVector<int8_t> hs = mouseExt ? splitSignedAxis(hpanLines) : QVector<int8_t>();
    int count = qMax(qMax(xs.size(), ys.size()), qMax(ws.size(), hs.size()));
    if (count == 0) count = 1;
    count = qMin(count, MAX_PACKETS_PER_FLUSH);

    for (int i = 0; i < count; ++i) {
        const int8_t stepX = i < xs.size() ? xs.at(i) : 0;
        const int8_t stepY = i < ys.size() ? ys.at(i) : 0;
        const int8_t wheel = i < ws.size() ? ws.at(i) : 0;
        const int8_t hpan = i < hs.size() ? hs.at(i) : 0;
        const QByteArray body = mouseExt
            ? InputAdapter::buildMouseRelExtBody(buttons, stepX, stepY, wheel, hpan)
            : InputAdapter::buildMouseRelBody(buttons, stepX, stepY, wheel);
        sendCommand(body);
    }
}

void MouseManager::handleAbsoluteMouseAction(int x, int y, int mouse_event, int wheelMovement,
                                             int horizontalWheelMovement)
{
    stopAutoMoveMouse();
    m_lastModeAbsolute = true;
    lastX = x;
    lastY = y;
    // Remote client session active: route the event to the remote peer instead
    // of the local USB HID target.
    if (RemoteClientManager::instance().forwardMouseAbsolute(x, y, mouse_event, wheelMovement)) {
        QString remoteStr;
        if (mouse_event == Qt::LeftButton) remoteStr = "L";
        else if (mouse_event == Qt::RightButton) remoteStr = "R";
        else if (mouse_event == Qt::MiddleButton) remoteStr = "M";
        if (statusEventCallback) statusEventCallback->onLastMouseLocation(QPoint(x, y), remoteStr);
        return;
    }

    currentMouseButton = static_cast<int>(static_cast<uint8_t>(mouse_event & BTN_EXT_MASK));
    if (!mouseExt) {
        currentMouseButton &= BTN_LEGACY_MASK;
    }

    const int wheel = takeWheelLines(wheelMovement);
    const int hpan = takeHpanLines(horizontalWheelMovement);
    flushAbsolute(x, y, static_cast<uint8_t>(currentMouseButton), wheel, hpan);

    if (statusEventCallback) {
        statusEventCallback->onLastMouseLocation(QPoint(x, y),
                                                 buttonStateString(static_cast<uint8_t>(currentMouseButton)));
    }
}

void MouseManager::handleRelativeMouseAction(int dx, int dy, int mouse_event, int wheelMovement,
                                             int horizontalWheelMovement)
{
    qCDebug(log_mouse_rel) << "handleRelativeMouseAction";
    if (RemoteClientManager::instance().forwardMouseRelative(dx, dy, mouse_event, wheelMovement)) {
        return;
    }

    m_lastModeAbsolute = false;
    currentMouseButton = static_cast<int>(static_cast<uint8_t>(mouse_event & BTN_EXT_MASK));
    if (!mouseExt) {
        currentMouseButton &= BTN_LEGACY_MASK;
    }

    const int wheel = takeWheelLines(wheelMovement);
    const int hpan = takeHpanLines(horizontalWheelMovement);
    flushRelative(dx, dy, static_cast<uint8_t>(currentMouseButton), wheel, hpan);

    if (statusEventCallback) {
        statusEventCallback->onLastMouseLocation(QPoint(dx, dy),
                                                 buttonStateString(static_cast<uint8_t>(currentMouseButton)));
    }
}

void MouseManager::setMouseExtension(bool enabled)
{
    if (mouseExt == enabled) {
        return;
    }
    if (mouseExt && !enabled) {
        // Release any held Back/Forward bits with the extended layout before
        // switching to legacy frames; otherwise a legacy data[0] mode byte
        // (0x02 / 0x01) would be read as a stray AC Pan on new firmware.
        const uint8_t buttons = static_cast<uint8_t>(currentMouseButton & BTN_LEGACY_MASK);
        if (m_lastModeAbsolute) {
            flushAbsolute(lastX, lastY, buttons, 0, 0);
        } else {
            flushRelative(0, 0, buttons, 0, 0);
        }
        pendingHpanDelta = 0;
    }
    mouseExt = enabled;
    currentMouseButton &= enabled ? BTN_EXT_MASK : BTN_LEGACY_MASK;
    qCDebug(log_mouse_abs) << "Mouse extension" << (enabled ? "enabled" : "disabled");
}

void MouseManager::scrollWheel(int direction, int lines)
{
    // direction: positive = scroll up, negative = scroll down
    // lines: number of scroll lines (default 1)
    if (lines < 1) lines = 1;
    qCDebug(log_mouse_scroll) << "Scroll wheel - direction:" << direction << "lines:" << lines;

    if (RemoteClientManager::instance().isConnected()) {
        for (int i = 0; i < lines; i++) {
            RemoteClientManager::instance().forwardMouseWheelAtCurrent(direction * 100);
            if (i < lines - 1) QThread::msleep(20);
        }
        return;
    }

    // Reuse last known coordinates and current button state
    const int x = lastX;
    const int y = lastY;
    const int buttons = currentMouseButton;

    for (int i = 0; i < lines; i++) {
        handleAbsoluteMouseAction(x, y, buttons, direction * 100);
        if (i < lines - 1) {
            QThread::msleep(20);
        }
    }
}

void MouseManager::startAutoMoveMouse() {
    if (!mouseMoverThread) {
        mouseMoverThread = new MouseMoverThread([this](const QByteArray &body, bool waitForAck) {
            sendCommand(body, waitForAck);
        });
        connect(mouseMoverThread, &MouseMoverThread::finished, mouseMoverThread, &MouseMoverThread::deleteLater);
        mouseMoverThread->start();
    }
}

void MouseManager::stopAutoMoveMouse() {
    if (mouseMoverThread) {
        mouseMoverThread->stop();
        mouseMoverThread = nullptr;
    }
}

void MouseManager::releaseAllButtons() {
    if (RemoteClientManager::instance().isConnected()) {
        RemoteClientManager::instance().forwardReleaseAll();
        currentMouseButton = 0;
        isDragging = false;
        return;
    }
    if (currentMouseButton == 0 && !isDragging) {
        return;  // Nothing held — skip
    }

    qCDebug(log_mouse_abs) << "releaseAllButtons: clearing button state 0x"
                           << QString::number(currentMouseButton, 16)
                           << "dragging:" << isDragging;

    pendingWheelDelta = 0;
    pendingHpanDelta = 0;
    if (mouseExt) {
        // Use the extended frame so data[0] stays 0 (no stray AC Pan).
        if (m_lastModeAbsolute) {
            flushAbsolute(lastX, lastY, 0, 0, 0);
        } else {
            flushRelative(0, 0, 0, 0, 0);
        }
    } else {
        flushAbsolute(lastX, lastY, 0, 0, 0);
    }

    currentMouseButton = 0;
    isDragging = false;
}
