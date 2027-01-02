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
*    WITHOUT ANY WARRANTY; without even the implied warranty of              *
*    MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the GNU        *
*    General Public License for more details.                                *
*                                                                            *
*    You should have received a copy of the GNU General Public License       *
*    along with this program. If not, see <http://www.gnu.org/licenses/>.    *
*                                                                            *
* ========================================================================== *
*/

#include "vncclientsession.h"
#include "vncclientworker.h"

#include <QLoggingCategory>
#include <QMutexLocker>
#include <QJsonObject>
#include <Qt>
#include <algorithm>

Q_LOGGING_CATEGORY(log_vnc_client_session, "opf.client.vnc.session")

namespace {

// Standard X11 keysyms
constexpr quint32 XK_BackSpace = 0xFF08;
constexpr quint32 XK_Tab = 0xFF09;
constexpr quint32 XK_Return = 0xFF0D;
constexpr quint32 XK_Pause = 0xFF13;
constexpr quint32 XK_Scroll_Lock = 0xFF14;
constexpr quint32 XK_Escape = 0xFF1B;
constexpr quint32 XK_Home = 0xFF50;
constexpr quint32 XK_Left = 0xFF51;
constexpr quint32 XK_Up = 0xFF52;
constexpr quint32 XK_Right = 0xFF53;
constexpr quint32 XK_Down = 0xFF54;
constexpr quint32 XK_Page_Up = 0xFF55;
constexpr quint32 XK_Page_Down = 0xFF56;
constexpr quint32 XK_End = 0xFF57;
constexpr quint32 XK_Print = 0xFF61;
constexpr quint32 XK_Insert = 0xFF63;
constexpr quint32 XK_Menu = 0xFF67;
constexpr quint32 XK_Num_Lock = 0xFF7F;
constexpr quint32 XK_KP_Enter = 0xFF8D;
constexpr quint32 XK_F1 = 0xFFBE;
constexpr quint32 XK_Shift_L = 0xFFE1;
constexpr quint32 XK_Shift_R = 0xFFE2;
constexpr quint32 XK_Control_L = 0xFFE3;
constexpr quint32 XK_Control_R = 0xFFE4;
constexpr quint32 XK_Caps_Lock = 0xFFE5;
constexpr quint32 XK_Alt_L = 0xFFE9;
constexpr quint32 XK_Alt_R = 0xFFEA;
constexpr quint32 XK_Super_L = 0xFFEB;
constexpr quint32 XK_Super_R = 0xFFEC;
constexpr quint32 XK_Delete = 0xFFFF;
constexpr quint32 XK_ISO_Left_Tab = 0xFE20;

} // namespace

VncClientSession::VncClientSession(const QString &host, quint16 port, const QString &password,
                                   QObject *parent)
    : RemoteClientSession(parent)
    , m_host(host)
    , m_port(port)
    , m_password(password)
{
}

VncClientSession::~VncClientSession()
{
    stop();
    if (m_thread.isRunning()) {
        m_thread.quit();
        m_thread.wait(2000);
    }
}

QString VncClientSession::stateName(State s)
{
    switch (s) {
    case State::Disconnected: return QStringLiteral("disconnected");
    case State::Connecting: return QStringLiteral("connecting");
    case State::Connected: return QStringLiteral("connected");
    case State::Failed: return QStringLiteral("failed");
    }
    return QStringLiteral("disconnected");
}

QString VncClientSession::statusText() const
{
    return m_statusText;
}

QSize VncClientSession::frameSize() const
{
    return m_frameSize;
}

QJsonObject VncClientSession::statusJson() const
{
    QJsonObject o;
    o["type"] = QStringLiteral("vnc");
    o["state"] = stateName(m_state);
    o["status"] = m_statusText;
    o["connected"] = (m_state == State::Connected);
    o["host"] = m_host;
    o["port"] = static_cast<int>(m_port);
    o["desktopName"] = m_desktopName;
    o["width"] = m_frameSize.width();
    o["height"] = m_frameSize.height();
    {
        QMutexLocker locker(&m_statsMutex);
        o["updates"] = static_cast<double>(m_updates);
        o["bytesReceived"] = static_cast<double>(m_bytesReceived);
        o["encoding"] = m_encoding;
    }
    if (!m_lastError.isEmpty()) {
        o["error"] = m_lastError;
    }
    return o;
}

void VncClientSession::setState(State s, const QString &text)
{
    const bool changed = (m_state != s);
    m_state = s;
    if (!text.isEmpty()) {
        m_statusText = text;
        emit statusTextChanged(m_statusText);
    }
    if (changed) {
        emit stateChanged(m_state);
    }
}

void VncClientSession::start()
{
    if (m_state == State::Connecting || m_state == State::Connected) return;
    if (m_worker) {
        stop();
    }
    m_lastError.clear();
    m_desktopName.clear();
    m_frameSize = QSize();
    {
        QMutexLocker locker(&m_statsMutex);
        m_updates = 0;
        m_bytesReceived = 0;
        m_encoding.clear();
    }
    m_keysDown.clear();
    m_currentVncButtons = 0;
    m_lastX = 2048;
    m_lastY = 2048;
    m_shiftDown = m_ctrlDown = m_altDown = m_metaDown = false;
    m_synthMods = 0;

    setState(State::Connecting, QStringLiteral("Connecting to %1:%2...").arg(m_host).arg(m_port));

    m_worker = new VncClientWorker(m_host, m_port, m_password);
    m_worker->moveToThread(&m_thread);
    connect(&m_thread, &QThread::finished, m_worker, &QObject::deleteLater);
    connect(m_worker, &VncClientWorker::connected, this, &VncClientSession::onWorkerConnected);
    connect(m_worker, &VncClientWorker::sizeChanged, this, &VncClientSession::onWorkerSizeChanged);
    connect(m_worker, &VncClientWorker::frameReady, this, &VncClientSession::onWorkerFrame);
    connect(m_worker, &VncClientWorker::statsUpdated, this, &VncClientSession::onWorkerStats);
    connect(m_worker, &VncClientWorker::errorOccurred, this, &VncClientSession::onWorkerError);
    connect(m_worker, &VncClientWorker::closed, this, &VncClientSession::onWorkerClosed);

    m_thread.start();
    QMetaObject::invokeMethod(m_worker, "start", Qt::QueuedConnection);
}

void VncClientSession::stop()
{
    if (m_worker && m_thread.isRunning()) {
        QMetaObject::invokeMethod(m_worker, "stop", Qt::BlockingQueuedConnection);
        m_thread.quit();
        m_thread.wait(3000);
    }
    m_worker = nullptr;
    m_keysDown.clear();
    m_currentVncButtons = 0;
    m_shiftDown = m_ctrlDown = m_altDown = m_metaDown = false;
    m_synthMods = 0;
    if (m_state != State::Disconnected) {
        setState(State::Disconnected, QStringLiteral("Disconnected"));
    }
}

void VncClientSession::onWorkerConnected(const QString &desktopName, const QSize &size)
{
    m_desktopName = desktopName;
    m_frameSize = size;
    setState(State::Connected,
             QStringLiteral("Connected to %1:%2 (%3x%4)")
                 .arg(m_host).arg(m_port).arg(size.width()).arg(size.height()));
}

void VncClientSession::onWorkerSizeChanged(const QSize &size)
{
    m_frameSize = size;
}

void VncClientSession::onWorkerFrame(const QImage &frame)
{
    emit frameReady(frame);
}

void VncClientSession::onWorkerStats(qint64 updates, qint64 bytesReceived, const QString &encoding)
{
    QMutexLocker locker(&m_statsMutex);
    m_updates = updates;
    m_bytesReceived = bytesReceived;
    m_encoding = encoding;
}

void VncClientSession::onWorkerError(const QString &message)
{
    m_lastError = message;
    setState(State::Failed, QStringLiteral("VNC connection failed: %1").arg(message));
    emit errorOccurred(message);
}

void VncClientSession::onWorkerClosed()
{
    if (m_state == State::Connected || m_state == State::Connecting) {
        setState(State::Disconnected, QStringLiteral("Disconnected"));
    }
    if (m_thread.isRunning()) {
        m_thread.quit();
    }
}

// ===========================================================================
// Input
// ===========================================================================

int VncClientSession::toVncButtons(int deviceButtons)
{
    int v = 0;
    if (deviceButtons & 0x01) v |= 0x01; // left
    if (deviceButtons & 0x02) v |= 0x04; // right
    if (deviceButtons & 0x04) v |= 0x02; // middle
    return v;
}

void VncClientSession::sendPointerVnc(int x, int y, int vncMask)
{
    if (!m_worker) return;
    const int x16 = qBound(0, x, 4095) * 65535 / 4095;
    const int y16 = qBound(0, y, 4095) * 65535 / 4095;
    QMetaObject::invokeMethod(m_worker, "sendPointer", Qt::QueuedConnection,
                              Q_ARG(int, x16), Q_ARG(int, y16), Q_ARG(int, vncMask));
}

void VncClientSession::rawSendKey(quint32 keysym, bool down)
{
    if (!m_worker) return;
    QMetaObject::invokeMethod(m_worker, "sendKey", Qt::QueuedConnection,
                              Q_ARG(quint32, keysym), Q_ARG(bool, down));
}

void VncClientSession::emitKey(quint32 keysym, bool down)
{
    if (keysym == 0) return;
    if (down) m_keysDown.insert(keysym);
    else m_keysDown.remove(keysym);
    rawSendKey(keysym, down);
}

void VncClientSession::handleMouse(int x, int y, int deviceButtons, int wheelDelta)
{
    if (m_state != State::Connected) return;
    x = qBound(0, x, 4095);
    y = qBound(0, y, 4095);
    m_lastX = x;
    m_lastY = y;

    const int vnc = toVncButtons(deviceButtons);
    if (wheelDelta != 0 && deviceButtons == 0) {
        // preserve current button state while scrolling
    } else {
        m_currentVncButtons = vnc;
    }

    const int x16 = x * 65535 / 4095;
    const int y16 = y * 65535 / 4095;
    if (wheelDelta == 0) {
        if (m_worker) {
            QMetaObject::invokeMethod(m_worker, "sendPointer", Qt::QueuedConnection,
                                      Q_ARG(int, x16), Q_ARG(int, y16), Q_ARG(int, m_currentVncButtons));
        }
        return;
    }
    const int wheelBit = (wheelDelta > 0) ? 0x08 : 0x10; // up : down
    const int notches = qMax(1, static_cast<int>(qRound(qAbs(wheelDelta) / 120.0)));
    for (int i = 0; i < notches; ++i) {
        if (!m_worker) break;
        QMetaObject::invokeMethod(m_worker, "sendPointer", Qt::QueuedConnection,
                                  Q_ARG(int, x16), Q_ARG(int, y16), Q_ARG(int, m_currentVncButtons | wheelBit));
        QMetaObject::invokeMethod(m_worker, "sendPointer", Qt::QueuedConnection,
                                  Q_ARG(int, x16), Q_ARG(int, y16), Q_ARG(int, m_currentVncButtons));
    }
}

void VncClientSession::handleMouseRelative(int dx, int dy, int deviceButtons, int wheelDelta)
{
    if (m_state != State::Connected) return;
    int nx = m_lastX;
    int ny = m_lastY;
    if (m_frameSize.width() > 0) {
        nx += qRound(static_cast<double>(dx) * 4096.0 / m_frameSize.width());
    } else {
        nx += dx;
    }
    if (m_frameSize.height() > 0) {
        ny += qRound(static_cast<double>(dy) * 4096.0 / m_frameSize.height());
    } else {
        ny += dy;
    }
    handleMouse(qBound(0, nx, 4095), qBound(0, ny, 4095), deviceButtons, wheelDelta);
}

quint32 VncClientSession::keysymForEvent(int qtKey, int modifiers, unsigned int nativeVirtualKey) const
{
    const bool shift = (modifiers & Qt::ShiftModifier) != 0;

    // Keypad keysyms are best identified from the native keysym when available.
    if (nativeVirtualKey >= 0xFF80 && nativeVirtualKey <= 0xFFBD) {
        return static_cast<quint32>(nativeVirtualKey);
    }

    switch (qtKey) {
    case Qt::Key_Escape: return XK_Escape;
    case Qt::Key_Tab: return XK_Tab;
    case Qt::Key_Backtab: return XK_ISO_Left_Tab;
    case Qt::Key_Backspace: return XK_BackSpace;
    case Qt::Key_Return:
    case Qt::Key_Enter: return XK_Return;
    case Qt::Key_Insert: return XK_Insert;
    case Qt::Key_Delete: return XK_Delete;
    case Qt::Key_Pause: return XK_Pause;
    case Qt::Key_Print: return XK_Print;
    case Qt::Key_Home: return XK_Home;
    case Qt::Key_End: return XK_End;
    case Qt::Key_Left: return XK_Left;
    case Qt::Key_Up: return XK_Up;
    case Qt::Key_Right: return XK_Right;
    case Qt::Key_Down: return XK_Down;
    case Qt::Key_PageUp: return XK_Page_Up;
    case Qt::Key_PageDown: return XK_Page_Down;
    case Qt::Key_Menu: return XK_Menu;
    case Qt::Key_CapsLock: return XK_Caps_Lock;
    case Qt::Key_NumLock: return XK_Num_Lock;
    case Qt::Key_ScrollLock: return XK_Scroll_Lock;
    case Qt::Key_Help: return 0xFF6A;
    default:
        break;
    }
    if (qtKey >= Qt::Key_F1 && qtKey <= Qt::Key_F24) {
        return XK_F1 + static_cast<quint32>(qtKey - Qt::Key_F1);
    }

    // Printable ASCII (Qt::Key_A..Z are 0x41..0x5A; typeText passes uppercase
    // letter key codes with ShiftModifier for uppercase characters).
    if (qtKey >= 0x20 && qtKey <= 0x7E) {
        if (qtKey >= 'A' && qtKey <= 'Z') {
            return shift ? static_cast<quint32>(qtKey) : static_cast<quint32>(qtKey + 32);
        }
        if (qtKey >= 'a' && qtKey <= 'z') {
            return shift ? static_cast<quint32>(qtKey - 32) : static_cast<quint32>(qtKey);
        }
        if (qtKey >= '0' && qtKey <= '9' && shift) {
            static const char shiftedDigits[] = ")!@#$%^&*(";
            return static_cast<quint32>(shiftedDigits[qtKey - '0']);
        }
        return static_cast<quint32>(qtKey);
    }
    // Latin-1 printable range
    if (qtKey >= 0xA0 && qtKey <= 0xFF) {
        return static_cast<quint32>(qtKey);
    }
#if defined(Q_OS_LINUX)
    // Layout-specific keys on Linux: nativeVirtualKey is usually the X11 keysym.
    if (nativeVirtualKey >= 0x100 && nativeVirtualKey <= 0x0110FFFFu) {
        return static_cast<quint32>(nativeVirtualKey);
    }
#endif
    // Other Unicode characters: X11 Unicode keysym convention
    if (qtKey > 0x100 && qtKey <= 0x10FFFF) {
        return 0x01000000u | static_cast<quint32>(qtKey);
    }
    return 0;
}

void VncClientSession::handleKey(int qtKey, int modifiers, bool down, unsigned int nativeVirtualKey)
{
    if (m_state != State::Connected) return;

    // Modifier keys themselves
    quint32 modSym = 0;
    switch (qtKey) {
    case Qt::Key_Shift:
        modSym = (nativeVirtualKey == XK_Shift_R) ? XK_Shift_R : XK_Shift_L;
        m_shiftDown = down;
        emitKey(modSym, down);
        return;
    case Qt::Key_Control:
        modSym = (nativeVirtualKey == XK_Control_R) ? XK_Control_R : XK_Control_L;
        m_ctrlDown = down;
        emitKey(modSym, down);
        return;
    case Qt::Key_Alt:
        modSym = (nativeVirtualKey == XK_Alt_R) ? XK_Alt_R : XK_Alt_L;
        m_altDown = down;
        emitKey(modSym, down);
        return;
    case Qt::Key_AltGr:
        m_altDown = down;
        emitKey(XK_Alt_R, down);
        return;
    case Qt::Key_Meta:
    case Qt::Key_Super_L:
    case Qt::Key_Super_R:
        modSym = (qtKey == Qt::Key_Super_R || nativeVirtualKey == XK_Super_R) ? XK_Super_R : XK_Super_L;
        m_metaDown = down;
        emitKey(modSym, down);
        return;
    default:
        break;
    }

    const bool ctrl = (modifiers & Qt::ControlModifier) != 0;
    const bool shift = (modifiers & Qt::ShiftModifier) != 0;
    const bool alt = (modifiers & Qt::AltModifier) != 0;
    const bool meta = (modifiers & Qt::MetaModifier) != 0;

    if (down) {
        // Press modifier keys that are only implied by the event modifiers
        // (e.g. MCP keyboard tools pass modifiers on the key event itself).
        if (shift && !m_shiftDown) { rawSendKey(XK_Shift_L, true); m_synthMods |= 1; }
        if (ctrl && !m_ctrlDown) { rawSendKey(XK_Control_L, true); m_synthMods |= 2; }
        if (alt && !m_altDown) { rawSendKey(XK_Alt_L, true); m_synthMods |= 4; }
        if (meta && !m_metaDown) { rawSendKey(XK_Super_L, true); m_synthMods |= 8; }
    }

    const quint32 keysym = keysymForEvent(qtKey, modifiers, nativeVirtualKey);
    if (keysym != 0) {
        emitKey(keysym, down);
    }

    if (!down && m_synthMods != 0) {
        if (m_synthMods & 8) rawSendKey(XK_Super_L, false);
        if (m_synthMods & 4) rawSendKey(XK_Alt_L, false);
        if (m_synthMods & 2) rawSendKey(XK_Control_L, false);
        if (m_synthMods & 1) rawSendKey(XK_Shift_L, false);
        m_synthMods = 0;
    }
}

void VncClientSession::handleReleaseAll()
{
    if (m_state != State::Connected) return;
    const QList<quint32> keys = m_keysDown.values();
    m_keysDown.clear();
    for (quint32 k : keys) {
        rawSendKey(k, false);
    }
    m_synthMods = 0;
    m_shiftDown = m_ctrlDown = m_altDown = m_metaDown = false;
    if (m_currentVncButtons != 0 || true) {
        m_currentVncButtons = 0;
        if (m_worker) {
            const int x16 = m_lastX * 65535 / 4095;
            const int y16 = m_lastY * 65535 / 4095;
            QMetaObject::invokeMethod(m_worker, "sendPointer", Qt::QueuedConnection,
                                      Q_ARG(int, x16), Q_ARG(int, y16), Q_ARG(int, 0));
        }
    }
}

void VncClientSession::handleCtrlAltDel()
{
    if (m_state != State::Connected) return;
    const quint32 syms[3] = {XK_Control_L, XK_Alt_L, XK_Delete};
    for (quint32 s : syms) emitKey(s, true);
    for (int i = 2; i >= 0; --i) emitKey(syms[i], false);
}
