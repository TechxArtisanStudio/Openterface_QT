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

#ifndef WEBRTC_SERVER_H
#define WEBRTC_SERVER_H

#include <QElapsedTimer>
#include <QHostAddress>
#include <QImage>
#include <QJsonObject>
#include <QList>
#include <QObject>
#include <QString>
#include <QStringList>
#include <memory>

class CameraManager;
class QTimer;
class WebRtcSignalingServer;

struct WebRtcServerConfig {
    QString bindAddress = QStringLiteral("0.0.0.0");
    quint16 port = 8090;
    QString accessToken;                       // empty => generate + persist
    int fps = 25;
    int width = 1280;
    int height = 720;
    int bitrateKbps = 4000;
    QString encoder = QStringLiteral("auto");  // auto | h264 | vp8
    bool hardwareH264 = true;
    QString stunServer = QStringLiteral("stun:stun.l.google.com:19302");
};

/**
 * Built-in WebRTC server for OpenterfaceQT.
 *
 * Exports the KVM target video (CameraManager::getLatestOriginalFrame) to a
 * browser over WebRTC (GStreamer webrtcbin) and forwards mouse/keyboard input
 * received on the WebRTC DataChannel to the target through HostManager,
 * mirroring the WebRTC server of the Openterface Android app.
 *
 * The bundled web client is protocol-compatible with the Android asset bundle
 * (see WebRtcSignalingServer): POST /offer, GET /sdp, POST /ice, GET /status.
 */
class WebRtcServer : public QObject {
    Q_OBJECT

public:
    explicit WebRtcServer(QObject* parent = nullptr);
    ~WebRtcServer() override;

    void setCameraManager(CameraManager* cameraManager);

    bool start(const WebRtcServerConfig& config);
    void stop();

    bool isRunning() const { return m_running; }
    quint16 port() const { return m_port; }
    QString bindAddress() const { return m_bindAddress; }
    QString accessToken() const { return m_config.accessToken; }
    QString state() const { return m_state; }
    QString codec() const { return m_codecName; }          // "h264" / "vp8"
    QString encoderName() const { return m_encoderName; }  // "v4l2h264enc" / "openh264enc" / "vp8enc"
    int clientCount() const { return m_peerConnected ? 1 : 0; }
    bool isClientConnected() const { return m_peerConnected; }
    int width() const { return m_config.width; }
    int height() const { return m_config.height; }
    int fps() const { return m_config.fps; }
    int bitrateKbps() const { return m_config.bitrateKbps; }
    QString signalingUrl() const;
    qint64 uptimeSeconds() const;
    quint64 framesSent() const { return m_framesSent; }
    QJsonObject statusJson() const;

    // Signaling hooks, called on the main thread by WebRtcSignalingServer.
    // Returns an empty string on success, otherwise an error message.
    QString handleOffer(const QString& sdp);
    QJsonObject sdpAnswerJson() const;
    void addRemoteIceCandidate(const QString& candidate, const QString& sdpMid, int sdpMLineIndex);

    // DataChannel message handler (also called from GStreamer callbacks via
    // queued invocation on the main thread).
    void handleDataChannelMessage(const QString& message);

public slots:
    void onFrameTick();
    void publishAnswer();
    void onGstPromiseDone(int kind, bool ok, const QString& sdpText);
    void handlePromiseReply(int kind, int gen, bool ok, const QString& sdpText);
    void onLocalIceCandidate(int mline, const QString& candidate);
    void onIceConnectionStateChanged(int state);

signals:
    void runningChanged(bool running);
    void clientConnected();
    void clientDisconnected();
    void stateChanged(const QString& state);
    void logMessage(const QString& message);

private:
    struct Impl;
    std::unique_ptr<Impl> d;

    void setState(const QString& state);
    void handleMouseJson(const QJsonObject& obj);
    void handleKeyboardJson(const QJsonObject& obj);
    void releaseInput();
    bool buildGstPipeline(const QString& codec, int payloadType, int videoMline);
    void stopGstPipeline();

    WebRtcServerConfig m_config;
    CameraManager* m_cameraManager = nullptr;
    WebRtcSignalingServer* m_signaling = nullptr;
    QTimer* m_timer = nullptr;
    QTimer* m_answerTimer = nullptr;
    QElapsedTimer m_uptime;
    bool m_running = false;
    quint16 m_port = 0;
    QString m_bindAddress;
    QString m_state = QStringLiteral("idle");
    QString m_codecName;
    QString m_encoderName;
    bool m_peerConnected = false;
    quint64 m_framesSent = 0;
    int m_framesPushed = 0;
    int m_lastButtonMask = 0;
    int m_lastHidX = -1;
    int m_lastHidY = -1;
    bool m_answerReady = false;
    bool m_answerPublished = false;
    QString m_answerSdp;
    struct Candidate { QString candidate; QString sdpMid; int mline = 0; };
    QList<Candidate> m_localCandidates;
    QList<Candidate> m_remoteCandidates;
    bool m_remoteDescriptionSet = false;
};

#endif // WEBRTC_SERVER_H
