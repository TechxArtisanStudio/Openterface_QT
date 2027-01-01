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

#include "vncClient.h"
#include "vncServer.h"
#include "vncFramebuffer.h"
#include "vncAuth.h"
#include "vncKeyMap.h"

#include <QTcpSocket>
#include <QHostAddress>
#include <QRandomGenerator>
#include <QImage>
#include <QSysInfo>
#include <QDebug>
#include <QLoggingCategory>

#include "log/opflogging.h"

OPF_LOGGING_CATEGORY(log_server_vnc_client, "opf.server.vnc.client")

namespace {

inline void appendU16(QByteArray& out, quint16 v)
{
    out.append(static_cast<char>((v >> 8) & 0xFF));
    out.append(static_cast<char>(v & 0xFF));
}

inline void appendU32(QByteArray& out, quint32 v)
{
    out.append(static_cast<char>((v >> 24) & 0xFF));
    out.append(static_cast<char>((v >> 16) & 0xFF));
    out.append(static_cast<char>((v >> 8) & 0xFF));
    out.append(static_cast<char>(v & 0xFF));
}

inline void appendI32(QByteArray& out, qint32 v)
{
    appendU32(out, static_cast<quint32>(v));
}

inline quint16 readU16(const char* p)
{
    const auto* b = reinterpret_cast<const uchar*>(p);
    return static_cast<quint16>((b[0] << 8) | b[1]);
}

inline quint32 readU32(const char* p)
{
    const auto* b = reinterpret_cast<const uchar*>(p);
    return (static_cast<quint32>(b[0]) << 24) | (static_cast<quint32>(b[1]) << 16)
         | (static_cast<quint32>(b[2]) << 8)  | static_cast<quint32>(b[3]);
}

inline qint32 readI32(const char* p)
{
    return static_cast<qint32>(readU32(p));
}

QByteArray randomBytes(int n)
{
    QByteArray b(n, '\0');
    QRandomGenerator* rng = QRandomGenerator::system();
    for (int i = 0; i < n; ++i) {
        b[i] = static_cast<char>(rng->generate() & 0xFF);
    }
    return b;
}

bool samePixelLayout(const VncPixelFormat& a, const VncPixelFormat& b)
{
    return a.bitsPerPixel == b.bitsPerPixel && a.depth == b.depth
        && a.bigEndian == b.bigEndian && a.trueColour == b.trueColour
        && a.redMax == b.redMax && a.greenMax == b.greenMax && a.blueMax == b.blueMax
        && a.redShift == b.redShift && a.greenShift == b.greenShift && a.blueShift == b.blueShift;
}

} // namespace

VncClient::VncClient(QTcpSocket* socket, VncServer* server, quint64 id)
    : QObject(server)
    , m_socket(socket)
    , m_server(server)
    , m_id(id)
    , m_pixelFormat(VncPixelFormat::native())
{
    if (m_socket) {
        m_socket->setParent(this);
        m_socket->setSocketOption(QAbstractSocket::LowDelayOption, 1);
        m_socket->setSocketOption(QAbstractSocket::KeepAliveOption, 1);
        connect(m_socket, &QTcpSocket::readyRead, this, &VncClient::onReadyRead);
        connect(m_socket, &QTcpSocket::disconnected, this, &VncClient::onDisconnected);
        connect(m_socket, &QAbstractSocket::errorOccurred, this, &VncClient::onSocketError);
    }
}

VncClient::~VncClient()
{
    if (m_socket) {
        m_socket->disconnect(this);
        m_socket->abort();
    }
}

QString VncClient::peerAddress() const
{
    if (!m_socket) return QString();
    const QHostAddress addr = m_socket->peerAddress();
    if (addr.protocol() == QAbstractSocket::IPv6Protocol && addr.isLoopback()) {
        return QStringLiteral("127.0.0.1");
    }
    bool ok = false;
    const quint32 v4 = addr.toIPv4Address(&ok);
    if (ok) {
        return QHostAddress(v4).toString();
    }
    return addr.toString();
}

QString VncClient::encodingName() const
{
    switch (m_selectedEncoding) {
    case Vnc::EncRaw:     return QStringLiteral("raw");
    case Vnc::EncHextile: return QStringLiteral("hextile");
    case Vnc::EncZlib:    return QStringLiteral("zlib");
    case Vnc::EncZRLE:    return QStringLiteral("zrle");
    case Vnc::EncTight:   return QStringLiteral("tight");
    default:              return QStringLiteral("raw");
    }
}

void VncClient::start()
{
    writeBytes(QByteArrayLiteral("RFB 003.008\n"));
    m_state = State::Version;
}

void VncClient::closeClient()
{
    if (m_state == State::Closed) {
        return;
    }
    m_state = State::Closed;
    if (m_socket) {
        m_socket->flush();
        m_socket->disconnectFromHost();
    }
    emit finished(this);
}

void VncClient::writeBytes(const QByteArray& data)
{
    if (m_socket && m_socket->state() == QAbstractSocket::ConnectedState && !data.isEmpty()) {
        m_socket->write(data);
    }
}

void VncClient::onReadyRead()
{
    if (!m_socket) return;
    m_buf.append(m_socket->readAll());
    processBuffer();
}

void VncClient::onDisconnected()
{
    if (m_state == State::Closed) {
        return;
    }
    m_state = State::Closed;
    emit finished(this);
}

void VncClient::onSocketError()
{
    if (m_state == State::Closed) {
        return;
    }
    qCWarning(log_server_vnc_client) << "socket error from" << peerAddress()
                                     << (m_socket ? m_socket->errorString() : QString());
    m_state = State::Closed;
    emit finished(this);
}

// ===========================================================================
// Handshake / protocol state machine
// ===========================================================================

void VncClient::processBuffer()
{
    while (m_state != State::Closed) {
        switch (m_state) {
        case State::Version: {
            if (m_buf.size() < 12) return;
            const QByteArray ver = m_buf.left(12);
            m_buf.remove(0, 12);
            if (!ver.startsWith("RFB ")) {
                qCWarning(log_server_vnc_client) << "bad protocol version from" << peerAddress();
                closeClient();
                return;
            }
            bool okMajor = false, okMinor = false;
            const int major = ver.mid(4, 3).toInt(&okMajor);
            const int minor = ver.mid(8, 3).toInt(&okMinor);
            if (!okMajor || !okMinor || major != 3) {
                qCWarning(log_server_vnc_client) << "unsupported RFB version" << ver << "from" << peerAddress();
                closeClient();
                return;
            }
            m_minor = (minor >= 8) ? 8 : (minor == 7 ? 7 : 3);
            const bool auth = m_server && !m_server->password().isEmpty();
            const quint8 secType = auth ? Vnc::SecurityVncAuth : Vnc::SecurityNone;

            QByteArray out;
            if (m_minor >= 7) {
                // RFB 3.7 and 3.8: the server advertises a list of security
                // types (U8 count + U8 types) and the client picks one.
                out.append(static_cast<char>(1));      // number of security types
                out.append(static_cast<char>(secType));
                writeBytes(out);
                m_state = State::Security;
            } else {
                // RFB 3.3: server dictates the security type
                appendU32(out, secType);
                writeBytes(out);
                if (auth) {
                    m_challenge = randomBytes(16);
                    writeBytes(m_challenge);
                    m_state = State::Challenge;
                } else {
                    m_state = State::ClientInit;
                }
            }
            qCDebug(log_server_vnc_client) << "client" << peerAddress() << "RFB 3." << m_minor
                                           << "security" << (auth ? "VNC auth" : "none");
            break;
        }

        case State::Security: {
            if (m_buf.isEmpty()) return;
            const quint8 choice = static_cast<quint8>(m_buf.at(0));
            m_buf.remove(0, 1);
            const bool auth = m_server && !m_server->password().isEmpty();

            if (choice == Vnc::SecurityNone && !auth) {
                if (m_minor >= 8) {
                    QByteArray out;
                    appendU32(out, 0); // SecurityResult: OK
                    writeBytes(out);
                }
                m_state = State::ClientInit;
            } else if (choice == Vnc::SecurityVncAuth && auth) {
                m_challenge = randomBytes(16);
                writeBytes(m_challenge);
                m_state = State::Challenge;
            } else {
                qCWarning(log_server_vnc_client) << "client" << peerAddress()
                                                 << "selected unsupported security type" << choice;
                sendSecurityFailure(QStringLiteral("Unsupported security type"));
                return;
            }
            break;
        }

        case State::Challenge: {
            if (m_buf.size() < 16) return;
            const QByteArray response = m_buf.left(16);
            m_buf.remove(0, 16);
            if (m_server && VncAuth::verifyResponse(m_server->password(), m_challenge, response)) {
                QByteArray out;
                appendU32(out, 0); // SecurityResult: OK
                writeBytes(out);
                m_state = State::ClientInit;
                qCInfo(log_server_vnc_client) << "client" << peerAddress() << "authenticated";
            } else {
                qCWarning(log_server_vnc_client) << "client" << peerAddress() << "authentication failed";
                sendSecurityFailure(QStringLiteral("Authentication failed"));
                return;
            }
            break;
        }

        case State::ClientInit: {
            if (m_buf.isEmpty()) return;
            m_shared = static_cast<quint8>(m_buf.at(0)) != 0;
            m_buf.remove(0, 1);
            sendServerInit();
            m_state = State::Normal;
            break;
        }

        case State::Normal:
            if (!processNormal()) {
                closeClient();
            }
            return;

        case State::Closed:
            return;
        }
    }
}

void VncClient::sendSecurityFailure(const QString& reason)
{
    QByteArray out;
    appendU32(out, 1); // SecurityResult: failed
    if (m_minor >= 8) {
        const QByteArray r = reason.toUtf8();
        appendU32(out, static_cast<quint32>(r.size()));
        out.append(r);
    }
    writeBytes(out);
    m_state = State::Closed;
    if (m_socket) {
        m_socket->flush();
        m_socket->disconnectFromHost();
    }
    emit finished(this);
}

void VncClient::sendServerInit()
{
    const VncFramebuffer& fb = m_server->framebuffer();
    const QSize sz = fb.hasFrame() ? fb.size() : QSize(640, 480);
    m_sentSize = sz;
    m_pixelFormat = VncPixelFormat::native();
    m_packedFrameValid = false;
    m_fullDirty = true;
    m_dirtyTiles.clear();

    const QByteArray name = QStringLiteral("Openterface KVM (%1)").arg(QSysInfo::machineHostName()).toUtf8();
    QByteArray out;
    appendU16(out, static_cast<quint16>(sz.width()));
    appendU16(out, static_cast<quint16>(sz.height()));
    out.append(m_pixelFormat.toBytes());
    appendU32(out, static_cast<quint32>(name.size()));
    out.append(name);
    writeBytes(out);

    qCInfo(log_server_vnc_client) << "client" << peerAddress() << "initialised, framebuffer"
                                  << sz.width() << "x" << sz.height();
}

bool VncClient::processNormal()
{
    while (!m_buf.isEmpty()) {
        const quint8 type = static_cast<quint8>(m_buf.at(0));
        switch (type) {
        case Vnc::MsgSetPixelFormat: {
            if (m_buf.size() < 20) return true;
            handleSetPixelFormat(m_buf.constData() + 4);
            m_buf.remove(0, 20);
            break;
        }
        case Vnc::MsgSetEncodings: {
            if (m_buf.size() < 4) return true;
            const int count = readU16(m_buf.constData() + 2);
            const int total = 4 + count * 4;
            if (m_buf.size() < total) return true;
            handleSetEncodings(m_buf.constData() + 4, count);
            m_buf.remove(0, total);
            break;
        }
        case Vnc::MsgFramebufferUpdateRequest: {
            if (m_buf.size() < 10) return true;
            const char* d = m_buf.constData();
            m_incremental = static_cast<quint8>(d[1]) != 0;
            const quint16 x = readU16(d + 2);
            const quint16 y = readU16(d + 4);
            const quint16 w = readU16(d + 6);
            const quint16 h = readU16(d + 8);
            m_buf.remove(0, 10);

            m_requestRegion = (w > 0 && h > 0) ? QRect(x, y, w, h) : QRect();
            const VncFramebuffer& fb = m_server->framebuffer();
            if (fb.hasFrame()) {
                const QRect full(QPoint(0, 0), fb.size());
                if (m_requestRegion.isValid()) {
                    m_requestRegion = m_requestRegion.intersected(full);
                }
                if (m_requestRegion == full) {
                    m_requestRegion = QRect(); // whole framebuffer
                }
            }
            m_pendingRequest = true;
            if (m_server) {
                m_server->onClientUpdateRequest(this);
            }
            break;
        }
        case Vnc::MsgKeyEvent: {
            if (m_buf.size() < 8) return true;
            const char* d = m_buf.constData();
            const bool down = static_cast<quint8>(d[1]) != 0;
            const quint32 keysym = readU32(d + 4);
            m_buf.remove(0, 8);
            if (m_server) {
                m_server->handleKeyEvent(this, down, keysym);
            }
            break;
        }
        case Vnc::MsgPointerEvent: {
            if (m_buf.size() < 6) return true;
            const char* d = m_buf.constData();
            const quint8 mask = static_cast<quint8>(d[1]);
            const quint16 x = readU16(d + 2);
            const quint16 y = readU16(d + 4);
            m_buf.remove(0, 6);
            if (m_server) {
                m_server->handlePointerEvent(this, mask, x, y);
            }
            break;
        }
        case Vnc::MsgClientCutText: {
            if (m_buf.size() < 8) return true;
            const quint32 len = readU32(m_buf.constData() + 4);
            if (len > 16u * 1024u * 1024u) {
                qCWarning(log_server_vnc_client) << "oversized ClientCutText from" << peerAddress();
                return false;
            }
            if (m_buf.size() < 8 + static_cast<int>(len)) return true;
            m_buf.remove(0, 8 + static_cast<int>(len));
            break;
        }
        default:
            qCWarning(log_server_vnc_client) << "unknown RFB message type" << type
                                             << "from" << peerAddress() << "- closing";
            return false;
        }
    }
    return true;
}

void VncClient::handleSetPixelFormat(const char* data)
{
    VncPixelFormat f;
    if (!VncPixelFormat::fromBytes(data, &f)) {
        return;
    }
    if (!f.isSupported()) {
        qCWarning(log_server_vnc_client) << "client" << peerAddress()
                                         << "requested unsupported pixel format ("
                                         << f.bitsPerPixel << "bpp, depth" << f.depth
                                         << ", shifts" << f.redShift << f.greenShift << f.blueShift
                                         << "); keeping current format";
        return;
    }
    if (!samePixelLayout(f, m_pixelFormat)) {
        m_pixelFormat = f;
        m_packedFrameValid = false;
        m_fullDirty = true;
        qCInfo(log_server_vnc_client) << "client" << peerAddress() << "pixel format set:"
                                      << f.bitsPerPixel << "bpp" << (f.bigEndian ? "BE" : "LE")
                                      << "shifts" << f.redShift << f.greenShift << f.blueShift;
        selectEncoding();
    }
}

void VncClient::handleSetEncodings(const char* data, int count)
{
    m_supportsRaw = false;
    m_supportsHextile = false;
    m_supportsZlib = false;
    m_supportsZrle = false;
    m_supportsTight = false;
    m_supportsDesktopSize = false;
    m_clientJpegQuality = 0;

    for (int i = 0; i < count; ++i) {
        const qint32 enc = readI32(data + i * 4);
        switch (enc) {
        case Vnc::EncRaw:     m_supportsRaw = true; break;
        case Vnc::EncHextile: m_supportsHextile = true; break;
        case Vnc::EncZlib:    m_supportsZlib = true; break;
        case Vnc::EncZRLE:    m_supportsZrle = true; break;
        case Vnc::EncTight:   m_supportsTight = true; break;
        case -223:            m_supportsDesktopSize = true; break; // DesktopSize pseudo-encoding
        default: {
            // Tight JPEG quality pseudo-encodings: -32..-23 => levels 0..9
            if (enc <= -23 && enc >= -32) {
                static const int kJpegQuality[10] = {10, 20, 30, 40, 50, 60, 70, 80, 90, 95};
                const int level = qBound(0, -enc - 32, 9);
                m_clientJpegQuality = kJpegQuality[level];
            }
            break; // Tight compression level, CopyRect, RRE etc. are ignored
        }
        }
    }
    selectEncoding();
    qCDebug(log_server_vnc_client) << "client" << peerAddress() << "encodings: raw" << m_supportsRaw
                                   << "hextile" << m_supportsHextile
                                   << "zlib" << m_supportsZlib << "zrle" << m_supportsZrle
                                   << "tight" << m_supportsTight
                                   << "-> selected" << encodingName();
}

qint32 VncClient::fallbackEncoding() const
{
#ifdef OPF_VNC_HAVE_ZLIB
    if (m_supportsZrle) {
        return Vnc::EncZRLE;
    }
    if (m_supportsZlib) {
        return Vnc::EncZlib;
    }
#endif
    if (m_supportsHextile) {
        return Vnc::EncHextile;
    }
    return Vnc::EncRaw;
}

bool VncClient::jpegPixelFormatOk() const
{
    return m_pixelFormat.trueColour && m_pixelFormat.bitsPerPixel == 32
        && m_pixelFormat.depth >= 24;
}

void VncClient::selectEncoding()
{
    const QString pref = m_server ? m_server->encodingPreference().toLower() : QStringLiteral("auto");

    // Tight/JPEG is usable only when the client announced Tight, the Pi
    // hardware JPEG encoder is open, and the client uses a 32bpp truecolour
    // pixel format (JPEG rectangles are independent of the pixel format).
    const bool canTightJpeg = m_supportsTight && m_server
        && m_server->hardwareJpegActive() && jpegPixelFormatOk();

    qint32 enc = Vnc::EncRaw;
    if (pref == QLatin1String("raw")) {
        enc = Vnc::EncRaw;
    } else if (pref == QLatin1String("hextile") && m_supportsHextile) {
        enc = Vnc::EncHextile;
    } else if (pref == QLatin1String("zlib") && m_supportsZlib) {
#ifdef OPF_VNC_HAVE_ZLIB
        enc = Vnc::EncZlib;
#else
        enc = fallbackEncoding();
#endif
    } else if (pref == QLatin1String("zrle") && m_supportsZrle) {
#ifdef OPF_VNC_HAVE_ZLIB
        enc = Vnc::EncZRLE;
#else
        enc = fallbackEncoding();
#endif
    } else if (canTightJpeg && (pref == QLatin1String("tight") || pref == QLatin1String("auto"))) {
        enc = Vnc::EncTight;
    } else {
        enc = fallbackEncoding();
    }
    m_selectedEncoding = enc;
}

// ===========================================================================
// Framebuffer updates
// ===========================================================================

void VncClient::accumulateDirty(const VncFramebuffer& fb)
{
    if (fb.isFullDirty()) {
        m_fullDirty = true;
    }
    const int tx = fb.tilesX();
    const int ty = fb.tilesY();
    if (tx <= 0 || ty <= 0) {
        return;
    }
    const QVector<quint8>& src = fb.dirtyFlags();
    if (m_dirtyTilesX != tx || m_dirtyTilesY != ty || m_dirtyTiles.size() != tx * ty) {
        m_dirtyTilesX = tx;
        m_dirtyTilesY = ty;
        m_dirtyTiles = src;
        m_fullDirty = true;
        return;
    }
    const int n = qMin(src.size(), m_dirtyTiles.size());
    for (int i = 0; i < n; ++i) {
        if (src.at(i)) {
            m_dirtyTiles[i] = 1;
        }
    }
}

bool VncClient::sendFramebufferUpdate(const VncFramebuffer& fb, bool forceFull)
{
    if (m_state != State::Normal || !m_pendingRequest) {
        return false;
    }
    if (!m_socket || m_socket->state() != QAbstractSocket::ConnectedState) {
        return false;
    }
    if (m_socket->bytesToWrite() > Vnc::kMaxBacklogBytes) {
        return false; // client is not reading fast enough; try again next tick
    }
    if (!fb.hasFrame()) {
        return false;
    }

    const QSize fbSize = fb.size();
    const QRect fullRect(QPoint(0, 0), fbSize);
    bool sendFull = forceFull || !m_incremental || m_fullDirty;
    bool sendDesktopSize = false;
    if (m_sentSize != fbSize) {
        // Resize the client's framebuffer when it understands DesktopSize;
        // otherwise just resend everything and hope it follows the rect size.
        sendDesktopSize = m_supportsDesktopSize;
        sendFull = true;
        m_sentSize = fbSize;
        m_packedFrameValid = false;
    }

    QVector<QRect> rects;
    if (sendFull) {
        QRect region = m_requestRegion.isValid() ? m_requestRegion.intersected(fullRect) : fullRect;
        if (region.isEmpty()) {
            region = fullRect;
        }
        rects.append(region);
    } else {
        rects = VncFramebuffer::mergeDirtyRects(m_dirtyTiles, m_dirtyTilesX, m_dirtyTilesY, fbSize);
        if (m_requestRegion.isValid()) {
            QVector<QRect> clipped;
            clipped.reserve(rects.size());
            for (const QRect& r : rects) {
                const QRect c = r.intersected(m_requestRegion);
                if (!c.isEmpty()) {
                    clipped.append(c);
                }
            }
            rects = clipped;
        }
        if (rects.isEmpty() && !sendDesktopSize) {
            return false; // nothing changed: keep the request pending
        }
    }

    // Pixel buffer in the client's format.
    VncPixelBuffer pb;
    if (m_pixelFormat.isNative()) {
        const QImage& img = fb.frame();
        pb.bits = img.constBits();
        pb.stride = static_cast<int>(img.bytesPerLine());
        pb.width = img.width();
        pb.height = img.height();
        pb.bpp = 4;
        pb.cpxOffset = 0;
    } else {
        if (!m_packedFrameValid || m_packedSize != fbSize) {
            packFrame(fb.frame());
        }
        pb.bits = reinterpret_cast<const uchar*>(m_packedFrame.constData());
        pb.stride = fbSize.width() * 4;
        pb.width = fbSize.width();
        pb.height = fbSize.height();
        pb.bpp = 4;
        pb.cpxOffset = m_pixelFormat.cpxOffset();
    }

    struct RectOut {
        QRect rect;
        qint32 encoding = Vnc::EncRaw;
        QByteArray payload;
    };
    QVector<RectOut> outputs;
    outputs.reserve(rects.size() + 1);

    bool sentTightJpeg = false;
    if (m_selectedEncoding == Vnc::EncTight && m_server && m_server->hardwareJpegActive()
        && jpegPixelFormatOk() && !sendDesktopSize) {
        // Hardware JPEG encode covers the whole framebuffer; use it for full
        // updates and for incremental updates that changed a large part of it.
        qint64 dirtyArea = 0;
        for (const QRect& r : rects) {
            dirtyArea += static_cast<qint64>(r.width()) * r.height();
        }
        const qint64 fullArea = static_cast<qint64>(fbSize.width()) * fbSize.height();
        const bool worthFullFrame = sendFull || (fullArea > 0 && dirtyArea * 3 >= fullArea);
        if (worthFullFrame) {
            const int quality = m_clientJpegQuality > 0 ? m_clientJpegQuality
                                                        : m_server->jpegQuality();
            QByteArray jpeg;
            if (m_server->encodeJpegFrame(fb.frame(), quality, jpeg) && !jpeg.isEmpty()) {
                QByteArray payload;
                payload.reserve(jpeg.size() + 5);
                payload.append(static_cast<char>(0x90)); // Tight: JPEG subencoding (0x09), no resets
                // Compact length: 7 bits per byte, little-endian groups, max 3 bytes.
                quint32 len = static_cast<quint32>(jpeg.size());
                uchar tmp[3];
                int n = 0;
                do {
                    uchar b = static_cast<uchar>(len & 0x7F);
                    len >>= 7;
                    if (len > 0 && n < 2) {
                        b |= 0x80;
                    }
                    tmp[n++] = b;
                } while (len > 0 && n < 3);
                payload.append(reinterpret_cast<const char*>(tmp), n);
                payload.append(jpeg);

                RectOut ro;
                ro.rect = fullRect;
                ro.encoding = Vnc::EncTight;
                ro.payload = payload;
                outputs.append(ro);
                sentTightJpeg = true;
            } else {
                qCWarning(log_server_vnc_client) << "hardware JPEG encode failed for"
                                                 << fbSize << "- falling back to software encoding";
            }
        }
    }

    if (!sentTightJpeg) {
        const qint32 baseEnc = (m_selectedEncoding == Vnc::EncTight) ? fallbackEncoding()
                                                                     : m_selectedEncoding;
        for (const QRect& r : rects) {
            RectOut ro;
            ro.rect = r;
            ro.encoding = baseEnc;
            if (!encodeRectPayload(ro.payload, pb, r, baseEnc)) {
                ro.payload.clear();
                ro.encoding = Vnc::EncRaw;
                VncEncoding::appendRaw(ro.payload, pb, r);
            }
            outputs.append(ro);
        }
    }

    QByteArray out;
    out.reserve(32 + outputs.size() * 64);
    out.append(static_cast<char>(Vnc::SrvFramebufferUpdate));
    out.append(static_cast<char>(0));
    appendU16(out, static_cast<quint16>(outputs.size() + (sendDesktopSize ? 1 : 0)));

    if (sendDesktopSize) {
        // DesktopSize pseudo-encoding (-223): resize without payload.
        appendU16(out, 0);
        appendU16(out, 0);
        appendU16(out, static_cast<quint16>(fbSize.width()));
        appendU16(out, static_cast<quint16>(fbSize.height()));
        appendI32(out, -223);
    }

    for (const RectOut& ro : outputs) {
        appendU16(out, static_cast<quint16>(ro.rect.x()));
        appendU16(out, static_cast<quint16>(ro.rect.y()));
        appendU16(out, static_cast<quint16>(ro.rect.width()));
        appendU16(out, static_cast<quint16>(ro.rect.height()));
        appendI32(out, ro.encoding);
        out.append(ro.payload);
    }

    writeBytes(out);
    m_pendingRequest = false;
    m_fullDirty = false;
    m_dirtyTiles.fill(0);
    ++m_framesSent;
    m_bytesSent += static_cast<quint64>(out.size());
    return true;
}

bool VncClient::encodeRectPayload(QByteArray& payload, const VncPixelBuffer& pb,
                                  const QRect& rect, qint32 encoding)
{
    switch (encoding) {
    case Vnc::EncRaw:
        VncEncoding::appendRaw(payload, pb, rect);
        return true;
    case Vnc::EncHextile:
        VncEncoding::appendHextile(payload, pb, rect);
        return true;
#ifdef OPF_VNC_HAVE_ZLIB
    case Vnc::EncZlib:
        return VncEncoding::appendZlib(payload, m_zlibStream, pb, rect);
    case Vnc::EncZRLE:
        return VncEncoding::appendZrle(payload, m_zrleStream, pb, rect);
#endif
    default:
        return false;
    }
}

void VncClient::packFrame(const QImage& rgb32)
{
    const int w = rgb32.width();
    const int h = rgb32.height();
    m_packedFrame.resize(w * h * 4);
    uchar* dst = reinterpret_cast<uchar*>(m_packedFrame.data());
    for (int y = 0; y < h; ++y) {
        const QRgb* line = reinterpret_cast<const QRgb*>(rgb32.constScanLine(y));
        uchar* d = dst + static_cast<qsizetype>(y) * w * 4;
        for (int x = 0; x < w; ++x) {
            const quint32 v = VncPixelFormat::packRgb32(static_cast<quint32>(line[x]), m_pixelFormat);
            VncPixelFormat::writePixel(d + x * 4, v, m_pixelFormat);
        }
    }
    m_packedSize = rgb32.size();
    m_packedFrameValid = true;
}
