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

#ifndef RD_CLIENT_SESSION_H
#define RD_CLIENT_SESSION_H

#include "remoteclientsession.h"

#include <QThread>
#include <QPointer>
#include <QMutex>
#include <QSet>

class RdClientWorker;

/**
 * RustDesk direct-IP client session. Owns the worker thread (framed protobuf
 * over TCP + GStreamer decoder) and translates normalized input events into
 * RustDesk MouseEvent / KeyEvent messages.
 */
class RdClientSession : public RemoteClientSession
{
    Q_OBJECT
public:
    RdClientSession(const QString &host, quint16 port, const QString &password,
                    QObject *parent = nullptr);
    ~RdClientSession() override;

    QString type() const override { return QStringLiteral("rustdesk"); }
    State state() const override { return m_state; }
    QString statusText() const override;
    QSize frameSize() const override;
    QJsonObject statusJson() const override;

    void start() override;
    void stop() override;

    void handleMouse(int x, int y, int deviceButtons, int wheelDelta) override;
    void handleMouseRelative(int dx, int dy, int deviceButtons, int wheelDelta) override;
    void handleKey(int qtKey, int modifiers, bool down, unsigned int nativeVirtualKey) override;
    void handleReleaseAll() override;
    void handleCtrlAltDel() override;

private slots:
    void onWorkerConnected(const QString &codec, const QSize &size);
    void onWorkerFrame(const QImage &frame);
    void onWorkerStats(qint64 frames, qint64 bytesReceived, const QString &encoding);
    void onWorkerError(const QString &message);
    void onWorkerClosed();

private:
    void setState(State s, const QString &text);
    bool rawSendKey(quint32 keysym, bool down);
    void emitKey(quint32 keysym, bool down);
    void sendMouseRd(int x, int y, int buttons, int wheelDelta);
    quint32 keysymForEvent(int qtKey, int modifiers, unsigned int nativeVirtualKey) const;
    static QString stateName(State s);

    QString m_host;
    quint16 m_port = 21118;
    QString m_password;

    QThread m_thread;
    QPointer<RdClientWorker> m_worker;

    State m_state = State::Disconnected;
    QString m_statusText;
    QString m_lastError;
    QString m_codec;
    QSize m_frameSize;

    mutable QMutex m_statsMutex;
    qint64 m_frames = 0;
    qint64 m_bytesReceived = 0;
    QString m_encoding;

    // Input state (GUI thread)
    int m_lastX = 2048;
    int m_lastY = 2048;
    int m_currentButtons = 0;
    QSet<quint32> m_keysDown;
    bool m_shiftDown = false;
    bool m_ctrlDown = false;
    bool m_altDown = false;
    bool m_metaDown = false;
    int m_synthMods = 0; // 1 shift, 2 ctrl, 4 alt, 8 meta
};

#endif // RD_CLIENT_SESSION_H
