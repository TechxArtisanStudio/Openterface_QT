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

#include "vncclientworker.h"
#include "../vnc/vncAuth.h"
#include "../vnc/vncPixelFormat.h"

#include <QLoggingCategory>
#include <QMetaObject>
#include <QImage>
#include <algorithm>
#include <cstring>

Q_LOGGING_CATEGORY(log_vnc_client_worker, "opf.client.vnc")

namespace {

constexpr qint32 kEncRaw = 0;
constexpr qint32 kEncCopyRect = 1;
constexpr qint32 kEncHextile = 5;
constexpr qint32 kEncZlib = 6;
constexpr qint32 kEncTight = 7;
constexpr qint32 kEncZrle = 16;
constexpr qint32 kEncDesktopSize = -223;

inline quint16 rd16(const uchar *p)
{
    return static_cast<quint16>((static_cast<quint16>(p[0]) << 8) | p[1]);
}

inline quint32 rd32(const uchar *p)
{
    return (static_cast<quint32>(p[0]) << 24) |
           (static_cast<quint32>(p[1]) << 16) |
           (static_cast<quint32>(p[2]) << 8) |
           static_cast<quint32>(p[3]);
}

inline qint32 rd32s(const uchar *p)
{
    return static_cast<qint32>(rd32(p));
}

inline void appendU16(QByteArray &out, quint16 v)
{
    out.append(static_cast<char>((v >> 8) & 0xFF));
    out.append(static_cast<char>(v & 0xFF));
}

inline void appendU32(QByteArray &out, quint32 v)
{
    out.append(static_cast<char>((v >> 24) & 0xFF));
    out.append(static_cast<char>((v >> 16) & 0xFF));
    out.append(static_cast<char>((v >> 8) & 0xFF));
    out.append(static_cast<char>(v & 0xFF));
}

// Tight compact length: 1-3 bytes, 7 bits per byte little-endian groups.
// Returns false when more bytes are needed.
bool readCompact(const uchar *p, int avail, int &len, int &bytes)
{
    if (avail < 1) return false;
    quint32 v = p[0] & 0x7Fu;
    bytes = 1;
    if (p[0] & 0x80u) {
        if (avail < 2) return false;
        v |= static_cast<quint32>(p[1] & 0x7Fu) << 7;
        bytes = 2;
        if (p[1] & 0x80u) {
            if (avail < 3) return false;
            v |= static_cast<quint32>(p[2]) << 14;
            bytes = 3;
        }
    }
    if (v > 64u * 1024u * 1024u) return false;
    len = static_cast<int>(v);
    return true;
}

inline QRgb tpixelToRgb(const uchar *p)
{
    // Native RFB 32bpp little-endian, R shift 16 / G 8 / B 0:
    // the 3 compact bytes on the wire are B, G, R.
    return qRgb(p[2], p[1], p[0]);
}

inline QRgb raw32ToRgb(const uchar *p)
{
    return qRgb(p[2], p[1], p[0]);
}

} // namespace

VncClientWorker::VncClientWorker(const QString &host, quint16 port, const QString &password)
    : QObject(nullptr)
    , m_host(host)
    , m_port(port)
    , m_password(password)
{
}

VncClientWorker::~VncClientWorker()
{
#ifdef OPF_VNC_HAVE_ZLIB
    endStreams();
#endif
    if (m_socket) {
        m_socket->disconnect(this);
        m_socket->abort();
        m_socket->deleteLater();
        m_socket = nullptr;
    }
}

void VncClientWorker::start()
{
    if (m_socket) {
        m_socket->disconnect(this);
        m_socket->abort();
        m_socket->deleteLater();
        m_socket = nullptr;
    }
    m_in.clear();
    m_closedEmitted = false;
    m_phase = Phase::Version;
    m_minor = 8;
    m_secChosen = 0;
    m_reasonLen = 0;
    m_reasonLenKnown = false;
    m_desktopName.clear();
    m_fb = QImage();
    m_inFbu = false;
    m_rectsRemaining = 0;
    m_updates = 0;
    m_bytesTotal = 0;
    m_lastEncoding.clear();
#ifdef OPF_VNC_HAVE_ZLIB
    endStreams();
#endif

    m_socket = new QTcpSocket(this);
    connect(m_socket, &QTcpSocket::connected, this, &VncClientWorker::onSocketConnected);
    connect(m_socket, &QTcpSocket::readyRead, this, &VncClientWorker::onSocketReadyRead);
    connect(m_socket, &QTcpSocket::disconnected, this, &VncClientWorker::onSocketDisconnected);
    connect(m_socket, &QTcpSocket::errorOccurred, this, &VncClientWorker::onSocketError);
    m_socket->connectToHost(m_host, m_port);
}

void VncClientWorker::stop()
{
    if (m_phase != Phase::Fatal) {
        m_phase = Phase::Idle;
    }
    closeSocket();
}

void VncClientWorker::closeSocket()
{
    if (m_socket) {
        m_socket->disconnect(this);
        m_socket->abort();
        m_socket->deleteLater();
        m_socket = nullptr;
    }
    if (!m_closedEmitted) {
        m_closedEmitted = true;
        emit closed();
    }
}

void VncClientWorker::fail(const QString &message)
{
    if (m_phase == Phase::Fatal) return;
    m_phase = Phase::Fatal;
    qCWarning(log_vnc_client_worker) << "VNC client error:" << message;
    emit errorOccurred(message);
    closeSocket();
}

void VncClientWorker::onSocketConnected()
{
    qCDebug(log_vnc_client_worker) << "TCP connected to" << m_host << m_port;
    // The server speaks first with the RFB version greeting.
}

void VncClientWorker::onSocketReadyRead()
{
    if (!m_socket) return;
    const QByteArray chunk = m_socket->readAll();
    if (!chunk.isEmpty()) {
        m_in.append(chunk);
        processBuffer();
    }
}

void VncClientWorker::onSocketDisconnected()
{
    if (m_phase == Phase::Fatal) {
        closeSocket();
        return;
    }
    if (m_phase == Phase::Normal) {
        qCDebug(log_vnc_client_worker) << "VNC server closed the connection";
        m_phase = Phase::Idle;
        closeSocket();
    } else {
        fail(QStringLiteral("Server closed the connection"));
    }
}

void VncClientWorker::onSocketError(QAbstractSocket::SocketError socketError)
{
    if (!m_socket) return;
    if (m_phase == Phase::Fatal || m_phase == Phase::Idle) return;
    if (socketError == QAbstractSocket::RemoteHostClosedError) {
        // handled by onSocketDisconnected as well; report a useful message here
        if (m_phase != Phase::Normal) {
            fail(QStringLiteral("Server closed the connection"));
        }
        return;
    }
    if (socketError == QAbstractSocket::OperationError) return;
    fail(m_socket->errorString());
}

void VncClientWorker::writeRaw(const QByteArray &data)
{
    if (m_socket && m_socket->state() == QAbstractSocket::ConnectedState) {
        m_socket->write(data);
    }
}

void VncClientWorker::sendPointer(int x16, int y16, int vncMask)
{
    if (m_phase != Phase::Normal || !m_socket || m_socket->state() != QAbstractSocket::ConnectedState) return;
    QByteArray msg;
    msg.reserve(6);
    msg.append(static_cast<char>(5));
    msg.append(static_cast<char>(vncMask & 0xFF));
    appendU16(msg, static_cast<quint16>(qBound(0, x16, 65535)));
    appendU16(msg, static_cast<quint16>(qBound(0, y16, 65535)));
    m_socket->write(msg);
    m_socket->flush();
}

void VncClientWorker::sendKey(quint32 keysym, bool down)
{
    if (m_phase != Phase::Normal || !m_socket || m_socket->state() != QAbstractSocket::ConnectedState) return;
    QByteArray msg;
    msg.reserve(8);
    msg.append(static_cast<char>(4));
    msg.append(static_cast<char>(down ? 1 : 0));
    msg.append(static_cast<char>(0));
    msg.append(static_cast<char>(0));
    appendU32(msg, keysym);
    m_socket->write(msg);
    m_socket->flush();
}

void VncClientWorker::sendClientInit()
{
    QByteArray msg(1, static_cast<char>(1)); // shared = 1
    writeRaw(msg);
}

void VncClientWorker::sendSetPixelFormat()
{
    QByteArray msg;
    msg.reserve(20);
    msg.append(static_cast<char>(0));
    msg.append(3, '\0');
    msg.append(VncPixelFormat::native().toBytes());
    writeRaw(msg);
}

void VncClientWorker::sendSetEncodings()
{
    QList<qint32> encodings;
    encodings << kEncTight;
#ifdef OPF_VNC_HAVE_ZLIB
    encodings << kEncZrle << kEncZlib;
#endif
    encodings << kEncHextile << kEncCopyRect << kEncRaw << kEncDesktopSize;

    QByteArray msg;
    msg.reserve(4 + encodings.size() * 4);
    msg.append(static_cast<char>(2));
    msg.append(static_cast<char>(0));
    appendU16(msg, static_cast<quint16>(encodings.size()));
    for (qint32 e : encodings) {
        appendU32(msg, static_cast<quint32>(e));
    }
    writeRaw(msg);
}

void VncClientWorker::sendFbur(bool incremental, int x, int y, int w, int h)
{
    QByteArray msg;
    msg.reserve(10);
    msg.append(static_cast<char>(3));
    msg.append(static_cast<char>(incremental ? 1 : 0));
    appendU16(msg, static_cast<quint16>(x));
    appendU16(msg, static_cast<quint16>(y));
    appendU16(msg, static_cast<quint16>(w));
    appendU16(msg, static_cast<quint16>(h));
    if (m_socket && m_socket->state() == QAbstractSocket::ConnectedState) {
        m_socket->write(msg);
    }
}

void VncClientWorker::processBuffer()
{
    if (m_phase == Phase::Idle || m_phase == Phase::Fatal) return;

    for (;;) {
        switch (m_phase) {
        case Phase::Version: {
            if (m_in.size() < 12) return;
            const QByteArray ver = m_in.left(12);
            m_in.remove(0, 12);
            if (!ver.startsWith("RFB ")) {
                fail(QStringLiteral("Not an RFB server (bad greeting)"));
                return;
            }
            bool ok = false;
            const int major = ver.mid(4, 3).toInt(&ok);
            if (!ok) {
                fail(QStringLiteral("Bad RFB version greeting"));
                return;
            }
            const int minor = ver.mid(8, 3).toInt(&ok);
            if (!ok) {
                fail(QStringLiteral("Bad RFB version greeting"));
                return;
            }
            if (major > 3 || (major == 3 && minor >= 8)) {
                m_minor = 8;
                writeRaw(QByteArrayLiteral("RFB 003.008\n"));
            } else if (major == 3 && minor >= 7) {
                m_minor = 7;
                writeRaw(QByteArrayLiteral("RFB 003.007\n"));
            } else {
                m_minor = 3;
                writeRaw(QByteArrayLiteral("RFB 003.003\n"));
            }
            m_phase = Phase::Security;
            continue;
        }
        case Phase::Security: {
            if (m_minor == 3) {
                if (m_in.size() < 4) return;
                const quint32 type = rd32(reinterpret_cast<const uchar *>(m_in.constData()));
                m_in.remove(0, 4);
                if (type == 0) {
                    m_phase = Phase::FailureReason;
                    m_reasonLenKnown = false;
                    continue;
                }
                if (type == 1) {
                    m_secChosen = 1;
                    sendClientInit();
                    m_phase = Phase::ServerInit;
                    continue;
                }
                if (type == 2) {
                    m_secChosen = 2;
                    m_phase = Phase::VncAuthChallenge;
                    continue;
                }
                fail(QStringLiteral("Unsupported RFB 3.3 security type %1").arg(type));
                return;
            }
            if (m_in.size() < 1) return;
            const int count = static_cast<uchar>(m_in.at(0));
            if (count == 0) {
                if (m_in.size() < 5) return;
                const quint32 rlen = rd32(reinterpret_cast<const uchar *>(m_in.constData()) + 1);
                if (static_cast<quint32>(m_in.size()) < 5 + rlen || rlen > 4096) return;
                const QString reason = QString::fromUtf8(m_in.constData() + 5, static_cast<int>(rlen));
                m_in.remove(0, 5 + static_cast<int>(rlen));
                fail(reason.isEmpty() ? QStringLiteral("Connection refused by server") : reason);
                return;
            }
            if (m_in.size() < 1 + count) return;
            QList<int> types;
            for (int i = 0; i < count; ++i) {
                types.append(static_cast<uchar>(m_in.at(1 + i)));
            }
            m_in.remove(0, 1 + count);

            const bool hasVncAuth = types.contains(2);
            const bool hasNone = types.contains(1);
            int chosen = 0;
            if (hasVncAuth && (!hasNone || !m_password.isEmpty())) chosen = 2;
            else if (hasNone) chosen = 1;
            else if (hasVncAuth) chosen = 2;
            if (chosen == 0) {
                QStringList names;
                for (int t : types) names << QString::number(t);
                fail(QStringLiteral("No supported security type (server offers: %1)")
                         .arg(names.join(QStringLiteral(", "))));
                return;
            }
            m_secChosen = chosen;
            const char c = static_cast<char>(chosen);
            writeRaw(QByteArray(&c, 1));
            if (chosen == 2) {
                m_phase = Phase::VncAuthChallenge;
            } else if (m_minor >= 8) {
                m_phase = Phase::SecurityResult;
            } else {
                sendClientInit();
                m_phase = Phase::ServerInit;
            }
            continue;
        }
        case Phase::VncAuthChallenge: {
            if (m_in.size() < 16) return;
            const QByteArray challenge = m_in.left(16);
            m_in.remove(0, 16);
            const QByteArray response = VncAuth::encryptChallenge(m_password, challenge);
            writeRaw(response);
            m_phase = Phase::SecurityResult;
            continue;
        }
        case Phase::SecurityResult: {
            if (m_in.size() < 4) return;
            const quint32 result = rd32(reinterpret_cast<const uchar *>(m_in.constData()));
            m_in.remove(0, 4);
            if (result == 0) {
                sendClientInit();
                m_phase = Phase::ServerInit;
                continue;
            }
            if (m_minor >= 8) {
                m_phase = Phase::FailureReason;
                m_reasonLenKnown = false;
                continue;
            }
            fail(m_secChosen == 2 ? QStringLiteral("Authentication failed (wrong VNC password?)")
                                  : QStringLiteral("Connection rejected by server"));
            return;
        }
        case Phase::FailureReason: {
            if (!m_reasonLenKnown) {
                if (m_in.size() < 4) return;
                m_reasonLen = rd32(reinterpret_cast<const uchar *>(m_in.constData()));
                m_in.remove(0, 4);
                m_reasonLenKnown = true;
                if (m_reasonLen > 4096) {
                    fail(QStringLiteral("Connection rejected by server"));
                    return;
                }
            }
            if (static_cast<quint32>(m_in.size()) < m_reasonLen) return;
            const QString reason = QString::fromUtf8(m_in.constData(), static_cast<int>(m_reasonLen));
            m_in.remove(0, static_cast<int>(m_reasonLen));
            fail(reason.isEmpty() ? QStringLiteral("Connection rejected by server") : reason);
            return;
        }
        case Phase::ServerInit: {
            if (m_in.size() < 24) return;
            const uchar *p = reinterpret_cast<const uchar *>(m_in.constData());
            const int w = rd16(p);
            const int h = rd16(p + 2);
            const quint32 nameLen = rd32(p + 20);
            if (nameLen > 65536u) {
                fail(QStringLiteral("Invalid desktop name length"));
                return;
            }
            if (static_cast<quint32>(m_in.size()) < 24 + nameLen) return;
            m_desktopName = QString::fromUtf8(m_in.constData() + 24, static_cast<int>(nameLen));
            m_in.remove(0, 24 + static_cast<int>(nameLen));
            if (w <= 0 || h <= 0 || w > 16384 || h > 16384) {
                fail(QStringLiteral("Invalid framebuffer size %1x%2").arg(w).arg(h));
                return;
            }
            m_fb = QImage(w, h, QImage::Format_RGB32);
            if (m_fb.isNull()) {
                fail(QStringLiteral("Failed to allocate %1x%2 framebuffer").arg(w).arg(h));
                return;
            }
            m_fb.fill(Qt::black);
#ifdef OPF_VNC_HAVE_ZLIB
            endStreams();
#endif
            sendSetPixelFormat();
            sendSetEncodings();
            sendFbur(false, 0, 0, w, h);
            m_phase = Phase::Normal;
            qCInfo(log_vnc_client_worker) << "RFB session established:" << m_desktopName
                                          << w << "x" << h << "version 3." << m_minor;
            emit connected(m_desktopName, QSize(w, h));
            continue;
        }
        case Phase::Normal: {
            parseNormal();
            return;
        }
        case Phase::Idle:
        case Phase::Fatal:
            return;
        }
    }
}

bool VncClientWorker::finishUpdate()
{
    m_inFbu = false;
    m_rectsRemaining = 0;
    if (!m_fb.isNull()) {
        sendFbur(true, 0, 0, m_fb.width(), m_fb.height());
        ++m_updates;
        emit statsUpdated(m_updates, m_bytesTotal, m_lastEncoding);
        emit frameReady(m_fb);
    }
    return true;
}

bool VncClientWorker::parseNormal()
{
    while (m_phase == Phase::Normal) {
        if (!m_inFbu) {
            if (m_in.size() < 1) return true;
            const uchar type = static_cast<uchar>(m_in.at(0));
            if (type == 0) {
                if (m_in.size() < 4) return true;
                const int nrects = rd16(reinterpret_cast<const uchar *>(m_in.constData()) + 2);
                m_in.remove(0, 4);
                m_rectsRemaining = nrects;
                m_inFbu = true;
                if (nrects == 0) {
                    finishUpdate();
                    continue;
                }
            } else if (type == 1) { // SetColourMapEntries
                if (m_in.size() < 6) return true;
                const int n = rd16(reinterpret_cast<const uchar *>(m_in.constData()) + 4);
                const int total = 6 + n * 6;
                if (m_in.size() < total) return true;
                m_in.remove(0, total);
            } else if (type == 2) { // Bell
                m_in.remove(0, 1);
            } else if (type == 3) { // ServerCutText
                if (m_in.size() < 8) return true;
                const quint32 len = rd32(reinterpret_cast<const uchar *>(m_in.constData()) + 4);
                if (len > 16u * 1024u * 1024u) {
                    fail(QStringLiteral("Server cut text too large"));
                    return false;
                }
                const int total = 8 + static_cast<int>(len);
                if (m_in.size() < total) return true;
                m_in.remove(0, total);
            } else {
                fail(QStringLiteral("Unknown RFB server message type %1").arg(type));
                return false;
            }
        } else {
            while (m_rectsRemaining > 0) {
                if (m_in.size() < 12) return true;
                const uchar *hdr = reinterpret_cast<const uchar *>(m_in.constData());
                const int x = rd16(hdr);
                const int y = rd16(hdr + 2);
                const int w = rd16(hdr + 4);
                const int h = rd16(hdr + 6);
                const qint32 enc = rd32s(hdr + 8);

                int payload = 0;
                if (enc != kEncDesktopSize) {
                    const SizeResult sr = payloadSize(enc, hdr + 12, m_in.size() - 12, w, h, &payload);
                    if (sr == SizeResult::Error) {
                        fail(QStringLiteral("Unsupported or malformed RFB rect (encoding %1, %2x%3)")
                                 .arg(enc).arg(w).arg(h));
                        return false;
                    }
                    if (sr == SizeResult::NeedMore) return true;
                }
                const int total = 12 + payload;
                if (m_in.size() < total) return true;

                const bool ok = decodeRect(enc, x, y, w, h, hdr + 12, payload);
                if (!ok) return false;
                m_in.remove(0, total);
                m_bytesTotal += total;
                if (enc == kEncTight) m_lastEncoding = QStringLiteral("tight");
                else if (enc == kEncZrle) m_lastEncoding = QStringLiteral("zrle");
                else if (enc == kEncZlib) m_lastEncoding = QStringLiteral("zlib");
                else if (enc == kEncHextile) m_lastEncoding = QStringLiteral("hextile");
                else if (enc == kEncRaw) m_lastEncoding = QStringLiteral("raw");
                else if (enc == kEncCopyRect) m_lastEncoding = QStringLiteral("copyrect");
                else if (enc == kEncDesktopSize) m_lastEncoding = QStringLiteral("desktopsize");
                --m_rectsRemaining;
            }
            finishUpdate();
        }
    }
    return true;
}

// ===========================================================================
// Payload size computation (non-destructive)
// ===========================================================================

VncClientWorker::SizeResult VncClientWorker::payloadSize(qint32 encoding, const uchar *p,
                                                          int avail, int w, int h, int *total)
{
    if (w < 0 || h < 0 || w > 16384 || h > 16384) return SizeResult::Error;
    switch (encoding) {
    case kEncRaw: {
        const qint64 need = static_cast<qint64>(w) * h * 4;
        if (need > 64LL * 1024 * 1024) return SizeResult::Error;
        *total = static_cast<int>(need);
        return SizeResult::Ok;
    }
    case kEncCopyRect:
        *total = 4;
        return SizeResult::Ok;
    case kEncHextile:
        return hextilePayloadSize(p, avail, w, h, total);
    case kEncZlib:
    case kEncZrle: {
        if (avail < 4) return SizeResult::NeedMore;
        const quint32 len = rd32(p);
        if (len > 64u * 1024u * 1024u) return SizeResult::Error;
        *total = 4 + static_cast<int>(len);
        return SizeResult::Ok;
    }
    case kEncTight:
        return tightPayloadSize(p, avail, w, h, total);
    default:
        return SizeResult::Error;
    }
}

VncClientWorker::SizeResult VncClientWorker::hextilePayloadSize(const uchar *p, int avail,
                                                                 int w, int h, int *total)
{
    int pos = 0;
    for (int ty = 0; ty < h; ty += 16) {
        const int th = qMin(16, h - ty);
        for (int tx = 0; tx < w; tx += 16) {
            const int tw = qMin(16, w - tx);
            if (pos >= avail) return SizeResult::NeedMore;
            const uchar sub = p[pos++];
            if (sub > 30) return SizeResult::Error;
            if (sub & 0x01) {
                const int need = tw * th * 4;
                if (pos + need > avail) return SizeResult::NeedMore;
                pos += need;
                continue;
            }
            int need = 0;
            if (sub & 0x02) need += 4;
            if (sub & 0x04) need += 4;
            if (sub & 0x08) {
                if (pos >= avail) return SizeResult::NeedMore;
                const int n = p[pos];
                need += 1 + n * ((sub & 0x10) ? 6 : 2);
            }
            if (pos + need > avail) return SizeResult::NeedMore;
            pos += need;
        }
    }
    *total = pos;
    return SizeResult::Ok;
}

VncClientWorker::SizeResult VncClientWorker::tightPayloadSize(const uchar *p, int avail,
                                                               int w, int h, int *total)
{
    if (avail < 1) return SizeResult::NeedMore;
    int pos = 1;
    const uchar ctl = p[0];
    const uchar sub = static_cast<uchar>(ctl >> 4);

    if (sub == 0x08) { // fill
        if (avail < pos + 3) return SizeResult::NeedMore;
        *total = pos + 3;
        return SizeResult::Ok;
    }
    if (sub == 0x09 || sub == 0x0A) { // jpeg / png
        int clen = 0, cbytes = 0;
        if (!readCompact(p + pos, avail - pos, clen, cbytes)) {
            return (avail - pos < 3) ? SizeResult::NeedMore : SizeResult::Error;
        }
        pos += cbytes;
        if (pos + clen > 64 * 1024 * 1024) return SizeResult::Error;
        *total = pos + clen;
        return SizeResult::Ok;
    }
    if (sub & 0x08) {
        return SizeResult::Error; // unknown/illegal subencoding
    }

    // Basic compression (sub 0..7)
    int filter = 0;
    if (sub & 0x04) {
        if (avail <= pos) return SizeResult::NeedMore;
        filter = p[pos++];
    }
    int expected = 0;
    if (filter == 0 || filter == 2) {
        expected = w * h * 3;
    } else if (filter == 1) {
        if (avail <= pos) return SizeResult::NeedMore;
        const int numColors = static_cast<int>(p[pos]) + 1;
        pos += 1;
        const int palBytes = numColors * 3;
        if (avail < pos + palBytes) return SizeResult::NeedMore;
        pos += palBytes;
        const int bpp = (numColors <= 2) ? 1 : 8;
        const int rowBytes = (w * bpp + 7) / 8;
        expected = rowBytes * h;
    } else {
        return SizeResult::Error;
    }
    if (expected == 0) {
        *total = pos;
        return SizeResult::Ok;
    }
    if (expected < 12) {
        if (avail < pos + expected) return SizeResult::NeedMore;
        *total = pos + expected;
        return SizeResult::Ok;
    }
    int clen = 0, cbytes = 0;
    if (!readCompact(p + pos, avail - pos, clen, cbytes)) {
        return (avail - pos < 3) ? SizeResult::NeedMore : SizeResult::Error;
    }
    pos += cbytes;
    if (pos + clen > 64 * 1024 * 1024) return SizeResult::Error;
    *total = pos + clen;
    return SizeResult::Ok;
}

// ===========================================================================
// Framebuffer drawing
// ===========================================================================

void VncClientWorker::fillRectRgb(int x, int y, int w, int h, uchar r, uchar g, uchar b)
{
    const QRgb c = qRgb(r, g, b);
    for (int yy = 0; yy < h; ++yy) {
        QRgb *row = reinterpret_cast<QRgb *>(m_fb.scanLine(y + yy)) + x;
        std::fill(row, row + w, c);
    }
}

void VncClientWorker::blitRaw32(int x, int y, int w, int h, const uchar *p, int srcStride)
{
    for (int yy = 0; yy < h; ++yy) {
        const uchar *s = p + yy * srcStride;
        QRgb *d = reinterpret_cast<QRgb *>(m_fb.scanLine(y + yy)) + x;
        for (int xx = 0; xx < w; ++xx) {
            d[xx] = raw32ToRgb(s);
            s += 4;
        }
    }
}

void VncClientWorker::blitImage(int x, int y, int w, int h, const QImage &img)
{
    if (img.isNull() || w <= 0 || h <= 0) return;
    QImage src = img;
    if (src.format() != QImage::Format_RGB32) {
        src = src.convertToFormat(QImage::Format_RGB32);
    }
    if (src.width() != w || src.height() != h) {
        src = src.scaled(w, h, Qt::IgnoreAspectRatio, Qt::FastTransformation);
    }
    const int copyW = qMin(w, m_fb.width() - x);
    const int copyH = qMin(h, m_fb.height() - y);
    for (int yy = 0; yy < copyH; ++yy) {
        std::memcpy(reinterpret_cast<QRgb *>(m_fb.scanLine(y + yy)) + x,
                    reinterpret_cast<const QRgb *>(src.constScanLine(yy)),
                    static_cast<size_t>(copyW) * 4);
    }
}

bool VncClientWorker::decodeRect(qint32 encoding, int x, int y, int w, int h,
                                 const uchar *payload, int payloadLen)
{
    if (encoding == kEncDesktopSize) {
        if (w <= 0 || h <= 0 || w > 16384 || h > 16384) {
            fail(QStringLiteral("Invalid DesktopSize %1x%2").arg(w).arg(h));
            return false;
        }
        qCInfo(log_vnc_client_worker) << "Remote desktop resized to" << w << "x" << h;
        m_fb = QImage(w, h, QImage::Format_RGB32);
        if (m_fb.isNull()) {
            fail(QStringLiteral("Failed to allocate resized framebuffer"));
            return false;
        }
        m_fb.fill(Qt::black);
        emit sizeChanged(QSize(w, h));
        return true;
    }

    if (w <= 0 || h <= 0) return true;
    if (x < 0 || y < 0 || x + w > m_fb.width() || y + h > m_fb.height()) {
        fail(QStringLiteral("RFB rect out of bounds (%1,%2 %3x%4 on %5x%6)")
                 .arg(x).arg(y).arg(w).arg(h).arg(m_fb.width()).arg(m_fb.height()));
        return false;
    }

    switch (encoding) {
    case kEncRaw:
        return decodeRaw(x, y, w, h, payload, payloadLen);
    case kEncCopyRect:
        return decodeCopyRect(x, y, w, h, payload, payloadLen);
    case kEncHextile:
        return decodeHextile(x, y, w, h, payload, payloadLen);
#ifdef OPF_VNC_HAVE_ZLIB
    case kEncZlib:
        return decodeZlib(x, y, w, h, payload, payloadLen);
    case kEncZrle:
        return decodeZrle(x, y, w, h, payload, payloadLen);
    case kEncTight:
        return decodeTight(x, y, w, h, payload, payloadLen);
#endif
    default:
        fail(QStringLiteral("Unsupported RFB encoding %1").arg(encoding));
        return false;
    }
}

bool VncClientWorker::decodeRaw(int x, int y, int w, int h, const uchar *p, int len)
{
    if (len < w * h * 4) {
        fail(QStringLiteral("Short Raw rect payload"));
        return false;
    }
    blitRaw32(x, y, w, h, p, w * 4);
    return true;
}

bool VncClientWorker::decodeCopyRect(int x, int y, int w, int h, const uchar *p, int len)
{
    if (len < 4) {
        fail(QStringLiteral("Short CopyRect payload"));
        return false;
    }
    const int sx = rd16(p);
    const int sy = rd16(p + 2);
    if (sx < 0 || sy < 0 || sx + w > m_fb.width() || sy + h > m_fb.height()) {
        fail(QStringLiteral("CopyRect source out of bounds"));
        return false;
    }
    const QImage src = m_fb.copy(sx, sy, w, h);
    for (int yy = 0; yy < h; ++yy) {
        std::memcpy(reinterpret_cast<QRgb *>(m_fb.scanLine(y + yy)) + x,
                    reinterpret_cast<const QRgb *>(src.constScanLine(yy)),
                    static_cast<size_t>(w) * 4);
    }
    return true;
}

bool VncClientWorker::decodeHextile(int x0, int y0, int w, int h, const uchar *p, int len)
{
    int pos = 0;
    uchar bg[3] = {0, 0, 0};
    uchar fg[3] = {0, 0, 0};
    bool haveBg = false;
    bool haveFg = false;
    bool lastRaw = false;

    for (int ty = 0; ty < h; ty += 16) {
        const int th = qMin(16, h - ty);
        for (int tx = 0; tx < w; tx += 16) {
            const int tw = qMin(16, w - tx);
            if (pos >= len) {
                fail(QStringLiteral("Truncated Hextile rect"));
                return false;
            }
            const uchar sub = p[pos++];
            if (sub > 30) {
                fail(QStringLiteral("Illegal Hextile subencoding %1").arg(sub));
                return false;
            }
            const int x = x0 + tx;
            const int y = y0 + ty;

            if (sub == 0) {
                if (!lastRaw) {
                    if (haveBg) fillRectRgb(x, y, tw, th, bg[0], bg[1], bg[2]);
                    else fillRectRgb(x, y, tw, th, 0, 0, 0);
                }
                lastRaw = false;
                continue;
            }
            if (sub & 0x01) { // raw tile
                const int need = tw * th * 4;
                if (pos + need > len) {
                    fail(QStringLiteral("Truncated Hextile raw tile"));
                    return false;
                }
                blitRaw32(x, y, tw, th, p + pos, tw * 4);
                pos += need;
                lastRaw = true;
                continue;
            }
            lastRaw = false;
            if (sub & 0x02) {
                if (pos + 4 > len) { fail(QStringLiteral("Truncated Hextile background")); return false; }
                bg[0] = p[pos + 2]; bg[1] = p[pos + 1]; bg[2] = p[pos + 0];
                haveBg = true;
                pos += 4;
            }
            if (sub & 0x04) {
                if (pos + 4 > len) { fail(QStringLiteral("Truncated Hextile foreground")); return false; }
                fg[0] = p[pos + 2]; fg[1] = p[pos + 1]; fg[2] = p[pos + 0];
                haveFg = true;
                pos += 4;
            }
            if (haveBg) fillRectRgb(x, y, tw, th, bg[0], bg[1], bg[2]);
            else fillRectRgb(x, y, tw, th, 0, 0, 0);

            if (sub & 0x08) {
                if (pos >= len) { fail(QStringLiteral("Truncated Hextile subrect count")); return false; }
                const int n = p[pos++];
                const bool colored = (sub & 0x10) != 0;
                for (int s = 0; s < n; ++s) {
                    uchar cr, cg, cb;
                    if (colored) {
                        if (pos + 4 > len) { fail(QStringLiteral("Truncated Hextile subrect colour")); return false; }
                        cb = p[pos + 0]; cg = p[pos + 1]; cr = p[pos + 2];
                        pos += 4;
                    } else {
                        if (!haveFg) { fail(QStringLiteral("Hextile subrect without foreground")); return false; }
                        cr = fg[0]; cg = fg[1]; cb = fg[2];
                    }
                    if (pos + 2 > len) { fail(QStringLiteral("Truncated Hextile subrect")); return false; }
                    const uchar xy = p[pos++];
                    const uchar whb = p[pos++];
                    const int sx = xy >> 4;
                    const int sy = xy & 0x0F;
                    const int sw = (whb >> 4) + 1;
                    const int sh = (whb & 0x0F) + 1;
                    if (sx + sw > tw || sy + sh > th) {
                        fail(QStringLiteral("Hextile subrect out of tile bounds"));
                        return false;
                    }
                    fillRectRgb(x + sx, y + sy, sw, sh, cr, cg, cb);
                }
            }
        }
    }
    return true;
}

#ifdef OPF_VNC_HAVE_ZLIB

// ===========================================================================
// zlib helpers
// ===========================================================================

bool VncClientWorker::ensureStream(z_stream &zs, bool &inited)
{
    if (inited) return true;
    std::memset(&zs, 0, sizeof(zs));
    if (inflateInit(&zs) != Z_OK) return false;
    inited = true;
    return true;
}

void VncClientWorker::resetStream(z_stream &zs, bool &inited)
{
    if (inited) {
        inflateReset(&zs);
    }
}

void VncClientWorker::endStreams()
{
    if (m_zrleInit) { inflateEnd(&m_zrleZ); m_zrleInit = false; }
    if (m_zlibInit) { inflateEnd(&m_zlibZ); m_zlibInit = false; }
    for (int i = 0; i < 4; ++i) {
        if (m_tightInit[i]) { inflateEnd(&m_tightZ[i]); m_tightInit[i] = false; }
    }
}

bool VncClientWorker::inflateStream(z_stream &zs, bool &inited, const uchar *in, int inLen,
                                    QByteArray &out, int expected)
{
    if (!ensureStream(zs, inited)) return false;
    out.clear();
    if (inLen <= 0) {
        return expected <= 0;
    }
    zs.next_in = const_cast<Bytef *>(reinterpret_cast<const Bytef *>(in));
    zs.avail_in = static_cast<uInt>(inLen);

    char chunk[32768];
    for (;;) {
        zs.next_out = reinterpret_cast<Bytef *>(chunk);
        zs.avail_out = sizeof(chunk);
        const int ret = inflate(&zs, Z_SYNC_FLUSH);
        if (ret != Z_OK && ret != Z_STREAM_END && ret != Z_BUF_ERROR) {
            qCWarning(log_vnc_client_worker) << "zlib inflate error" << ret;
            return false;
        }
        const int produced = static_cast<int>(sizeof(chunk) - zs.avail_out);
        if (produced > 0) {
            out.append(chunk, produced);
        }
        if (ret == Z_STREAM_END) {
            inflateReset(&zs);
            break;
        }
        if (zs.avail_in == 0 && zs.avail_out > 0) break;
        if (ret == Z_BUF_ERROR && produced == 0) break;
    }
    if (expected > 0 && out.size() < expected) {
        qCWarning(log_vnc_client_worker) << "zlib short output" << out.size() << "expected" << expected;
        return false;
    }
    return true;
}

bool VncClientWorker::decodeZlib(int x, int y, int w, int h, const uchar *p, int len)
{
    if (len < 4) { fail(QStringLiteral("Short Zlib rect")); return false; }
    const quint32 clen = rd32(p);
    if (static_cast<quint32>(len - 4) < clen) { fail(QStringLiteral("Truncated Zlib rect")); return false; }
    const int expected = w * h * 4;
    if (!inflateStream(m_zlibZ, m_zlibInit, p + 4, static_cast<int>(clen), m_inflateBuf, expected)) {
        fail(QStringLiteral("Failed to decompress Zlib rect"));
        return false;
    }
    if (m_inflateBuf.size() < expected) {
        fail(QStringLiteral("Zlib rect decoded too short"));
        return false;
    }
    blitRaw32(x, y, w, h, reinterpret_cast<const uchar *>(m_inflateBuf.constData()), w * 4);
    return true;
}

bool VncClientWorker::decodeZrle(int x, int y, int w, int h, const uchar *p, int len)
{
    if (len < 4) { fail(QStringLiteral("Short ZRLE rect")); return false; }
    const quint32 clen = rd32(p);
    if (static_cast<quint32>(len - 4) < clen) { fail(QStringLiteral("Truncated ZRLE rect")); return false; }
    if (!inflateStream(m_zrleZ, m_zrleInit, p + 4, static_cast<int>(clen), m_inflateBuf, 0)) {
        fail(QStringLiteral("Failed to decompress ZRLE rect"));
        return false;
    }
    const uchar *d = reinterpret_cast<const uchar *>(m_inflateBuf.constData());
    const int dlen = m_inflateBuf.size();
    int pos = 0;

    auto readCpx = [&](QRgb &rgb) -> bool {
        if (pos + 3 > dlen) return false;
        rgb = tpixelToRgb(d + pos);
        pos += 3;
        return true;
    };
    auto fillRun = [&](int tx, int ty, int tw, int th, int startIdx, int count, QRgb c) {
        int idx = startIdx;
        int remaining = count;
        while (remaining > 0) {
            const int ry = idx / tw;
            const int rx = idx % tw;
            if (ry >= th) break;
            const int run = qMin(remaining, tw - rx);
            QRgb *row = reinterpret_cast<QRgb *>(m_fb.scanLine(y + ty + ry)) + (x + tx + rx);
            std::fill(row, row + run, c);
            idx += run;
            remaining -= run;
        }
    };

    for (int ty = 0; ty < h; ty += 64) {
        const int th = qMin(64, h - ty);
        for (int tx = 0; tx < w; tx += 64) {
            const int tw = qMin(64, w - tx);
            const int tileSize = tw * th;
            if (pos >= dlen) { fail(QStringLiteral("Truncated ZRLE tile data")); return false; }
            const uchar sub = d[pos++];

            if (sub == 0) { // raw CPIXELs
                if (pos + tileSize * 3 > dlen) { fail(QStringLiteral("Truncated ZRLE raw tile")); return false; }
                for (int yy = 0; yy < th; ++yy) {
                    QRgb *row = reinterpret_cast<QRgb *>(m_fb.scanLine(y + ty + yy)) + (x + tx);
                    for (int xx = 0; xx < tw; ++xx) {
                        row[xx] = tpixelToRgb(d + pos);
                        pos += 3;
                    }
                }
            } else if (sub == 1) { // solid
                if (pos + 3 > dlen) { fail(QStringLiteral("Truncated ZRLE solid tile")); return false; }
                const QRgb c = tpixelToRgb(d + pos);
                pos += 3;
                for (int yy = 0; yy < th; ++yy) {
                    QRgb *row = reinterpret_cast<QRgb *>(m_fb.scanLine(y + ty + yy)) + (x + tx);
                    std::fill(row, row + tw, c);
                }
            } else if (sub >= 2 && sub <= 16) { // packed palette
                const int palSize = sub;
                if (pos + palSize * 3 > dlen) { fail(QStringLiteral("Truncated ZRLE palette")); return false; }
                QRgb pal[16];
                for (int i = 0; i < palSize; ++i) {
                    pal[i] = tpixelToRgb(d + pos);
                    pos += 3;
                }
                const int bpp = (palSize <= 2) ? 1 : (palSize <= 4 ? 2 : 4);
                const int mask = (1 << bpp) - 1;
                const int rowBytes = (tw * bpp + 7) / 8;
                if (pos + rowBytes * th > dlen) { fail(QStringLiteral("Truncated ZRLE packed palette tile")); return false; }
                for (int yy = 0; yy < th; ++yy) {
                    const uchar *rowData = d + pos;
                    pos += rowBytes;
                    QRgb *row = reinterpret_cast<QRgb *>(m_fb.scanLine(y + ty + yy)) + (x + tx);
                    for (int xx = 0; xx < tw; ++xx) {
                        const int bitPos = xx * bpp;
                        const uchar byte = rowData[bitPos >> 3];
                        const int shift = 8 - bpp - (bitPos & 7);
                        const int idx = (byte >> shift) & mask;
                        if (idx >= palSize) { fail(QStringLiteral("ZRLE palette index out of range")); return false; }
                        row[xx] = pal[idx];
                    }
                }
            } else if (sub == 128) { // plain RLE
                int filled = 0;
                while (filled < tileSize) {
                    QRgb c;
                    if (!readCpx(c)) { fail(QStringLiteral("Truncated ZRLE RLE pixel")); return false; }
                    int run = 1;
                    for (;;) {
                        if (pos >= dlen) { fail(QStringLiteral("Truncated ZRLE RLE length")); return false; }
                        const uchar b = d[pos++];
                        run += b;
                        if (b != 255) break;
                    }
                    if (filled + run > tileSize) { fail(QStringLiteral("ZRLE RLE run overflow")); return false; }
                    fillRun(tx, ty, tw, th, filled, run, c);
                    filled += run;
                }
            } else if (sub >= 130) { // palette RLE
                const int palSize = sub - 128;
                if (pos + palSize * 3 > dlen) { fail(QStringLiteral("Truncated ZRLE palette RLE")); return false; }
                QRgb pal[128];
                for (int i = 0; i < palSize; ++i) {
                    pal[i] = tpixelToRgb(d + pos);
                    pos += 3;
                }
                int filled = 0;
                while (filled < tileSize) {
                    if (pos >= dlen) { fail(QStringLiteral("Truncated ZRLE palette RLE data")); return false; }
                    uchar b = d[pos++];
                    int idx = b;
                    int run = 1;
                    if (b & 0x80) {
                        idx = b & 0x7F;
                        for (;;) {
                            if (pos >= dlen) { fail(QStringLiteral("Truncated ZRLE palette RLE length")); return false; }
                            const uchar b2 = d[pos++];
                            run += b2;
                            if (b2 != 255) break;
                        }
                    }
                    if (idx >= palSize) { fail(QStringLiteral("ZRLE palette RLE index out of range")); return false; }
                    if (filled + run > tileSize) { fail(QStringLiteral("ZRLE palette RLE run overflow")); return false; }
                    fillRun(tx, ty, tw, th, filled, run, pal[idx]);
                    filled += run;
                }
            } else {
                fail(QStringLiteral("Unknown ZRLE subencoding %1").arg(sub));
                return false;
            }
        }
    }
    return true;
}

bool VncClientWorker::decodeTight(int x, int y, int w, int h, const uchar *p, int len)
{
    int pos = 0;
    if (pos >= len) { fail(QStringLiteral("Short Tight rect")); return false; }
    const uchar ctl = p[pos++];
    for (int i = 0; i < 4; ++i) {
        if (ctl & (1u << i)) {
            resetStream(m_tightZ[i], m_tightInit[i]);
        }
    }
    const uchar sub = static_cast<uchar>(ctl >> 4);

    if (sub == 0x08) { // fill
        if (pos + 3 > len) { fail(QStringLiteral("Short Tight fill rect")); return false; }
        const QRgb c = tpixelToRgb(p + pos);
        fillRectRgb(x, y, w, h, qRed(c), qGreen(c), qBlue(c));
        return true;
    }
    if (sub == 0x09 || sub == 0x0A) { // jpeg / png
        int clen = 0, cbytes = 0;
        if (!readCompact(p + pos, len - pos, clen, cbytes)) {
            fail(QStringLiteral("Bad Tight image length"));
            return false;
        }
        pos += cbytes;
        if (pos + clen > len) { fail(QStringLiteral("Truncated Tight image rect")); return false; }
        QImage img;
        const bool ok = img.loadFromData(p + pos, clen, sub == 0x09 ? "JPEG" : "PNG");
        pos += clen;
        if (!ok || img.isNull()) {
            fail(QStringLiteral("Failed to decode Tight %1 image").arg(sub == 0x09 ? QStringLiteral("JPEG") : QStringLiteral("PNG")));
            return false;
        }
        blitImage(x, y, w, h, img);
        return true;
    }
    if (sub & 0x08) {
        fail(QStringLiteral("Illegal Tight subencoding %1").arg(sub));
        return false;
    }

    // Basic compression
    int filter = 0;
    if (sub & 0x04) {
        if (pos >= len) { fail(QStringLiteral("Short Tight filter byte")); return false; }
        filter = p[pos++];
    }
    const int streamId = sub & 0x03;

    auto readBlock = [&](int expected, const uchar *&outPtr) -> bool {
        if (expected <= 0) { outPtr = nullptr; return true; }
        if (expected < 12) {
            if (pos + expected > len) return false;
            outPtr = p + pos;
            pos += expected;
            return true;
        }
        int clen = 0, cbytes = 0;
        if (!readCompact(p + pos, len - pos, clen, cbytes)) return false;
        pos += cbytes;
        if (pos + clen > len) return false;
        if (!inflateStream(m_tightZ[streamId], m_tightInit[streamId], p + pos, clen,
                           m_tightBuf, expected)) {
            return false;
        }
        pos += clen;
        if (m_tightBuf.size() < expected) return false;
        outPtr = reinterpret_cast<const uchar *>(m_tightBuf.constData());
        return true;
    };

    if (filter == 0) { // copy filter: RGB triplets in TPIXEL order (B,G,R)
        const uchar *d = nullptr;
        if (!readBlock(w * h * 3, d)) { fail(QStringLiteral("Tight copy-filter decode failed")); return false; }
        for (int yy = 0; yy < h; ++yy) {
            QRgb *row = reinterpret_cast<QRgb *>(m_fb.scanLine(y + yy)) + x;
            const uchar *s = d + yy * w * 3;
            for (int xx = 0; xx < w; ++xx) {
                row[xx] = tpixelToRgb(s);
                s += 3;
            }
        }
        return true;
    }

    if (filter == 1) { // palette filter
        if (pos >= len) { fail(QStringLiteral("Short Tight palette header")); return false; }
        const int numColors = static_cast<int>(p[pos]) + 1;
        pos += 1;
        if (pos + numColors * 3 > len) { fail(QStringLiteral("Short Tight palette")); return false; }
        QVarLengthArray<QRgb, 256> pal(numColors);
        for (int i = 0; i < numColors; ++i) {
            pal[i] = tpixelToRgb(p + pos + i * 3);
        }
        pos += numColors * 3;

        const int bpp = (numColors <= 2) ? 1 : 8;
        const int rowBytes = (w * bpp + 7) / 8;
        const uchar *d = nullptr;
        if (!readBlock(rowBytes * h, d)) { fail(QStringLiteral("Tight palette-filter decode failed")); return false; }
        for (int yy = 0; yy < h; ++yy) {
            QRgb *row = reinterpret_cast<QRgb *>(m_fb.scanLine(y + yy)) + x;
            if (bpp == 1) {
                const uchar *bits = d + yy * rowBytes;
                for (int xx = 0; xx < w; ++xx) {
                    const int idx = (bits[xx >> 3] >> (7 - (xx & 7))) & 1;
                    row[xx] = pal[qMin(idx, numColors - 1)];
                }
            } else {
                const uchar *idxRow = d + yy * w;
                for (int xx = 0; xx < w; ++xx) {
                    const int idx = idxRow[xx];
                    if (idx >= numColors) { fail(QStringLiteral("Tight palette index out of range")); return false; }
                    row[xx] = pal[idx];
                }
            }
        }
        return true;
    }

    if (filter == 2) { // gradient filter
        const uchar *d = nullptr;
        if (!readBlock(w * h * 3, d)) { fail(QStringLiteral("Tight gradient-filter decode failed")); return false; }
        int dp = 0;
        // First row: only left prediction
        {
            int left[3] = {0, 0, 0};
            QRgb *row = reinterpret_cast<QRgb *>(m_fb.scanLine(y)) + x;
            for (int xx = 0; xx < w; ++xx) {
                for (int c = 0; c < 3; ++c) {
                    left[c] = (left[c] + d[dp++]) & 0xFF;
                }
                // TPIXEL channel order is B,G,R
                row[xx] = qRgb(left[2], left[1], left[0]);
            }
        }
        for (int yy = 1; yy < h; ++yy) {
            int left[3] = {0, 0, 0};
            int upperLeft[3] = {0, 0, 0};
            const QRgb *prev = reinterpret_cast<const QRgb *>(m_fb.constScanLine(y + yy - 1)) + x;
            QRgb *row = reinterpret_cast<QRgb *>(m_fb.scanLine(y + yy)) + x;
            for (int xx = 0; xx < w; ++xx) {
                const QRgb up = prev[xx];
                // upper in TPIXEL channel order B,G,R
                const int upper[3] = {qBlue(up), qGreen(up), qRed(up)};
                int val[3];
                for (int c = 0; c < 3; ++c) {
                    int pred = left[c] + upper[c] - upperLeft[c];
                    if (pred < 0) pred = 0;
                    else if (pred > 255) pred = 255;
                    val[c] = (d[dp++] + pred) & 0xFF;
                    upperLeft[c] = upper[c];
                    left[c] = val[c];
                }
                row[xx] = qRgb(val[2], val[1], val[0]);
            }
        }
        return true;
    }

    fail(QStringLiteral("Illegal Tight filter %1").arg(filter));
    return false;
}

#endif // OPF_VNC_HAVE_ZLIB
