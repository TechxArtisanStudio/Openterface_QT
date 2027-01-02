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

#ifndef WEBRTC_CLIENT_WORKER_H
#define WEBRTC_CLIENT_WORKER_H

#include <QObject>
#include <QImage>
#include <QSize>
#include <QString>
#include <QByteArray>
#include <atomic>
#include <memory>

/**
 * WebRTC client (viewer) worker. Talks to the Openterface WebRTC signaling
 * protocol (POST /offer, GET /sdp, POST /ice, optional ?token=) and receives
 * the H.264 video track through GStreamer webrtcbin. Input is sent back on the
 * ordered "hid" DataChannel as JSON:
 *   {"type":"mouse","buttonMask":M,"x":X,"y":Y,"pressed":bool}
 *   {"type":"keyboard","keysym":K,"down":bool,"modifier":M}
 *
 * Lives in its own QThread with a private GMainContext; GStreamer callbacks
 * run on the worker thread. Decoded frames are emitted as RGB888 QImages.
 */
class WebRtcClientWorker : public QObject
{
    Q_OBJECT
public:
    struct Impl;

    explicit WebRtcClientWorker(const QString &host, quint16 port, const QString &token);
    ~WebRtcClientWorker() override;

    /// Thread-safe: ask the worker loop to stop (takes effect within a tick).
    void requestStop();

public slots:
    void start();
    void sendMouse(int x, int y, int vncButtonMask);
    void sendKey(quint32 keysym, bool down, int modifier);

signals:
    void connected(const QString &codec, const QSize &size);
    void frameReady(const QImage &frame);
    void statsUpdated(qint64 frames, qint64 bytesReceived, const QString &encoding);
    void errorOccurred(const QString &message);
    void closed();

private:
    QString m_host;
    quint16 m_port = 8090;
    QString m_token;
    std::atomic<bool> m_stop{false};
    std::unique_ptr<Impl> d;
};

#endif // WEBRTC_CLIENT_WORKER_H
