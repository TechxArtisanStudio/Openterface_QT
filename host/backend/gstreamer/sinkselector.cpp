// SPDX-License-Identifier: GPL-3.0-or-later
#include "sinkselector.h"
#include "ui/globalsetting.h"

#include <QByteArray>
#include <QDebug>
#include <QGuiApplication>
#include <QLoggingCategory>
#include <QProcessEnvironment>

#ifdef HAVE_GSTREAMER
#include <gst/gst.h>
#endif

#if defined(Q_OS_LINUX)
#include <X11/Xlib.h>
#endif

#include "log/opflogging.h"
OPF_LOGGING_CATEGORY(log_gst_sink_selector, "opf.backend.gstreamer.sinkselector")

using namespace Openterface::GStreamer;

namespace {

// xvimagesink needs the XVideo extension on the X server it renders into. When
// the extension is missing the element still instantiates and even reports
// PLAYING, but it never shows more than the first frame: XvPutImage cannot be
// issued without an adaptor, so the sink stops taking buffers. The pipeline then
// looks healthy (v4l2src negotiated, state PLAYING) while nothing arrives, which
// is what cost a full teardown + rollback on the Mint test box (Xorg 1.21 without
// the XVideo extension).
//
// The extension lives on the display, so ask X once and remember the answer.
bool xvideoExtensionAvailable(const QString &platform)
{
#if defined(Q_OS_LINUX)
    static const bool available = []() {
        if (QGuiApplication::platformName() != QLatin1String("xcb")) {
            // Wayland/offscreen: no X server to ask.
            return false;
        }
        Display *display = XOpenDisplay(nullptr);
        if (!display) {
            qCWarning(log_gst_sink_selector)
                << "Could not open the X11 display to probe the XVideo extension";
            return false;
        }
        int opcode = 0;
        int eventBase = 0;
        int errorBase = 0;
        const bool hasXv = XQueryExtension(display, "XVideo", &opcode, &eventBase, &errorBase) != 0;
        XCloseDisplay(display);
        qCDebug(log_gst_sink_selector) << "XVideo extension available:" << hasXv;
        return hasXv;
    }();
    Q_UNUSED(platform);
    return available;
#else
    Q_UNUSED(platform);
    return true;
#endif
}

// True when the named sink can be expected to render into the current session.
bool sinkUsable(const QString &sinkName, const QString &platform)
{
    if (sinkName == QLatin1String("xvimagesink")) {
        return xvideoExtensionAvailable(platform);
    }
    return true;
}

} // namespace

QString SinkSelector::selectSink(const QString &platform)
{
    // Read environment override first
    const QByteArray envOverride = qgetenv("OPENTERFACE_GST_SINK");
    if (!envOverride.isEmpty()) {
        const QString override = QString::fromLatin1(envOverride);
        qCDebug(log_gst_sink_selector) << "OPENTERFACE_GST_SINK override set to:" << override;

#ifdef HAVE_GSTREAMER
        // Validate that the element exists in this GStreamer runtime
        GstElementFactory* f = gst_element_factory_find(override.toUtf8().constData());
        if (f) {
            gst_object_unref(f);
            qCDebug(log_gst_sink_selector) << "Override sink validated in GStreamer build:" << override;
            return override;
        }
        qCWarning(log_gst_sink_selector) << "OPENTERFACE_GST_SINK refers to an element not present in this GStreamer build:" << override;
#else
        qCWarning(log_gst_sink_selector) << "OPENTERFACE_GST_SINK is set but GStreamer support is unavailable, ignoring:" << override;
#endif
    }

    // Probe for preferred sinks in order of preference
    QStringList preferredList = GlobalSetting::instance().getGStreamerSinkPriority();

#ifdef HAVE_GSTREAMER
    for (const QString &sinkName : preferredList) {
        GstElementFactory* factory = gst_element_factory_find(sinkName.toUtf8().constData());
        if (factory) {
            gst_object_unref(factory);
            if (!sinkUsable(sinkName, platform)) {
                qCInfo(log_gst_sink_selector) << "Skipping sink" << sinkName
                                              << "- it cannot render in this session";
                continue;
            }
            qCDebug(log_gst_sink_selector) << "Selected available sink:" << sinkName;
            return sinkName;
        }
    }
#else
    Q_UNUSED(preferredList);
#endif

    // Last-resort fallback
    qCWarning(log_gst_sink_selector) << "No preferred sinks found or GStreamer not available - defaulting to autovideosink";
    return QStringLiteral("autovideosink");
}

QStringList SinkSelector::candidateSinks(const QString &platform)
{
    QStringList candidates;

    // If OPENTERFACE_GST_SINK is set, make it first in the list so it will be tried first
    const QByteArray envOverride = qgetenv("OPENTERFACE_GST_SINK");
    if (!envOverride.isEmpty()) {
        const QString override = QString::fromLatin1(envOverride);
        candidates.append(override);
#ifdef HAVE_GSTREAMER
        // If the override exists but is not present, we still keep it first so callers can log/diagnose
#endif
    }

    // Preferred sinks in order
    QStringList preferredList = GlobalSetting::instance().getGStreamerSinkPriority();

#ifdef HAVE_GSTREAMER
    for (const QString &sinkName : preferredList) {
        // Avoid duplicates (e.g., override matches one of these)
        if (candidates.contains(sinkName)) continue;

        GstElementFactory* factory = gst_element_factory_find(sinkName.toUtf8().constData());
        if (factory) {
            gst_object_unref(factory);
            if (!sinkUsable(sinkName, platform)) {
                qCInfo(log_gst_sink_selector) << "Not adding sink" << sinkName
                                              << "to the candidates - it cannot render in this session";
                continue;
            }
            candidates.append(sinkName);
        }
    }
#else
    for (const QString &sinkName : preferredList) {
        if (!candidates.contains(sinkName)) candidates.append(sinkName);
    }
#endif

    // Make sure we always have at least a fallback
    if (candidates.isEmpty()) candidates.append(QStringLiteral("autovideosink"));

    return candidates;
}
