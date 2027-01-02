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

#ifndef VNC_CLIENT_WORKER_H
#define VNC_CLIENT_WORKER_H

#include <QObject>
#include <QTcpSocket>
#include <QImage>
#include <QByteArray>
#include <QSize>
#include <QString>

#ifdef OPF_VNC_HAVE_ZLIB
#include <zlib.h>
#endif

/**
 * RFB 3.3 / 3.7 / 3.8 client protocol engine. Lives in a dedicated worker
 * thread: all socket I/O and framebuffer decoding happen there; decoded
 * QImages are emitted to the GUI thread through queued signals, and input is
 * queued back with invokeMethod().
 *
 * Requests the native 32bpp RGB32 little-endian pixel format
 * (R shift 16, G 8, B 0) and the Tight(JPEG)/ZRLE/Zlib/Hextile/CopyRect/Raw
 * encodings (Tight/ZRLE/Zlib only when zlib is available).
 */
class VncClientWorker : public QObject
{
    Q_OBJECT
public:
    explicit VncClientWorker(const QString &host, quint16 port, const QString &password);
    ~VncClientWorker() override;

public slots:
    void start();
    void stop();
    void sendPointer(int x16, int y16, int vncMask);
    void sendKey(quint32 keysym, bool down);

signals:
    void connected(const QString &desktopName, const QSize &size);
    void sizeChanged(const QSize &size);
    void frameReady(const QImage &frame);
    void statsUpdated(qint64 updates, qint64 bytesReceived, const QString &encoding);
    void errorOccurred(const QString &message);
    void closed();

private slots:
    void onSocketConnected();
    void onSocketReadyRead();
    void onSocketDisconnected();
    void onSocketError(QAbstractSocket::SocketError socketError);

private:
    enum class Phase {
        Idle,
        Version,
        Security,
        VncAuthChallenge,
        SecurityResult,
        FailureReason,
        ServerInit,
        Normal,
        Fatal
    };

    enum class SizeResult { Ok, NeedMore, Error };

    void processBuffer();
    bool parseNormal();
    bool finishUpdate();
    void fail(const QString &message);
    void closeSocket();

    void writeRaw(const QByteArray &data);
    void sendClientInit();
    void sendSetPixelFormat();
    void sendSetEncodings();
    void sendFbur(bool incremental, int x, int y, int w, int h);

    // Framebuffer drawing helpers (all coordinates already validated)
    void fillRectRgb(int x, int y, int w, int h, uchar r, uchar g, uchar b);
    void blitRaw32(int x, int y, int w, int h, const uchar *p, int srcStride);
    void blitImage(int x, int y, int w, int h, const QImage &img);

    bool decodeRect(qint32 encoding, int x, int y, int w, int h,
                    const uchar *payload, int payloadLen);
    bool decodeRaw(int x, int y, int w, int h, const uchar *p, int len);
    bool decodeCopyRect(int x, int y, int w, int h, const uchar *p, int len);
    bool decodeHextile(int x, int y, int w, int h, const uchar *p, int len);

    SizeResult payloadSize(qint32 encoding, const uchar *p, int avail,
                           int w, int h, int *total);
    SizeResult hextilePayloadSize(const uchar *p, int avail, int w, int h, int *total);
    SizeResult tightPayloadSize(const uchar *p, int avail, int w, int h, int *total);

#ifdef OPF_VNC_HAVE_ZLIB
    bool ensureStream(z_stream &zs, bool &inited);
    void resetStream(z_stream &zs, bool &inited);
    void endStreams();
    bool inflateStream(z_stream &zs, bool &inited, const uchar *in, int inLen,
                       QByteArray &out, int expected);
    bool decodeZlib(int x, int y, int w, int h, const uchar *p, int len);
    bool decodeZrle(int x, int y, int w, int h, const uchar *p, int len);
    bool decodeTight(int x, int y, int w, int h, const uchar *p, int len);

    z_stream m_zrleZ {};
    z_stream m_zlibZ {};
    z_stream m_tightZ[4] {};
    bool m_zrleInit = false;
    bool m_zlibInit = false;
    bool m_tightInit[4] = {false, false, false, false};
    QByteArray m_inflateBuf;
    QByteArray m_tightBuf;
#endif

    QString m_host;
    quint16 m_port = 5900;
    QString m_password;

    QTcpSocket *m_socket = nullptr;
    QByteArray m_in;

    Phase m_phase = Phase::Idle;
    int m_minor = 8;
    int m_secChosen = 0;
    quint32 m_reasonLen = 0;
    bool m_reasonLenKnown = false;

    QString m_desktopName;
    QImage m_fb;

    bool m_inFbu = false;
    int m_rectsRemaining = 0;

    bool m_closedEmitted = false;
    qint64 m_updates = 0;
    qint64 m_bytesTotal = 0;
    QString m_lastEncoding;
};

#endif // VNC_CLIENT_WORKER_H
