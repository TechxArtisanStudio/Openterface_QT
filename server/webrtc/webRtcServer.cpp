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

#include "webRtcServer.h"
#include "webRtcSignalingServer.h"

#include "ui/globalsetting.h"
#include "host/cameramanager.h"
#include "host/HostManager.h"
#include "server/client/remoteclientmanager.h"
#include "target/MouseManager.h"
#include "server/vnc/vncKeyMap.h"

#include <QElapsedTimer>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonParseError>
#include <QLoggingCategory>
#include <QRandomGenerator>
#include <QTimer>
#include <cstring>

Q_LOGGING_CATEGORY(lcWebRtc, "opf.server.webrtc")

#ifdef HAVE_GSTREAMER
#include <gst/gst.h>
#include <gst/app/gstappsrc.h>
#include <gst/app/gstappsink.h>
#include <gst/sdp/gstsdpmessage.h>
#include <gst/sdp/gstsdp.h>

/*
 * The WebRTC C API (gst/webrtc/webrtc.h) ships in a separate development
 * package (gstreamer1.0-plugins-bad devel) which is not always present on the
 * build host. Only one structure from that API is needed across the boundary:
 *
 *   GstWebRTCSessionDescription { GstWebRTCSDPType type; GstSDPMessage *sdp; }
 *   GstWebRTCSDPType: OFFER=1, PRANSWER=2, ANSWER=3, ROLLBACK=4.
 *
 * Declaring it locally keeps the build independent of the plugins-bad headers
 * and of an explicit libgstwebrtc link dependency: webrtcbin is created by
 * factory name and driven through its signals/actions; SDP handling uses the
 * core libgstreamer SDP API.
 */
typedef struct _WebRtcSessionDescription {
    gint type;
    GstSDPMessage* sdp;
} WebRtcSessionDescription;

static constexpr gint kSdpOffer = 1;
static constexpr gint kSdpAnswer = 3;
#endif // HAVE_GSTREAMER

namespace {

const char* const kTokenAlphabet = "ABCDEFGHJKLMNPQRSTUVWXYZ23456789";

QString generateToken()
{
    QString out;
    for (int i = 0; i < 8; ++i) {
        out += QLatin1Char(kTokenAlphabet[QRandomGenerator::global()->bounded(32)]);
    }
    return out;
}

// ---------------------------------------------------------------------------
// Minimal SDP helpers (offer filtering + m-line mid lookup)
// ---------------------------------------------------------------------------

QStringList splitSdp(const QString& sdp)
{
    QString norm = sdp;
    norm.replace(QLatin1String("\r\n"), QLatin1String("\n"));
    return norm.split('\n');
}

bool isSectionStart(const QString& line)
{
    return line.startsWith(QLatin1String("m="));
}

// Returns the video m-line index, or -1 when the offer has no video section.
int findVideoMline(const QStringList& lines)
{
    int current = -1;
    for (const QString& raw : lines) {
        const QString line = raw.trimmed();
        if (isSectionStart(line)) {
            ++current;
            if (line.startsWith(QLatin1String("m=video "))) return current;
        }
    }
    return -1;
}

// Codec names (rtpmap encoding names, no RTX) listed in the video m= section.
QStringList offerVideoCodecNames(const QStringList& lines)
{
    QStringList names;
    bool inVideo = false;
    for (const QString& raw : lines) {
        const QString line = raw.trimmed();
        if (isSectionStart(line)) {
            inVideo = line.startsWith(QLatin1String("m=video "));
            continue;
        }
        if (!inVideo) continue;
        if (line.startsWith(QLatin1String("a=rtpmap:"))) {
            const QString rest = line.mid(9);
            const int sp = rest.indexOf(' ');
            if (sp <= 0) continue;
            const QString enc = rest.mid(sp + 1).section('/', 0, 0).toUpper();
            if (enc == QLatin1String("RTX")) continue;
            if (!names.contains(enc)) names.append(enc);
        }
    }
    return names;
}

// Rewrites the offer so the video m= section only keeps `encodingName` (and
// drops its rtx/fec companions and all other codecs). Returns the filtered SDP
// and the kept payload type; empty string on failure.
QString filterOfferSdpToCodec(const QString& sdp, const QString& encodingName, int* payloadTypeOut)
{
    const QStringList lines = splitSdp(sdp);
    QList<int> keepPts;

    bool inV = false;
    for (const QString& raw : lines) {
        const QString line = raw.trimmed();
        if (isSectionStart(line)) { inV = line.startsWith(QLatin1String("m=video ")); continue; }
        if (!inV) continue;
        if (line.startsWith(QLatin1String("a=rtpmap:"))) {
            const QString rest = line.mid(9);
            const int sp = rest.indexOf(' ');
            if (sp <= 0) continue;
            bool ok = false;
            const int pt = rest.left(sp).toInt(&ok);
            if (!ok) continue;
            const QString enc = rest.mid(sp + 1).section('/', 0, 0);
            if (enc.compare(encodingName, Qt::CaseInsensitive) == 0) keepPts.append(pt);
        }
    }
    if (keepPts.isEmpty()) return QString();
    // Keep only the first payload type of the requested codec: the m= line is
    // rewritten to advertise a single payload, so leaving rtpmap/fmtp entries
    // for the other payload types in place produces an SDP that webrtcbin
    // rejects when setting the remote description.
    const int chosenPt = keepPts.first();
    keepPts = QList<int>{chosenPt};

    QStringList out;
    bool inVideo = false;
    bool videoSeen = false;
    for (const QString& raw : lines) {
        const QString line = raw.trimmed();
        if (isSectionStart(line)) {
            inVideo = line.startsWith(QLatin1String("m=video "));
            if (inVideo) {
                videoSeen = true;
                const QStringList parts = line.split(' ', Qt::SkipEmptyParts);
                if (parts.size() < 4) return QString();
                out.append(parts.at(0) + QLatin1Char(' ') + parts.at(1) + QLatin1Char(' ')
                           + parts.at(2) + QLatin1Char(' ') + QString::number(chosenPt));
                continue;
            }
            out.append(raw);
            continue;
        }
        if (!inVideo) {
            out.append(raw);
            continue;
        }
        bool drop = false;
        if (line.startsWith(QLatin1String("a=rtpmap:")) || line.startsWith(QLatin1String("a=fmtp:"))
            || line.startsWith(QLatin1String("a=rtcp-fb:"))) {
            const QString rest = line.section(':', 1);
            const int sp = rest.indexOf(' ');
            const QString ptStr = (sp >= 0) ? rest.left(sp) : rest;
            bool ok = false;
            const int pt = ptStr.toInt(&ok);
            if (!ok || !keepPts.contains(pt)) drop = true;
        }
        if (!drop) out.append(raw);
    }
    if (!videoSeen) return QString();
    if (payloadTypeOut) *payloadTypeOut = chosenPt;
    return out.join(QLatin1Char('\n'));
}

// Returns the a=mid value of m-line `mline`, or its index as a string.
QString sdpMidForMline(const QString& sdp, int mline)
{
    if (sdp.isEmpty()) return QString::number(mline);
    const QStringList lines = splitSdp(sdp);
    int current = -1;
    bool inTarget = false;
    for (const QString& raw : lines) {
        const QString line = raw.trimmed();
        if (isSectionStart(line)) {
            ++current;
            inTarget = (current == mline);
            continue;
        }
        if (inTarget && line.startsWith(QLatin1String("a=mid:"))) {
            return line.mid(6).trimmed();
        }
    }
    return QString::number(mline);
}

// Inserts "b=AS:<kbps>" after the video m= line when no bandwidth line exists.
QString addVideoBandwidth(const QString& sdp, int kbps)
{
    if (kbps <= 0 || sdp.isEmpty()) return sdp;
    const QStringList lines = splitSdp(sdp);
    QStringList out;
    bool inVideo = false;
    for (int i = 0; i < lines.size(); ++i) {
        const QString line = lines.at(i).trimmed();
        if (isSectionStart(line)) {
            inVideo = line.startsWith(QLatin1String("m=video "));
            out.append(lines.at(i));
            if (inVideo) {
                bool hasBandwidth = false;
                for (int j = i + 1; j < lines.size(); ++j) {
                    const QString l2 = lines.at(j).trimmed();
                    if (isSectionStart(l2)) break;
                    if (l2.startsWith(QLatin1String("b="))) { hasBandwidth = true; break; }
                }
                if (!hasBandwidth) out.append(QStringLiteral("b=AS:%1").arg(kbps));
            }
            continue;
        }
        if (inVideo && line.startsWith(QLatin1String("b="))) continue;
        out.append(lines.at(i));
    }
    return out.join(QLatin1Char('\n'));
}

#ifdef HAVE_GSTREAMER
struct WebRtcGstState {
    GstElement* pipeline = nullptr;
    GstElement* chain = nullptr;
    GstElement* webrtc = nullptr;
    GstAppSrc* appsrc = nullptr;
    GstPad* webrtcSinkPad = nullptr;
    int generation = 0;
    bool hasCaps = false;
    int capsWidth = 0;
    int capsHeight = 0;
    bool capsBgra = true;
    guint64 frameIndex = 0;
    int fps = 25;
    int videoMline = 0;
    QString codec;
    QString encoderName;
};

struct PromiseCtx {
    WebRtcServer* self;
    int kind; // 0 = set-remote-description, 1 = create-answer, 2 = set-local-description
    int gen;
};

void promiseReplyCb(GstPromise* pr, gpointer user)
{
    PromiseCtx* c = static_cast<PromiseCtx*>(user);
    WebRtcServer* self = c->self;
    const int kind = c->kind;
    const int gen = c->gen;
    delete c;

    bool ok = true;
    QString sdpText;
    const GstStructure* reply = gst_promise_get_reply(pr);
    // A successful webrtcbin action replies with an empty (or NULL) structure;
    // failures carry an "error" field in the reply structure.
    if (reply && gst_structure_has_field(reply, "error")) {
        ok = false;
        gchar* st = gst_structure_to_string(reply);
        qWarning() << "WebRTC promise error (kind" << kind << "):" << (st ? st : "?");
        g_free(st);
    } else if (kind == 1) {
        const GValue* v = gst_structure_get_value(reply, "answer");
        if (v) {
            const WebRtcSessionDescription* dsc =
                static_cast<const WebRtcSessionDescription*>(g_value_get_boxed(v));
            if (dsc && dsc->sdp) {
                gchar* txt = gst_sdp_message_as_text(dsc->sdp);
                if (txt) {
                    sdpText = QString::fromUtf8(txt);
                    g_free(txt);
                }
            }
        }
        if (sdpText.isEmpty()) ok = false;
    }
    gst_promise_unref(pr);

    if (!self) return;
    QMetaObject::invokeMethod(self, [self, kind, gen, ok, sdpText]() {
        self->handlePromiseReply(kind, gen, ok, sdpText);
    }, Qt::QueuedConnection);
}

GstPromise* makePromise(WebRtcServer* self, int kind, int gen)
{
    return gst_promise_new_with_change_func(promiseReplyCb, new PromiseCtx{self, kind, gen}, nullptr);
}

void onDataChannelMessageCb(gpointer /*channel*/, gchar* message, gpointer userData)
{
    WebRtcServer* self = static_cast<WebRtcServer*>(userData);
    if (!self || !message) return;
    const QString msg = QString::fromUtf8(message);
    QMetaObject::invokeMethod(self, [self, msg]() {
        self->handleDataChannelMessage(msg);
    }, Qt::QueuedConnection);
}

// The web client encodes JSON payloads as UTF-8 bytes and sends them as binary
// data channel messages (TextEncoder().encode(JSON.stringify(...))), so we
// must listen to "on-message-data" (GBytes) in addition to "on-message-string".
void onDataChannelDataCb(gpointer /*channel*/, gpointer data, gpointer userData)
{
    WebRtcServer* self = static_cast<WebRtcServer*>(userData);
    if (!self || !data) return;
    gsize size = 0;
    const guint8* bytes = static_cast<const guint8*>(g_bytes_get_data(static_cast<GBytes*>(data), &size));
    if (!bytes || size == 0) return;
    const QString msg = QString::fromUtf8(reinterpret_cast<const char*>(bytes), static_cast<int>(size));
    QMetaObject::invokeMethod(self, [self, msg]() {
        self->handleDataChannelMessage(msg);
    }, Qt::QueuedConnection);
}

void onIncomingDataChannelCb(GstElement* /*webrtc*/, gpointer channel, gpointer userData)
{
    if (!channel) return;
    g_signal_connect(channel, "on-message-string", G_CALLBACK(onDataChannelMessageCb), userData);
    g_signal_connect(channel, "on-message-data", G_CALLBACK(onDataChannelDataCb), userData);
    qCDebug(lcWebRtc) << "WebRTC data channel established";
}

void onIceCandidateCb(GstElement* /*webrtc*/, guint mlineindex, gchar* candidate, gpointer userData)
{
    WebRtcServer* self = static_cast<WebRtcServer*>(userData);
    if (!self || !candidate) return;
    const QString cand = QString::fromUtf8(candidate);
    const int idx = static_cast<int>(mlineindex);
    QMetaObject::invokeMethod(self, [self, idx, cand]() {
        self->onLocalIceCandidate(idx, cand);
    }, Qt::QueuedConnection);
}

void onIceGatheringStateNotifyCb(GObject* object, GParamSpec* /*pspec*/, gpointer userData)
{
    WebRtcServer* self = static_cast<WebRtcServer*>(userData);
    if (!self) return;
    gint state = 0;
    g_object_get(object, "ice-gathering-state", &state, nullptr);
    // GstWebRTCICEGatheringState: NEW=0, GATHERING=1, COMPLETE=2
    if (state == 2) {
        QMetaObject::invokeMethod(self, [self]() { self->publishAnswer(); }, Qt::QueuedConnection);
    }
}

void onIceConnectionStateNotifyCb(GObject* object, GParamSpec* /*pspec*/, gpointer userData)
{
    WebRtcServer* self = static_cast<WebRtcServer*>(userData);
    if (!self) return;
    gint state = 0;
    g_object_get(object, "ice-connection-state", &state, nullptr);
    QMetaObject::invokeMethod(self, [self, state]() {
        self->onIceConnectionStateChanged(state);
    }, Qt::QueuedConnection);
}

// GStreamer's v4l2h264enc negotiates the H.264 profile/level with downstream
// caps and falls back to level 1.0 (max 176x144@15) when none are given. The
// bcm2835-codec driver then rejects the stream at port-enable time (the VPU
// firmware returns MMAL_EINVAL, logged as "Failed enabling i/p port, ret -3"),
// so always request a level that matches the configured resolution/fps.
QString h264LevelForSize(int width, int height, int fps)
{
    const int w = qMax(width, height);
    const int h = qMin(width, height);
    if (w <= 1280 && h <= 720) {
        return fps <= 30 ? QStringLiteral("3.1") : QStringLiteral("3.2");
    }
    if (w <= 1920 && h <= 1080) {
        return fps <= 30 ? QStringLiteral("4") : QStringLiteral("4.2");
    }
    if (w <= 2560 && h <= 1440) {
        return fps <= 30 ? QStringLiteral("5") : QStringLiteral("5.1");
    }
    return QStringLiteral("5.1");
}

QString buildChainDescription(const WebRtcServerConfig& cfg, const QString& codec,
                              int payloadType, const QString& encoder)
{
    const int fps = qMax(1, cfg.fps);
    const int gop = qMax(1, fps * 3);
    const int bps = qMax(100, cfg.bitrateKbps) * 1000;
    QString desc;
    desc += QStringLiteral("appsrc name=videosrc is-live=true format=time block=false max-bytes=33554432 leaky-type=downstream ");
    desc += QStringLiteral("! videoconvert ! videoscale ! videorate ");
    if (codec == QLatin1String("vp8")) {
        desc += QStringLiteral("! video/x-raw,format=I420,width=%1,height=%2,framerate=%3/1 ")
                    .arg(cfg.width).arg(cfg.height).arg(fps);
        desc += QStringLiteral("! vp8enc deadline=1 cpu-used=4 target-bitrate=%1 keyframe-max-dist=%2 threads=2 error-resilient=1 ")
                    .arg(bps).arg(gop);
        desc += QStringLiteral("! rtpvp8pay pt=%1 picture-id-mode=15-bit ").arg(payloadType);
        desc += QStringLiteral("! capsfilter name=rtpcaps caps=\"application/x-rtp,media=video,encoding-name=VP8,payload=%1,clock-rate=90000\"")
                    .arg(payloadType);
    } else if (encoder == QLatin1String("v4l2h264enc")) {
        desc += QStringLiteral("! video/x-raw,format=NV12,width=%1,height=%2,framerate=%3/1 ")
                    .arg(cfg.width).arg(cfg.height).arg(fps);
        desc += QStringLiteral("! v4l2h264enc extra-controls=\"controls,video_bitrate=(int)%1\" ")
                    .arg(qBound(25000, bps, 25000000));
        desc += QStringLiteral("! video/x-h264,profile=(string)high,level=(string)%1 ")
                    .arg(h264LevelForSize(cfg.width, cfg.height, fps));
        desc += QStringLiteral("! h264parse config-interval=-1 ");
        desc += QStringLiteral("! rtph264pay pt=%1 config-interval=-1 aggregate-mode=zero-latency ").arg(payloadType);
        desc += QStringLiteral("! capsfilter name=rtpcaps caps=\"application/x-rtp,media=video,encoding-name=H264,payload=%1,clock-rate=90000\"")
                    .arg(payloadType);
    } else {
        desc += QStringLiteral("! video/x-raw,format=I420,width=%1,height=%2,framerate=%3/1 ")
                    .arg(cfg.width).arg(cfg.height).arg(fps);
        desc += QStringLiteral("! openh264enc bitrate=%1 gop-size=%2 complexity=0 ").arg(bps).arg(gop);
        desc += QStringLiteral("! h264parse config-interval=-1 ");
        desc += QStringLiteral("! rtph264pay pt=%1 config-interval=-1 aggregate-mode=zero-latency ").arg(payloadType);
        desc += QStringLiteral("! capsfilter name=rtpcaps caps=\"application/x-rtp,media=video,encoding-name=H264,payload=%1,clock-rate=90000\"")
                    .arg(payloadType);
    }
    return desc;
}

// Verify that the encoder chain actually produces encoded output before we
// commit to it. Some hardware encoders (v4l2h264enc on certain SoCs) accept the
// caps and reach PLAYING but fail asynchronously on the first real buffer; if
// that happened in the live pipeline the appsrc would stop draining and the
// client would never receive video, so probe with synthetic frames first and
// fall back to the next encoder candidate.
bool probeWebRtcEncoder(const WebRtcServerConfig& cfg, const QString& codec,
                        int payloadType, const QString& enc, QString* errOut)
{
    const QString desc = buildChainDescription(cfg, codec, payloadType, enc)
        + QStringLiteral(" ! appsink name=probesink sync=false max-buffers=1 drop=true");
    GError* err = nullptr;
    GstElement* pipe = gst_parse_launch(desc.toUtf8().constData(), &err);
    if (!pipe) {
        if (errOut) *errOut = err ? QString::fromUtf8(err->message) : QStringLiteral("parse error");
        if (err) g_error_free(err);
        return false;
    }
    if (err) g_error_free(err);

    GstElement* src = gst_bin_get_by_name(GST_BIN(pipe), "videosrc");
    GstElement* sink = gst_bin_get_by_name(GST_BIN(pipe), "probesink");
    bool ok = false;
    QString perr;
    if (!src || !sink) {
        perr = QStringLiteral("pipeline elements not found");
    } else if (gst_element_set_state(pipe, GST_STATE_PLAYING) == GST_STATE_CHANGE_FAILURE) {
        perr = QStringLiteral("failed to start");
    } else {
        const int pw = 320, ph = 240;
        const int fps = qMax(1, cfg.fps);
        GstCaps* caps = gst_caps_new_simple("video/x-raw",
                                            "format", G_TYPE_STRING, "RGB",
                                            "width", G_TYPE_INT, pw,
                                            "height", G_TYPE_INT, ph,
                                            "framerate", GST_TYPE_FRACTION, fps, 1,
                                            nullptr);
        gst_app_src_set_caps(GST_APP_SRC(src), caps);
        gst_caps_unref(caps);
        const gsize size = static_cast<gsize>(pw) * ph * 3;
        const GstClockTime frameDur = gst_util_uint64_scale(GST_SECOND, 1, fps);
        QByteArray fill(static_cast<int>(size), '\0');
        for (int i = 0; i < 4; ++i) {
            GstBuffer* buf = gst_buffer_new_allocate(nullptr, size, nullptr);
            if (!buf) break;
            gst_buffer_fill(buf, 0, fill.constData(), size);
            GST_BUFFER_PTS(buf) = static_cast<GstClockTime>(i) * frameDur;
            GST_BUFFER_DURATION(buf) = frameDur;
            gst_app_src_push_buffer(GST_APP_SRC(src), buf);
        }
        GstBus* bus = gst_element_get_bus(pipe);
        QElapsedTimer timer;
        timer.start();
        while (timer.elapsed() < 2500 && !ok) {
            GstSample* sample = gst_app_sink_try_pull_sample(GST_APP_SINK(sink), 50 * GST_MSECOND);
            if (sample) {
                ok = true;
                gst_sample_unref(sample);
                break;
            }
            if (bus) {
                GstMessage* m = gst_bus_timed_pop_filtered(
                    bus, 0, static_cast<GstMessageType>(GST_MESSAGE_ERROR | GST_MESSAGE_EOS));
                if (m) {
                    if (GST_MESSAGE_TYPE(m) == GST_MESSAGE_ERROR) {
                        GError* gerr = nullptr;
                        gchar* dbg = nullptr;
                        gst_message_parse_error(m, &gerr, &dbg);
                        perr = gerr ? QString::fromUtf8(gerr->message) : QStringLiteral("pipeline error");
                        if (gerr) g_error_free(gerr);
                        if (dbg) g_free(dbg);
                    } else {
                        perr = QStringLiteral("pipeline reached EOS");
                    }
                    gst_message_unref(m);
                    break;
                }
            }
        }
        if (bus) gst_object_unref(bus);
    }
    if (src) gst_object_unref(src);
    if (sink) gst_object_unref(sink);
    gst_element_set_state(pipe, GST_STATE_NULL);
    gst_object_unref(pipe);
    if (!ok && errOut) *errOut = perr.isEmpty() ? QStringLiteral("no output") : perr;
    return ok;
}

bool gstFactoryExists(const char* name)
{
    GstElementFactory* f = gst_element_factory_find(name);
    if (f) {
        gst_object_unref(f);
        return true;
    }
    return false;
}
#endif // HAVE_GSTREAMER

} // namespace

// ---------------------------------------------------------------------------
// Impl
// ---------------------------------------------------------------------------

struct WebRtcServer::Impl {
#ifdef HAVE_GSTREAMER
    WebRtcGstState gst;
    bool gstReady = false;
#endif
};

// ---------------------------------------------------------------------------
// Construction / lifecycle
// ---------------------------------------------------------------------------

WebRtcServer::WebRtcServer(QObject* parent)
    : QObject(parent), d(new Impl)
{
}

WebRtcServer::~WebRtcServer()
{
    stop();
}

void WebRtcServer::setCameraManager(CameraManager* cameraManager)
{
    m_cameraManager = cameraManager;
}

void WebRtcServer::setState(const QString& state)
{
    if (m_state == state) return;
    m_state = state;
    emit stateChanged(state);
    qCDebug(lcWebRtc) << "state ->" << state;
}

QString WebRtcServer::signalingUrl() const
{
    if (!m_running) return QString();
    return QStringLiteral("http://%1:%2/?token=%3")
        .arg(m_bindAddress.isEmpty() ? QStringLiteral("127.0.0.1") : m_bindAddress)
        .arg(m_port)
        .arg(m_config.accessToken);
}

qint64 WebRtcServer::uptimeSeconds() const
{
    return m_running && m_uptime.isValid() ? (m_uptime.elapsed() / 1000) : 0;
}

QJsonObject WebRtcServer::statusJson() const
{
    QJsonObject o;
    o["state"] = m_state;
    o["port"] = static_cast<int>(m_port);
    o["bindAddress"] = m_bindAddress;
    o["running"] = m_running;
    o["clientConnected"] = m_peerConnected;
    o["clientCount"] = clientCount();
    o["codec"] = m_codecName;
    o["encoder"] = m_encoderName;
    o["hardwareH264"] = m_config.hardwareH264;
    o["width"] = m_config.width;
    o["height"] = m_config.height;
    o["fps"] = m_config.fps;
    o["bitrateKbps"] = m_config.bitrateKbps;
    o["framesSent"] = static_cast<double>(m_framesSent);
    o["uptimeSeconds"] = static_cast<double>(uptimeSeconds());
    o["accessToken"] = m_config.accessToken;
    if (m_running) o["url"] = signalingUrl();
    return o;
}

bool WebRtcServer::start(const WebRtcServerConfig& config)
{
    stop();

    m_config = config;
    if (m_config.accessToken.isEmpty()) {
        m_config.accessToken = generateToken();
        GlobalSetting::instance().setWebRtcAccessToken(m_config.accessToken);
    }
    m_config.fps = qBound(1, m_config.fps, 60);
    m_config.width = qBound(160, m_config.width, 3840);
    m_config.height = qBound(120, m_config.height, 2160);
    m_config.bitrateKbps = qBound(100, m_config.bitrateKbps, 50000);
    if (m_config.encoder.isEmpty()) m_config.encoder = QStringLiteral("auto");

    m_signaling = new WebRtcSignalingServer(this, this);
    connect(m_signaling, &WebRtcSignalingServer::logMessage, this, &WebRtcServer::logMessage);

    QHostAddress bind(m_config.bindAddress);
    if (bind.isNull()) bind = QHostAddress::Any;
    m_bindAddress = (bind == QHostAddress::Any) ? QStringLiteral("0.0.0.0") : bind.toString();

    if (!m_signaling->start(bind, m_config.port, m_config.accessToken)) {
        delete m_signaling;
        m_signaling = nullptr;
        return false;
    }

    m_port = m_signaling->port();
    m_running = true;
    m_framesSent = 0;
    m_framesPushed = 0;
    m_answerReady = false;
    m_answerPublished = false;
    m_answerSdp.clear();
    m_localCandidates.clear();
    m_remoteCandidates.clear();
    m_remoteDescriptionSet = false;
    m_peerConnected = false;
    m_codecName.clear();
    m_encoderName.clear();
    m_lastButtonMask = 0;
    m_lastHidX = -1;
    m_lastHidY = -1;
    m_uptime.start();
    setState(QStringLiteral("waiting"));

    m_timer = new QTimer(this);
    m_timer->setTimerType(Qt::PreciseTimer);
    m_timer->setInterval(qMax(1, 1000 / m_config.fps));
    connect(m_timer, &QTimer::timeout, this, &WebRtcServer::onFrameTick);
    m_timer->start();

    m_answerTimer = new QTimer(this);
    m_answerTimer->setSingleShot(true);
    m_answerTimer->setInterval(600);
    connect(m_answerTimer, &QTimer::timeout, this, &WebRtcServer::publishAnswer);

    emit runningChanged(true);
    emit logMessage(QString("WebRTC server started on %1:%2").arg(m_bindAddress).arg(m_port));
    return true;
}

void WebRtcServer::stop()
{
    if (m_timer) {
        m_timer->stop();
        delete m_timer;
        m_timer = nullptr;
    }
    if (m_answerTimer) {
        m_answerTimer->stop();
        delete m_answerTimer;
        m_answerTimer = nullptr;
    }
    releaseInput();

#ifdef HAVE_GSTREAMER
    stopGstPipeline();
#endif

    if (m_signaling) {
        m_signaling->stop();
        delete m_signaling;
        m_signaling = nullptr;
    }

    const bool wasRunning = m_running;
    m_running = false;
    m_peerConnected = false;
    m_answerReady = false;
    m_answerPublished = false;
    m_answerSdp.clear();
    m_localCandidates.clear();
    m_remoteCandidates.clear();
    m_remoteDescriptionSet = false;
    m_port = 0;
    setState(QStringLiteral("idle"));

    if (wasRunning) {
        emit runningChanged(false);
        emit logMessage(QStringLiteral("WebRTC server stopped"));
    }
}

// ---------------------------------------------------------------------------
// Signaling implementation
// ---------------------------------------------------------------------------

QString WebRtcServer::handleOffer(const QString& sdp)
{
#ifndef HAVE_GSTREAMER
    Q_UNUSED(sdp);
    return QStringLiteral("WebRTC streaming is unavailable: built without GStreamer support");
#else
    if (!m_running) return QStringLiteral("WebRTC server is not running");

    const QStringList offerLines = splitSdp(sdp);
    const int videoMline = findVideoMline(offerLines);
    if (videoMline < 0) {
        return QStringLiteral("SDP offer contains no video m-line");
    }
    const QStringList offeredCodecs = offerVideoCodecNames(offerLines);
    const bool offerHasH264 = offeredCodecs.contains(QStringLiteral("H264"));
    const bool offerHasVP8 = offeredCodecs.contains(QStringLiteral("VP8"));
    if (!offerHasH264 && !offerHasVP8) {
        return QStringLiteral("SDP offer video codecs not supported (need H.264 or VP8)");
    }

    const QString wanted = m_config.encoder.trimmed().toLower();
    QString codec;
    if (wanted == QLatin1String("vp8")) {
        codec = offerHasVP8 ? QStringLiteral("vp8") : QStringLiteral("h264");
    } else if (wanted == QLatin1String("h264")) {
        codec = offerHasH264 ? QStringLiteral("h264") : QStringLiteral("vp8");
    } else {
        codec = offerHasH264 ? QStringLiteral("h264") : QStringLiteral("vp8");
    }

    // Make sure an encoder for the chosen codec is actually installed; fall
    // back to the other codec when the offer allows it.
    const bool canH264 = (m_config.hardwareH264 && gstFactoryExists("v4l2h264enc")
                          && QFile::exists(QStringLiteral("/dev/video11")))
                         || gstFactoryExists("openh264enc");
    const bool canVp8 = gstFactoryExists("vp8enc");
    if (codec == QLatin1String("h264") && !canH264 && canVp8 && offerHasVP8) {
        codec = QStringLiteral("vp8");
    } else if (codec == QLatin1String("vp8") && !canVp8 && canH264 && offerHasH264) {
        codec = QStringLiteral("h264");
    }
    if ((codec == QLatin1String("h264") && !canH264) || (codec == QLatin1String("vp8") && !canVp8)) {
        return QStringLiteral("No GStreamer encoder available for %1 (need v4l2h264enc/openh264enc/vp8enc)")
            .arg(codec.toUpper());
    }

    int payloadType = 96;
    const QString encodingName = (codec == QLatin1String("vp8")) ? QStringLiteral("VP8") : QStringLiteral("H264");
    const QString filteredOffer = filterOfferSdpToCodec(sdp, encodingName, &payloadType);
    if (filteredOffer.isEmpty()) {
        return QStringLiteral("Failed to filter offer SDP for codec %1").arg(encodingName);
    }

    // Reset per-session state.
    m_answerReady = false;
    m_answerPublished = false;
    m_answerSdp.clear();
    m_localCandidates.clear();
    m_remoteCandidates.clear();
    m_remoteDescriptionSet = false;
    if (m_peerConnected) {
        m_peerConnected = false;
        emit clientDisconnected();
    }
    if (m_answerTimer) m_answerTimer->stop();

    if (d->gst.pipeline) {
        stopGstPipeline();
    }

    if (!buildGstPipeline(codec, payloadType, videoMline)) {
        setState(QStringLiteral("error"));
        return QStringLiteral("Failed to initialize WebRTC pipeline for codec %1").arg(encodingName);
    }
    m_codecName = d->gst.codec;
    m_encoderName = d->gst.encoderName;
    setState(QStringLiteral("offer_received"));

    // set-remote-description(filteredOffer)
    GstSDPMessage* sdpMsg = nullptr;
    gst_sdp_message_new(&sdpMsg);
    const QByteArray utf8 = filteredOffer.toUtf8();
    if (gst_sdp_message_parse_buffer(reinterpret_cast<const guint8*>(utf8.constData()),
                                     static_cast<guint>(utf8.size()), sdpMsg) != GST_SDP_OK) {
        setState(QStringLiteral("error"));
        return QStringLiteral("Failed to parse filtered offer SDP");
    }
    WebRtcSessionDescription* desc = g_new0(WebRtcSessionDescription, 1);
    desc->type = kSdpOffer;
    desc->sdp = sdpMsg;
    const int gen = ++d->gst.generation;
    GstPromise* promise = makePromise(this, 0, gen);
    g_signal_emit_by_name(d->gst.webrtc, "set-remote-description", desc, promise);
    g_free(desc);
    gst_sdp_message_free(sdpMsg);
    return QString();
#endif
}

QJsonObject WebRtcServer::sdpAnswerJson() const
{
    QJsonObject o;
    QJsonArray cands;
    for (const Candidate& c : m_localCandidates) {
        QJsonObject co;
        co["candidate"] = c.candidate;
        co["sdpMid"] = c.sdpMid.isEmpty() ? sdpMidForMline(m_answerSdp, c.mline) : c.sdpMid;
        co["sdpMLineIndex"] = c.mline;
        cands.append(co);
    }
    o["candidates"] = cands;
    if (m_answerReady && !m_answerSdp.isEmpty()) {
        o["type"] = QStringLiteral("answer");
        o["sdp"] = m_answerSdp;
        o["status"] = QStringLiteral("ready");
    } else {
        o["status"] = QStringLiteral("waiting");
        o["message"] = QStringLiteral("SDP answer not ready yet");
    }
    return o;
}

void WebRtcServer::addRemoteIceCandidate(const QString& candidate, const QString& sdpMid, int sdpMLineIndex)
{
    if (candidate.trimmed().isEmpty()) return;
#ifdef HAVE_GSTREAMER
    if (m_remoteDescriptionSet && d->gst.webrtc) {
        const QByteArray cand = candidate.toUtf8();
        const guint mline = static_cast<guint>(qMax(0, sdpMLineIndex));
        g_signal_emit_by_name(d->gst.webrtc, "add-ice-candidate", mline, cand.constData());
        return;
    }
#endif
    m_remoteCandidates.append(Candidate{candidate, sdpMid, sdpMLineIndex});
}

void WebRtcServer::publishAnswer()
{
    if (!m_running || m_answerPublished || m_answerSdp.isEmpty()) return;
    m_answerPublished = true;
    m_answerReady = true;
    m_peerConnected = true;
    setState(QStringLiteral("connected"));
    emit clientConnected();
    emit logMessage(QStringLiteral("WebRTC client connected"));
}

// ---------------------------------------------------------------------------
// GStreamer pipeline
// ---------------------------------------------------------------------------

#ifdef HAVE_GSTREAMER

void WebRtcServer::stopGstPipeline()
{
    WebRtcGstState& g = d->gst;
    ++g.generation;
    if (g.webrtc) {
        g_signal_handlers_disconnect_by_data(g.webrtc, this);
    }
    if (g.webrtc && g.webrtcSinkPad) {
        gst_element_release_request_pad(g.webrtc, g.webrtcSinkPad);
    }
    if (g.webrtcSinkPad) {
        gst_object_unref(g.webrtcSinkPad);
        g.webrtcSinkPad = nullptr;
    }
    if (g.appsrc) {
        gst_object_unref(g.appsrc);
        g.appsrc = nullptr;
    }
    g.webrtc = nullptr;
    g.chain = nullptr;
    if (g.pipeline) {
        gst_element_set_state(g.pipeline, GST_STATE_NULL);
        gst_object_unref(g.pipeline);
        g.pipeline = nullptr;
    }
    g.hasCaps = false;
    g.capsWidth = 0;
    g.capsHeight = 0;
    g.frameIndex = 0;
    g.encoderName.clear();
    g.codec.clear();
}

// webrtcbin sends RECONFIGURE upstream when it sees the first RTP caps. If
// that event is forwarded into the raw-video elements, videoscale renegotiates
// and redoes buffer pool allocation: it deactivates the pool it adopted from
// v4l2h264enc (the encoder offers its own pool to upstream while that pool is
// still inactive). Deactivating the encoder's input pool puts it into the
// flushing state for good, so every later frame returns GST_FLOW_FLUSHING and
// the stream stalls after the first frame. The raw-video caps are fixed by the
// capsfilter in front of the encoder, so the encoder never has to renegotiate
// its upstream side; drop RECONFIGURE before it reaches the encoder.
static GstPadProbeReturn dropReconfigureUpstreamProbe(GstPad*, GstPadProbeInfo* info, gpointer)
{
    GstEvent* event = GST_PAD_PROBE_INFO_EVENT(info);
    if (event && GST_EVENT_TYPE(event) == GST_EVENT_RECONFIGURE) {
        return GST_PAD_PROBE_DROP;
    }
    return GST_PAD_PROBE_OK;
}

static GstElement* findElementByFactory(GstBin* bin, const char* factoryName)
{
    GstElement* found = nullptr;
    GstIterator* it = gst_bin_iterate_elements(bin);
    GValue item = G_VALUE_INIT;
    while (gst_iterator_next(it, &item) == GST_ITERATOR_OK) {
        GstElement* elem = GST_ELEMENT(g_value_get_object(&item));
        GstElementFactory* factory = gst_element_get_factory(elem);
        if (factory && g_strcmp0(gst_plugin_feature_get_name(GST_PLUGIN_FEATURE(factory)), factoryName) == 0) {
            found = GST_ELEMENT(gst_object_ref(elem));
            g_value_reset(&item);
            break;
        }
        g_value_reset(&item);
    }
    g_value_unset(&item);
    gst_iterator_free(it);
    return found;
}

bool WebRtcServer::buildGstPipeline(const QString& codec, int payloadType, int videoMline)
{
    WebRtcGstState& g = d->gst;
    if (!d->gstReady) {
        gst_init(nullptr, nullptr);
        d->gstReady = true;
    }

    QStringList encoderCandidates;
    if (codec == QLatin1String("vp8")) {
        if (gstFactoryExists("vp8enc")) encoderCandidates << QStringLiteral("vp8enc");
    } else {
        if (m_config.hardwareH264 && gstFactoryExists("v4l2h264enc")
            && QFile::exists(QStringLiteral("/dev/video11"))) {
            encoderCandidates << QStringLiteral("v4l2h264enc");
        }
        if (gstFactoryExists("openh264enc")) encoderCandidates << QStringLiteral("openh264enc");
    }
    if (encoderCandidates.isEmpty()) {
        emit logMessage(QStringLiteral("WebRTC: no usable video encoder found (need v4l2h264enc/openh264enc/vp8enc)"));
        return false;
    }

    for (const QString& enc : encoderCandidates) {
        QString probeErr;
        if (!probeWebRtcEncoder(m_config, codec, payloadType, enc, &probeErr)) {
            emit logMessage(QStringLiteral("WebRTC: encoder %1 failed self-test: %2").arg(enc, probeErr));
            continue;
        }
        const QString chainDesc = buildChainDescription(m_config, codec, payloadType, enc);
        GError* err = nullptr;
        GstElement* chain = gst_parse_bin_from_description(chainDesc.toUtf8().constData(), TRUE, &err);
        if (!chain) {
            emit logMessage(QStringLiteral("WebRTC: encoder %1 pipeline parse failed: %2")
                                .arg(enc, err ? QString::fromUtf8(err->message) : QStringLiteral("?")));
            if (err) g_error_free(err);
            continue;
        }
        if (enc == QLatin1String("v4l2h264enc")) {
            GstElement* encElem = findElementByFactory(GST_BIN(chain), "v4l2h264enc");
            if (encElem) {
                GstPad* encSrc = gst_element_get_static_pad(encElem, "src");
                if (encSrc) {
                    gst_pad_add_probe(encSrc, GST_PAD_PROBE_TYPE_EVENT_UPSTREAM,
                                      dropReconfigureUpstreamProbe, nullptr, nullptr);
                    gst_object_unref(encSrc);
                }
                gst_object_unref(encElem);
            }
        }
        GstElement* pipeline = gst_pipeline_new("webrtc-pipeline");
        GstElement* webrtc = gst_element_factory_make("webrtcbin", "webrtc");
        if (!pipeline || !webrtc) {
            if (webrtc) gst_object_unref(webrtc);
            if (pipeline) gst_object_unref(pipeline);
            gst_object_unref(chain);
            emit logMessage(QStringLiteral("WebRTC: webrtcbin is not available (install gstreamer1.0-nice and the plugins-bad WebRTC plugin)"));
            return false;
        }
        g_object_set(webrtc, "bundle-policy", 3 /* max-bundle */, nullptr);
        QString stun = m_config.stunServer.trimmed();
        if (!stun.isEmpty()) {
            if (stun.startsWith(QLatin1String("stun:")) && !stun.startsWith(QLatin1String("stun://"))) {
                stun = QStringLiteral("stun://") + stun.mid(5);
            }
            g_object_set(webrtc, "stun-server", stun.toUtf8().constData(), nullptr);
        }

        gst_bin_add_many(GST_BIN(pipeline), chain, webrtc, nullptr);

        GstPad* srcPad = gst_element_get_static_pad(chain, "src");
        const QByteArray padName = QStringLiteral("sink_%1").arg(videoMline).toUtf8();
#if GST_CHECK_VERSION(1, 20, 0)
        GstPad* sinkPad = gst_element_request_pad_simple(webrtc, padName.constData());
#else
        GstPad* sinkPad = gst_element_get_request_pad(webrtc, padName.constData());
#endif
        bool linked = false;
        if (srcPad && sinkPad) {
            linked = (gst_pad_link(srcPad, sinkPad) == GST_PAD_LINK_OK);
        }
        if (srcPad) gst_object_unref(srcPad);
        if (!linked) {
            if (sinkPad) {
                gst_element_release_request_pad(webrtc, sinkPad);
                gst_object_unref(sinkPad);
            }
            gst_element_set_state(pipeline, GST_STATE_NULL);
            gst_object_unref(pipeline);
            emit logMessage(QStringLiteral("WebRTC: failed to link payloader to webrtcbin (encoder %1)").arg(enc));
            continue;
        }

        GstAppSrc* appsrc = GST_APP_SRC(gst_bin_get_by_name(GST_BIN(chain), "videosrc"));
        g_signal_connect(webrtc, "on-ice-candidate", G_CALLBACK(onIceCandidateCb), this);
        g_signal_connect(webrtc, "notify::ice-gathering-state", G_CALLBACK(onIceGatheringStateNotifyCb), this);
        g_signal_connect(webrtc, "on-data-channel", G_CALLBACK(onIncomingDataChannelCb), this);
        g_signal_connect(webrtc, "notify::ice-connection-state", G_CALLBACK(onIceConnectionStateNotifyCb), this);

        const GstStateChangeReturn ret = gst_element_set_state(pipeline, GST_STATE_PLAYING);
        if (ret == GST_STATE_CHANGE_FAILURE) {
            g_signal_handlers_disconnect_by_data(webrtc, this);
            if (appsrc) gst_object_unref(appsrc);
            gst_element_release_request_pad(webrtc, sinkPad);
            gst_object_unref(sinkPad);
            gst_element_set_state(pipeline, GST_STATE_NULL);
            gst_object_unref(pipeline);
            emit logMessage(QStringLiteral("WebRTC: encoder %1 failed to start, trying fallback").arg(enc));
            continue;
        }

        g.webrtcSinkPad = sinkPad;
        g.chain = chain;
        g.webrtc = webrtc;
        g.pipeline = pipeline;
        g.appsrc = appsrc;
        g.codec = codec;
        g.encoderName = enc;
        g.videoMline = videoMline;
        g.fps = m_config.fps;
        g.hasCaps = false;
        g.capsWidth = 0;
        g.capsHeight = 0;
        g.frameIndex = 0;
        emit logMessage(QStringLiteral("WebRTC: pipeline ready (codec=%1 encoder=%2 %3x%4@%5)")
                            .arg(codec, enc).arg(m_config.width).arg(m_config.height).arg(m_config.fps));
        return true;
    }
    return false;
}

#endif // HAVE_GSTREAMER

// ---------------------------------------------------------------------------
// GStreamer promise / ICE callbacks marshalled to the Qt thread
// ---------------------------------------------------------------------------

void WebRtcServer::handlePromiseReply(int kind, int gen, bool ok, const QString& sdpText)
{
#ifdef HAVE_GSTREAMER
    if (d->gst.generation != gen) return;
#else
    Q_UNUSED(kind); Q_UNUSED(gen); Q_UNUSED(ok); Q_UNUSED(sdpText);
#endif
    onGstPromiseDone(kind, ok, sdpText);
}

void WebRtcServer::onGstPromiseDone(int kind, bool ok, const QString& sdpText)
{
#ifndef HAVE_GSTREAMER
    Q_UNUSED(kind); Q_UNUSED(ok); Q_UNUSED(sdpText);
#else
    if (!m_running) return;
    if (kind == 0) { // set-remote-description done
        if (!ok) {
            emit logMessage(QStringLiteral("WebRTC: set-remote-description failed"));
            setState(QStringLiteral("error"));
            return;
        }
        m_remoteDescriptionSet = true;
        if (d->gst.webrtc) {
            for (const Candidate& c : m_remoteCandidates) {
                const QByteArray cand = c.candidate.toUtf8();
                g_signal_emit_by_name(d->gst.webrtc, "add-ice-candidate",
                                      static_cast<guint>(qMax(0, c.mline)), cand.constData());
            }
            m_remoteCandidates.clear();

            setState(QStringLiteral("connecting"));
            GstPromise* p = makePromise(this, 1, d->gst.generation);
            g_signal_emit_by_name(d->gst.webrtc, "create-answer", nullptr, p);
        }
        return;
    }

    if (kind == 1) { // create-answer done
        if (!ok || sdpText.isEmpty()) {
            emit logMessage(QStringLiteral("WebRTC: create-answer failed"));
            setState(QStringLiteral("error"));
            return;
        }
        m_answerSdp = addVideoBandwidth(sdpText, m_config.bitrateKbps);

        GstSDPMessage* sdpMsg = nullptr;
        gst_sdp_message_new(&sdpMsg);
        const QByteArray utf8 = m_answerSdp.toUtf8();
        if (gst_sdp_message_parse_buffer(reinterpret_cast<const guint8*>(utf8.constData()),
                                         static_cast<guint>(utf8.size()), sdpMsg) != GST_SDP_OK) {
            setState(QStringLiteral("error"));
            return;
        }
        WebRtcSessionDescription* desc = g_new0(WebRtcSessionDescription, 1);
        desc->type = kSdpAnswer;
        desc->sdp = sdpMsg;
        GstPromise* p = makePromise(this, 2, d->gst.generation);
        g_signal_emit_by_name(d->gst.webrtc, "set-local-description", desc, p);
        g_free(desc);
        gst_sdp_message_free(sdpMsg);
        if (m_answerTimer) m_answerTimer->start();
        return;
    }

    if (kind == 2) { // set-local-description done
        if (!ok) {
            emit logMessage(QStringLiteral("WebRTC: set-local-description failed"));
            setState(QStringLiteral("error"));
            return;
        }
        if (m_answerTimer && !m_answerPublished) {
            m_answerTimer->start(350);
        }
        return;
    }
#endif
}

void WebRtcServer::onLocalIceCandidate(int mline, const QString& candidate)
{
    Q_UNUSED(mline);
    m_localCandidates.append(Candidate{candidate, QString(), mline});
}

void WebRtcServer::onIceConnectionStateChanged(int state)
{
    // GstWebRTCICEConnectionState: NEW=0, CHECKING=1, CONNECTED=2, COMPLETED=3,
    // FAILED=4, DISCONNECTED=5, CLOSED=6
    if (state == 2 || state == 3) {
        if (!m_answerPublished) publishAnswer();
        if (!m_peerConnected) {
            m_peerConnected = true;
            setState(QStringLiteral("connected"));
            emit clientConnected();
        }
    } else if (state == 4 || state == 5 || state == 6) {
        if (m_peerConnected) {
            m_peerConnected = false;
            releaseInput();
            setState(QStringLiteral("waiting"));
            emit clientDisconnected();
            emit logMessage(QStringLiteral("WebRTC client disconnected"));
        }
    }
}

// ---------------------------------------------------------------------------
// Frame pump
// ---------------------------------------------------------------------------

void WebRtcServer::onFrameTick()
{
    if (!m_running) return;
#ifdef HAVE_GSTREAMER
    WebRtcGstState& g = d->gst;
    if (!g.appsrc || !g.pipeline) return;
    // Only push once a peer session has a negotiated/ready answer (mirrors the
    // Android server which only captures while a client is connected).
    if (!m_answerReady && !m_answerPublished) return;
    if (!m_cameraManager) return;

    const QImage frame = m_cameraManager->getLatestOriginalFrame();
    if (frame.isNull()) return;

    const int w = frame.width();
    const int h = frame.height();
    if (w <= 0 || h <= 0) return;

    bool bgra = false;
    QImage converted;
    const QImage* src = &frame;
    switch (frame.format()) {
    case QImage::Format_RGB32:
    case QImage::Format_ARGB32:
    case QImage::Format_ARGB32_Premultiplied:
        bgra = true;
        break;
    case QImage::Format_RGB888:
        bgra = false;
        break;
    default:
        converted = frame.convertToFormat(QImage::Format_RGB888);
        src = &converted;
        bgra = false;
        break;
    }

    if (!g.hasCaps || g.capsWidth != w || g.capsHeight != h || g.capsBgra != bgra) {
        GstCaps* caps = gst_caps_new_simple("video/x-raw",
                                            "format", G_TYPE_STRING, bgra ? "BGRA" : "RGB",
                                            "width", G_TYPE_INT, w,
                                            "height", G_TYPE_INT, h,
                                            "framerate", GST_TYPE_FRACTION, g.fps, 1,
                                            nullptr);
        gst_app_src_set_caps(g.appsrc, caps);
        gst_caps_unref(caps);
        g.capsWidth = w;
        g.capsHeight = h;
        g.capsBgra = bgra;
        g.hasCaps = true;
    }

    const int bpp = bgra ? 4 : 3;
    const int stride = w * bpp;
    const gsize size = static_cast<gsize>(stride) * static_cast<gsize>(h);
    GstBuffer* buf = gst_buffer_new_allocate(nullptr, size, nullptr);
    if (!buf) return;
    GstMapInfo map;
    if (gst_buffer_map(buf, &map, GST_MAP_WRITE)) {
        const uchar* srcBits = src->constBits();
        const int srcStride = src->bytesPerLine();
        if (srcStride == stride) {
            memcpy(map.data, srcBits, size);
        } else {
            for (int y = 0; y < h; ++y) {
                memcpy(map.data + static_cast<gsize>(y) * stride,
                       srcBits + static_cast<gsize>(y) * srcStride, stride);
            }
        }
        gst_buffer_unmap(buf, &map);
    }

    const GstClockTime frameDuration = gst_util_uint64_scale(GST_SECOND, 1, g.fps);
    GST_BUFFER_PTS(buf) = g.frameIndex * frameDuration;
    GST_BUFFER_DTS(buf) = GST_CLOCK_TIME_NONE;
    GST_BUFFER_DURATION(buf) = frameDuration;
    ++g.frameIndex;

    if (gst_app_src_push_buffer(g.appsrc, buf) == GST_FLOW_OK) {
        ++m_framesPushed;
        ++m_framesSent;
    }
#endif
}

// ---------------------------------------------------------------------------
// Input routing (DataChannel JSON -> HostManager)
// ---------------------------------------------------------------------------

void WebRtcServer::releaseInput()
{
    RemoteClientForwardBypass bypass;
    HostManager& hm = HostManager::getInstance();
    hm.getMouseManager().releaseAllButtons();
    hm.releaseAllKeys();
    m_lastButtonMask = 0;
    m_lastHidX = -1;
    m_lastHidY = -1;
}

void WebRtcServer::handleDataChannelMessage(const QString& message)
{
    if (message.isEmpty()) return;
    QJsonParseError pe{};
    const QJsonDocument doc = QJsonDocument::fromJson(message.toUtf8(), &pe);
    if (pe.error != QJsonParseError::NoError || !doc.isObject()) return;
    const QJsonObject o = doc.object();
    const QString type = o.value("type").toString();
    if (type == QLatin1String("mouse")) {
        handleMouseJson(o);
    } else if (type == QLatin1String("keyboard")) {
        handleKeyboardJson(o);
    }
}

void WebRtcServer::handleMouseJson(const QJsonObject& obj)
{
    const int buttonMask = obj.value("buttonMask").toInt(0);
    const int x = qBound(0, obj.value("x").toInt(0), 4095);
    const int y = qBound(0, obj.value("y").toInt(0), 4095);

    // Web client button mask: bit0=left, bit1=middle, bit2=right (RFB-style).
    // CH9329/device mask: 0x01=left, 0x02=right, 0x04=middle.
    int deviceMask = 0;
    if (buttonMask & 0x01) deviceMask |= 0x01;
    if (buttonMask & 0x04) deviceMask |= 0x02;
    if (buttonMask & 0x02) deviceMask |= 0x04;

    if (buttonMask == m_lastButtonMask && x == m_lastHidX && y == m_lastHidY) {
        return;
    }
    m_lastButtonMask = buttonMask;
    m_lastHidX = x;
    m_lastHidY = y;

    RemoteClientForwardBypass bypass;
    HostManager::getInstance().getMouseManager().handleAbsoluteMouseAction(x, y, deviceMask, 0);
}

void WebRtcServer::handleKeyboardJson(const QJsonObject& obj)
{
    const int keysym = obj.value("keysym").toInt(0);
    const bool down = obj.value("down").toBool(false);
    const int modifierByte = obj.value("modifier").toInt(0);

    if (keysym == 0) {
        if (!down) {
            // Release-all frame from the browser WASM keyboard encoder.
            RemoteClientForwardBypass bypass;
            HostManager::getInstance().releaseAllKeys();
        }
        return;
    }

    const VncKeyMap::MappedKey mk = VncKeyMap::mapKeysym(static_cast<quint32>(keysym));
    if (mk.keyCode == 0) {
        qCDebug(lcWebRtc) << "unmapped keysym" << Qt::hex << keysym;
        return;
    }

    int mods = mk.modifiers;
    // CH9329 modifier byte: 0x01 LCtrl, 0x02 LShift, 0x04 LAlt, 0x08 LWin,
    // 0x10 RCtrl, 0x20 RShift, 0x40 RAlt.
    if (modifierByte & 0x11) mods |= Qt::ControlModifier;
    if (modifierByte & 0x22) mods |= Qt::ShiftModifier;
    if (modifierByte & 0x44) mods |= Qt::AltModifier;
    if (modifierByte & 0x08) mods |= Qt::MetaModifier;

    RemoteClientForwardBypass bypass;
    HostManager::getInstance().handleKeyboardAction(mk.keyCode, mods, down, static_cast<quint32>(keysym));
}
