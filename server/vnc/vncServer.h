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

#ifndef VNC_SERVER_H
#define VNC_SERVER_H

#include <QObject>
#include <QElapsedTimer>
#include <QHash>
#include <QHostAddress>
#include <QPoint>
#include <QSize>
#include <QString>
#include <QStringList>
#include <QVector>

#include "vncConstants.h"
#include "vncFramebuffer.h"
#include "piJpegEncoder.h"

class QTcpServer;
class QTcpSocket;
class QTimer;
class CameraManager;
class VncClient;

/**
 * Built-in VNC (RFB 3.8) server for OpenterfaceQT.
 *
 * Re-exports the KVM target's video stream (CameraManager::getLatestOriginalFrame)
 * to VNC clients and routes pointer/keyboard input from those clients to the
 * target through HostManager (MouseManager / KeyboardManager), mirroring the
 * VNC server feature of the Openterface Android app.
 */
class VncServer : public QObject {
    Q_OBJECT

public:
    explicit VncServer(QObject* parent = nullptr);
    ~VncServer() override;

    void setCameraManager(CameraManager* cameraManager);

    /**
     * Start listening. Stops any previous instance first.
     * @param port        TCP port (0 = ephemeral, useful for tests)
     * @param bindAddress Interface to bind (Any = 0.0.0.0)
     * @param password    Empty = security type None, otherwise VNC DES auth
     * @param fps         Frame push rate (1..60)
     * @param encoding    "auto", "zrle", "zlib", "hextile" or "raw"
     */
    bool start(quint16 port = Vnc::kDefaultPort,
               const QHostAddress& bindAddress = QHostAddress::Any,
               const QString& password = QString(),
               int fps = Vnc::kDefaultFps,
               const QString& encoding = QStringLiteral("auto"));
    void stop();

    bool isRunning() const { return m_running; }
    quint16 port() const { return m_port; }
    QString bindAddress() const { return m_bindAddress; }
    bool hasPassword() const { return !m_password.isEmpty(); }
    QString password() const { return m_password; }
    int fps() const { return m_fps; }
    QString encoding() const { return m_encoding; }
    QString encodingPreference() const { return m_encoding; }

    /**
     * Raspberry Pi hardware JPEG encoder used for Tight encoding (JPEG
     * sub-rectangles). When enabled and /dev/video31 (bcm2835-codec-encode_image)
     * is present, VNC clients that support Tight receive full-frame JPEG updates
     * encoded in hardware; all other clients/updates use the software encoders.
     * Disabled or unavailable => transparent fallback to ZRLE/Zlib/Hextile/Raw.
     */
    void setHardwareJpeg(bool enabled, int quality = 75,
                         const QString& device = QStringLiteral("/dev/video31"));
    bool hardwareJpegEnabled() const { return m_hwJpegEnabled; }
    bool hardwareJpegActive() const { return m_jpegEncoder.isOpen(); }
    int jpegQuality() const { return m_jpegQuality; }
    QString encoderName() const;
    bool encodeJpegFrame(const QImage& rgb32, int quality, QByteArray& out);
    quint64 jpegFrames() const { return m_jpegEncoder.frames(); }
    qint64 jpegAvgMs() const;

    int clientCount() const { return m_clients.size(); }
    bool isClientConnected() const { return !m_clients.isEmpty(); }
    QStringList clientAddresses() const;
    QString connectedClientIp() const;
    /**
     * Current framebuffer size. If the server is running but no frame has been
     * captured yet, this refreshes from CameraManager so callers (status
     * tools, ServerInit) see the real target resolution even with no clients.
     */
    QSize resolution();
    quint64 framesCaptured() const { return m_framesCaptured; }
    quint64 framesSent() const;
    quint64 bytesSent() const;
    qint64 uptimeSeconds() const;

    const VncFramebuffer& framebuffer() const { return m_fb; }

    // --- Input from clients (called by VncClient) ---
    void handlePointerEvent(VncClient* client, quint8 buttonMask, quint16 x, quint16 y);
    void handleKeyEvent(VncClient* client, bool down, quint32 keysym);
    void onClientUpdateRequest(VncClient* client);
    void onClientClosed(VncClient* client);

signals:
    void clientConnected(const QString& ip);
    void clientDisconnected(const QString& ip);
    void runningChanged(bool running);
    void logMessage(const QString& message);

private slots:
    void onNewConnection();
    void onTick();

private:
    void servePendingClients();
    bool refreshFramebuffer();
    void releaseClientInput(VncClient* client);
    QString normalizedEncoding(const QString& enc) const;

    CameraManager* m_cameraManager = nullptr;
    QTcpServer* m_tcpServer = nullptr;
    QTimer* m_timer = nullptr;
    VncFramebuffer m_fb;

    bool m_running = false;
    quint16 m_port = Vnc::kDefaultPort;
    QString m_bindAddress = QStringLiteral("0.0.0.0");
    QString m_password;
    int m_fps = Vnc::kDefaultFps;
    QString m_encoding = QStringLiteral("auto");

    bool m_hwJpegEnabled = true;
    int m_jpegQuality = 75;
    QString m_jpegDevice = QStringLiteral("/dev/video31");
    PiJpegEncoder m_jpegEncoder;

    QVector<VncClient*> m_clients;
    quint64 m_nextClientId = 1;

    // Per-client pointer state (wheel edge detection, move dedup)
    QHash<VncClient*, quint8> m_lastButtonMask;
    QHash<VncClient*, QPoint> m_lastHidPos;

    // Stats
    QElapsedTimer m_startedAt;
    quint64 m_framesCaptured = 0;
};

#endif // VNC_SERVER_H
