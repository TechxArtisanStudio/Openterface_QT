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

#include "rdclientworker.h"

#include "../rustdesk/rdCrypto.h"
#include "../rustdesk/rdMessages.h"
#include "../rustdesk/rdProtobuf.h"
#include "../rustdesk/rdTransport.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QEventLoop>
#include <QLoggingCategory>
#include <QThread>
#include <cstring>
#include <mutex>

#ifdef Q_OS_WIN
#include <winsock2.h>
#include <ws2tcpip.h>
using rsock_t = SOCKET;
static constexpr rsock_t kBadSock = INVALID_SOCKET;
#else
#include <errno.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
using rsock_t = int;
static constexpr rsock_t kBadSock = -1;
#endif

#ifdef HAVE_GSTREAMER
#include <gst/gst.h>
#include <gst/app/gstappsrc.h>
#include <gst/app/gstappsink.h>
#include <gst/video/video.h>
#endif

Q_LOGGING_CATEGORY(lcRdClient, "opf.client.rustdesk")

namespace {

qint64 nowMs()
{
    return QDateTime::currentMSecsSinceEpoch();
}

constexpr qint64 kConnectTimeoutMs = 8000;
constexpr qint64 kLoginTimeoutMs = 15000;

QByteArray buildFrameHeader(quint64 payloadLength)
{
    QByteArray h;
    if (payloadLength <= 0x3F) {
        h.append(static_cast<char>((payloadLength << 2) & 0xFF));
    } else if (payloadLength <= 0x3FFF) {
        const quint16 v = static_cast<quint16>((payloadLength << 2) | 1);
        h.append(static_cast<char>(v & 0xFF));
        h.append(static_cast<char>((v >> 8) & 0xFF));
    } else if (payloadLength <= 0x3FFFFF) {
        const quint32 v = static_cast<quint32>((payloadLength << 2) | 2);
        h.append(static_cast<char>(v & 0xFF));
        h.append(static_cast<char>((v >> 8) & 0xFF));
        h.append(static_cast<char>((v >> 16) & 0xFF));
    } else {
        const quint32 v = static_cast<quint32>((payloadLength << 2) | 3);
        h.append(static_cast<char>(v & 0xFF));
        h.append(static_cast<char>((v >> 8) & 0xFF));
        h.append(static_cast<char>((v >> 16) & 0xFF));
        h.append(static_cast<char>((v >> 24) & 0xFF));
    }
    return h;
}

struct EncodedFrame {
    QByteArray data;
    bool key = false;
    qint64 ptsMs = 0;
};

} // namespace

struct RdClientWorker::Impl {
    enum class Phase { Idle, WaitHash, WaitLogin, Authed, Failed };

    QString host;
    quint16 port = 21118;
    QString password;
    Phase phase = Phase::Idle;
    rsock_t fd = kBadSock;
    QByteArray rxBuf;
    QString error;
    bool errorEmitted = false;

    int frameW = 0;
    int frameH = 0;
    int lastButtons = 0;
    qint64 frames = 0;
    qint64 bytes = 0;
    QByteArray sessionPasswordHash;
    qint64 phaseStartMs = 0;

    // ---- framing -------------------------------------------------------
    int pollFrame(QByteArray *out, int timeoutMs);
    bool sendFrame(const QByteArray &payload);
    bool sendAll(const char *data, int len);

    // ---- protocol ------------------------------------------------------
    void handleFrame(RdClientWorker *owner, const QByteArray &frame);
    void handleHash(RdClientWorker *owner, const QByteArray &frame);
    void handleVideoFrame(RdClientWorker *owner, const QByteArray &frame);
    void handleLoginResponse(RdClientWorker *owner, const QByteArray &frame);
    void handleMessageBox(RdClientWorker *owner, const QByteArray &frame);
    void fail(RdClientWorker *owner, const QString &message);

    void sendMouseEvent(int mask, int x, int y);
    void sendKeyEvent(int kind, int value, bool down);

#ifdef HAVE_GSTREAMER
    GstElement *pipeline = nullptr;
    GstElement *appsrc = nullptr;
    GstElement *appsink = nullptr;
    int decoderCodec = 0; // 10 h264, 11 h265, 12 vp8
    void ensureDecoder(RdClientWorker *owner, int unionField);
    void pushEncoded(const QByteArray &data, bool key, qint64 ptsMs);
    void drainSamples(RdClientWorker *owner);
    void destroyDecoder();
#endif
};

// ===========================================================================
// Socket framing
// ===========================================================================

bool RdClientWorker::Impl::sendAll(const char *data, int len)
{
    int sent = 0;
    while (sent < len) {
        const int n = static_cast<int>(::send(fd, data + sent, len - sent, 0));
        if (n <= 0) return false;
        sent += n;
    }
    return true;
}

bool RdClientWorker::Impl::sendFrame(const QByteArray &payload)
{
    if (fd == kBadSock) return false;
    const QByteArray header = buildFrameHeader(static_cast<quint64>(payload.size()));
    if (!sendAll(header.constData(), header.size())) return false;
    if (!payload.isEmpty() && !sendAll(payload.constData(), payload.size())) return false;
    return true;
}

int RdClientWorker::Impl::pollFrame(QByteArray *out, int timeoutMs)
{
    // Try to extract a complete frame already buffered first.
    for (;;) {
        if (rxBuf.isEmpty()) break;
        const int headerLen = (static_cast<quint8>(rxBuf.at(0)) & 0x03) + 1;
        if (rxBuf.size() < headerLen) break;
        quint64 header = 0;
        for (int i = 0; i < headerLen; ++i) {
            header |= static_cast<quint64>(static_cast<quint8>(rxBuf.at(i))) << (8 * i);
        }
        const quint64 length = header >> 2;
        if (length > 16ULL * 1024 * 1024) {
            error = QStringLiteral("RustDesk frame too large");
            return -1;
        }
        if (static_cast<quint64>(rxBuf.size()) < static_cast<quint64>(headerLen) + length) break;
        *out = rxBuf.mid(headerLen, static_cast<int>(length));
        rxBuf.remove(0, headerLen + static_cast<int>(length));
        return 1;
    }

    if (fd == kBadSock) return -1;
    fd_set rfds;
    FD_ZERO(&rfds);
    FD_SET(fd, &rfds);
    struct timeval tv;
    tv.tv_sec = timeoutMs / 1000;
    tv.tv_usec = (timeoutMs % 1000) * 1000;
    const int sel = ::select(static_cast<int>(fd) + 1, &rfds, nullptr, nullptr, &tv);
    if (sel == 0) return 0;
    if (sel < 0) {
#ifndef Q_OS_WIN
        if (errno == EINTR) return 0;
#endif
        error = QStringLiteral("RustDesk socket select failed");
        return -1;
    }
    char tmp[65536];
    const int n = static_cast<int>(::recv(fd, tmp, sizeof(tmp), 0));
    if (n == 0) {
        error = QStringLiteral("Connection closed by remote host");
        return -1;
    }
    if (n < 0) {
        error = QStringLiteral("RustDesk socket receive failed");
        return -1;
    }
    rxBuf.append(tmp, n);
    return pollFrame(out, 0);
}

// ===========================================================================
// Protocol handling
// ===========================================================================

void RdClientWorker::Impl::fail(RdClientWorker *owner, const QString &message)
{
    if (phase == Phase::Failed) return;
    phase = Phase::Failed;
    error = message;
    if (!errorEmitted) {
        errorEmitted = true;
        qCWarning(lcRdClient) << "RustDesk client error:" << message;
        emit owner->errorOccurred(message);
    }
}

void RdClientWorker::Impl::sendMouseEvent(int mask, int x, int y)
{
    rd::Writer me;
    me.varint(1, static_cast<uint64_t>(mask));
    me.varint(2, rd::encodeZigZag32(static_cast<int32_t>(x)));
    me.varint(3, rd::encodeZigZag32(static_cast<int32_t>(y)));
    rd::Writer w;
    w.message(rd::msg::U_MOUSE_EVENT, me);
    if (!sendFrame(w.toByteArray())) {
        error = QStringLiteral("RustDesk send failed");
    }
}

void RdClientWorker::Impl::sendKeyEvent(int kind, int value, bool down)
{
    rd::Writer ke;
    ke.boolField(1, down).boolField(2, false).varint(kind, static_cast<uint64_t>(value));
    rd::Writer w;
    w.message(rd::msg::U_KEY_EVENT, ke);
    if (!sendFrame(w.toByteArray())) {
        error = QStringLiteral("RustDesk send failed");
    }
}

void RdClientWorker::Impl::handleHash(RdClientWorker *owner, const QByteArray &frame)
{
    rd::msg::Incoming msg;
    if (!rd::msg::parse(frame, &msg) || msg.type != rd::msg::U_HASH) return;
    if (phase != Phase::WaitHash) return;

    // password hash = sha256( sha256(password + salt) + challenge )
    const QByteArray h1 = rd::crypto::sha256((password + msg.salt).toUtf8());
    sessionPasswordHash = rd::crypto::sha256(h1 + msg.challenge.toUtf8());

    rd::Writer sd;
    sd.boolField(2, true)   // h264
      .boolField(3, false)  // h265
      .varint(4, 0)         // preference: auto
      .boolField(5, true);  // vp8
    rd::Writer opt;
    opt.message(10, sd);

    rd::Writer lr;
    lr.string(1, QStringLiteral("openterface-client"))
      .bytes(2, sessionPasswordHash)
      .string(5, QStringLiteral("OpenterfaceQT-Client"))
      .message(6, opt)
      .string(11, QStringLiteral("1.4.6"))
      .string(13, QStringLiteral("Linux"));
    rd::Writer w;
    w.message(rd::msg::U_LOGIN_REQUEST, lr);
    if (!sendFrame(w.toByteArray())) {
        fail(owner, QStringLiteral("Failed to send RustDesk login request"));
        return;
    }
    phase = Phase::WaitLogin;
    phaseStartMs = nowMs();
    qCInfo(lcRdClient) << "RustDesk: login request sent to" << host << port;
}

void RdClientWorker::Impl::handleLoginResponse(RdClientWorker *owner, const QByteArray &frame)
{
    QList<rd::Field> top;
    if (!rd::parse(frame, &top)) return;
    for (const rd::Field &f : top) {
        if (f.number != rd::msg::U_LOGIN_RESPONSE || f.wireType != rd::WT_LEN) continue;
        QList<rd::Field> lrs;
        if (!rd::parse(f.bytes, &lrs)) return;
        QString errText;
        QString hostname;
        int width = 0;
        int height = 0;
        for (const rd::Field &lr : lrs) {
            if (lr.number == 1 && lr.wireType == rd::WT_LEN) {
                errText = lr.asString();
            } else if (lr.number == 2 && lr.wireType == rd::WT_LEN) {
                QList<rd::Field> pi;
                if (!rd::parse(lr.bytes, &pi)) continue;
                for (const rd::Field &pf : pi) {
                    if (pf.number == 2 && pf.wireType == rd::WT_LEN) hostname = pf.asString();
                    else if (pf.number == 4 && pf.wireType == rd::WT_LEN) {
                        QList<rd::Field> disp;
                        if (!rd::parse(pf.bytes, &disp)) continue;
                        for (const rd::Field &df : disp) {
                            if (df.number == 3 && df.wireType == rd::WT_VARINT) width = static_cast<int>(df.varint);
                            else if (df.number == 4 && df.wireType == rd::WT_VARINT) height = static_cast<int>(df.varint);
                        }
                    }
                }
            }
        }
        if (!errText.isEmpty()) {
            fail(owner, errText);
            return;
        }
        if (phase != Phase::WaitLogin) return;
        if (width > 0 && height > 0) {
            frameW = width;
            frameH = height;
        }
        phase = Phase::Authed;
        const QSize size(frameW, frameH);
        qCInfo(lcRdClient) << "RustDesk: login OK, remote" << hostname << size;
        emit owner->connected(QString(), size);
        return;
    }
}

void RdClientWorker::Impl::handleMessageBox(RdClientWorker *owner, const QByteArray &frame)
{
    QList<rd::Field> top;
    if (!rd::parse(frame, &top)) return;
    for (const rd::Field &f : top) {
        if (f.number != rd::msg::U_MESSAGE_BOX || f.wireType != rd::WT_LEN) continue;
        QList<rd::Field> mb;
        if (!rd::parse(f.bytes, &mb)) return;
        QString msgtype;
        QString title;
        QString text;
        for (const rd::Field &mf : mb) {
            if (mf.number == 1 && mf.wireType == rd::WT_LEN) msgtype = mf.asString();
            else if (mf.number == 2 && mf.wireType == rd::WT_LEN) title = mf.asString();
            else if (mf.number == 3 && mf.wireType == rd::WT_LEN) text = mf.asString();
        }
        if (msgtype == QLatin1String("input-password") ||
            msgtype == QLatin1String("re-input-password")) {
            if (phase != Phase::Authed) {
                fail(owner, text.isEmpty() ? (title.isEmpty() ? QStringLiteral("Password required") : title) : text);
            }
        }
        qCInfo(lcRdClient) << "RustDesk server message:" << msgtype << title << text;
        return;
    }
}

void RdClientWorker::Impl::handleVideoFrame(RdClientWorker *owner, const QByteArray &frame)
{
    if (phase != Phase::Authed) return;
    QList<rd::Field> top;
    if (!rd::parse(frame, &top)) return;
    for (const rd::Field &f : top) {
        if (f.number != rd::msg::U_VIDEO_FRAME || f.wireType != rd::WT_LEN) continue;
        QList<rd::Field> vf;
        if (!rd::parse(f.bytes, &vf)) continue;
        int unionField = 0;
        QByteArray framesBytes;
        for (const rd::Field &v : vf) {
            if ((v.number == 10 || v.number == 11 || v.number == 12) && v.wireType == rd::WT_LEN) {
                unionField = v.number;
                framesBytes = v.bytes;
                break;
            }
        }
        if (unionField == 0 || framesBytes.isEmpty()) continue;
        QList<rd::Field> vfs;
        if (!rd::parse(framesBytes, &vfs)) continue;
        QList<EncodedFrame> list;
        for (const rd::Field &ff : vfs) {
            if (ff.number != 1 || ff.wireType != rd::WT_LEN) continue;
            QList<rd::Field> ef;
            if (!rd::parse(ff.bytes, &ef)) continue;
            EncodedFrame e;
            for (const rd::Field &x : ef) {
                if (x.number == 1 && x.wireType == rd::WT_LEN) e.data = x.bytes;
                else if (x.number == 2 && x.wireType == rd::WT_VARINT) e.key = x.varint != 0;
                else if (x.number == 3 && x.wireType == rd::WT_VARINT) e.ptsMs = static_cast<qint64>(x.varint);
            }
            if (!e.data.isEmpty()) list.append(e);
        }
        if (list.isEmpty()) continue;
#ifdef HAVE_GSTREAMER
        ensureDecoder(owner, unionField);
        for (const EncodedFrame &e : list) {
            pushEncoded(e.data, e.key, e.ptsMs);
            bytes += e.data.size();
        }
#else
        static bool warned = false;
        if (!warned) {
            warned = true;
            fail(owner, QStringLiteral("GStreamer is not available in this build; cannot decode RustDesk video"));
        }
#endif
        return;
    }
}

void RdClientWorker::Impl::handleFrame(RdClientWorker *owner, const QByteArray &frame)
{
    if (frame.isEmpty()) return;
    int type = 0;
    {
        QList<rd::Field> top;
        if (!rd::parse(frame, &top)) return;
        for (const rd::Field &f : top) {
            if (f.wireType == rd::WT_LEN) {
                type = f.number;
                break;
            }
        }
    }
    switch (type) {
    case rd::msg::U_HASH:
        handleHash(owner, frame);
        break;
    case rd::msg::U_LOGIN_RESPONSE:
        handleLoginResponse(owner, frame);
        break;
    case rd::msg::U_VIDEO_FRAME:
        handleVideoFrame(owner, frame);
        break;
    case rd::msg::U_MESSAGE_BOX:
        handleMessageBox(owner, frame);
        break;
    case rd::msg::U_LOGIN_REQUEST:
    case rd::msg::U_MOUSE_EVENT:
    case rd::msg::U_KEY_EVENT:
    case rd::msg::U_TEST_DELAY:
    case rd::msg::U_MISC:
    default:
        break;
    }
}

// ===========================================================================
// Video decoding (GStreamer)
// ===========================================================================

#ifdef HAVE_GSTREAMER

namespace {

bool ensureGstInit()
{
    static std::once_flag once;
    static bool ok = false;
    std::call_once(once, []() {
        GError *err = nullptr;
        ok = gst_init_check(nullptr, nullptr, &err) && !err;
        if (err) g_error_free(err);
    });
    return ok;
}

} // namespace

void RdClientWorker::Impl::destroyDecoder()
{
    if (pipeline) {
        gst_element_set_state(pipeline, GST_STATE_NULL);
    }
    if (appsrc) {
        gst_object_unref(appsrc);
        appsrc = nullptr;
    }
    if (appsink) {
        gst_object_unref(appsink);
        appsink = nullptr;
    }
    if (pipeline) {
        gst_object_unref(pipeline);
        pipeline = nullptr;
    }
    decoderCodec = 0;
}

void RdClientWorker::Impl::ensureDecoder(RdClientWorker *owner, int unionField)
{
    if (pipeline && decoderCodec == unionField) return;
    destroyDecoder();
    if (!ensureGstInit()) {
        fail(owner, QStringLiteral("GStreamer initialization failed"));
        return;
    }
    QString caps;
    switch (unionField) {
    case 10: caps = QStringLiteral("video/x-h264,stream-format=byte-stream"); break;
    case 11: caps = QStringLiteral("video/x-h265,stream-format=byte-stream"); break;
    case 12: caps = QStringLiteral("video/x-vp8"); break;
    default: return;
    }
    const QString desc = QStringLiteral(
        "appsrc name=src is-live=true format=time block=false max-bytes=8000000 caps=\"%1\" "
        "! decodebin ! videoconvert ! videoscale ! video/x-raw,format=RGB "
        "! appsink name=sink emit-signals=false max-buffers=2 drop=true sync=false").arg(caps);
    GError *gerr = nullptr;
    GstElement *pipe = gst_parse_launch(desc.toUtf8().constData(), &gerr);
    if (!pipe || gerr) {
        const QString msg = gerr ? QString::fromUtf8(gerr->message) : QStringLiteral("unknown error");
        if (gerr) g_error_free(gerr);
        if (pipe) gst_object_unref(pipe);
        fail(owner, QStringLiteral("RustDesk decoder pipeline failed: %1").arg(msg));
        return;
    }
    GstElement *src = gst_bin_get_by_name(GST_BIN(pipe), "src");
    GstElement *sink = gst_bin_get_by_name(GST_BIN(pipe), "sink");
    if (!src || !sink) {
        if (src) gst_object_unref(src);
        if (sink) gst_object_unref(sink);
        gst_object_unref(pipe);
        fail(owner, QStringLiteral("RustDesk decoder elements missing"));
        return;
    }
    gst_app_sink_set_emit_signals(GST_APP_SINK(sink), FALSE);
    gst_app_sink_set_max_buffers(GST_APP_SINK(sink), 2);
    gst_app_sink_set_drop(GST_APP_SINK(sink), TRUE);
    g_object_set(sink, "sync", FALSE, nullptr);
    g_object_set(src, "format", GST_FORMAT_TIME, nullptr);

    pipeline = pipe;
    appsrc = src;
    appsink = sink;
    decoderCodec = unionField;
    const GstStateChangeReturn ret = gst_element_set_state(pipeline, GST_STATE_PLAYING);
    if (ret == GST_STATE_CHANGE_FAILURE) {
        fail(owner, QStringLiteral("RustDesk decoder failed to start"));
        destroyDecoder();
        return;
    }
    qCInfo(lcRdClient) << "RustDesk decoder pipeline started for" << caps;
}

void RdClientWorker::Impl::pushEncoded(const QByteArray &data, bool key, qint64 ptsMs)
{
    if (!appsrc || !pipeline) return;
    GstBuffer *buf = gst_buffer_new_allocate(nullptr, static_cast<gsize>(data.size()), nullptr);
    if (!buf) return;
    gst_buffer_fill(buf, 0, data.constData(), static_cast<gsize>(data.size()));
    const GstClockTime pts = static_cast<GstClockTime>(ptsMs > 0 ? ptsMs : 0) * GST_MSECOND;
    GST_BUFFER_PTS(buf) = pts;
    GST_BUFFER_DTS(buf) = pts;
    GST_BUFFER_DURATION(buf) = 33 * GST_MSECOND;
    Q_UNUSED(key);
    const GstFlowReturn ret = gst_app_src_push_buffer(GST_APP_SRC(appsrc), buf);
    if (ret != GST_FLOW_OK) {
        qCWarning(lcRdClient) << "RustDesk appsrc push failed" << ret;
    }
}

void RdClientWorker::Impl::drainSamples(RdClientWorker *owner)
{
    if (!appsink) return;
    for (;;) {
        GstSample *sample = gst_app_sink_try_pull_sample(GST_APP_SINK(appsink), 0);
        if (!sample) break;
        GstCaps *caps = gst_sample_get_caps(sample);
        GstBuffer *buf = gst_sample_get_buffer(sample);
        if (caps && buf) {
            GstVideoInfo vi;
            if (gst_video_info_from_caps(&vi, caps) &&
                GST_VIDEO_INFO_FORMAT(&vi) == GST_VIDEO_FORMAT_RGB) {
                const int w = static_cast<int>(GST_VIDEO_INFO_WIDTH(&vi));
                const int h = static_cast<int>(GST_VIDEO_INFO_HEIGHT(&vi));
                const int stride = static_cast<int>(vi.stride[0]);
                GstMapInfo map;
                if (w > 0 && h > 0 && stride >= w * 3 &&
                    gst_buffer_map(buf, &map, GST_MAP_READ)) {
                    QImage img(w, h, QImage::Format_RGB888);
                    if (img.isNull()) {
                        // allocation failed; skip frame
                    } else {
                        for (int y = 0; y < h; ++y) {
                            std::memcpy(img.scanLine(y), map.data + y * stride, static_cast<size_t>(w * 3));
                        }
                        gst_buffer_unmap(buf, &map);
                        const bool sizeChanged = (frameW != w || frameH != h);
                        if (sizeChanged) {
                            frameW = w;
                            frameH = h;
                        }
                        frames++;
                        if (sizeChanged) {
                            const QString codecName = decoderCodec == 10 ? QStringLiteral("h264")
                                                    : decoderCodec == 11 ? QStringLiteral("h265")
                                                                         : QStringLiteral("vp8");
                            emit owner->connected(codecName, QSize(w, h));
                        }
                        emit owner->statsUpdated(frames, bytes,
                                                 decoderCodec == 10 ? QStringLiteral("h264")
                                                 : decoderCodec == 11 ? QStringLiteral("h265")
                                                                      : QStringLiteral("vp8"));
                        emit owner->frameReady(img);
                        gst_sample_unref(sample);
                        continue;
                    }
                    gst_buffer_unmap(buf, &map);
                }
            }
        }
        gst_sample_unref(sample);
    }
}

#endif // HAVE_GSTREAMER

// ===========================================================================
// Worker
// ===========================================================================

RdClientWorker::RdClientWorker(const QString &host, quint16 port, const QString &password)
    : m_host(host)
    , m_port(port)
    , m_password(password)
    , d(new Impl)
{
    d->host = host;
    d->port = port;
    d->password = password;
}

RdClientWorker::~RdClientWorker()
{
    requestStop();
#ifdef HAVE_GSTREAMER
    if (d) d->destroyDecoder();
#endif
}

void RdClientWorker::requestStop()
{
    m_stop.store(true);
}

void RdClientWorker::start()
{
    d->host = m_host;
    d->port = m_port;
    d->password = m_password;
    d->error.clear();
    d->errorEmitted = false;
    d->phase = Impl::Phase::Idle;
    d->frames = 0;
    d->bytes = 0;
    d->lastButtons = 0;

    QString err;
    const qintptr rawfd = rd::net::tcpConnect(m_host, m_port, static_cast<int>(kConnectTimeoutMs), &err);
    if (rawfd < 0) {
        const QString msg = QStringLiteral("RustDesk connect failed: %1").arg(err.isEmpty() ? QStringLiteral("timeout") : err);
        qCWarning(lcRdClient) << msg;
        emit errorOccurred(msg);
        emit closed();
        return;
    }
    d->fd = static_cast<rsock_t>(rawfd);
    d->phase = Impl::Phase::WaitHash;
    d->phaseStartMs = nowMs();
    qCInfo(lcRdClient) << "RustDesk client connected to" << m_host << m_port << "- waiting for Hash";

    while (!m_stop.load() && d->phase != Impl::Phase::Failed) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 1);
        QByteArray frame;
        const int n = d->pollFrame(&frame, 8);
        if (n < 0) {
            d->fail(this, d->error.isEmpty() ? QStringLiteral("Connection closed by remote host") : d->error);
            break;
        }
        if (n > 0 && !frame.isEmpty()) {
            d->handleFrame(this, frame);
        }
        if ((d->phase == Impl::Phase::WaitHash || d->phase == Impl::Phase::WaitLogin) &&
            nowMs() - d->phaseStartMs > kLoginTimeoutMs && d->phase != Impl::Phase::Failed) {
            d->fail(this, QStringLiteral("RustDesk handshake timed out"));
            break;
        }
#ifdef HAVE_GSTREAMER
        if (d->phase == Impl::Phase::Authed) {
            d->drainSamples(this);
        }
#endif
    }

#ifdef HAVE_GSTREAMER
    d->destroyDecoder();
#endif
    if (d->fd != kBadSock) {
        rd::net::closeSocket(static_cast<qintptr>(d->fd));
        d->fd = kBadSock;
    }
    qCInfo(lcRdClient) << "RustDesk client closed, frames=" << d->frames << "bytes=" << d->bytes;
    emit closed();
}

void RdClientWorker::sendMouse(int x, int y, int buttons, int wheelDelta)
{
    if (!d || d->phase != Impl::Phase::Authed || d->fd == kBadSock) return;
    const int w = d->frameW > 0 ? d->frameW : 1920;
    const int h = d->frameH > 0 ? d->frameH : 1080;
    const int px = qBound(0, static_cast<int>(qRound(x * w / 4095.0)), w);
    const int py = qBound(0, static_cast<int>(qRound(y * h / 4095.0)), h);
    buttons &= 0x07;

    if (wheelDelta != 0) {
        int steps = static_cast<int>(qRound(wheelDelta / 100.0));
        if (steps == 0) steps = wheelDelta > 0 ? 1 : -1;
        // RustDesk sends positive mouse_y for wheel-down; the server inverts it.
        const int mouseY = -steps * 40;
        d->sendMouseEvent(rd::msg::MOUSE_TYPE_WHEEL | (buttons << 3), px, mouseY);
        return;
    }

    int type = rd::msg::MOUSE_TYPE_MOVE;
    const int changed = buttons ^ d->lastButtons;
    if (changed != 0) {
        type = (buttons & changed) ? rd::msg::MOUSE_TYPE_DOWN : rd::msg::MOUSE_TYPE_UP;
    }
    d->lastButtons = buttons;
    d->sendMouseEvent(type | (buttons << 3), px, py);
}

void RdClientWorker::sendKeyControl(int controlKey, bool down)
{
    if (!d || d->phase != Impl::Phase::Authed || d->fd == kBadSock) return;
    d->sendKeyEvent(rd::msg::KEY_CONTROL, controlKey, down);
}

void RdClientWorker::sendKeyUnicode(int charCode, bool down)
{
    if (!d || d->phase != Impl::Phase::Authed || d->fd == kBadSock) return;
    d->sendKeyEvent(rd::msg::KEY_UNICODE, charCode, down);
}
