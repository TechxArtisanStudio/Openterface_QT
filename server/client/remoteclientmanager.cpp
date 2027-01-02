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

#include "remoteclientmanager.h"
#include "vncclientsession.h"
#include "webrtclientsession.h"
#include "rdclientsession.h"

#include <QLoggingCategory>
#include <QMutexLocker>

Q_LOGGING_CATEGORY(log_client_manager, "opf.client.manager")

namespace {
thread_local int t_forwardBypassDepth = 0;
}

RemoteClientForwardBypass::RemoteClientForwardBypass()
{
    ++t_forwardBypassDepth;
}

RemoteClientForwardBypass::~RemoteClientForwardBypass()
{
    --t_forwardBypassDepth;
}

bool RemoteClientManager::isForwardingBypassed() const
{
    return t_forwardBypassDepth > 0;
}

RemoteClientManager &RemoteClientManager::instance()
{
    static RemoteClientManager inst;
    return inst;
}

RemoteClientManager::RemoteClientManager(QObject *parent) : QObject(parent)
{
    qRegisterMetaType<RemoteClientSession::State>("RemoteClientSession::State");
}

quint16 RemoteClientManager::defaultPort(const QString &type)
{
    const QString t = type.trimmed().toLower();
    if (t == QLatin1String("vnc")) return 5900;
    if (t == QLatin1String("webrtc")) return 8090;
    if (t == QLatin1String("rustdesk")) return 21118;
    return 0;
}

void RemoteClientManager::destroySession()
{
    if (!m_session) return;
    RemoteClientSession *old = m_session.data();
    m_session.clear();
    old->disconnect(this);
    old->stop();
    old->deleteLater();
}

bool RemoteClientManager::connectTo(const QString &type, const QString &host, quint16 port,
                                    const QString &password, const QString &token)
{
    const QString t = type.trimmed().toLower();
    if (host.trimmed().isEmpty()) {
        emit errorOccurred(QStringLiteral("Remote host is empty"));
        return false;
    }
    if (port == 0) port = defaultPort(t);
    if (t == QLatin1String("vnc")) {
        return connectToVnc(host.trimmed(), port, password);
    }
    if (t == QLatin1String("webrtc")) {
        return connectToWebRtc(host.trimmed(), port, token);
    }
    if (t == QLatin1String("rustdesk")) {
        return connectToRustDesk(host.trimmed(), port, password);
    }
    emit errorOccurred(QStringLiteral("Client type '%1' is not implemented yet").arg(t));
    return false;
}

bool RemoteClientManager::connectToVnc(const QString &host, quint16 port, const QString &password)
{
    destroySession();
    clearFrame();
    m_lastX = 2048;
    m_lastY = 2048;
    m_lastButtons = 0;

    auto *session = new VncClientSession(host, port, password, this);
    m_session = session;
    connect(session, &RemoteClientSession::stateChanged,
            this, &RemoteClientManager::onSessionStateChanged);
    connect(session, &RemoteClientSession::frameReady,
            this, &RemoteClientManager::onSessionFrame);
    connect(session, &RemoteClientSession::errorOccurred,
            this, &RemoteClientManager::errorOccurred);
    connect(session, &RemoteClientSession::statusTextChanged,
            this, &RemoteClientManager::statusTextChanged);

    emit sessionChanged();
    session->start();
    return true;
}

bool RemoteClientManager::connectToWebRtc(const QString &host, quint16 port, const QString &token)
{
    destroySession();
    clearFrame();
    m_lastX = 2048;
    m_lastY = 2048;
    m_lastButtons = 0;

    auto *session = new WebRtcClientSession(host, port, token, this);
    m_session = session;
    connect(session, &RemoteClientSession::stateChanged,
            this, &RemoteClientManager::onSessionStateChanged);
    connect(session, &RemoteClientSession::frameReady,
            this, &RemoteClientManager::onSessionFrame);
    connect(session, &RemoteClientSession::errorOccurred,
            this, &RemoteClientManager::errorOccurred);
    connect(session, &RemoteClientSession::statusTextChanged,
            this, &RemoteClientManager::statusTextChanged);

    emit sessionChanged();
    session->start();
    return true;
}

bool RemoteClientManager::connectToRustDesk(const QString &host, quint16 port, const QString &password)
{
    destroySession();
    clearFrame();
    m_lastX = 2048;
    m_lastY = 2048;
    m_lastButtons = 0;

    auto *session = new RdClientSession(host, port, password, this);
    m_session = session;
    connect(session, &RemoteClientSession::stateChanged,
            this, &RemoteClientManager::onSessionStateChanged);
    connect(session, &RemoteClientSession::frameReady,
            this, &RemoteClientManager::onSessionFrame);
    connect(session, &RemoteClientSession::errorOccurred,
            this, &RemoteClientManager::errorOccurred);
    connect(session, &RemoteClientSession::statusTextChanged,
            this, &RemoteClientManager::statusTextChanged);

    emit sessionChanged();
    session->start();
    return true;
}

void RemoteClientManager::disconnectSession()
{
    if (m_session) {
        m_session->stop();
    }
    clearFrame();
}

void RemoteClientManager::onSessionStateChanged(RemoteClientSession::State state)
{
    if (state == RemoteClientSession::State::Disconnected ||
        state == RemoteClientSession::State::Failed) {
        clearFrame();
    }
    emit stateChanged(static_cast<int>(state));
    emit sessionChanged();
}

void RemoteClientManager::onSessionFrame(const QImage &frame)
{
    if (frame.isNull()) return;
    {
        QMutexLocker locker(&m_frameMutex);
        m_latestFrame = frame;
        m_hasFrame = true;
    }
    emit frameReady(frame);
}

void RemoteClientManager::clearFrame()
{
    QMutexLocker locker(&m_frameMutex);
    m_latestFrame = QImage();
    m_hasFrame = false;
}

bool RemoteClientManager::hasFrame() const
{
    QMutexLocker locker(&m_frameMutex);
    return m_hasFrame && !m_latestFrame.isNull();
}

QImage RemoteClientManager::latestFrame() const
{
    QMutexLocker locker(&m_frameMutex);
    return m_latestFrame;
}

bool RemoteClientManager::isConnected() const
{
    return m_session && m_session->state() == RemoteClientSession::State::Connected;
}

bool RemoteClientManager::isConnecting() const
{
    return m_session && m_session->state() == RemoteClientSession::State::Connecting;
}

QJsonObject RemoteClientManager::statusJson() const
{
    if (!m_session) {
        QJsonObject o;
        o["type"] = QString();
        o["state"] = QStringLiteral("disconnected");
        o["connected"] = false;
        return o;
    }
    return m_session->statusJson();
}

bool RemoteClientManager::forwardMouseAbsolute(int x, int y, int deviceButtons, int wheelDelta)
{
    if (t_forwardBypassDepth > 0) return false;
    RemoteClientSession *s = m_session.data();
    if (!s || s->state() != RemoteClientSession::State::Connected) return false;
    m_lastX = qBound(0, x, 4095);
    m_lastY = qBound(0, y, 4095);
    m_lastButtons = deviceButtons;
    s->handleMouse(m_lastX, m_lastY, deviceButtons, wheelDelta);
    return true;
}

bool RemoteClientManager::forwardMouseRelative(int dx, int dy, int deviceButtons, int wheelDelta)
{
    if (t_forwardBypassDepth > 0) return false;
    RemoteClientSession *s = m_session.data();
    if (!s || s->state() != RemoteClientSession::State::Connected) return false;
    const QSize fs = s->frameSize();
    if (fs.width() > 0) m_lastX += qRound(static_cast<double>(dx) * 4096.0 / fs.width());
    else m_lastX += dx;
    if (fs.height() > 0) m_lastY += qRound(static_cast<double>(dy) * 4096.0 / fs.height());
    else m_lastY += dy;
    m_lastX = qBound(0, m_lastX, 4095);
    m_lastY = qBound(0, m_lastY, 4095);
    m_lastButtons = deviceButtons;
    s->handleMouse(m_lastX, m_lastY, deviceButtons, wheelDelta);
    return true;
}

bool RemoteClientManager::forwardMouseWheelAtCurrent(int wheelDelta)
{
    return forwardMouseAbsolute(m_lastX, m_lastY, 0, wheelDelta);
}

bool RemoteClientManager::forwardKey(int keyCode, int modifiers, bool down, unsigned int nativeVirtualKey)
{
    if (t_forwardBypassDepth > 0) return false;
    RemoteClientSession *s = m_session.data();
    if (!s || s->state() != RemoteClientSession::State::Connected) return false;
    s->handleKey(keyCode, modifiers, down, nativeVirtualKey);
    return true;
}

bool RemoteClientManager::forwardReleaseAll()
{
    if (t_forwardBypassDepth > 0) return false;
    RemoteClientSession *s = m_session.data();
    if (!s || s->state() != RemoteClientSession::State::Connected) return false;
    s->handleReleaseAll();
    return true;
}

bool RemoteClientManager::forwardCtrlAltDel()
{
    if (t_forwardBypassDepth > 0) return false;
    RemoteClientSession *s = m_session.data();
    if (!s || s->state() != RemoteClientSession::State::Connected) return false;
    s->handleCtrlAltDel();
    return true;
}

bool RemoteClientManager::forwardText(const QString &text)
{
    if (t_forwardBypassDepth > 0) return false;
    RemoteClientSession *s = m_session.data();
    if (!s || s->state() != RemoteClientSession::State::Connected) return false;
    s->handleText(text);
    return true;
}
