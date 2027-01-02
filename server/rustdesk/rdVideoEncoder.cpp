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

#include "rdVideoEncoder.h"
#include "rdCodecNegotiator.h"

#include <QDebug>
#include <QElapsedTimer>
#include <QFile>
#include <QLoggingCategory>
#include <QStringList>
#include <atomic>
#include <mutex>

Q_LOGGING_CATEGORY(lcRdVideo, "opf.server.rustdesk.video")

#ifdef HAVE_GSTREAMER
#include <gst/gst.h>

#include <gst/app/gstappsrc.h>
#include <gst/app/gstappsink.h>
#include <gst/video/video-event.h>
#endif

namespace rd {

namespace {

#ifdef HAVE_GSTREAMER
bool gstFactoryExists(const char* name)
{
    GstElementFactory* f = gst_element_factory_find(name);
    if (f) {
        gst_object_unref(f);
        return true;
    }
    return false;
}

bool ensureGstInit()
{
    static std::once_flag once;
    static bool ok = false;
    std::call_once(once, []() {
        GError* err = nullptr;
        ok = gst_init_check(nullptr, nullptr, &err) && !err;
        if (err) g_error_free(err);
    });
    return ok;
}

bool hardwareH264DevicePresent()
{
    return QFile::exists(QStringLiteral("/dev/video11"));
}

// GStreamer's v4l2h264enc negotiates the H.264 level with downstream caps and
// falls back to level 1.0 (max 176x144@15) when none are given. The
// bcm2835-codec driver then rejects the stream at port-enable time (VPU
// firmware returns MMAL_EINVAL: "Failed enabling i/p port, ret -3"), so
// request a level that matches the configured resolution/fps.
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

// Build the encoder chain for a given encoder element.
QString chainDescription(int codecId, const QString& encoder, int width, int height,
                         int fps, int bitrate, int gopFrames)
{
    const int bps = qMax(50000, bitrate);
    QString desc;
    desc += QStringLiteral("appsrc name=src is-live=true format=time block=false max-bytes=4000000 ");
    desc += QStringLiteral("! videoconvert ! videoscale ! videorate ");

    if (codecId == codec::CODEC_VP8) {
        desc += QStringLiteral("! video/x-raw,format=I420,width=%1,height=%2,framerate=%3/1 ")
                    .arg(width).arg(height).arg(fps);
        desc += QStringLiteral("! vp8enc deadline=1 cpu-used=4 target-bitrate=%1 keyframe-max-dist=%2 threads=2 error-resilient=1 ")
                    .arg(bps).arg(gopFrames);
        desc += QStringLiteral("! appsink name=sink emit-signals=true max-buffers=1 drop=true sync=false");
    } else if (codecId == codec::CODEC_H264 && encoder == QLatin1String("v4l2h264enc")) {
        desc += QStringLiteral("! video/x-raw,format=NV12,width=%1,height=%2,framerate=%3/1 ")
                    .arg(width).arg(height).arg(fps);
        desc += QStringLiteral("! v4l2h264enc extra-controls=\"controls,video_bitrate=(int)%1\" ")
                    .arg(qBound(25000, bps, 25000000));
        desc += QStringLiteral("! video/x-h264,profile=(string)high,level=(string)%1 ")
                    .arg(h264LevelForSize(width, height, fps));
        desc += QStringLiteral("! h264parse config-interval=-1 ");
        desc += QStringLiteral("! video/x-h264,stream-format=byte-stream ");
        desc += QStringLiteral("! appsink name=sink emit-signals=true max-buffers=1 drop=true sync=false");
    } else if (codecId == codec::CODEC_H264) {
        desc += QStringLiteral("! video/x-raw,format=I420,width=%1,height=%2,framerate=%3/1 ")
                    .arg(width).arg(height).arg(fps);
        desc += QStringLiteral("! openh264enc bitrate=%1 gop-size=%2 complexity=0 ").arg(bps).arg(gopFrames);
        desc += QStringLiteral("! h264parse config-interval=-1 ");
        desc += QStringLiteral("! video/x-h264,stream-format=byte-stream ");
        desc += QStringLiteral("! appsink name=sink emit-signals=true max-buffers=1 drop=true sync=false");
    } else if (codecId == codec::CODEC_H265) {
        desc += QStringLiteral("! video/x-raw,format=I420,width=%1,height=%2,framerate=%3/1 ")
                    .arg(width).arg(height).arg(fps);
        // x265enc takes its bitrate in kbit/s.
        desc += QStringLiteral("! x265enc bitrate=%1 key-int-max=%2 speed-preset=ultrafast tune=zerolatency ")
                    .arg(qMax(50, bps / 1000)).arg(gopFrames);
        desc += QStringLiteral("! h265parse config-interval=-1 ");
        desc += QStringLiteral("! video/x-h265,stream-format=byte-stream ");
        desc += QStringLiteral("! appsink name=sink emit-signals=true max-buffers=1 drop=true sync=false");
    } else {
        return QString();
    }
    return desc;
}
#endif

} // namespace

struct VideoEncoder::Impl {
#ifdef HAVE_GSTREAMER
    GstElement* pipeline = nullptr;
    GstElement* appsrc = nullptr;
    GstElement* appsink = nullptr;
    GstElement* encoder = nullptr;
    bool hasCaps = false;
    int capsWidth = 0;
    int capsHeight = 0;
    bool capsBgra = false;
    quint64 frameIndex = 0;
#endif
    std::mutex mutex;
    std::atomic<bool> acceptFrames{false};
    bool started = false;
    bool released = false;
    int fps = 15;
    int bitrate = 0;
    int gopFrames = 45;
    int srcWidth = 0;
    int srcHeight = 0;
    int width = 0;
    int height = 0;
    QString encoderName;
};

VideoEncoder::VideoEncoder(int codecId, int srcWidth, int srcHeight, int maxWidth, int maxHeight,
                           int fps, int bitrate, int gopSeconds, bool preferHardware,
                           FrameListener listener)
    : d(new Impl), m_listener(std::move(listener))
{
    m_preferHardware = preferHardware;
    m_codec = codecId;
    m_srcWidth = srcWidth > 0 ? srcWidth : 1920;
    m_srcHeight = srcHeight > 0 ? srcHeight : 1080;
    m_fps = fps > 0 ? fps : 15;
    codec::encodeSize(m_srcWidth, m_srcHeight, maxWidth, maxHeight, &m_width, &m_height);
    m_bitrate = bitrate > 0 ? bitrate : codec::bitrateFor(codecId, m_width, m_height);
    m_gopSeconds = codec::clampGop(gopSeconds);

    d->fps = m_fps;
    d->bitrate = m_bitrate;
    d->gopFrames = qMax(1, m_fps * m_gopSeconds);
    d->srcWidth = m_srcWidth;
    d->srcHeight = m_srcHeight;
    d->width = m_width;
    d->height = m_height;
}

VideoEncoder::~VideoEncoder()
{
    release();
}

bool VideoEncoder::isEncoderAvailable(int codecId, bool allowHardware)
{
#ifdef HAVE_GSTREAMER
    if (!ensureGstInit()) return false;
    if (codecId == codec::CODEC_VP8) {
        return gstFactoryExists("vp8enc");
    }
    if (codecId == codec::CODEC_H264) {
        if (allowHardware && hardwareH264DevicePresent() && gstFactoryExists("v4l2h264enc")) return true;
        return gstFactoryExists("openh264enc");
    }
    if (codecId == codec::CODEC_H265) {
        return gstFactoryExists("x265enc");
    }
    return false;
#else
    Q_UNUSED(codecId);
    Q_UNUSED(allowHardware);
    return false;
#endif
}

QString VideoEncoder::encoderName() const
{
    return d->encoderName;
}

bool VideoEncoder::isStarted() const
{
    return d->started && !d->released;
}

bool VideoEncoder::start(QString* error)
{
#ifdef HAVE_GSTREAMER
    std::lock_guard<std::mutex> lock(d->mutex);
    if (d->released) {
        if (error) *error = QStringLiteral("encoder already released");
        return false;
    }
    if (d->started) return true;
    if (!ensureGstInit()) {
        if (error) *error = QStringLiteral("GStreamer initialization failed");
        return false;
    }

    QStringList candidates;
    if (m_codec == codec::CODEC_VP8) {
        if (gstFactoryExists("vp8enc")) candidates << QStringLiteral("vp8enc");
    } else if (m_codec == codec::CODEC_H264) {
        if (m_preferHardware && hardwareH264DevicePresent() && gstFactoryExists("v4l2h264enc")) candidates << QStringLiteral("v4l2h264enc");
        if (gstFactoryExists("openh264enc")) candidates << QStringLiteral("openh264enc");
    } else if (m_codec == codec::CODEC_H265) {
        if (gstFactoryExists("x265enc")) candidates << QStringLiteral("x265enc");
    }
    if (candidates.isEmpty()) {
        if (error) *error = QStringLiteral("no GStreamer encoder element installed for %1")
                                .arg(codec::codecName(m_codec));
        return false;
    }

    struct Built {
        GstElement* pipeline = nullptr;
        GstElement* appsrc = nullptr;
        GstElement* appsink = nullptr;
        GstElement* encoder = nullptr;
    };

    auto buildNoSignal = [&](const QString& enc, QString* err) -> Built {
        Built b;
        const QString desc = chainDescription(m_codec, enc, d->width, d->height, d->fps,
                                              d->bitrate, d->gopFrames);
        if (desc.isEmpty()) {
            if (err) *err = QStringLiteral("unsupported encoder chain");
            return b;
        }
        GError* gerr = nullptr;
        b.pipeline = gst_parse_launch(desc.toUtf8().constData(), &gerr);
        if (!b.pipeline) {
            if (err) *err = gerr ? QString::fromUtf8(gerr->message) : QStringLiteral("parse error");
            if (gerr) g_error_free(gerr);
            return b;
        }
        if (gerr) g_error_free(gerr);
        b.appsrc = gst_bin_get_by_name(GST_BIN(b.pipeline), "src");
        b.appsink = gst_bin_get_by_name(GST_BIN(b.pipeline), "sink");
        b.encoder = gst_bin_get_by_name(GST_BIN(b.pipeline), enc.toUtf8().constData());
        if (!b.encoder) b.encoder = nullptr;
        if (!b.appsrc || !b.appsink) {
            if (b.appsrc) gst_object_unref(b.appsrc);
            if (b.appsink) gst_object_unref(b.appsink);
            if (b.encoder) gst_object_unref(b.encoder);
            if (b.pipeline) {
                gst_element_set_state(b.pipeline, GST_STATE_NULL);
                gst_object_unref(b.pipeline);
            }
            if (err) *err = QStringLiteral("pipeline elements not found");
            return Built();
        }
        gst_app_sink_set_emit_signals(GST_APP_SINK(b.appsink), TRUE);
        gst_app_sink_set_max_buffers(GST_APP_SINK(b.appsink), 1);
        gst_app_sink_set_drop(GST_APP_SINK(b.appsink), TRUE);
        g_object_set(b.appsink, "sync", FALSE, nullptr);
        return b;
    };

    auto destroyBuilt = [](Built& b, gpointer cbData) {
        if (b.appsink) g_signal_handlers_disconnect_by_data(b.appsink, cbData);
        if (b.pipeline) {
            gst_element_set_state(b.pipeline, GST_STATE_NULL);
            gst_object_unref(b.pipeline);
        }
        if (b.appsrc) gst_object_unref(b.appsrc);
        if (b.appsink) gst_object_unref(b.appsink);
        if (b.encoder) gst_object_unref(b.encoder);
        b = Built();
    };

    QString lastError;
    for (const QString& enc : candidates) {
        // ---- self-test candidate with a tiny synthetic stream ----------------
        // Hardware encoders (v4l2h264enc on some Pi kernels) report PLAYING and
        // then fail asynchronously on the first buffer. Probe with a throwaway
        // pipeline so a broken candidate falls through to the next encoder
        // instead of silently producing no video.
        QString buildErr;
        Built probe = buildNoSignal(enc, &buildErr);
        if (!probe.pipeline) {
            lastError = QStringLiteral("encoder %1: %2").arg(enc, buildErr);
            qCWarning(lcRdVideo).noquote() << lastError;
            continue;
        }
        std::atomic<bool> probeOk{false};
        g_signal_connect(probe.appsink, "new-sample", G_CALLBACK(+[](GstAppSink* sink, gpointer userData) -> GstFlowReturn {
            GstSample* sample = gst_app_sink_pull_sample(sink);
            if (sample) {
                static_cast<std::atomic<bool>*>(userData)->store(true);
                gst_sample_unref(sample);
            }
            return GST_FLOW_OK;
        }), &probeOk);
        if (gst_element_set_state(probe.pipeline, GST_STATE_PLAYING) == GST_STATE_CHANGE_FAILURE) {
            destroyBuilt(probe, &probeOk);
            lastError = QStringLiteral("encoder %1 failed to start").arg(enc);
            qCWarning(lcRdVideo).noquote() << lastError;
            continue;
        }
        {
            const int pw = 320, ph = 240;
            QImage img(pw, ph, QImage::Format_RGB888);
            img.fill(Qt::black);
            GstCaps* caps = gst_caps_new_simple("video/x-raw", "format", G_TYPE_STRING, "RGB",
                                                "width", G_TYPE_INT, pw, "height", G_TYPE_INT, ph,
                                                "framerate", GST_TYPE_FRACTION, d->fps, 1, nullptr);
            gst_app_src_set_caps(GST_APP_SRC(probe.appsrc), caps);
            gst_caps_unref(caps);
            const gsize size = static_cast<gsize>(pw) * ph * 3;
            const GstClockTime frameDur = gst_util_uint64_scale(GST_SECOND, 1, d->fps);
            for (int i = 0; i < 4; ++i) {
                GstBuffer* buf = gst_buffer_new_allocate(nullptr, size, nullptr);
                if (!buf) break;
                GstMapInfo map;
                if (gst_buffer_map(buf, &map, GST_MAP_WRITE)) {
                    memcpy(map.data, img.constBits(), size);
                    gst_buffer_unmap(buf, &map);
                }
                GST_BUFFER_PTS(buf) = static_cast<GstClockTime>(i) * frameDur;
                GST_BUFFER_DURATION(buf) = frameDur;
                gst_app_src_push_buffer(GST_APP_SRC(probe.appsrc), buf);
            }
        }
        QString probeError;
        GstBus* bus = gst_element_get_bus(probe.pipeline);
        QElapsedTimer probeTimer;
        probeTimer.start();
        while (probeTimer.elapsed() < 2000 && !probeOk.load()) {
            if (!bus) break;
            GstMessage* m = gst_bus_timed_pop_filtered(
                bus, 50 * GST_MSECOND, static_cast<GstMessageType>(GST_MESSAGE_ERROR | GST_MESSAGE_EOS));
            if (!m) continue;
            if (GST_MESSAGE_TYPE(m) == GST_MESSAGE_ERROR) {
                GError* gerr = nullptr;
                gchar* dbg = nullptr;
                gst_message_parse_error(m, &gerr, &dbg);
                probeError = gerr ? QString::fromUtf8(gerr->message) : QStringLiteral("pipeline error");
                if (gerr) g_error_free(gerr);
                if (dbg) g_free(dbg);
            } else {
                probeError = QStringLiteral("pipeline reached EOS");
            }
            gst_message_unref(m);
            break;
        }
        if (bus) gst_object_unref(bus);
        const bool ok = probeOk.load();
        destroyBuilt(probe, &probeOk);
        if (!ok) {
            lastError = QStringLiteral("encoder %1 failed self-test: %2")
                            .arg(enc, probeError.isEmpty() ? QStringLiteral("no output") : probeError);
            qCWarning(lcRdVideo).noquote() << lastError;
            continue;
        }

        // ---- real streaming pipeline ------------------------------------------
        Built real = buildNoSignal(enc, &buildErr);
        if (!real.pipeline) {
            lastError = QStringLiteral("encoder %1: %2").arg(enc, buildErr);
            qCWarning(lcRdVideo).noquote() << lastError;
            continue;
        }
        g_signal_connect(real.appsink, "new-sample", G_CALLBACK(+[](GstAppSink* sink, gpointer userData) -> GstFlowReturn {
            VideoEncoder* self = static_cast<VideoEncoder*>(userData);
            if (!self) return GST_FLOW_OK;
            GstSample* sample = gst_app_sink_pull_sample(sink);
            if (!sample) return GST_FLOW_OK;
            if (self->d->acceptFrames.load()) {
                GstBuffer* buffer = gst_sample_get_buffer(sample);
                if (buffer) {
                    GstMapInfo map;
                    if (gst_buffer_map(buffer, &map, GST_MAP_READ)) {
                        QByteArray data(reinterpret_cast<const char*>(map.data), static_cast<int>(map.size));
                        gst_buffer_unmap(buffer, &map);
                        const bool key = !GST_BUFFER_FLAG_IS_SET(buffer, GST_BUFFER_FLAG_DELTA_UNIT);
                        qint64 ptsMs = 0;
                        const GstClockTime pts = GST_BUFFER_PTS(buffer);
                        if (GST_CLOCK_TIME_IS_VALID(pts)) {
                            ptsMs = static_cast<qint64>(pts / GST_MSECOND);
                        }
                        if (self->m_listener && !data.isEmpty()) {
                            self->m_listener(data, key, ptsMs);
                        }
                    }
                }
            }
            gst_sample_unref(sample);
            return GST_FLOW_OK;
        }), this);
        if (gst_element_set_state(real.pipeline, GST_STATE_PLAYING) == GST_STATE_CHANGE_FAILURE) {
            destroyBuilt(real, this);
            lastError = QStringLiteral("encoder %1 failed to start").arg(enc);
            qCWarning(lcRdVideo).noquote() << lastError;
            continue;
        }

        d->pipeline = real.pipeline;
        d->appsrc = real.appsrc;
        d->appsink = real.appsink;
        d->encoder = real.encoder; // may be null if element name lookup failed; not required
        d->encoderName = enc;
        d->hasCaps = false;
        d->capsWidth = 0;
        d->capsHeight = 0;
        d->frameIndex = 0;
        d->started = true;
        d->acceptFrames.store(true);
        if (error) error->clear();
        qCDebug(lcRdVideo) << "encoder started:" << enc << codec::codecName(m_codec)
                          << m_srcWidth << "x" << m_srcHeight << "->" << d->width << "x" << d->height
                          << "@" << d->fps << "fps" << d->bitrate << "bps gop=" << d->gopFrames;
        return true;
    }

    if (error) *error = lastError.isEmpty() ? QStringLiteral("no usable encoder") : lastError;
    return false;
#else
    Q_UNUSED(error);
    return false;
#endif
}

void VideoEncoder::encode(const QImage& frame, qint64 ptsMs)
{
#ifdef HAVE_GSTREAMER
    if (frame.isNull()) return;
    std::lock_guard<std::mutex> lock(d->mutex);
    if (!d->started || !d->appsrc || !d->acceptFrames.load()) return;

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

    if (!d->hasCaps || d->capsWidth != w || d->capsHeight != h || d->capsBgra != bgra) {
        GstCaps* caps = gst_caps_new_simple("video/x-raw",
                                            "format", G_TYPE_STRING, bgra ? "BGRA" : "RGB",
                                            "width", G_TYPE_INT, w,
                                            "height", G_TYPE_INT, h,
                                            "framerate", GST_TYPE_FRACTION, d->fps, 1,
                                            nullptr);
        gst_app_src_set_caps(GST_APP_SRC(d->appsrc), caps);
        gst_caps_unref(caps);
        d->capsWidth = w;
        d->capsHeight = h;
        d->capsBgra = bgra;
        d->hasCaps = true;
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

    const GstClockTime frameDuration = gst_util_uint64_scale(GST_SECOND, 1, d->fps);
    GST_BUFFER_PTS(buf) = static_cast<GstClockTime>(qMax<qint64>(0, ptsMs)) * GST_MSECOND;
    GST_BUFFER_DTS(buf) = GST_CLOCK_TIME_NONE;
    GST_BUFFER_DURATION(buf) = frameDuration;
    ++d->frameIndex;

    gst_app_src_push_buffer(GST_APP_SRC(d->appsrc), buf); // takes ownership of buf
#else
    Q_UNUSED(frame);
    Q_UNUSED(ptsMs);
#endif
}

void VideoEncoder::setBitrate(int bitrate)
{
#ifdef HAVE_GSTREAMER
    if (bitrate <= 0) return;
    std::lock_guard<std::mutex> lock(d->mutex);
    if (!d->started || !d->encoder) return;
    d->bitrate = bitrate;
    if (d->encoderName == QLatin1String("openh264enc")) {
        g_object_set(d->encoder, "bitrate", static_cast<guint>(bitrate), nullptr);
    } else if (d->encoderName == QLatin1String("vp8enc")) {
        g_object_set(d->encoder, "target-bitrate", static_cast<gint>(bitrate), nullptr);
    } else if (d->encoderName == QLatin1String("v4l2h264enc")) {
        const QByteArray controls = QStringLiteral("controls,video_bitrate=(int)%1").arg(bitrate).toUtf8();
        gst_util_set_object_arg(G_OBJECT(d->encoder), "extra-controls", controls.constData());
    } else if (d->encoderName == QLatin1String("x265enc")) {
        g_object_set(d->encoder, "bitrate", static_cast<gint>(qMax(50, bitrate / 1000)), nullptr);
    }
#else
    Q_UNUSED(bitrate);
#endif
}

void VideoEncoder::requestKeyFrame()
{
#ifdef HAVE_GSTREAMER
    std::lock_guard<std::mutex> lock(d->mutex);
    if (!d->started || !d->appsink) return;
    GstEvent* ev = gst_video_event_new_upstream_force_key_unit(GST_CLOCK_TIME_NONE, TRUE, 1);
    if (!ev) return;
    if (!gst_element_send_event(d->appsink, ev)) {
        gst_event_unref(ev);
    }
#endif
}

void VideoEncoder::release()
{
#ifdef HAVE_GSTREAMER
    GstElement* pipeline = nullptr;
    GstElement* appsrc = nullptr;
    GstElement* appsink = nullptr;
    GstElement* encoder = nullptr;
    {
        std::lock_guard<std::mutex> lock(d->mutex);
        if (d->released) return;
        d->released = true;
        d->started = false;
        d->acceptFrames.store(false);
        pipeline = d->pipeline;
        appsrc = d->appsrc;
        appsink = d->appsink;
        encoder = d->encoder;
        d->pipeline = nullptr;
        d->appsrc = nullptr;
        d->appsink = nullptr;
        d->encoder = nullptr;
    }
    if (appsink) g_signal_handlers_disconnect_by_data(appsink, this);
    if (pipeline) {
        gst_element_set_state(pipeline, GST_STATE_NULL);
        gst_object_unref(pipeline);
    }
    if (appsrc) gst_object_unref(appsrc);
    if (appsink) gst_object_unref(appsink);
    if (encoder) gst_object_unref(encoder);
#else
    std::lock_guard<std::mutex> lock(d->mutex);
    d->released = true;
    d->started = false;
#endif
}

} // namespace rd
