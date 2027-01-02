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

#ifndef RD_CLIENT_WORKER_H
#define RD_CLIENT_WORKER_H

#include <QByteArray>
#include <QImage>
#include <QObject>
#include <QSize>
#include <QString>
#include <atomic>
#include <memory>

/**
 * RustDesk direct-IP client (viewer) worker. Talks to a RustDesk-compatible
 * server (Openterface's built-in RustDesk server) over plain TCP:
 *   Hash{salt,challenge} -> LoginRequest{sha256(sha256(pw+salt)+challenge),
 *   SupportedDecoding} -> LoginSuccess -> H.264/H.265/VP8 VideoFrame stream.
 * Input is sent back as MouseEvent / KeyEvent protobuf messages.
 *
 * Video frames are decoded through a GStreamer appsrc/decodebin/appsink
 * pipeline; decoded RGB frames are emitted as QImages. Lives in its own
 * QThread; the socket is polled with a short timeout so input slots queued
 * from the session thread are processed between frames.
 */
class RdClientWorker : public QObject
{
    Q_OBJECT
public:
    struct Impl;

    explicit RdClientWorker(const QString &host, quint16 port, const QString &password);
    ~RdClientWorker() override;

    /// Thread-safe: ask the worker loop to stop (takes effect within a tick).
    void requestStop();

public slots:
    void start();
    /// x, y in 0..4095 (HID scale); buttons: 0x01 left, 0x02 right, 0x04 middle;
    /// wheelDelta > 0 scrolls up, 100 units per notch.
    void sendMouse(int x, int y, int buttons, int wheelDelta);
    /// RustDesk ControlKey enum value (KEY_CONTROL union field).
    void sendKeyControl(int controlKey, bool down);
    /// ASCII code 0x20..0x7E (KEY_UNICODE union field).
    void sendKeyUnicode(int charCode, bool down);

signals:
    void connected(const QString &codec, const QSize &size);
    void frameReady(const QImage &frame);
    void statsUpdated(qint64 frames, qint64 bytesReceived, const QString &encoding);
    void errorOccurred(const QString &message);
    void closed();

private:
    QString m_host;
    quint16 m_port = 21118;
    QString m_password;
    std::atomic<bool> m_stop{false};
    std::unique_ptr<Impl> d;
};

#endif // RD_CLIENT_WORKER_H
