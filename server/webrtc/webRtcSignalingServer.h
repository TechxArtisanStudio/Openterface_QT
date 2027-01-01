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

#ifndef WEBRTC_SIGNALING_SERVER_H
#define WEBRTC_SIGNALING_SERVER_H

#include <QByteArray>
#include <QHash>
#include <QHostAddress>
#include <QJsonObject>
#include <QObject>
#include <QString>

class QTcpServer;
class QTcpSocket;
class WebRtcServer;

/**
 * Minimal HTTP/1.1 signaling server for the built-in WebRTC server.
 *
 * Protocol-compatible with the Openterface Android app's WebRtcSignalingServer
 * and its bundled browser client:
 *   GET  / /index.html /assets/* /keymod.js /keymod.wasm  -> static web client
 *   POST /offer  {type:"offer", sdp}         -> {status:"processing", ...}
 *   GET  /sdp                                -> {type:"answer", sdp, candidates:[...]} or {status:"waiting"}
 *   POST /ice    {candidate, sdpMid, sdpMLineIndex}
 *   GET  /status                             -> {state, port, ...}
 *   POST /input                              -> {status:"ok"} (compat stub)
 *
 * Access token (optional, empty disables auth) may be supplied as ?token=...,
 * X-Openterface-Token header or Authorization: Bearer <token>.
 */
class WebRtcSignalingServer : public QObject {
    Q_OBJECT

public:
    explicit WebRtcSignalingServer(WebRtcServer* server, QObject* parent = nullptr);
    ~WebRtcSignalingServer() override;

    bool start(const QHostAddress& address, quint16 port, const QString& token);
    void stop();

    bool isListening() const;
    quint16 port() const;
    QString token() const { return m_token; }
    void setToken(const QString& token) { m_token = token; }

signals:
    void logMessage(const QString& message);

private slots:
    void onNewConnection();
    void onReadyRead();
    void onDisconnected();

private:
    struct Conn {
        QByteArray buffer;
        bool handled = false;
    };

    void handleRequest(QTcpSocket* socket, Conn& conn);
    bool checkAuth(const QString& path, const QHash<QByteArray, QByteArray>& headers) const;
    void sendResponse(QTcpSocket* socket, int status, const QByteArray& contentType,
                      const QByteArray& body, const QByteArray& extraHeaders = QByteArray());
    void sendJson(QTcpSocket* socket, int status, const QJsonObject& obj,
                  const QByteArray& extraHeaders = QByteArray());
    QByteArray serveStatic(const QString& path, QByteArray& contentType) const;

    WebRtcServer* m_server = nullptr;
    QTcpServer* m_tcp = nullptr;
    QString m_token;
    QHash<QTcpSocket*, Conn> m_conns;
};

#endif // WEBRTC_SIGNALING_SERVER_H
