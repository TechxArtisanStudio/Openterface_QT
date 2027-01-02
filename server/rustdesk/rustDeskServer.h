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

#ifndef RUSTDESK_SERVER_H
#define RUSTDESK_SERVER_H

#include <QJsonObject>
#include <QObject>
#include <QString>
#include <memory>

class CameraManager;

struct RustDeskServerConfig {
    QString bindAddress = QStringLiteral("0.0.0.0");
    quint16 port = 21118;
    QString password;                              // permanent password, empty => one-time only
    int width = 0;                                 // source hint, 0 => detect from camera frames
    int height = 0;
    int fps = 20;
    int gopSeconds = 3;                            // 1..10
    QString quality = QStringLiteral("balanced");  // low | balanced | best
    QString codec = QStringLiteral("auto");        // auto | h264 | h265 | vp8
    bool hardwareH264 = true;                      // prefer V4L2 hardware H.264 encoder (v4l2h264enc)
    bool relayEnabled = false;
    QString idServer;
    QString relayServer;
    QString key;
    QString deviceId;
};

/**
 * RustDesk-compatible server for OpenterfaceQT (port of the Android
 * RustDeskServerService).
 *
 * Exports the KVM target video (CameraManager::getLatestOriginalFrame) through
 * the official RustDesk wire protocol: direct-IP access on TCP 21118 (the port
 * is configurable) with the Hash/LoginRequest SHA-256 password handshake,
 * H.264/H.265/VP8 VideoFrame streaming, MouseEvent/KeyEvent forwarding to the
 * target through HostManager, TestDelay echo and Misc handling. When relay mode
 * is enabled it also registers with an ID server (hbbs) and accepts sessions
 * through a relay server (hbbr) using the secure NaCl handshake.
 */
class RustDeskServer : public QObject {
    Q_OBJECT

public:
    explicit RustDeskServer(QObject* parent = nullptr);
    ~RustDeskServer() override;

    void setCameraManager(CameraManager* cameraManager);

    bool start(const RustDeskServerConfig& config);
    void stop();

    bool isRunning() const;
    quint16 port() const;
    QString bindAddress() const;
    int width() const;                         // encoded frame width
    int height() const;                        // encoded frame height
    int fps() const;
    int gopSeconds() const;
    int imageQuality() const;                  // configured quality tier
    QString qualityName() const;               // active quality tier name
    int activeBitrate() const;
    int clientCount() const;
    int activeVideoCodec() const;              // codec id (VP8=1,H264=2,H265=3)
    QString activeVideoCodecName() const;
    QString activeEncoderName() const;         // GStreamer encoder element in use (e.g. v4l2h264enc, openh264enc)
    QString supportedVideoCodecs() const;      // e.g. "H.264/VP8"
    QString temporaryPassword() const;
    QString permanentPassword() const;
    bool hasPermanentPassword() const;
    bool rotateTemporaryPassword();
    QString relayDeviceId() const;
    QString localIpAddress() const;
    bool isRelayActive() const;
    bool isRelayRegistered() const;
    QString relayDetail() const;
    quint64 framesSent() const;
    qint64 uptimeSeconds() const;
    QJsonObject statusJson() const;

signals:
    void runningChanged(bool running);
    void clientConnected(const QString& clientInfo);
    void clientDisconnected(const QString& clientInfo);
    void relayStateChanged(bool registered, const QString& detail);
    void logMessage(const QString& message);
    void errorOccurred(const QString& error);

private:
    struct Impl;
    std::unique_ptr<Impl> d;
    friend struct Impl;
};

#endif // RUSTDESK_SERVER_H
