// SPDX-License-Identifier: GPL-3.0-or-later
#include "pipelinebuilder.h"

#include <QDebug>
#include <QLoggingCategory>
#include "log/opflogging.h"

#ifdef HAVE_GSTREAMER
#include <gst/gst.h>
#endif

OPF_LOGGING_CATEGORY(log_gstreamer_pipelinebuilder, "opf.backend.gstreamer.pipelinebuilder")

using namespace Openterface::GStreamer;

namespace {

// A capture bridge starts streaming wherever it happens to be in the signal, so
// the very first buffer a freshly created pipeline gets can be the tail of a
// frame: "Failed to decode JPEG image / Decode error #55: Not a JPEG file: starts
// with 0x14 0x1a". jpegdec treats that as fatal and posts an error on the bus,
// which tears the whole pipeline down - observed on Mint after every backend
// switch, where the switch then rolled back with "capture did not start" although
// the caps were right and a cold start worked.
//
// jpegparse is the fix: it resynchronises on the JPEG SOI marker and only hands
// complete frames to jpegdec. Verified with a garbage-prefixed JPEG - plain
// jpegdec exits 1 with five errors, jpegparse + jpegdec exits 0 with none.
// Filtering the buffer in the source pad instead is not an option: dropping a
// buffer that the v4l2 pool owns leaves the source blocked in DQBUF after the
// first frame. gst-plugins-bad is not guaranteed to be installed, so probe.
QString jpegDecoderElement()
{
    QString decoder;
#ifdef HAVE_GSTREAMER
    static const bool haveJpegParse = []() {
        GstElementFactory* factory = gst_element_factory_find("jpegparse");
        if (!factory) return false;
        gst_object_unref(factory);
        return true;
    }();
    if (haveJpegParse) decoder = QStringLiteral("jpegparse ! ");
#endif
    return decoder + QStringLiteral("jpegdec");
}

} // namespace

QString PipelineBuilder::buildFlexiblePipeline(const QString& device, const QSize& resolution, int framerate, const QString& videoSink, const QSize& widgetSize, int capsProfile)
{
    // Keep the same structure as old generatePipelineString to preserve recording/tee names
    QString sourceElement = "v4l2src device=%DEVICE% do-timestamp=true";
    QString decoderElement = "image/jpeg,width=%WIDTH%,height=%HEIGHT%,framerate=%FRAMERATE%/1 ! " + jpegDecoderElement();

    // Cameras do not always advertise the configured mode exactly (e.g. 30/1 vs
    // 30000/1001, or only some sizes). Pinning all three fields makes v4l2src
    // fail to negotiate, which leaves the video pane black, so the caller can
    // retry with progressively looser caps.
    switch (capsProfile) {
    case 1:
        decoderElement = "image/jpeg,width=%WIDTH%,height=%HEIGHT% ! " + jpegDecoderElement();
        break;
    case 2:
        decoderElement = "image/jpeg ! " + jpegDecoderElement();
        break;
    case 3:
        decoderElement = "video/x-raw";
        break;
    default:
        // framerate 0 = the caller has no mode to pin (e.g. the size was carried
        // over from another backend). Constrain only the size so v4l2src keeps
        // the interval the bridge already streams.
        if (framerate <= 0) {
            decoderElement = "image/jpeg,width=%WIDTH%,height=%HEIGHT% ! " + jpegDecoderElement();
        }
        break;
    }

    // Calculate the output size for videoscale: output EXACTLY the display size.
    // This is critical on small screens (e.g. 640x480 Pi touchscreens) where the
    // camera resolution (e.g. 1280x720) exceeds the display.
    // Note: with an exact width/height and pixel-aspect-ratio=1/1, videoscale
    // scales the frame to exactly that size. add-borders only takes effect when
    // videoscale is free to choose a size inside a range, so the sink output
    // fills the widget (no letterbox/pillarbox bars are generated here).
    QString scaleCaps = "video/x-raw,pixel-aspect-ratio=1/1";
    if (widgetSize.width() > 0 && widgetSize.height() > 0 && resolution.width() > 0 && resolution.height() > 0) {
        // Exact display size: the picture is stretched to fill it.
        scaleCaps = QString("video/x-raw,width=%1,height=%2,pixel-aspect-ratio=1/1").arg(widgetSize.width()).arg(widgetSize.height());
    }

    QString pipelineTemplate = sourceElement + " ! " +
                      decoderElement + " ! " +
                      "videoconvert ! "
                      "videoscale method=lanczos ! "
                      "%SCALE_CAPS% ! " +
                      "identity sync=true ! "
                      "tee name=t allow-not-linked=true "
                      "t. ! queue name=display-queue max-size-buffers=2 leaky=downstream ! " + videoSink + " name=videosink sync=true "
                      "t. ! valve name=recording-valve drop=true ! queue name=recording-queue ! identity name=recording-ready";

    QString pipelineStr = pipelineTemplate;
    pipelineStr.replace("%DEVICE%", device);
    pipelineStr.replace("%WIDTH%", QString::number(resolution.width()));
    pipelineStr.replace("%HEIGHT%", QString::number(resolution.height()));
    pipelineStr.replace("%FRAMERATE%", QString::number(framerate));
    pipelineStr.replace("%SCALE_CAPS%", scaleCaps);

    return pipelineStr;
}

QString PipelineBuilder::buildVideotestMjpegFallback(const QSize& resolution, int framerate, const QString& videoSink)
{
    // framerate 0 means "do not constrain the rate"; "framerate=0/1" is not a
    // caps the source can ever produce, so drop the field instead of writing 0.
    QString rateCaps = framerate > 0 ? QString(",framerate=%1/1").arg(framerate) : QString();
    QString tmpl(
        "videotestsrc pattern=0 is-live=true ! "
        "video/x-raw,width=%WIDTH%,height=%HEIGHT%%RATE% ! "
        "videoconvert ! "
        "tee name=t ! queue name=display-queue max-size-buffers=5 leaky=downstream ! %SINK% name=videosink sync=false "
        "t. ! valve name=recording-valve drop=true ! queue name=recording-queue max-size-buffers=10 leaky=upstream ! identity name=recording-ready");

    tmpl.replace("%WIDTH%", QString::number(resolution.width()));
    tmpl.replace("%HEIGHT%", QString::number(resolution.height()));
    tmpl.replace("%RATE%", rateCaps);
    tmpl.replace("%SINK%", videoSink);
    return tmpl;
}

QString PipelineBuilder::buildV4l2JpegFallback(const QString& device, const QSize& resolution, int framerate, const QString& videoSink)
{
    QString rateCaps = framerate > 0 ? QString(",framerate=%1/1").arg(framerate) : QString();
    QString tmpl(
        "v4l2src device=%DEVICE% ! "
        "image/jpeg,width=%WIDTH%,height=%HEIGHT%%RATE% ! "
        "%DECODER% ! "
        "videoconvert ! "
        "tee name=t ! queue name=display-queue max-size-buffers=5 leaky=downstream ! %SINK% name=videosink sync=false "
        "t. ! valve name=recording-valve drop=true ! queue name=recording-queue max-size-buffers=10 leaky=upstream ! identity name=recording-ready");

    tmpl.replace("%DEVICE%", device);
    tmpl.replace("%WIDTH%", QString::number(resolution.width()));
    tmpl.replace("%HEIGHT%", QString::number(resolution.height()));
    tmpl.replace("%RATE%", rateCaps);
    tmpl.replace("%DECODER%", jpegDecoderElement());
    tmpl.replace("%SINK%", videoSink);
    return tmpl;
}

QString PipelineBuilder::buildV4l2RawFallback(const QString& device, const QSize& resolution, int framerate, const QString& videoSink)
{
    QString rateCaps = framerate > 0 ? QString(",framerate=%1/1").arg(framerate) : QString();
    QString tmpl(
        "v4l2src device=%DEVICE% ! "
        "video/x-raw,width=%WIDTH%,height=%HEIGHT%%RATE% ! "
        "videoconvert ! "
        "tee name=t ! queue name=display-queue max-size-buffers=5 leaky=downstream ! %SINK% name=videosink sync=false "
        "t. ! valve name=recording-valve drop=true ! queue name=recording-queue max-size-buffers=10 leaky=upstream ! identity name=recording-ready");

    tmpl.replace("%DEVICE%", device);
    tmpl.replace("%WIDTH%", QString::number(resolution.width()));
    tmpl.replace("%HEIGHT%", QString::number(resolution.height()));
    tmpl.replace("%RATE%", rateCaps);
    tmpl.replace("%SINK%", videoSink);
    return tmpl;
}

QString PipelineBuilder::buildVideotestFallback(const QSize& resolution, int framerate, const QString& videoSink)
{
    return buildVideotestMjpegFallback(resolution, framerate, videoSink);
}

QString PipelineBuilder::buildMinimalPipeline()
{
    return QString(
        "videotestsrc pattern=0 num-buffers=100 ! "
        "video/x-raw,width=320,height=240,framerate=15/1 ! "
        "fakesink name=videosink");
}

QString PipelineBuilder::buildConservativeTestPipeline(const QString& videoSink)
{
    QString tmpl(
        "videotestsrc pattern=0 is-live=true ! "
        "video/x-raw,width=640,height=480,framerate=15/1 ! "
        "videoconvert ! "
        "tee name=t ! queue name=display-queue max-size-buffers=5 leaky=downstream ! %SINK% name=videosink sync=false "
        "t. ! valve name=recording-valve drop=true ! queue name=recording-queue max-size-buffers=10 leaky=upstream ! identity name=recording-ready");

    tmpl.replace("%SINK%", videoSink);
    return tmpl;
}
