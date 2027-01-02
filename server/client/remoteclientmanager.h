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

#ifndef REMOTE_CLIENT_MANAGER_H
#define REMOTE_CLIENT_MANAGER_H

#include "remoteclientsession.h"

#include <QObject>
#include <QPointer>
#include <QMutex>
#include <QImage>
#include <QJsonObject>

/**
 * Global owner of the active remote client (viewer) session.
 *
 * Input sinks (MouseManager / KeyboardManager) call the forward* helpers; when
 * a session is connected the events go to the remote peer instead of the local
 * USB KVM target. CameraManager::getLatestOriginalFrame() serves the latest
 * remote frame while a session is active so capture/MCP tools see the remote
 * screen. MainWindow listens to frameReady() to paint the VideoPane.
 */
class RemoteClientManager : public QObject
{
    Q_OBJECT
public:
    static RemoteClientManager &instance();

    /// Create and start a session of the given type ("vnc", "webrtc", "rustdesk").
    bool connectTo(const QString &type, const QString &host, quint16 port,
                   const QString &password, const QString &token = QString());
    bool connectToVnc(const QString &host, quint16 port, const QString &password);
    bool connectToWebRtc(const QString &host, quint16 port, const QString &token);
    bool connectToRustDesk(const QString &host, quint16 port, const QString &password);
    void disconnectSession();

    bool isConnected() const;
    bool isConnecting() const;
    bool isActive() const { return isConnected(); }
    RemoteClientSession *session() const { return m_session.data(); }

    QJsonObject statusJson() const;

    bool hasFrame() const;
    QImage latestFrame() const;

    // Input forwarding. Return true when the event was consumed by the remote session.
    bool forwardMouseAbsolute(int x, int y, int deviceButtons, int wheelDelta);
    bool forwardMouseRelative(int dx, int dy, int deviceButtons, int wheelDelta);
    bool forwardMouseWheelAtCurrent(int wheelDelta);
    bool forwardKey(int keyCode, int modifiers, bool down, unsigned int nativeVirtualKey);
    bool forwardReleaseAll();
    bool forwardCtrlAltDel();
    bool forwardText(const QString &text);

    /// Default port for a session type (0 when unknown).
    static quint16 defaultPort(const QString &type);

    /// True while the current thread is inside a RemoteClientForwardBypass
    /// scope: the forward* helpers then return false so events reach the local
    /// USB HID path (used by the built-in servers to inject input for their
    /// own clients without bouncing it back into a co-located client session).
    bool isForwardingBypassed() const;

signals:
    void sessionChanged();
    void stateChanged(int state);
    void frameReady(const QImage &frame);
    void statusTextChanged(const QString &text);
    void errorOccurred(const QString &error);

private:
    explicit RemoteClientManager(QObject *parent = nullptr);
    void destroySession();
    void onSessionStateChanged(RemoteClientSession::State state);
    void onSessionFrame(const QImage &frame);
    void clearFrame();

    QPointer<RemoteClientSession> m_session;
    mutable QMutex m_frameMutex;
    QImage m_latestFrame;
    bool m_hasFrame = false;
    int m_lastX = 2048;
    int m_lastY = 2048;
    int m_lastButtons = 0;
};

/**
 * RAII scope guard: while an instance is alive on the current thread, input
 * sent through HostManager / MouseManager / KeyboardManager goes to the local
 * USB HID target even if a remote client session is connected.
 */
class RemoteClientForwardBypass
{
public:
    RemoteClientForwardBypass();
    ~RemoteClientForwardBypass();
    RemoteClientForwardBypass(const RemoteClientForwardBypass &) = delete;
    RemoteClientForwardBypass &operator=(const RemoteClientForwardBypass &) = delete;
};

#endif // REMOTE_CLIENT_MANAGER_H
