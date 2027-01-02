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

#include "webrtcclientworker.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QList>
#include <QLoggingCategory>
#include <QMutex>
#include <QMutexLocker>
#include <QSet>
#include <QTcpSocket>
#include <QThread>
#include <QUrl>
#include <cstring>

Q_LOGGING_CATEGORY(lcWebRtcClient, "opf.client.webrtc")

#ifdef HAVE_GSTREAMER
#include <gst/gst.h>
#include <gst/app/gstappsink.h>
#include <gst/sdp/gstsdpmessage.h>

// Same minimal local mirror of the webrtc-bad C API used by the server side
// (see server/webrtc/webRtcServer.cpp): the plugins-bad development headers
// are not available on all build hosts.
typedef struct _WebRtcSdpDesc {
    gint type;
    GstSDPMessage* sdp;
} WebRtcSdpDesc;

static constexpr gint kSdpOffer = 1;
static constexpr gint kSdpAnswer = 3;
// GstWebRTCRTPTransceiverDirection: NONE=0, INACTIVE=1, SENDONLY=2, RECVONLY=3,
// SENDRECV=4. The client only receives video from the server, so the offer
// must carry a=recvonly (an offer with a=sendonly makes webrtcbin create a
// sink pad instead of a receive src pad and no video pad is ever added).
static constexpr gint kTransceiverRecvOnly = 3;
#endif

namespace {

qint64 nowMs()
{
    return QDateTime::currentMSecsSinceEpoch();
}

constexpr qint64 kAnswerPollMs = 400;
constexpr qint64 kIcePollMs = 900;
constexpr qint64 kOfferDelayMs = 150;
constexpr qint64 kSignalingTimeoutMs = 20000;
constexpr qint64 kConnectTimeoutMs = 25000;

#ifdef HAVE_GSTREAMER
// GStreamer >= 1.26 regression in webrtcbin: when a remote answer is applied,
// _create_and_associate_transceivers_from_sdp() already assigns the
// transceiver's current-direction (gstwebrtcbin.c: trans->current_direction =
// direction). For an offerer, _update_transceiver_from_sdp_media() then sees
// new_dir == prev_dir and skips the block that creates the receive src pad,
// so pad-added never fires and no video is ever delivered. Our own offer is
// a=recvonly, so feeding webrtcbin an answer that says a=sendrecv instead of
// the server's a=sendonly leaves the negotiated direction at recvonly while
// making prev_dir (sendrecv) differ from new_dir (recvonly), which restores
// create of the receive pad on every GStreamer version.
QByteArray adjustAnswerSdpForReceive(const QByteArray& sdp)
{
    QByteArray out = sdp;
    out.replace("\r\na=sendonly\r\n", "\r\na=sendrecv\r\n");
    out.replace("\na=sendonly\n", "\na=sendrecv\n");
    return out;
}
#endif

} // namespace

struct WebRtcClientWorker::Impl {
    enum class Phase {
        Idle,
        NeedOffer,
        CreatingOffer,
        SettingLocal,
        PostOffer,
        WaitingAnswer,
        SettingRemote,
        Connecting,
        Connected,
        Failed
    };

    WebRtcClientWorker* owner = nullptr;
    Phase phase = Phase::Idle;
    qint64 phaseStartMs = 0;
    qint64 lastPollMs = 0;
    QString error;
    QSize frameSize;
    qint64 frames = 0;
    qint64 bytes = 0;
    QString encoding;

    void fail(const QString& message);

#ifdef HAVE_GSTREAMER
    GMainContext* ctx = nullptr;
    bool ctxPushed = false;
    GstElement* pipeline = nullptr;
    GstElement* webrtc = nullptr;
    GstElement* decodebin = nullptr;
    GstElement* conv = nullptr;
    GstElement* capsfilter = nullptr;
    GstElement* appsink = nullptr;
    GstElement* depay = nullptr;
    GstElement* vqueue = nullptr;
    GstBus* bus = nullptr;
    // pad-added is emitted from the GStreamer streaming thread that first
    // receives RTP, so the pending queue is guarded by padsMutex and drained
    // from the worker loop.
    QMutex padsMutex;
    QList<GstPad*> pendingPads; // ref'd webrtc src pads waiting to be linked
    gpointer datachannel = nullptr;
    bool dcOpen = false;
    bool offerReady = false;
    bool offerFailed = false;
    bool localDescSet = false;
    bool localDescFailed = false;
    bool remoteDescSet = false;
    bool remoteDescFailed = false;
    QByteArray offerSdp;
    QByteArray answerSdp;
    int iceState = 0;

    struct Ice {
        int mline = 0;
        QString candidate;
    };
    QList<Ice> pendingLocalIce;
    QList<Ice> deferredRemoteIce;
    QSet<QString> addedRemoteIce;

    static void onOfferPromise(GstPromise* pr, gpointer user);
    static bool setDescription(GstElement* webrtc, const QByteArray& sdp, gint type,
                               GstPromiseChangeFunc cb, Impl* impl);
    static void onLocalDescPromise(GstPromise* pr, gpointer user);
    static void onRemoteDescPromise(GstPromise* pr, gpointer user);
    static void onIceCandidate(GstElement* webrtc, guint mline, gchar* cand, gpointer user);
    static void onIceStateNotify(GObject* obj, GParamSpec* pspec, gpointer user);
    static void onDataChannelOpen(gpointer ch, gpointer user);
    static void onDataChannelClose(gpointer ch, gpointer user);
    static void onPadAdded(GstElement* webrtc, GstPad* pad, gpointer user);
    static void onDecodePadAdded(GstElement* dec, GstPad* pad, gpointer user);

    void pushSample(GstSample* sample);
    void onWebRtcPad(GstPad* pad);
#endif
};

namespace {

bool httpRequest(const QString& host, quint16 port, const QByteArray& method,
                 const QString& path, const QString& token, const QByteArray& body,
                 int* statusOut, QByteArray* bodyOut, QString* errOut)
{
    QTcpSocket sock;
    sock.connectToHost(host, port);
    if (!sock.waitForConnected(3000)) {
        if (errOut) *errOut = QStringLiteral("signaling connect %1:%2 failed: %3")
                                  .arg(host).arg(port).arg(sock.errorString());
        return false;
    }

    QString target = path;
    if (!token.isEmpty()) {
        target += QStringLiteral("?token=") + QString::fromLatin1(QUrl::toPercentEncoding(token));
    }
    QByteArray req;
    req += method + " " + target.toUtf8() + " HTTP/1.1\r\n";
    req += "Host: " + host.toUtf8() + ":" + QByteArray::number(port) + "\r\n";
    req += "Connection: close\r\n";
    req += "Accept: application/json\r\n";
    if (!token.isEmpty()) {
        req += "X-Openterface-Token: " + token.toUtf8() + "\r\n";
    }
    if (!body.isEmpty()) {
        req += "Content-Type: application/json\r\n";
    }
    req += "Content-Length: " + QByteArray::number(body.size()) + "\r\n\r\n";
    req += body;
    sock.write(req);
    if (!sock.waitForBytesWritten(3000)) {
        if (errOut) *errOut = QStringLiteral("signaling write failed");
        return false;
    }

    QByteArray response;
    int headerEnd = -1;
    int contentLength = -1;
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < 6000) {
        if (sock.bytesAvailable() > 0 || sock.waitForReadyRead(150)) {
            response += sock.readAll();
            if (headerEnd < 0) {
                headerEnd = response.indexOf("\r\n\r\n");
                if (headerEnd >= 0) {
                    const QByteArray head = response.left(headerEnd).toLower();
                    const int cl = head.indexOf("\ncontent-length:");
                    if (cl >= 0) {
                        contentLength = head.mid(cl + 16).trimmed().split('\n').value(0).trimmed().toInt();
                    } else {
                        contentLength = 0;
                    }
                }
            }
            if (headerEnd >= 0 && contentLength >= 0
                && response.size() >= headerEnd + 4 + contentLength) {
                break;
            }
        }
        if (sock.state() == QAbstractSocket::UnconnectedState) {
            response += sock.readAll();
            break;
        }
    }
    if (headerEnd < 0) headerEnd = response.indexOf("\r\n\r\n");
    if (headerEnd < 0) {
        if (errOut) *errOut = QStringLiteral("signaling: malformed HTTP response");
        return false;
    }
    const QByteArray head = response.left(headerEnd);
    const QList<QByteArray> lines = head.split('\n');
    const QList<QByteArray> statusParts = lines.value(0).trimmed().split(' ');
    const int status = statusParts.size() >= 2 ? statusParts.at(1).toInt() : 0;
    if (statusOut) *statusOut = status;
    if (bodyOut) *bodyOut = response.mid(headerEnd + 4);
    return true;
}

} // namespace

void WebRtcClientWorker::Impl::fail(const QString& message)
{
    if (phase == Phase::Failed) return;
    error = message;
    phase = Phase::Failed;
    qCWarning(lcWebRtcClient) << "WebRTC client error:" << message;
    if (owner) owner->errorOccurred(message);
}

#ifdef HAVE_GSTREAMER
namespace {

bool extractPromiseSdp(GstPromise* pr, const char* field, QByteArray* out)
{
    const GstStructure* reply = gst_promise_get_reply(pr);
    if (!reply) return false;
    if (gst_structure_has_field(reply, "error")) {
        return false;
    }
    const GValue* v = gst_structure_get_value(reply, field);
    if (!v) return false;
    const WebRtcSdpDesc* desc = static_cast<const WebRtcSdpDesc*>(g_value_get_boxed(v));
    if (!desc || !desc->sdp) return false;
    gchar* txt = gst_sdp_message_as_text(desc->sdp);
    if (!txt) return false;
    out->append(txt);
    g_free(txt);
    return true;
}

} // namespace

bool WebRtcClientWorker::Impl::setDescription(GstElement* webrtc, const QByteArray& sdp, gint type,
                                               GstPromiseChangeFunc cb, Impl* impl)
{
    GstSDPMessage* msg = nullptr;
    gst_sdp_message_new(&msg);
    if (!msg) return false;
    if (gst_sdp_message_parse_buffer(reinterpret_cast<const guint8*>(sdp.constData()),
                                     static_cast<guint>(sdp.size()), msg) != GST_SDP_OK) {
        gst_sdp_message_free(msg);
        return false;
    }
    WebRtcSdpDesc* desc = g_new0(WebRtcSdpDesc, 1);
    desc->type = type;
    desc->sdp = msg;
    GstPromise* p = gst_promise_new_with_change_func(cb, impl, nullptr);
    const char* signalName = (type == kSdpOffer) ? "set-local-description" : "set-remote-description";
    g_signal_emit_by_name(webrtc, signalName, desc, p);
    g_free(desc);
    gst_sdp_message_free(msg);
    return true;
}

void WebRtcClientWorker::Impl::onOfferPromise(GstPromise* pr, gpointer user)
{
    auto* d = static_cast<Impl*>(user);
    QByteArray sdp;
    const GstStructure* reply = gst_promise_get_reply(pr);
    if (reply && !gst_structure_has_field(reply, "error") && extractPromiseSdp(pr, "offer", &sdp)) {
        d->offerSdp = sdp;
        d->offerReady = true;
    } else {
        d->offerFailed = true;
    }
    gst_promise_unref(pr);
}

void WebRtcClientWorker::Impl::onLocalDescPromise(GstPromise* pr, gpointer user)
{
    auto* d = static_cast<Impl*>(user);
    const GstStructure* reply = gst_promise_get_reply(pr);
    if (reply && gst_structure_has_field(reply, "error")) {
        d->localDescFailed = true;
    } else {
        d->localDescSet = true;
    }
    gst_promise_unref(pr);
}

void WebRtcClientWorker::Impl::onRemoteDescPromise(GstPromise* pr, gpointer user)
{
    auto* d = static_cast<Impl*>(user);
    const GstStructure* reply = gst_promise_get_reply(pr);
    if (reply && gst_structure_has_field(reply, "error")) {
        d->remoteDescFailed = true;
    } else {
        d->remoteDescSet = true;
    }
    gst_promise_unref(pr);
}

void WebRtcClientWorker::Impl::onIceCandidate(GstElement*, guint mline, gchar* cand, gpointer user)
{
    auto* d = static_cast<Impl*>(user);
    if (!cand || !*cand) return;
    d->pendingLocalIce.append(Ice{static_cast<int>(mline), QString::fromUtf8(cand)});
}

void WebRtcClientWorker::Impl::onIceStateNotify(GObject* obj, GParamSpec*, gpointer user)
{
    auto* d = static_cast<Impl*>(user);
    gint state = 0;
    g_object_get(obj, "ice-connection-state", &state, nullptr);
    d->iceState = state;
    qCDebug(lcWebRtcClient) << "ICE connection state:" << state;
}

void WebRtcClientWorker::Impl::onDataChannelOpen(gpointer, gpointer user)
{
    auto* d = static_cast<Impl*>(user);
    d->dcOpen = true;
    qCInfo(lcWebRtcClient) << "WebRTC data channel open";
}

void WebRtcClientWorker::Impl::onDataChannelClose(gpointer, gpointer user)
{
    auto* d = static_cast<Impl*>(user);
    d->dcOpen = false;
    qCInfo(lcWebRtcClient) << "WebRTC data channel closed";
}

void WebRtcClientWorker::Impl::onPadAdded(GstElement*, GstPad* pad, gpointer user)
{
    auto* d = static_cast<Impl*>(user);
    if (!d || !d->decodebin) return;
    // A receive src pad is only added by webrtcbin once the first RTP packets
    // flow, and pad-added is emitted from that GStreamer thread. Queue the pad
    // and link it from the worker loop.
    gst_object_ref(pad);
    GstCaps* cur = gst_pad_get_current_caps(pad);
    GstCaps* qry = gst_pad_query_caps(pad, nullptr);
    gchar* curStr = cur ? gst_caps_to_string(cur) : nullptr;
    gchar* qryStr = qry ? gst_caps_to_string(qry) : nullptr;
    qCInfo(lcWebRtcClient) << "webrtc pad-added: pad=" << gst_pad_get_name(pad)
                           << "dir=" << (GST_PAD_DIRECTION(pad) == GST_PAD_SRC ? "src" : "sink")
                           << "currentCaps=" << (curStr ? curStr : "(none)")
                           << "queryCaps=" << (qryStr ? qryStr : "(none)");
    g_free(curStr);
    g_free(qryStr);
    if (cur) gst_caps_unref(cur);
    if (qry) gst_caps_unref(qry);
    QMutexLocker lock(&d->padsMutex);
    d->pendingPads.append(pad);
}

void WebRtcClientWorker::Impl::onWebRtcPad(GstPad* pad)
{
    if (!pad || !decodebin || !depay) return;
    if (GST_PAD_DIRECTION(pad) != GST_PAD_SRC) return;
    GstCaps* caps = gst_pad_get_current_caps(pad);
    const bool current = caps != nullptr;
    if (!caps) caps = gst_pad_query_caps(pad, nullptr);
    if (!caps) return; // still waiting for caps
    bool isVideo = false;
    bool unresolvedAny = false;
    const guint n = gst_caps_get_size(caps);
    for (guint i = 0; i < n; ++i) {
        const GstStructure* st = gst_caps_get_structure(caps, i);
        if (gst_structure_has_name(st, "ANY")) unresolvedAny = true;
        const gchar* media = gst_structure_get_string(st, "media");
        const gchar* encName = gst_structure_get_string(st, "encoding-name");
        if (media && g_ascii_strcasecmp(media, "video") == 0) isVideo = true;
        if (encName && g_ascii_strcasecmp(encName, "H264") == 0) isVideo = true;
    }
    if (!isVideo && unresolvedAny) {
        // Allowed caps are still unresolved (ANY): we only offer a single
        // H.264 video m-line, so after a short grace period treat this src pad
        // as that video pad.
        if (!current && nowMs() - phaseStartMs <= 1500) {
            gst_caps_unref(caps);
            return; // keep the pad pending and retry
        }
        isVideo = true;
        qCInfo(lcWebRtcClient) << "webrtc pad-added: assuming H.264 video pad for unresolved pad"
                               << gst_pad_get_name(pad);
    }
    if (!isVideo) {
        if (current) {
            gchar* capStr = gst_caps_to_string(caps);
            qCInfo(lcWebRtcClient) << "webrtc pad-added: ignoring non-video pad, pad="
                                   << gst_pad_get_name(pad) << "caps=" << (capStr ? capStr : "");
            g_free(capStr);
        }
        gst_caps_unref(caps);
        bool removed = false;
        {
            QMutexLocker lock(&padsMutex);
            removed = pendingPads.removeOne(pad);
        }
        if (removed) gst_object_unref(pad);
        return;
    }
    gst_caps_unref(caps);
    // The decode chain (rtph264depay ! queue ! decodebin ! videoconvert) is
    // already linked and playing; only the webrtcbin src pad is dynamic.
    GstPad* sink = gst_element_get_static_pad(depay, "sink");
    GstPadLinkReturn lr = GST_PAD_LINK_OK;
    if (!sink) {
        lr = GST_PAD_LINK_REFUSED;
    } else if (!gst_pad_is_linked(sink)) {
        lr = gst_pad_link(pad, sink);
    }
    if (sink) gst_object_unref(sink);
    if (lr != GST_PAD_LINK_OK) {
        qCWarning(lcWebRtcClient) << "WebRTC client: failed to link video pad to rtph264depay"
                                  << lr;
    } else {
        qCInfo(lcWebRtcClient) << "WebRTC video pad linked: webrtc src_0 -> rtph264depay";
    }
    bool removed = false;
    {
        QMutexLocker lock(&padsMutex);
        removed = pendingPads.removeOne(pad);
    }
    if (removed) gst_object_unref(pad);
}

void WebRtcClientWorker::Impl::onDecodePadAdded(GstElement*, GstPad* pad, gpointer user)
{
    auto* d = static_cast<Impl*>(user);
    if (!d || !d->conv) return;
    GstCaps* caps = gst_pad_get_current_caps(pad);
    if (!caps) caps = gst_pad_query_caps(pad, nullptr);
    gchar* capStr = caps ? gst_caps_to_string(caps) : nullptr;
    bool rawVideo = true;
    if (caps) {
        const gchar* name = gst_structure_get_name(gst_caps_get_structure(caps, 0));
        rawVideo = (name && (g_str_has_prefix(name, "video/x-raw") || g_strcmp0(name, "ANY") == 0));
    }
    if (!rawVideo) {
        qCInfo(lcWebRtcClient) << "decodebin exposed non-raw pad, ignoring:" << (capStr ? capStr : "");
        if (caps) gst_caps_unref(caps);
        g_free(capStr);
        return;
    }
    if (caps) gst_caps_unref(caps);
    GstPad* sink = gst_element_get_static_pad(d->conv, "sink");
    if (sink) {
        if (!gst_pad_is_linked(sink)) {
            const GstPadLinkReturn r = gst_pad_link(pad, sink);
            qCInfo(lcWebRtcClient) << "Linked decodebin to videoconvert:" << r
                                   << "caps=" << (capStr ? capStr : "(none)");
        }
        gst_object_unref(sink);
    }
    g_free(capStr);
}

void WebRtcClientWorker::Impl::pushSample(GstSample* sample)
{
    GstCaps* caps = gst_sample_get_caps(sample);
    GstBuffer* buf = gst_sample_get_buffer(sample);
    if (!caps || !buf) {
        gst_sample_unref(sample);
        return;
    }
    const GstStructure* s = gst_caps_get_structure(caps, 0);
    int w = 0;
    int h = 0;
    gst_structure_get_int(s, "width", &w);
    gst_structure_get_int(s, "height", &h);
    GstMapInfo map;
    if (w > 0 && h > 0 && gst_buffer_map(buf, &map, GST_MAP_READ)) {
        int stride = static_cast<int>(map.size / static_cast<gsize>(h));
        if (stride < w * 3) stride = w * 3;
        QImage img(w, h, QImage::Format_RGB888);
        const uchar* src = map.data;
        if (stride == w * 3) {
            memcpy(img.bits(), src, static_cast<size_t>(w) * 3 * static_cast<size_t>(h));
        } else {
            for (int y = 0; y < h; ++y) {
                memcpy(img.scanLine(y), src + static_cast<size_t>(y) * stride,
                       static_cast<size_t>(w) * 3);
            }
        }
        gst_buffer_unmap(buf, &map);
        gst_sample_unref(sample);

        bytes += static_cast<qint64>(w) * h * 3;
        ++frames;
        if (frameSize != QSize(w, h)) {
            frameSize = QSize(w, h);
            qCInfo(lcWebRtcClient) << "WebRTC video frame size:" << frameSize;
        }
        if (encoding.isEmpty()) {
            encoding = QStringLiteral("h264");
        }
        if (phase != Phase::Connected) {
            phase = Phase::Connected;
            qCInfo(lcWebRtcClient) << "WebRTC client connected, video receiving" << frameSize;
            if (owner) owner->connected(encoding, frameSize);
        }
        if (owner) owner->frameReady(img);
        return;
    }
    gst_sample_unref(sample);
}
#endif // HAVE_GSTREAMER

WebRtcClientWorker::WebRtcClientWorker(const QString &host, quint16 port, const QString &token)
    : m_host(host), m_port(port), m_token(token), d(new Impl)
{
    d->owner = this;
    d->encoding = QStringLiteral("h264");
}

WebRtcClientWorker::~WebRtcClientWorker() = default;

void WebRtcClientWorker::requestStop()
{
    m_stop.store(true);
}

void WebRtcClientWorker::sendMouse(int x, int y, int vncButtonMask)
{
#ifdef HAVE_GSTREAMER
    if (!d || !d->datachannel || !d->dcOpen) return;
    QJsonObject o;
    o[QStringLiteral("type")] = QStringLiteral("mouse");
    o[QStringLiteral("buttonMask")] = vncButtonMask;
    o[QStringLiteral("x")] = qBound(0, x, 4095);
    o[QStringLiteral("y")] = qBound(0, y, 4095);
    o[QStringLiteral("pressed")] = (vncButtonMask != 0);
    const QByteArray json = QJsonDocument(o).toJson(QJsonDocument::Compact);
    gboolean ok = FALSE;
    g_signal_emit_by_name(d->datachannel, "send-string", json.constData(), &ok);
#else
    Q_UNUSED(x); Q_UNUSED(y); Q_UNUSED(vncButtonMask);
#endif
}

void WebRtcClientWorker::sendKey(quint32 keysym, bool down, int modifier)
{
#ifdef HAVE_GSTREAMER
    if (!d || !d->datachannel || !d->dcOpen) return;
    QJsonObject o;
    o[QStringLiteral("type")] = QStringLiteral("keyboard");
    o[QStringLiteral("keysym")] = static_cast<qint64>(keysym);
    o[QStringLiteral("down")] = down;
    o[QStringLiteral("modifier")] = modifier;
    const QByteArray json = QJsonDocument(o).toJson(QJsonDocument::Compact);
    gboolean ok = FALSE;
    g_signal_emit_by_name(d->datachannel, "send-string", json.constData(), &ok);
#else
    Q_UNUSED(keysym); Q_UNUSED(down); Q_UNUSED(modifier);
#endif
}

void WebRtcClientWorker::start()
{
#ifndef HAVE_GSTREAMER
    emit errorOccurred(QStringLiteral("WebRTC client requires GStreamer support (built without GStreamer)"));
    emit closed();
#else
    qCInfo(lcWebRtcClient) << "Connecting WebRTC client to" << m_host << m_port
                           << (m_token.isEmpty() ? QStringLiteral("(no token)") : QStringLiteral("(token)"));

    // Private GLib main context so webrtcbin/GStreamer sources are dispatched
    // on this worker thread only.
    d->ctx = g_main_context_new();
    g_main_context_push_thread_default(d->ctx);
    d->ctxPushed = true;

    gst_init(nullptr, nullptr);

    d->pipeline = gst_pipeline_new("webrtc-client");
    d->webrtc = gst_element_factory_make("webrtcbin", "webrtc");
    d->depay = gst_element_factory_make("rtph264depay", "depay");
    d->vqueue = gst_element_factory_make("queue", "vqueue");
    d->decodebin = gst_element_factory_make("decodebin", "dec");
    d->conv = gst_element_factory_make("videoconvert", "conv");
    d->capsfilter = gst_element_factory_make("capsfilter", "capf");
    d->appsink = gst_element_factory_make("appsink", "sink");
    if (!d->pipeline || !d->webrtc || !d->depay || !d->vqueue || !d->decodebin
        || !d->conv || !d->capsfilter || !d->appsink) {
        d->fail(QStringLiteral("WebRTC client: failed to create GStreamer elements "
                               "(need webrtcbin/rtph264depay/queue/decodebin/videoconvert/appsink)"));
    }

    if (d->phase != Impl::Phase::Failed) {
        GstCaps* rawCaps = gst_caps_from_string("video/x-raw,format=RGB");
        g_object_set(d->capsfilter, "caps", rawCaps, nullptr);
        g_object_set(d->appsink, "emit-signals", FALSE, "sync", FALSE,
                     "max-buffers", 2, "drop", TRUE, "caps", rawCaps, nullptr);
        gst_caps_unref(rawCaps);
        g_object_set(d->vqueue, "max-size-buffers", 4, "max-size-bytes", 0,
                     "max-size-time", static_cast<guint64>(0),
                     "leaky", 2 /* downstream */, nullptr);

        g_object_set(d->webrtc, "bundle-policy", 3 /* max-bundle */, nullptr);

        gst_bin_add_many(GST_BIN(d->pipeline), d->webrtc, d->depay, d->vqueue,
                         d->decodebin, d->conv, d->capsfilter, d->appsink, nullptr);
        // Link the whole decode chain statically at construction time (the same
        // layout the RustDesk client decoder uses); only the webrtcbin src pad
        // is linked dynamically once RTP starts flowing. Linking decodebin's
        // input into an already-PLAYING pipeline left it unable to autoplug on
        // the bundled GStreamer.
        if (!gst_element_link_many(d->depay, d->vqueue, d->decodebin, nullptr)) {
            d->fail(QStringLiteral("WebRTC client: failed to link depayloader chain"));
        } else if (!gst_element_link_many(d->conv, d->capsfilter, d->appsink, nullptr)) {
            d->fail(QStringLiteral("WebRTC client: failed to link decode chain"));
        }

        d->bus = gst_element_get_bus(d->pipeline);
        g_signal_connect(d->webrtc, "pad-added", G_CALLBACK(Impl::onPadAdded), d.get());
        g_signal_connect(d->webrtc, "on-ice-candidate", G_CALLBACK(Impl::onIceCandidate), d.get());
        g_signal_connect(d->webrtc, "notify::ice-connection-state",
                         G_CALLBACK(Impl::onIceStateNotify), d.get());
        g_signal_connect(d->decodebin, "pad-added", G_CALLBACK(Impl::onDecodePadAdded), d.get());

        // One receive-only video transceiver offering H.264.
        GstCaps* videoCaps = gst_caps_from_string(
            "application/x-rtp,media=video,encoding-name=H264,payload=96,clock-rate=90000");
        gpointer transceiver = nullptr;
        g_signal_emit_by_name(d->webrtc, "add-transceiver", kTransceiverRecvOnly,
                              videoCaps, &transceiver);
        gst_caps_unref(videoCaps);

    }

    if (d->phase != Impl::Phase::Failed) {
        const GstStateChangeReturn ret = gst_element_set_state(d->pipeline, GST_STATE_PLAYING);
        if (ret == GST_STATE_CHANGE_FAILURE) {
            d->fail(QStringLiteral("WebRTC client: failed to start GStreamer pipeline"));
        } else {
            // Ordered "hid" data channel, created after the pipeline is PLAYING
            // and before the offer so it is negotiated in the SDP.
            gpointer channel = nullptr;
            g_signal_emit_by_name(d->webrtc, "create-data-channel", "hid", nullptr, &channel);
            if (!channel) {
                d->fail(QStringLiteral("WebRTC client: failed to create hid data channel"));
            } else {
                d->datachannel = channel;
                g_signal_connect(d->datachannel, "on-open", G_CALLBACK(Impl::onDataChannelOpen), d.get());
                g_signal_connect(d->datachannel, "on-close", G_CALLBACK(Impl::onDataChannelClose), d.get());
                d->phase = Impl::Phase::NeedOffer;
                d->phaseStartMs = nowMs();
            }
        }
    }

    qint64 lastStatsMs = 0;
    qint64 lastStatsFrames = -1;

    while (!m_stop.load() && d->phase != Impl::Phase::Failed) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 1);
        while (g_main_context_iteration(d->ctx, FALSE)) {
        }
        QList<GstPad*> pendingSnapshot;
        {
            QMutexLocker lock(&d->padsMutex);
            pendingSnapshot = d->pendingPads;
        }
        for (GstPad* p : pendingSnapshot) {
            d->onWebRtcPad(p);
        }

        const qint64 now = nowMs();

        if (d->phase != Impl::Phase::Connected
            && d->phase != Impl::Phase::Idle
            && now - d->phaseStartMs > ((d->phase == Impl::Phase::Connecting)
                                            ? kConnectTimeoutMs : kSignalingTimeoutMs)) {
            d->fail(d->phase == Impl::Phase::Connecting
                        ? QStringLiteral("WebRTC: no video received before timeout")
                        : QStringLiteral("WebRTC signaling timed out"));
            break;
        }

        switch (d->phase) {
        case Impl::Phase::NeedOffer:
            if (now - d->phaseStartMs >= kOfferDelayMs) {
                GstPromise* p = gst_promise_new_with_change_func(Impl::onOfferPromise, d.get(), nullptr);
                g_signal_emit_by_name(d->webrtc, "create-offer", nullptr, p);
                d->phase = Impl::Phase::CreatingOffer;
                d->phaseStartMs = now;
            }
            break;
        case Impl::Phase::CreatingOffer:
            if (d->offerFailed) {
                d->fail(QStringLiteral("WebRTC: create-offer failed"));
            } else if (d->offerReady) {
                if (!Impl::setDescription(d->webrtc, d->offerSdp, kSdpOffer,
                                             Impl::onLocalDescPromise, d.get())) {
                    d->fail(QStringLiteral("WebRTC: unable to parse local offer SDP"));
                } else {
                    d->phase = Impl::Phase::SettingLocal;
                }
            }
            break;
        case Impl::Phase::SettingLocal:
            if (d->localDescFailed) {
                d->fail(QStringLiteral("WebRTC: set-local-description failed"));
            } else if (d->localDescSet) {
                d->phase = Impl::Phase::PostOffer;
            }
            break;
        case Impl::Phase::PostOffer: {
            QJsonObject o;
            o[QStringLiteral("type")] = QStringLiteral("offer");
            o[QStringLiteral("sdp")] = QString::fromUtf8(d->offerSdp);
            const QByteArray body = QJsonDocument(o).toJson(QJsonDocument::Compact);
            int status = 0;
            QByteArray resp;
            QString err;
            if (!httpRequest(m_host, m_port, "POST", QStringLiteral("/offer"), m_token,
                             body, &status, &resp, &err)) {
                d->fail(QStringLiteral("WebRTC signaling: %1").arg(err));
            } else if (status != 200) {
                d->fail(QStringLiteral("WebRTC server rejected offer (HTTP %1): %2")
                            .arg(status).arg(QString::fromUtf8(resp.left(200))));
            } else {
                qCInfo(lcWebRtcClient) << "WebRTC offer accepted, waiting for answer";
                d->phase = Impl::Phase::WaitingAnswer;
                d->lastPollMs = 0;
                d->phaseStartMs = now;
            }
            break;
        }
        case Impl::Phase::WaitingAnswer:
        case Impl::Phase::SettingRemote:
        case Impl::Phase::Connecting:
        case Impl::Phase::Connected: {
            // Send gathered local ICE candidates to the peer through signaling.
            while (!d->pendingLocalIce.isEmpty()) {
                const Impl::Ice ice = d->pendingLocalIce.takeFirst();
                QJsonObject io;
                io[QStringLiteral("candidate")] = ice.candidate;
                io[QStringLiteral("sdpMid")] = QString::number(ice.mline);
                io[QStringLiteral("sdpMLineIndex")] = ice.mline;
                int st = 0;
                QByteArray rb;
                QString er;
                if (!httpRequest(m_host, m_port, "POST", QStringLiteral("/ice"), m_token,
                                 QJsonDocument(io).toJson(QJsonDocument::Compact), &st, &rb, &er)) {
                    qCDebug(lcWebRtcClient) << "ICE post failed:" << er;
                }
            }

            const qint64 pollInterval = (d->phase == Impl::Phase::WaitingAnswer)
                                            ? kAnswerPollMs
                                            : (d->phase == Impl::Phase::Connected ? 2000 : kIcePollMs);
            if (d->phase != Impl::Phase::SettingRemote && now - d->lastPollMs >= pollInterval) {
                d->lastPollMs = now;
                int st = 0;
                QByteArray rb;
                QString er;
                if (httpRequest(m_host, m_port, "GET", QStringLiteral("/sdp"), m_token,
                                QByteArray(), &st, &rb, &er) && st == 200) {
                    QJsonParseError pe{};
                    const QJsonDocument doc = QJsonDocument::fromJson(rb, &pe);
                    if (pe.error == QJsonParseError::NoError && doc.isObject()) {
                        const QJsonObject jo = doc.object();
                        if (d->phase == Impl::Phase::WaitingAnswer
                            && jo.value(QStringLiteral("type")).toString() == QLatin1String("answer")
                            && !jo.value(QStringLiteral("sdp")).toString().isEmpty()) {
                            const QByteArray rawAnswer =
                                jo.value(QStringLiteral("sdp")).toString().toUtf8();
                            d->answerSdp = adjustAnswerSdpForReceive(rawAnswer);
                            d->deferredRemoteIce.clear();
                            for (const QJsonValue& v : jo.value(QStringLiteral("candidates")).toArray()) {
                                const QJsonObject co = v.toObject();
                                const QString cand = co.value(QStringLiteral("candidate")).toString();
                                if (cand.isEmpty()) continue;
                                d->deferredRemoteIce.append(Impl::Ice{
                                    co.value(QStringLiteral("sdpMLineIndex")).toInt(0), cand});
                            }
                            if (!Impl::setDescription(d->webrtc, d->answerSdp, kSdpAnswer,
                                                         Impl::onRemoteDescPromise, d.get())) {
                                d->fail(QStringLiteral("WebRTC: unable to parse answer SDP"));
                            } else {
                                qCInfo(lcWebRtcClient) << "WebRTC answer received";
                                d->phase = Impl::Phase::SettingRemote;
                            }
                        } else if (d->phase == Impl::Phase::Connecting
                                   || d->phase == Impl::Phase::Connected) {
                            for (const QJsonValue& v : jo.value(QStringLiteral("candidates")).toArray()) {
                                const QJsonObject co = v.toObject();
                                const QString cand = co.value(QStringLiteral("candidate")).toString();
                                if (cand.isEmpty()) continue;
                                const int mline = co.value(QStringLiteral("sdpMLineIndex")).toInt(0);
                                const QString key = QString::number(mline) + QLatin1Char('|') + cand;
                                if (d->addedRemoteIce.contains(key)) continue;
                                d->addedRemoteIce.insert(key);
                                g_signal_emit_by_name(d->webrtc, "add-ice-candidate",
                                                      static_cast<guint>(qMax(0, mline)),
                                                      cand.toUtf8().constData());
                            }
                        }
                    }
                }
            }

            if (d->phase == Impl::Phase::SettingRemote) {
                if (d->remoteDescFailed) {
                    d->fail(QStringLiteral("WebRTC: set-remote-description failed"));
                } else if (d->remoteDescSet) {
                    for (const Impl::Ice& ice : d->deferredRemoteIce) {
                        const QString key = QString::number(ice.mline) + QLatin1Char('|') + ice.candidate;
                        if (d->addedRemoteIce.contains(key)) continue;
                        d->addedRemoteIce.insert(key);
                        g_signal_emit_by_name(d->webrtc, "add-ice-candidate",
                                              static_cast<guint>(qMax(0, ice.mline)),
                                              ice.candidate.toUtf8().constData());
                    }
                    d->deferredRemoteIce.clear();
                    d->phase = Impl::Phase::Connecting;
                    d->phaseStartMs = now;
                    d->lastPollMs = now - kIcePollMs + 200; // pick up trickled candidates soon
                }
            }

            // Surface pipeline errors/warnings from GStreamer on the log.
            if (d->bus) {
                GstMessage* msg = nullptr;
                while ((msg = gst_bus_pop_filtered(
                            d->bus, static_cast<GstMessageType>(GST_MESSAGE_ERROR
                                                                    | GST_MESSAGE_WARNING
                                                                    | GST_MESSAGE_EOS)))) {
                    const GstMessageType mt = GST_MESSAGE_TYPE(msg);
                    GstObject* src = GST_MESSAGE_SRC(msg);
                    const QString srcName = (src && GST_IS_OBJECT(src))
                                                ? QString::fromLatin1(GST_OBJECT_NAME(src))
                                                : QStringLiteral("?");
                    if (mt == GST_MESSAGE_ERROR) {
                        GError* gerr = nullptr;
                        gchar* dbg = nullptr;
                        gst_message_parse_error(msg, &gerr, &dbg);
                        qCWarning(lcWebRtcClient) << "GStreamer error from" << srcName << ":"
                                                  << (gerr ? QString::fromUtf8(gerr->message) : QString())
                                                  << (dbg ? QString::fromUtf8(dbg) : QString());
                        if (gerr) g_error_free(gerr);
                        if (dbg) g_free(dbg);
                    } else if (mt == GST_MESSAGE_WARNING) {
                        GError* gerr = nullptr;
                        gst_message_parse_warning(msg, &gerr, nullptr);
                        qCDebug(lcWebRtcClient) << "GStreamer warning from" << srcName << ":"
                                                << (gerr ? QString::fromUtf8(gerr->message) : QString());
                        if (gerr) g_error_free(gerr);
                    } else {
                        qCInfo(lcWebRtcClient) << "GStreamer EOS from" << srcName;
                    }
                    gst_message_unref(msg);
                }
            }

            // Drain decoded video frames.
            if (d->appsink) {
                for (int i = 0; i < 3; ++i) {
                    GstSample* sample = gst_app_sink_try_pull_sample(
                        GST_APP_SINK(d->appsink), 0);
                    if (!sample) break;
                    d->pushSample(sample);
                }
            }

            if (d->phase == Impl::Phase::Connected
                && (d->iceState == 4 || d->iceState == 5 || d->iceState == 6)) {
                d->fail(QStringLiteral("WebRTC connection lost (ICE state %1)").arg(d->iceState));
            }

            if (d->frames != lastStatsFrames && now - lastStatsMs >= 400) {
                lastStatsMs = now;
                lastStatsFrames = d->frames;
                emit statsUpdated(d->frames, d->bytes, d->encoding);
            }
            break;
        }
        default:
            break;
        }

        QThread::msleep(2);
    }

    if (d->webrtc) g_signal_handlers_disconnect_by_data(d->webrtc, d.get());
    if (d->decodebin) g_signal_handlers_disconnect_by_data(d->decodebin, d.get());
    if (d->datachannel) {
        g_signal_handlers_disconnect_by_data(d->datachannel, d.get());
        gst_object_unref(d->datachannel);
        d->datachannel = nullptr;
    }
    {
        QMutexLocker lock(&d->padsMutex);
        for (GstPad* p : d->pendingPads) {
            gst_object_unref(p);
        }
        d->pendingPads.clear();
    }
    if (d->bus) {
        gst_object_unref(d->bus);
        d->bus = nullptr;
    }
    if (d->pipeline) {
        gst_element_set_state(d->pipeline, GST_STATE_NULL);
        gst_object_unref(d->pipeline);
        d->pipeline = nullptr;
    }
    d->webrtc = nullptr;
    d->decodebin = nullptr;
    d->conv = nullptr;
    d->capsfilter = nullptr;
    d->appsink = nullptr;
    d->depay = nullptr;
    d->vqueue = nullptr;
    if (d->ctxPushed) {
        g_main_context_pop_thread_default(d->ctx);
        d->ctxPushed = false;
    }
    if (d->ctx) {
        g_main_context_unref(d->ctx);
        d->ctx = nullptr;
    }

    qCInfo(lcWebRtcClient) << "WebRTC client worker finished, frames=" << d->frames;
    emit closed();
#endif
}
