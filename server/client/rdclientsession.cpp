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

#include "rdclientsession.h"
#include "rdclientworker.h"

#include <QJsonObject>
#include <QLoggingCategory>
#include <QMutexLocker>
#include <Qt>

Q_LOGGING_CATEGORY(log_rd_client_session, "opf.client.rustdesk.session")

namespace {

// Standard X11 keysyms (mirrors vncclientsession.cpp)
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

// RustDesk ControlKey enum values understood by the server's input router.
constexpr int RD_CK_ALT = 1;
constexpr int RD_CK_BACKSPACE = 2;
constexpr int RD_CK_CAPS_LOCK = 3;
constexpr int RD_CK_CONTROL = 4;
constexpr int RD_CK_DELETE = 5;
constexpr int RD_CK_DOWN = 6;
constexpr int RD_CK_END = 7;
constexpr int RD_CK_ESCAPE = 8;
constexpr int RD_CK_HOME = 21;
constexpr int RD_CK_LEFT = 22;
constexpr int RD_CK_META = 23;
constexpr int RD_CK_PAGE_DOWN = 25;
constexpr int RD_CK_PAGE_UP = 26;
constexpr int RD_CK_RETURN = 27;
constexpr int RD_CK_RIGHT = 28;
constexpr int RD_CK_SHIFT = 29;
constexpr int RD_CK_TAB = 31;
constexpr int RD_CK_UP = 32;
constexpr int RD_CK_RSHIFT = 73;
constexpr int RD_CK_RCONTROL = 74;
constexpr int RD_CK_RALT = 75;

bool keysymToRdControl(quint32 ks, int *ck)
{
    switch (ks) {
    case XK_Shift_L: *ck = RD_CK_SHIFT; return true;
    case XK_Shift_R: *ck = RD_CK_RSHIFT; return true;
    case XK_Control_L: *ck = RD_CK_CONTROL; return true;
    case XK_Control_R: *ck = RD_CK_RCONTROL; return true;
    case XK_Alt_L: *ck = RD_CK_ALT; return true;
    case XK_Alt_R: *ck = RD_CK_RALT; return true;
    case XK_Super_L:
    case XK_Super_R: *ck = RD_CK_META; return true;
    case XK_BackSpace: *ck = RD_CK_BACKSPACE; return true;
    case XK_Caps_Lock: *ck = RD_CK_CAPS_LOCK; return true;
    case XK_Delete: *ck = RD_CK_DELETE; return true;
    case XK_Down: *ck = RD_CK_DOWN; return true;
    case XK_End: *ck = RD_CK_END; return true;
    case XK_Escape: *ck = RD_CK_ESCAPE; return true;
    case XK_Home: *ck = RD_CK_HOME; return true;
    case XK_Left: *ck = RD_CK_LEFT; return true;
    case XK_Page_Down: *ck = RD_CK_PAGE_DOWN; return true;
    case XK_Page_Up: *ck = RD_CK_PAGE_UP; return true;
    case XK_Return:
    case XK_KP_Enter: *ck = RD_CK_RETURN; return true;
    case XK_Right: *ck = RD_CK_RIGHT; return true;
    case XK_Tab:
    case XK_ISO_Left_Tab: *ck = RD_CK_TAB; return true;
    case XK_Up: *ck = RD_CK_UP; return true;
    default:
        break;
    }
    if (ks >= XK_F1 && ks <= XK_F1 + 11) {
        // RustDesk ControlKey enum: F1=9, F2=13..F9=20, F10=10, F11=11, F12=12
        static const int kF[] = {9, 13, 14, 15, 16, 17, 18, 19, 20, 10, 11, 12};
        *ck = kF[ks - XK_F1];
        return true;
    }
    return false;
}

} // namespace

RdClientSession::RdClientSession(const QString &host, quint16 port, const QString &password,
                                 QObject *parent)
    : RemoteClientSession(parent)
    , m_host(host)
    , m_port(port)
    , m_password(password)
{
}

RdClientSession::~RdClientSession()
{
    stop();
}

QString RdClientSession::stateName(State s)
{
    switch (s) {
    case State::Disconnected: return QStringLiteral("disconnected");
    case State::Connecting: return QStringLiteral("connecting");
    case State::Connected: return QStringLiteral("connected");
    case State::Failed: return QStringLiteral("failed");
    }
    return QStringLiteral("disconnected");
}

QString RdClientSession::statusText() const
{
    return m_statusText;
}

QSize RdClientSession::frameSize() const
{
    return m_frameSize;
}

QJsonObject RdClientSession::statusJson() const
{
    QJsonObject o;
    o[QStringLiteral("type")] = type();
    o[QStringLiteral("state")] = stateName(m_state);
    o[QStringLiteral("status")] = stateName(m_state);
    o[QStringLiteral("connected")] = (m_state == State::Connected);
    o[QStringLiteral("host")] = m_host;
    o[QStringLiteral("port")] = static_cast<int>(m_port);
    o[QStringLiteral("width")] = m_frameSize.width();
    o[QStringLiteral("height")] = m_frameSize.height();
    if (!m_codec.isEmpty()) o[QStringLiteral("codec")] = m_codec;
    {
        QMutexLocker locker(&m_statsMutex);
        o[QStringLiteral("frames")] = static_cast<double>(m_frames);
        o[QStringLiteral("updates")] = static_cast<double>(m_frames);
        o[QStringLiteral("bytesReceived")] = static_cast<double>(m_bytesReceived);
        if (!m_encoding.isEmpty()) o[QStringLiteral("encoding")] = m_encoding;
    }
    if (!m_lastError.isEmpty()) {
        o[QStringLiteral("error")] = m_lastError;
    }
    return o;
}

void RdClientSession::setState(State s, const QString &text)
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

void RdClientSession::start()
{
    if (m_state == State::Connecting || m_state == State::Connected) return;
    if (m_worker) {
        stop();
    }
    m_lastError.clear();
    m_codec.clear();
    m_frameSize = QSize();
    {
        QMutexLocker locker(&m_statsMutex);
        m_frames = 0;
        m_bytesReceived = 0;
        m_encoding.clear();
    }
    m_keysDown.clear();
    m_currentButtons = 0;
    m_lastX = 2048;
    m_lastY = 2048;
    m_shiftDown = m_ctrlDown = m_altDown = m_metaDown = false;
    m_synthMods = 0;

    setState(State::Connecting, QStringLiteral("Connecting to %1:%2 (RustDesk)...").arg(m_host).arg(m_port));

    m_worker = new RdClientWorker(m_host, m_port, m_password);
    m_worker->moveToThread(&m_thread);
    connect(&m_thread, &QThread::finished, m_worker, &QObject::deleteLater);
    connect(m_worker, &RdClientWorker::connected, this, &RdClientSession::onWorkerConnected);
    connect(m_worker, &RdClientWorker::frameReady, this, &RdClientSession::onWorkerFrame);
    connect(m_worker, &RdClientWorker::statsUpdated, this, &RdClientSession::onWorkerStats);
    connect(m_worker, &RdClientWorker::errorOccurred, this, &RdClientSession::onWorkerError);
    connect(m_worker, &RdClientWorker::closed, this, &RdClientSession::onWorkerClosed);

    m_thread.start();
    QMetaObject::invokeMethod(m_worker, "start", Qt::QueuedConnection);
}

void RdClientSession::stop()
{
    if (m_worker) {
        m_worker->requestStop();
    }
    if (m_thread.isRunning()) {
        m_thread.quit();
        if (!m_thread.wait(3500)) {
            m_thread.requestInterruption();
            m_thread.wait(1000);
        }
    }
    m_worker = nullptr;
    m_keysDown.clear();
    m_currentButtons = 0;
    m_shiftDown = m_ctrlDown = m_altDown = m_metaDown = false;
    m_synthMods = 0;
    if (m_state != State::Disconnected) {
        setState(State::Disconnected, QStringLiteral("Disconnected"));
    }
}

void RdClientSession::onWorkerConnected(const QString &codec, const QSize &size)
{
    if (!codec.isEmpty()) m_codec = codec;
    if (size.width() > 0 && size.height() > 0) {
        m_frameSize = size;
    }
    if (m_state != State::Connected) {
        setState(State::Connected,
                 QStringLiteral("Connected to %1:%2 (%3x%4 RustDesk)")
                     .arg(m_host).arg(m_port).arg(m_frameSize.width()).arg(m_frameSize.height()));
    }
}

void RdClientSession::onWorkerFrame(const QImage &frame)
{
    if (frame.isNull()) return;
    if (frame.size() != m_frameSize) {
        m_frameSize = frame.size();
    }
    emit frameReady(frame);
}

void RdClientSession::onWorkerStats(qint64 frames, qint64 bytesReceived, const QString &encoding)
{
    QString text;
    {
        QMutexLocker locker(&m_statsMutex);
        m_frames = frames;
        m_bytesReceived = bytesReceived;
        m_encoding = encoding;
        if (!encoding.isEmpty() && m_codec != encoding) {
            m_codec = encoding;
        }
        if (m_state == State::Connected && m_frameSize.isValid()) {
            text = QStringLiteral("Connected to %1:%2 (%3x%4 RustDesk %5)")
                       .arg(m_host).arg(m_port)
                       .arg(m_frameSize.width()).arg(m_frameSize.height())
                       .arg(m_encoding);
        }
    }
    if (!text.isEmpty() && text != m_statusText) {
        m_statusText = text;
        emit statusTextChanged(m_statusText);
    }
}

void RdClientSession::onWorkerError(const QString &message)
{
    m_lastError = message;
    qCWarning(log_rd_client_session) << "RustDesk client error:" << message;
    setState(State::Failed, message);
    emit errorOccurred(message);
}

void RdClientSession::onWorkerClosed()
{
    if (m_state == State::Connected || m_state == State::Connecting) {
        setState(State::Disconnected, m_lastError.isEmpty()
                                          ? QStringLiteral("Disconnected")
                                          : m_lastError);
    }
    if (m_thread.isRunning()) {
        m_thread.quit();
    }
}

void RdClientSession::sendMouseRd(int x, int y, int buttons, int wheelDelta)
{
    if (!m_worker) return;
    QMetaObject::invokeMethod(m_worker, "sendMouse", Qt::QueuedConnection,
                              Q_ARG(int, x), Q_ARG(int, y),
                              Q_ARG(int, buttons), Q_ARG(int, wheelDelta));
}

void RdClientSession::handleMouse(int x, int y, int deviceButtons, int wheelDelta)
{
    if (m_state != State::Connected) return;
    x = qBound(0, x, 4095);
    y = qBound(0, y, 4095);
    m_lastX = x;
    m_lastY = y;

    if (wheelDelta != 0 && deviceButtons == 0) {
        // preserve current button state while scrolling
    } else {
        m_currentButtons = deviceButtons & 0x07;
    }

    if (wheelDelta == 0) {
        sendMouseRd(m_lastX, m_lastY, m_currentButtons, 0);
        return;
    }
    const int notches = qMax(1, static_cast<int>(qRound(qAbs(wheelDelta) / 100.0)));
    const int direction = wheelDelta > 0 ? 100 : -100; // 1 notch up / down
    for (int i = 0; i < notches; ++i) {
        sendMouseRd(m_lastX, m_lastY, m_currentButtons, direction);
    }
}

void RdClientSession::handleMouseRelative(int dx, int dy, int deviceButtons, int wheelDelta)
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

quint32 RdClientSession::keysymForEvent(int qtKey, int modifiers, unsigned int nativeVirtualKey) const
{
    const bool shift = (modifiers & Qt::ShiftModifier) != 0;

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
    if (qtKey >= 0xA0 && qtKey <= 0xFF) {
        return static_cast<quint32>(qtKey);
    }
#if defined(Q_OS_LINUX)
    if (nativeVirtualKey >= 0x100 && nativeVirtualKey <= 0x0110FFFFu) {
        return static_cast<quint32>(nativeVirtualKey);
    }
#endif
    if (qtKey > 0x100 && qtKey <= 0x10FFFF) {
        return 0x01000000u | static_cast<quint32>(qtKey);
    }
    return 0;
}

bool RdClientSession::rawSendKey(quint32 keysym, bool down)
{
    if (!m_worker) return false;
    int ck = 0;
    if (keysymToRdControl(keysym, &ck)) {
        QMetaObject::invokeMethod(m_worker, "sendKeyControl", Qt::QueuedConnection,
                                  Q_ARG(int, ck), Q_ARG(bool, down));
        return true;
    }
    if (keysym >= 0x20 && keysym <= 0x7E) {
        QMetaObject::invokeMethod(m_worker, "sendKeyUnicode", Qt::QueuedConnection,
                                  Q_ARG(int, static_cast<int>(keysym)), Q_ARG(bool, down));
        return true;
    }
    return false;
}

void RdClientSession::emitKey(quint32 keysym, bool down)
{
    if (keysym == 0) return;
    if (!rawSendKey(keysym, down)) return;
    if (down) {
        m_keysDown.insert(keysym);
    } else {
        m_keysDown.remove(keysym);
    }
}

void RdClientSession::handleKey(int qtKey, int modifiers, bool down, unsigned int nativeVirtualKey)
{
    if (m_state != State::Connected) return;

    switch (qtKey) {
    case Qt::Key_Shift: {
        const quint32 modSym = (nativeVirtualKey == XK_Shift_R) ? XK_Shift_R : XK_Shift_L;
        m_shiftDown = down;
        emitKey(modSym, down);
        return;
    }
    case Qt::Key_Control: {
        const quint32 modSym = (nativeVirtualKey == XK_Control_R) ? XK_Control_R : XK_Control_L;
        m_ctrlDown = down;
        emitKey(modSym, down);
        return;
    }
    case Qt::Key_Alt: {
        const quint32 modSym = (nativeVirtualKey == XK_Alt_R) ? XK_Alt_R : XK_Alt_L;
        m_altDown = down;
        emitKey(modSym, down);
        return;
    }
    case Qt::Key_AltGr:
        m_altDown = down;
        emitKey(XK_Alt_R, down);
        return;
    case Qt::Key_Meta:
    case Qt::Key_Super_L:
    case Qt::Key_Super_R: {
        const quint32 modSym = (qtKey == Qt::Key_Super_R || nativeVirtualKey == XK_Super_R)
                                   ? XK_Super_R : XK_Super_L;
        m_metaDown = down;
        emitKey(modSym, down);
        return;
    }
    default:
        break;
    }

    const bool ctrl = (modifiers & Qt::ControlModifier) != 0;
    const bool shift = (modifiers & Qt::ShiftModifier) != 0;
    const bool alt = (modifiers & Qt::AltModifier) != 0;
    const bool meta = (modifiers & Qt::MetaModifier) != 0;

    if (down) {
        if (shift && !m_shiftDown && !(m_synthMods & 1)) { m_synthMods |= 1; rawSendKey(XK_Shift_L, true); }
        if (ctrl && !m_ctrlDown && !(m_synthMods & 2)) { m_synthMods |= 2; rawSendKey(XK_Control_L, true); }
        if (alt && !m_altDown && !(m_synthMods & 4)) { m_synthMods |= 4; rawSendKey(XK_Alt_L, true); }
        if (meta && !m_metaDown && !(m_synthMods & 8)) { m_synthMods |= 8; rawSendKey(XK_Super_L, true); }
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

void RdClientSession::handleReleaseAll()
{
    if (m_state != State::Connected) return;
    const QList<quint32> keys = m_keysDown.values();
    m_keysDown.clear();
    for (quint32 k : keys) {
        rawSendKey(k, false);
    }
    m_synthMods = 0;
    m_shiftDown = m_ctrlDown = m_altDown = m_metaDown = false;
    m_currentButtons = 0;
    sendMouseRd(m_lastX, m_lastY, 0, 0);
}

void RdClientSession::handleCtrlAltDel()
{
    if (m_state != State::Connected) return;
    m_ctrlDown = true;
    emitKey(XK_Control_L, true);
    m_altDown = true;
    emitKey(XK_Alt_L, true);
    emitKey(XK_Delete, true);
    emitKey(XK_Delete, false);
    m_altDown = false;
    emitKey(XK_Alt_L, false);
    m_ctrlDown = false;
    emitKey(XK_Control_L, false);
}
