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

#ifndef VNC_CLIENT_H
#define VNC_CLIENT_H

#include <QObject>
#include <QByteArray>
#include <QRect>
#include <QSize>
#include <QString>
#include <QVector>

#include "vncConstants.h"
#include "vncPixelFormat.h"
#include "vncEncoding.h"

class QTcpSocket;
class VncServer;
class VncFramebuffer;

/**
 * One connected VNC (RFB) client: handshake, security, encodings, frame
 * updates and input events.  Lives in the server's (main) thread.
 */
class VncClient : public QObject {
    Q_OBJECT

public:
    VncClient(QTcpSocket* socket, VncServer* server, quint64 id);
    ~VncClient() override;

    quint64 id() const { return m_id; }
    QString peerAddress() const;
    bool isReady() const { return m_state == State::Normal; }
    bool hasPendingRequest() const { return m_pendingRequest; }

    /// Send "RFB 003.008\n" and start the handshake.
    void start();
    void closeClient();

    /// Merge the server framebuffer's dirty tiles into this client's map.
    void accumulateDirty(const VncFramebuffer& fb);

    /**
     * Serve a pending FramebufferUpdateRequest from the current framebuffer.
     * Returns true if a FramebufferUpdate was written to the socket.
     */
    bool sendFramebufferUpdate(const VncFramebuffer& fb, bool forceFull = false);

    QString encodingName() const;
    quint64 framesSent() const { return m_framesSent; }
    quint64 bytesSent() const { return m_bytesSent; }

signals:
    void finished(VncClient* self);

private slots:
    void onReadyRead();
    void onDisconnected();
    void onSocketError();

private:
    enum class State {
        Version,
        Security,
        Challenge,
        ClientInit,
        Normal,
        Closed,
    };

    void processBuffer();
    bool processNormal();
    void sendSecurityFailure(const QString& reason);
    void sendServerInit();
    void handleSetPixelFormat(const char* data);
    void handleSetEncodings(const char* data, int count);
    void selectEncoding();
    qint32 fallbackEncoding() const;
    bool jpegPixelFormatOk() const;
    bool encodeRectPayload(QByteArray& payload, const VncPixelBuffer& pb,
                           const QRect& rect, qint32 encoding);
    void packFrame(const QImage& rgb32);
    void writeBytes(const QByteArray& data);

    QTcpSocket* m_socket = nullptr;
    VncServer* m_server = nullptr;
    quint64 m_id = 0;

    QByteArray m_buf;
    State m_state = State::Version;
    int m_minor = 8;
    QByteArray m_challenge;
    VncPixelFormat m_pixelFormat;
    bool m_shared = false;

    // Pending FramebufferUpdateRequest
    bool m_pendingRequest = false;
    bool m_incremental = true;
    QRect m_requestRegion; // invalid = whole framebuffer

    // Negotiated encodings
    bool m_supportsRaw = true;
    bool m_supportsHextile = false;
    bool m_supportsZlib = false;
    bool m_supportsZrle = false;
    bool m_supportsTight = false;
    bool m_supportsDesktopSize = false;
    qint32 m_selectedEncoding = Vnc::EncRaw;
    int m_clientJpegQuality = 0; // from Tight JPEG quality pseudo-encoding (0 = unset)

    // Size announced to the client (via ServerInit or DesktopSize)
    QSize m_sentSize;

    // Per-client dirty tile map (so slow or idle clients never miss changes)
    QVector<quint8> m_dirtyTiles;
    int m_dirtyTilesX = 0;
    int m_dirtyTilesY = 0;
    bool m_fullDirty = true;

#ifdef OPF_VNC_HAVE_ZLIB
    VncEncoding::ZlibStream m_zrleStream;
    VncEncoding::ZlibStream m_zlibStream;
#endif

    // Repacked frame for non-native client pixel formats
    QByteArray m_packedFrame;
    QSize m_packedSize;
    bool m_packedFrameValid = false;

    // Stats
    quint64 m_framesSent = 0;
    quint64 m_bytesSent = 0;
};

#endif // VNC_CLIENT_H
