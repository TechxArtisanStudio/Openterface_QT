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

#include "gstreamerbackendhandler.h"
    // Increment frame count logic remains unchanged
#include "../../ui/globalsetting.h"
#include "../../global.h"
#include "../../device/DeviceManager.h"
#include "../../device/HotplugMonitor.h"
#include "../../device/DeviceInfo.h"
#include <QThread>
#include <QApplication>
#include <QGuiApplication>
#include <QScreen>
#include <QWindow>
#include <QDebug>
#include <QWidget>
#include <QEvent>
#include <QResizeEvent>
#include <QGraphicsView>
#include <QFile>
#include <QScopeGuard>
#include <QDir>
#include <QFileInfo>
#include <QLoggingCategory>
#include <QGraphicsVideoItem>
#include <QPainter>
#include <QGraphicsScene>
#ifdef Q_OS_LINUX
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#endif

#include "gstreamer/sinkselector.h"
#include "gstreamer/pipelinebuilder.h"
#include "gstreamer/queueconfigurator.h"
#include "gstreamer/videooverlaymanager.h"
#include "gstreamer/pipelinefactory.h"
#include "gstreamer/gstreamerhelpers.h"

// Runner and recording helpers
#include "gstreamer/inprocessgstrunner.h"
#include "gstreamer/externalgstrunner.h"
#include "gstreamer/recordingmanager.h"

#include "log/opflogging.h"

// logging category for this translation unit
OPF_LOGGING_CATEGORY(log_gstreamer_backend, "opf.backend.gstreamer")

// Small helper that maps common QEvent types to readable names used in debug logging
static const char* qEventTypeName(QEvent::Type t)
{
    switch (t) {
    case QEvent::Show: return "Show";
    case QEvent::Hide: return "Hide";
    case QEvent::WinIdChange: return "WinIdChange";
    case QEvent::ShowToParent: return "ShowToParent";
    case QEvent::Resize: return "Resize";
    case QEvent::Destroy: return "Destroy";
    default: return "Other";
    }
}

// Decides whether decoded frames are handed to a display sink (which embeds a
// native child window through GstVideoOverlay) or painted by VideoPane.
static bool platformRequiresFrameRenderingFallback()
{
    // Escape hatch for bringing the native overlay path back for a test run.
    if (!qgetenv("OPENTERFX_GST_OVERLAY").isEmpty()) {
        return false;
    }

    const QString platform = QGuiApplication::platformName();
    if (platform.isEmpty()) {
        return false;
    }

    // Render through VideoPane on every platform this app runs on. Embedding a
    // display sink needs a native child window that the sink draws into with
    // XvShmPutImage; on a composited desktop that produces no damage the
    // compositor can see, and once an overlay widget has been created and
    // destroyed (a backend switch does exactly that) the pane is left with a
    // stale native window and the picture freezes on the last frame while the
    // pipeline keeps running at 30 fps. The QImage path the FFmpeg backend
    // already uses has none of that: VideoPane paints the frames as pixmaps.
    qCInfo(log_gstreamer_backend) << "Native video overlay disabled on platform"
                                  << platform
                                  << "- delivering GStreamer frames through VideoPane QImage rendering";
    return true;
}

QList<int> GStreamerBackendHandler::getSupportedFrameRates(const QCameraFormat& format) const
{
    if (m_config.useStandardFrameRatesOnly) {
        qCDebug(log_gstreamer_backend) << "GStreamer: Providing only standard, safe frame rates.";
        QList<int> rates;
        std::vector<int> safeRates = {5, 10, 15, 20, 24, 25, 30, 50, 60};
        for (int rate : safeRates) {
            if (rate >= format.minFrameRate() && rate <= format.maxFrameRate()) {
                rates.append(rate);
            }
        }
        return rates;
    }
    return MultimediaBackendHandler::getSupportedFrameRates(format);
}

#ifdef HAVE_GSTREAMER
#include <gst/video/videooverlay.h>
#include <gst/gstpad.h>
#include <gst/video/video.h>
#include <gst/app/gstappsink.h>
#endif

#ifdef HAVE_GSTREAMER
// Pad probe used to count frames for realtime FPS logging
GstPadProbeReturn GStreamerBackendHandler::gstreamer_frame_probe_cb(GstPad* pad, GstPadProbeInfo* info, gpointer user_data)
{
    Q_UNUSED(pad)
    if (!user_data) return GST_PAD_PROBE_OK;
    if (info->type & GST_PAD_PROBE_TYPE_BUFFER) {
        GStreamerBackendHandler* self = static_cast<GStreamerBackendHandler*>(user_data);
        if (self) {
            self->incrementFrameCount();
        }
    }
    return GST_PAD_PROBE_OK;
}
#endif

GStreamerBackendHandler::GStreamerBackendHandler(QObject *parent)
    : MultimediaBackendHandler(parent),
      m_pipeline(nullptr), m_source(nullptr), m_sink(nullptr), m_bus(nullptr),
      m_hotplugMonitor(nullptr),
      m_recordingPipeline(nullptr), m_recordingTee(nullptr), m_recordingValve(nullptr),
      m_recordingSink(nullptr), m_recordingQueue(nullptr), m_recordingEncoder(nullptr),
      m_recordingVideoConvert(nullptr), m_recordingMuxer(nullptr), m_recordingFileSink(nullptr),
      m_recordingAppSink(nullptr), m_recordingTeeSrcPad(nullptr), m_captureAppSink(nullptr), m_captureQueue(nullptr),
      m_captureVideoConvert(nullptr), m_captureCapsFilter(nullptr), m_recordingManager(nullptr),
      m_videoWidget(nullptr), m_graphicsVideoItem(nullptr), m_videoPane(nullptr),
    m_healthCheckTimer(nullptr), m_gstProcess(nullptr), m_pipelineRunning(false), m_selectedSink(),
      m_overlaySetupPending(false), m_recordingActive(false), m_recordingPaused(false),
      m_recordingStartTime(0), m_recordingPausedTime(0), m_totalPausedDuration(0), m_recordingFrameNumber(0),
      m_inProcessRunner(nullptr), m_externalRunner(nullptr)
{
    qCDebug(log_gstreamer_backend) << "GStreamerBackendHandler initializing";

    // Load default configuration
    m_config = getDefaultConfig();

    // create health check timer
    m_healthCheckTimer = new QTimer(this);
    m_healthCheckTimer->setInterval(1000);
    connect(m_healthCheckTimer, &QTimer::timeout, this, &GStreamerBackendHandler::checkPipelineHealth);

    // create overlay rebuild timer used to coalesce rapid resize events
    m_overlayRebuildTimer = new QTimer(this);
    m_overlayRebuildTimer->setSingleShot(true);
    connect(m_overlayRebuildTimer, &QTimer::timeout, this, &GStreamerBackendHandler::handleOverlayResizeRebuildTimeout);

    // runners
    m_inProcessRunner = new InProcessGstRunner(this);
    m_externalRunner = new ExternalGstRunner(this);
    connect(m_externalRunner, &ExternalGstRunner::started, this, &GStreamerBackendHandler::onExternalRunnerStarted);
    connect(m_externalRunner, &ExternalGstRunner::failed, this, &GStreamerBackendHandler::onExternalRunnerFailed);
    connect(m_externalRunner, &ExternalGstRunner::finished, this, &GStreamerBackendHandler::onExternalRunnerFinished);

    // recording manager
    m_recordingManager = new RecordingManager(this);
    connect(m_recordingManager, &RecordingManager::recordingStarted, this, &GStreamerBackendHandler::recordingStarted);
    connect(m_recordingManager, &RecordingManager::recordingStopped, this, &GStreamerBackendHandler::recordingStopped);
    connect(m_recordingManager, &RecordingManager::recordingError, this, &GStreamerBackendHandler::recordingError);
    
    // Connect to hotplug monitor to handle device unplugging
    connectToHotplugMonitor();
}

// incrementFrameCount is implemented under HAVE_GSTREAMER guard later in the file

GStreamerBackendHandler::~GStreamerBackendHandler()
{
    qCDebug(log_gstreamer_backend) << "GStreamerBackendHandler destructor";

    // CRITICAL: Set destruction flag FIRST to signal event filter to exit early
    // This prevents access to potentially destroyed members (m_videoPane, m_videoWidget, etc.)
    m_isDestructing = true;

    // SECOND: Block all signals to prevent any signal/slot activity during destruction
    blockSignals(true);

    // NOTE: Do NOT try to remove event filters - Qt's destruction sequence will handle this.
    // If we try to call removeEventFilter() on objects being destroyed, it will crash.
    // The event filter will check m_isDestructing and return early for any events during shutdown.
    // Simply clear our tracking set.
    m_watchedObjects.clear();

    // Stop camera / pipelines cleanly
    stopCamera();

    // Clean up any GStreamer objects
    cleanupGStreamer();

    if (m_healthCheckTimer) {
        m_healthCheckTimer->stop();
        delete m_healthCheckTimer;
        m_healthCheckTimer = nullptr;
    }

    if (m_overlayRebuildTimer) {
        m_overlayRebuildTimer->stop();
        delete m_overlayRebuildTimer;
        m_overlayRebuildTimer = nullptr;
    }

    if (m_externalRunner) {
        m_externalRunner->stop();
        delete m_externalRunner;
        m_externalRunner = nullptr;
    }

    if (m_inProcessRunner) {
        delete m_inProcessRunner;
        m_inProcessRunner = nullptr;
    }

    if (m_recordingManager) {
        delete m_recordingManager;
        m_recordingManager = nullptr;
    }
}

MultimediaBackendType GStreamerBackendHandler::getBackendType() const
{
    return MultimediaBackendType::GStreamer;
}

QString GStreamerBackendHandler::getBackendName() const
{
    return QStringLiteral("GStreamer");
}

MultimediaBackendConfig GStreamerBackendHandler::getDefaultConfig() const
{
    MultimediaBackendConfig cfg;
    cfg.cameraInitDelay = 200;
    cfg.deviceSwitchDelay = 300;
    cfg.videoOutputSetupDelay = 200;
    cfg.captureSessionDelay = 50;
    cfg.useConservativeFrameRates = true;
    cfg.useStandardFrameRatesOnly = true;
    return cfg;
}

void GStreamerBackendHandler::prepareCameraCreation()
{
    qCDebug(log_gstreamer_backend) << "GStreamer: prepareCameraCreation";
    // Placeholder for any GStreamer-specific camera init steps
}

void GStreamerBackendHandler::configureCameraDevice()
{
    qCDebug(log_gstreamer_backend) << "GStreamer: configureCameraDevice";
    // Configure device parameters if needed
}

void GStreamerBackendHandler::setupCaptureSession(QMediaCaptureSession* session)
{
    qCDebug(log_gstreamer_backend) << "GStreamer: setupCaptureSession";
    Q_UNUSED(session);
}

void GStreamerBackendHandler::prepareVideoOutputConnection(QMediaCaptureSession* session, QObject* videoOutput)
{
    qCDebug(log_gstreamer_backend) << "GStreamer: prepareVideoOutputConnection";
    Q_UNUSED(session);
    Q_UNUSED(videoOutput);
}

void GStreamerBackendHandler::finalizeVideoOutputConnection(QMediaCaptureSession* session, QObject* videoOutput)
{
    qCDebug(log_gstreamer_backend) << "GStreamer: finalizeVideoOutputConnection";
    Q_UNUSED(session);

    // Accept different video output types
    if (!videoOutput) return;

    if (auto widget = qobject_cast<QWidget*>(videoOutput)) {
        setVideoOutput(widget);
        return;
    }

    if (auto graphicsItem = qobject_cast<QGraphicsVideoItem*>(videoOutput)) {
        setVideoOutput(graphicsItem);
        return;
    }

    if (auto vp = qobject_cast<VideoPane*>(videoOutput)) {
        setVideoOutput(vp);
        return;
    }
}

void GStreamerBackendHandler::stopCamera()
{
    qCDebug(log_gstreamer_backend) << "GStreamer: stopCamera called";

    stopFrameRenderingFallback();
    m_frameRenderingFallback = false;
    m_selectedCapsProfile = 0;
    m_noFrameHealthTicks = 0;
    m_capsFallbackExhausted = false;
    // fakesink is only valid while frames are painted by VideoPane. Drop a
    // stale selection so the next start retries the real display sinks.
    if (m_selectedSink == QStringLiteral("fakesink")) {
        m_selectedSink.clear();
    }

#ifdef HAVE_GSTREAMER
    if (m_pipeline) {
        stopGStreamerPipeline();
        gst_element_set_state(m_pipeline, GST_STATE_NULL);
    }
}

QCameraFormat GStreamerBackendHandler::selectOptimalFormat(const QList<QCameraFormat>& formats,
                                                         const QSize& resolution,
                                                         int desiredFrameRate,
                                                         QVideoFrameFormat::PixelFormat pixelFormat) const
{
    qCDebug(log_gstreamer_backend) << "GStreamer: Selecting optimal format with conservative frame rate matching.";
    for (const auto& format : formats) {
        if (format.resolution() == resolution && format.pixelFormat() == pixelFormat) {
            if (desiredFrameRate >= format.minFrameRate() && desiredFrameRate <= format.maxFrameRate()) {
                if (desiredFrameRate == format.minFrameRate() || desiredFrameRate == format.maxFrameRate()) {
                    return format;
                }
            }
        }
    }
    return MultimediaBackendHandler::selectOptimalFormat(formats, resolution, desiredFrameRate, pixelFormat);
}

void GStreamerBackendHandler::handleCameraError(int errorCode, const QString& errorString)
{
    qCCritical(log_gstreamer_backend) << "GStreamer Camera Error:" << errorCode << "-" << errorString;
    if (errorString.contains("GStreamer")) {
        emit backendWarning("A GStreamer-specific error occurred. Please check GStreamer installation and plugins.");
    }
}

// Direct GStreamer pipeline methods
bool GStreamerBackendHandler::createGStreamerPipeline(const QString& device, const QSize& resolution, int framerate)
{
    qCDebug(log_gstreamer_backend) << "Creating GStreamer pipeline for device:" << device 
                                   << "resolution:" << resolution.width() << "x" << resolution.height() 
                                   << "framerate:" << framerate;
    
    // Clean up any existing pipeline first
    if (m_pipeline) {
        qCDebug(log_gstreamer_backend) << "Cleaning up existing pipeline before creating new one";
        cleanupGStreamer();
    }
    
    // Validate parameters before creating pipeline
    if (device.isEmpty()) {
        qCCritical(log_gstreamer_backend) << "Cannot create pipeline: device path is empty";
        return false;
    }
    
    if (resolution.width() <= 0 || resolution.height() <= 0) {
        qCCritical(log_gstreamer_backend) << "Cannot create pipeline: invalid resolution" << resolution;
        return false;
    }
    
    // framerate <= 0 means "let the device decide": the caps then carry only the
    // size and v4l2src keeps whatever interval it negotiated. A caller that has
    // no declared mode (a switch that only knows the previous size) must use this
    // instead of guessing 30 - the bridge may be streaming 1080p60, where 30/1 is
    // not an interval it offers and the pipeline never prerolls.
    if (framerate < 0) {
        framerate = 0;
    }
    
    m_currentDevicePath = device;
    m_currentResolution = resolution;
    m_currentFramerate = framerate;

    if (m_videoPane) {
        m_videoPane->setOriginalVideoSize(m_currentResolution);
    }
    
    // Determine the appropriate video sink for current environment
    const QString platform = QGuiApplication::platformName();
    const bool hasXDisplay = !qgetenv("DISPLAY").isEmpty();
    const bool hasWaylandDisplay = !qgetenv("WAYLAND_DISPLAY").isEmpty();

    // Do not clear a fallback decision made earlier in this session (e.g. an
    // overlay embedding failure), only decide it when none has been made yet.
    // A caller that already measured the display path failing pins the decision
    // through setPreferFrameRendering().
    if (!m_frameRenderingFallback) {
        m_frameRenderingFallback = m_videoPane
            && (m_preferFrameRendering || platformRequiresFrameRenderingFallback());
    }

    // Without native overlay support no display sink is required: frames are
    // pulled from the appsink branch and painted by VideoPane. A fakesink keeps
    // the tee's display branch linked without depending on X11/Wayland sinks.
    QStringList candidateSinks = m_frameRenderingFallback
        ? QStringList{QStringLiteral("fakesink")}
        : Openterface::GStreamer::SinkSelector::candidateSinks(platform);
    qCDebug(log_gstreamer_backend) << "Candidate sinks to try:" << candidateSinks << "(platform:" << platform
                                   << ", X DISPLAY:" << hasXDisplay << ", WAYLAND_DISPLAY:" << hasWaylandDisplay
                                   << ", frame fallback:" << m_frameRenderingFallback << ")";

    // In fallback mode keep the camera's native frame size and let VideoPane
    // scale it, matching the FFmpeg/Media Foundation rendering path.
    QSize displaySize = m_frameRenderingFallback ? QSize() : getDisplaySizeForPipeline();
    m_pipelineDisplaySize = displaySize;

    qCDebug(log_gstreamer_backend) << "Pipeline display size determined:" << displaySize
                                   << "overlay widget available:" << (m_videoPane && m_videoPane->getOverlayWidget() ? true : false)
                                   << "overlay widget size:" << (m_videoPane && m_videoPane->getOverlayWidget() ? m_videoPane->getOverlayWidget()->size() : QSize());

    // Centralize pipeline creation and fallbacks in PipelineFactory (HAVE_GSTREAMER)
#ifdef HAVE_GSTREAMER
    QString err;
    for (const QString &trySink : candidateSinks) {
        qCDebug(log_gstreamer_backend) << "Trying to create pipeline with sink:" << trySink;
        GstElement* pipeline = Openterface::GStreamer::PipelineFactory::createPipeline(device, resolution, framerate, trySink, err, displaySize, m_selectedCapsProfile);
        if (!pipeline) {
            qCWarning(log_gstreamer_backend) << "Pipeline creation failed for sink" << trySink << ":" << err;
            continue; // try the next sink
        }
        qCDebug(log_gstreamer_backend) << "PipelineFactory created pipeline successfully with sink:" << trySink;

        // Basic sanity check: ensure pipeline can reach NULL state (some sinks/elements may fail early)
        GstStateChangeReturn sanityRet = gst_element_set_state(pipeline, GST_STATE_NULL);
        if (sanityRet == GST_STATE_CHANGE_FAILURE) {
            qCWarning(log_gstreamer_backend) << "Sanity check (set NULL) failed for sink" << trySink << "- trying next candidate";
            gst_object_unref(pipeline);
            err = QStringLiteral("Pipeline failed basic state change (NULL)");
            continue; // try next sink
        }

        // Assign pipeline and selected sink
        m_pipeline = pipeline;
        m_selectedSink = trySink;
        err.clear();
        break; // stop trying further sinks
    }

    if (!m_pipeline) {
        qCCritical(log_gstreamer_backend) << "Failed to create any GStreamer pipeline from candidate sinks. Last error:" << err;
        return false;
    }
#else
    // No in-process GStreamer: just generate the pipeline string for external launch
    // For external gst-launch builds, we will try the candidate sinks and pick the first pipeline string that is non-empty.
    QString pipelineStr;
    for (const QString &trySink : candidateSinks) {
        pipelineStr = generatePipelineString(device, resolution, framerate, trySink);
        if (!pipelineStr.isEmpty()) {
            m_selectedSink = trySink;
            break;
        }
    }
    qCDebug(log_gstreamer_backend) << "Generated pipeline string (external gst-launch expected):" << pipelineStr;
#endif
    
    // Get bus for message handling with proper validation
    m_bus = gst_element_get_bus(m_pipeline);
    if (m_bus) {
        gst_bus_add_signal_watch(m_bus);
        qCDebug(log_gstreamer_backend) << "GStreamer bus initialized successfully";
        // Connect to Qt's signal system would require additional setup
    } else {
        qCWarning(log_gstreamer_backend) << "Failed to get GStreamer bus - error reporting will be limited";
    }
    
    // Configure queues (display & recording) using helper
    Openterface::GStreamer::QueueConfigurator::configureQueues(m_pipeline);
    
    // Final validation - ensure pipeline is actually usable
    if (!m_pipeline) {
        qCCritical(log_gstreamer_backend) << "Pipeline is null after creation attempts";
        return false;
    }
    
    // Test if pipeline can reach NULL state (basic sanity check)
    GstStateChangeReturn testRet = gst_element_set_state(m_pipeline, GST_STATE_NULL);
    if (testRet == GST_STATE_CHANGE_FAILURE) {
        qCCritical(log_gstreamer_backend) << "Pipeline failed basic state change test";
        gst_object_unref(m_pipeline);
        m_pipeline = nullptr;
        return false;
    }
    
    qCDebug(log_gstreamer_backend) << "GStreamer pipeline created and validated successfully";
    attachJpegResyncGuard();

    // Attach the capture branch while the pipeline is still in NULL. The branch
    // has to exist for the QImage path anyway, and adding a live branch to a
    // PLAYING pipeline makes the bin report an asynchronous state change until
    // the new sink has prerolled. On the MS2109 bridge that window sometimes
    // never closes: the source delivers one partial JPEG plus one whole frame
    // and then nothing, the pipeline never prerolls, and the switch falls into
    // the retry ladder. Building the branch here keeps the topology constant
    // from the first state change on, which is what gst-launch does (the same
    // pipeline, same device, 8 of 8 clean starts after the app released the
    // node - measured on Fedora 45).
    if (prefersFrameRendering() && !m_captureAppSink) {
        if (!createCaptureAppSink()) {
            qCWarning(log_gstreamer_backend) << "Could not attach the capture branch before starting";
        }
    }
    return true;
}

QString GStreamerBackendHandler::generatePipelineString(const QString& device, const QSize& resolution, int framerate, const QString& videoSink) const
{
    if (device.isEmpty()) {
        qCWarning(log_gstreamer_backend) << "Device path is empty, cannot generate pipeline";
        return QString();
    }

    if (resolution.width() <= 0 || resolution.height() <= 0) {
        qCWarning(log_gstreamer_backend) << "Invalid resolution:" << resolution << "- using fallback 1280x720";
        QSize fallbackResolution(1280, 720);
        return generatePipelineString(device, fallbackResolution, framerate, videoSink);
    }

    // framerate 0 is valid here ("no declared mode"): the builder then leaves the
    // interval out of the caps and the source keeps its own.
    return Openterface::GStreamer::PipelineBuilder::buildFlexiblePipeline(device, resolution, framerate, videoSink);
}

void GStreamerBackendHandler::startCamera()
{
    qCDebug(log_gstreamer_backend) << "GStreamer startCamera called";
    qCDebug(log_gstreamer_backend) << "Current device:" << m_currentDevicePath;
    qCDebug(log_gstreamer_backend) << "Current resolution:" << m_currentResolution;
    qCDebug(log_gstreamer_backend) << "Current framerate:" << m_currentFramerate;

    // Duplicate start requests arrive from the lifecycle/hotplug and menu paths.
    // Rebuilding the pipeline while it is already streaming races with the V4L2
    // node release of the previous instance; when the rebuild fails the video
    // stays black until the USB unit is replugged. A running pipeline already
    // satisfies the request.
    if (m_pipelineRunning) {
        qCDebug(log_gstreamer_backend) << "GStreamer pipeline already running, ignoring duplicate start";
        return;
    }

    // Prefer direct pipeline when we have a configured device
    if (!m_currentDevicePath.isEmpty()) {
#else
    if (m_gstProcess && m_gstProcess->state() == QProcess::Running) {
        m_gstProcess->terminate();
        if (!m_gstProcess->waitForFinished(2000)) m_gstProcess->kill();
    }
#endif
        if (startDirectPipeline()) {
            qCDebug(log_gstreamer_backend) << "Direct GStreamer pipeline started";
            return;
        }
        qCWarning(log_gstreamer_backend) << "Direct GStreamer pipeline failed, attempting fallback";
    }

    // Fallback to starting via external runner
    if (!startGStreamerPipeline()) {
        qCWarning(log_gstreamer_backend) << "Failed to start any GStreamer pipeline";
    }
}

bool GStreamerBackendHandler::startDirectPipeline()
{
    qCDebug(log_gstreamer_backend) << "GStreamer: attempting direct pipeline for device" << m_currentDevicePath;

    if (m_currentDevicePath.isEmpty()) {
        qCWarning(log_gstreamer_backend) << "No device configured for direct pipeline";
        return false;
    }

    // On the very first pipeline creation, defer until after the layout has settled.
    // This is critical on small screens where the overlay widget may be created at a
    // larger initial size and then shrunk by the layout manager. X11 sinks (xvimagesink)
    // render video at the pipeline's output resolution — if the pipeline output is larger
    // than the widget, the video will be clipped.
    //
    // That only ever applies to the *startup* pipeline. A runtime backend switch
    // creates a brand new handler with a brand new overlay widget that is not
    // shown yet, so a bare "!m_initialPipelineCreated" check (and any test of the
    // overlay's own visibility) made every switch pay the delay again - while the
    // caller was already polling for a first frame. Measured on the Mint box the
    // pipeline had barely one second of runtime before the probe window closed,
    // which read as "no frame", tore down a pipeline that was still prerolling
    // and cost a rebuild. The switcher knows the window has been up and laid out
    // for a while and says so through setLayoutSettled().
    if (!m_initialPipelineCreated && !m_layoutSettled) {
        qCDebug(log_gstreamer_backend) << "Deferring initial pipeline creation until layout settles";
        QTimer::singleShot(1000, this, [this]() {
            if (!m_isDestructing && !m_currentDevicePath.isEmpty() && !m_initialPipelineCreated) {
                QSize overlaySize;
                if (m_videoPane && m_videoPane->getOverlayWidget()) {
                    overlaySize = m_videoPane->getOverlayWidget()->size();
                }
                qCDebug(log_gstreamer_backend) << "Creating deferred initial pipeline, overlay size:" << overlaySize;
                if (createGStreamerPipeline(m_currentDevicePath, m_currentResolution, m_currentFramerate)) {
                    m_initialPipelineCreated = true;
                    startGStreamerPipeline();
                } else {
                    qCWarning(log_gstreamer_backend) << "Deferred pipeline creation failed";
                }
            }
        });
        return true; // Indicate "pending" so caller doesn't try fallback
    }

    if (!createGStreamerPipeline(m_currentDevicePath, m_currentResolution, m_currentFramerate)) {
        qCWarning(log_gstreamer_backend) << "createGStreamerPipeline failed";
        return false;
    }
    m_initialPipelineCreated = true;

    return startGStreamerPipeline();
}

bool GStreamerBackendHandler::startGStreamerPipeline()
{
    qCDebug(log_gstreamer_backend) << "Starting GStreamer pipeline";
#ifdef HAVE_GSTREAMER
    const QString platform = QGuiApplication::platformName();

    auto candidatesForMode = [this, &platform]() {
        if (m_frameRenderingFallback) {
            // No display sink is needed when VideoPane paints the frames.
            return QStringList{QStringLiteral("fakesink")};
        }
        QStringList candidates = Openterface::GStreamer::SinkSelector::candidateSinks(platform);
        if (!m_selectedSink.isEmpty()) {
            candidates.removeAll(m_selectedSink);
            candidates.prepend(m_selectedSink);
        }
        return candidates;
    };

    auto tryCandidates = [this](const QStringList &candidates, const QList<int> &profiles, QString &lastErr) -> bool {
        for (const QString &trySink : candidates) {
            for (int profile : profiles) {
                qCDebug(log_gstreamer_backend) << "Attempting to start pipeline using sink:" << trySink
                                               << "caps profile:" << profile;

                // If the pipeline, its sink or its source caps don't match the
                // attempt, (re)create it.
                if (!m_pipeline || m_selectedSink != trySink || m_selectedCapsProfile != profile) {
                    cleanupGStreamer();

                    QString createErr;
                    m_pipeline = Openterface::GStreamer::PipelineFactory::createPipeline(
                        m_currentDevicePath, m_currentResolution, m_currentFramerate, trySink, createErr,
                        m_frameRenderingFallback ? QSize() : getDisplaySizeForPipeline(), profile);
                    if (!m_pipeline) {
                        qCWarning(log_gstreamer_backend) << "Failed to create pipeline with sink" << trySink
                                                         << "caps profile" << profile << ":" << createErr;
                        lastErr = createErr;
                        continue; // try next profile/sink
                    }
                    m_selectedSink = trySink;
                    m_selectedCapsProfile = profile;
                    // get bus for error diagnostics
                    m_bus = gst_element_get_bus(m_pipeline);
                }

                // Try start in-process first
                if (m_inProcessRunner) {
                    QString err;
                    bool ok = m_inProcessRunner->start(m_pipeline, 5000, &err);
                    if (ok) {
                        handlePipelineStarted(trySink);
                        return true;
                    }

                    qCWarning(log_gstreamer_backend) << "In-process runner failed with sink" << trySink
                                                     << "caps profile" << profile << ":" << err;
                    Openterface::GStreamer::GstHelpers::parseAndLogGstErrorMessage(m_bus, "START_PIPELINE");
                    lastErr = err;
                    cleanupGStreamer();
                    continue;
                }

                // Fallback to gst_element_set_state
                GstStateChangeReturn ret = gst_element_set_state(m_pipeline, GST_STATE_PLAYING);
                if (ret == GST_STATE_CHANGE_FAILURE) {
                    qCWarning(log_gstreamer_backend) << "gst_element_set_state PLAYING failed for sink" << trySink
                                                     << "caps profile" << profile;
                    Openterface::GStreamer::GstHelpers::parseAndLogGstErrorMessage(m_bus, "START_PIPELINE");
                    lastErr = QStringLiteral("gst_element_set_state failed");
                    cleanupGStreamer();
                    continue;
                }

                handlePipelineStarted(trySink);
                return true;
            }
        }
        return false;
    };

    QString lastErr;
    if (tryCandidates(candidatesForMode(), {0}, lastErr)) {
        return true;
    }

    // The preferred sink did not come up with the configured mode. Cameras do
    // not always advertise it exactly (framerate expressed as 30000/1001, a
    // subset of sizes, or raw formats only), so retry it with looser caps
    // before giving up on native rendering.
    {
        const QStringList preferred = candidatesForMode();
        if (!preferred.isEmpty() && tryCandidates({preferred.first()}, {1, 2, 3}, lastErr)) {
            return true;
        }
    }

    // No native display sink could be started. Deliver decoded frames to
    // VideoPane through the appsink branch instead of showing nothing.
    if (!m_frameRenderingFallback && m_videoPane) {
        qCWarning(log_gstreamer_backend) << "All native display sinks failed; switching to QImage frame rendering fallback";
        m_frameRenderingFallback = true;
        m_videoPane->enableDirectFFmpegMode(true);
        cleanupGStreamer();
        if (tryCandidates(QStringList{QStringLiteral("fakesink")}, {0, 1, 2, 3}, lastErr)) {
            return true;
        }
    }

    qCCritical(log_gstreamer_backend) << "Failed to start any pipeline using candidate sinks. Last error:" << lastErr;
    return false;
#else
    // Fallback: external runner (gst-launch) if available. Try candidate sinks in order.
    QString program = "gst-launch-1.0";

    bool started = false;
    for (const QString &trySink : Openterface::GStreamer::SinkSelector::candidateSinks(QGuiApplication::platformName())) {
        QString candidatePipeline = generatePipelineString(m_currentDevicePath, m_currentResolution, m_currentFramerate, trySink);
        if (candidatePipeline.isEmpty()) continue;

        qCDebug(log_gstreamer_backend) << "Trying external runner with sink:" << trySink << "pipeline:" << candidatePipeline;

        if (!m_externalRunner) {
            qCWarning(log_gstreamer_backend) << "No external runner available";
            break;
        }

        bool ok = false;
        if (m_gstProcess) ok = m_externalRunner->start(m_gstProcess, candidatePipeline, program);
        else ok = m_externalRunner->start(candidatePipeline, program);

        if (ok) {
            m_selectedSink = trySink;
            started = true;
            break;
        }
    }

    if (!started) return false;

    m_pipelineRunning = true;
    return true;
#endif
}

// startExternalGstProcess removed: ExternalGstRunner is used instead

void GStreamerBackendHandler::updateNegotiatedModeFromPipeline()
{
#ifdef HAVE_GSTREAMER
    if (!m_pipeline) {
        return;
    }

    // The caller may have left the size and/or rate open (a backend switch only
    // knows the previous size, and no framerate). Report what v4l2src settled on
    // so capture_* is the truth instead of the request.
    GstIterator* it = gst_bin_iterate_sources(GST_BIN(m_pipeline));
    GValue item = G_VALUE_INIT;
    bool looked = false;
    bool done = false;
    while (!done) {
        switch (gst_iterator_next(it, &item)) {
        case GST_ITERATOR_OK: {
            GstElement* element = GST_ELEMENT(g_value_get_object(&item));
            GstElementFactory* factory = element ? gst_element_get_factory(element) : nullptr;
            const gchar* factoryName = factory
                ? gst_plugin_feature_get_name(GST_PLUGIN_FEATURE(factory)) : nullptr;
            if (factoryName && QString::fromUtf8(factoryName).startsWith(QStringLiteral("v4l2src"))) {
                GstPad* pad = gst_element_get_static_pad(element, "src");
                GstCaps* caps = pad ? gst_pad_get_current_caps(pad) : nullptr;
                if (caps && gst_caps_get_size(caps) > 0) {
                    const GstStructure* structure = gst_caps_get_structure(caps, 0);
                    gint width = 0, height = 0, num = 0, den = 0;
                    gst_structure_get_int(structure, "width", &width);
                    gst_structure_get_int(structure, "height", &height);
                    gst_structure_get_fraction(structure, "framerate", &num, &den);
                    if (width > 0 && height > 0) {
                        m_currentResolution = QSize(width, height);
                        if (m_videoPane) {
                            m_videoPane->setOriginalVideoSize(m_currentResolution);
                        }
                    }
                    if (num > 0 && den > 0) {
                        m_currentFramerate = qMax(1, qRound(static_cast<double>(num) / den));
                    }
                    qCInfo(log_gstreamer_backend) << "Negotiated capture mode:"
                                                  << m_currentResolution << m_currentFramerate << "fps";
                    looked = true;
                }
                if (caps) gst_caps_unref(caps);
                if (pad) gst_object_unref(pad);
            }
            g_value_unset(&item);
            break;
        }
        case GST_ITERATOR_RESYNC:
            gst_iterator_resync(it);
            break;
        default:
            done = true;
            break;
        }
    }
    gst_iterator_free(it);
    if (!looked) {
        qCDebug(log_gstreamer_backend) << "Negotiated capture mode not readable yet";
    }
#else
    // no GStreamer build: nothing to read back
#endif
}

void GStreamerBackendHandler::handlePipelineStarted(const QString& sink)
{
    m_pipelineRunning = true;
    m_noFrameHealthTicks = 0;
    m_asyncStateTicks = 0;
    m_capsFallbackExhausted = false;
    qCDebug(log_gstreamer_backend) << "Pipeline started successfully with sink:" << sink;

    updateNegotiatedModeFromPipeline();

    if (!m_frameRenderingFallback) {
        qCDebug(log_gstreamer_backend) << "Attempting overlay setup after pipeline start (sink:" << sink << ")";
        setupVideoOverlayForCurrentPipeline();
        if (m_overlaySetupPending) completePendingOverlaySetup();
    }

    // Attach frame probe to count buffers and show realtime FPS
    m_frameCount.store(0, std::memory_order_relaxed);
    attachFrameProbe();
    if (m_healthCheckTimer && !m_healthCheckTimer->isActive()) m_healthCheckTimer->start(1000);

    // Pre-initialize capture appsink for AI screen capture (also the frame
    // source for the QImage rendering fallback).
    createCaptureAppSink();
    if (m_frameRenderingFallback) startFrameRenderingFallback();
}

bool GStreamerBackendHandler::retryWithRelaxedCaps()
{
#ifdef HAVE_GSTREAMER
    if (m_isDestructing || !m_pipeline || !m_inProcessRunner || m_capsFallbackExhausted
        || m_selectedCapsProfile >= 3) {
        return false;
    }

    const QString sink = m_selectedSink;
    if (sink.isEmpty()) {
        return false;
    }

    qCWarning(log_gstreamer_backend) << "Pipeline produced no frames for" << m_noFrameHealthTicks
                                     << "second(s); retrying sink" << sink << "with looser source caps";

    m_pipelineRunning = false;
    m_healthCheckTimer->stop();

    const QSize displaySize = m_frameRenderingFallback ? QSize()
        : (m_pipelineDisplaySize.isValid() ? m_pipelineDisplaySize : getDisplaySizeForPipeline());
    for (int profile = m_selectedCapsProfile + 1; profile <= 3; ++profile) {
        cleanupGStreamer();

        QString createErr;
        m_pipeline = Openterface::GStreamer::PipelineFactory::createPipeline(
            m_currentDevicePath, m_currentResolution, m_currentFramerate, sink, createErr, displaySize, profile);
        if (!m_pipeline) {
            qCWarning(log_gstreamer_backend) << "Relaxed caps profile" << profile << "could not create a pipeline:"
                                             << createErr;
            continue;
        }
        m_selectedSink = sink;
        m_selectedCapsProfile = profile;
        m_bus = gst_element_get_bus(m_pipeline);

        QString err;
        if (!m_inProcessRunner->start(m_pipeline, 5000, &err)) {
            qCWarning(log_gstreamer_backend) << "Relaxed caps profile" << profile << "failed to start:" << err;
            Openterface::GStreamer::GstHelpers::parseAndLogGstErrorMessage(m_bus, "RELAXED_CAPS");
            cleanupGStreamer();
            continue;
        }

        qCInfo(log_gstreamer_backend) << "Pipeline restarted with caps profile" << profile;
        handlePipelineStarted(sink);
        return true;
    }

    qCWarning(log_gstreamer_backend) << "No relaxed caps profile produced a working pipeline";
    // Stop retrying; the camera manager's frame-timeout watchdog takes over.
    m_noFrameHealthTicks = 0;
    m_capsFallbackExhausted = true;
    return false;
#else
    return false;
#endif
}

// Start the current device on the given sink, walking the caps profiles from
// firstProfile upwards. Shared by the sink ladder below.
bool GStreamerBackendHandler::restartPipelineWithSink(const QString& sink, int firstProfile)
{
#ifdef HAVE_GSTREAMER
    if (m_isDestructing || sink.isEmpty()) {
        return false;
    }

    m_pipelineRunning = false;
    m_healthCheckTimer->stop();

    const QSize displaySize = m_frameRenderingFallback ? QSize()
        : (m_pipelineDisplaySize.isValid() ? m_pipelineDisplaySize : getDisplaySizeForPipeline());

    for (int profile = qMax(0, firstProfile); profile <= 3; ++profile) {
        cleanupGStreamer();

        QString createErr;
        m_pipeline = Openterface::GStreamer::PipelineFactory::createPipeline(
            m_currentDevicePath, m_currentResolution, m_currentFramerate, sink, createErr, displaySize, profile);
        if (!m_pipeline) {
            qCWarning(log_gstreamer_backend) << "Sink" << sink << "caps profile" << profile
                                             << "could not create a pipeline:" << createErr;
            continue;
        }
        m_selectedSink = sink;
        m_selectedCapsProfile = profile;
        m_bus = gst_element_get_bus(m_pipeline);

        QString err;
        if (!m_inProcessRunner->start(m_pipeline, 5000, &err)) {
            qCWarning(log_gstreamer_backend) << "Sink" << sink << "caps profile" << profile
                                             << "failed to start:" << err;
            Openterface::GStreamer::GstHelpers::parseAndLogGstErrorMessage(m_bus, "NEXT_SINK");
            cleanupGStreamer();
            continue;
        }

        qCInfo(log_gstreamer_backend) << "Pipeline restarted with sink" << sink
                                      << "caps profile" << profile;
        handlePipelineStarted(sink);
        return true;
    }
#else
    Q_UNUSED(sink);
    Q_UNUSED(firstProfile);
#endif
    return false;
}

// A display sink that never prerolled can be blocked inside its own render call
// with the queue downstream of it full. Setting the pipeline to NULL cannot
// interrupt that, so the V4L2 node stays streaming and the *next* pipeline (even
// one with fakesink) is doomed to the same fate. Give the node a moment to come
// back before the next pipeline opens it.
static bool waitForV4l2NodeRelease(int timeoutMs)
{
#ifdef Q_OS_LINUX
    const qint64 deadline = QDateTime::currentMSecsSinceEpoch() + timeoutMs;
    while (QDateTime::currentMSecsSinceEpoch() <= deadline) {
        bool busy = false;
        QDir fdDir(QStringLiteral("/proc/self/fd"));
        const QStringList entries = fdDir.entryList(QDir::Files | QDir::System);
        for (const QString& entry : entries) {
            const QString target = QFile::symLinkTarget(fdDir.filePath(entry));
            if (target.contains(QStringLiteral("/dev/video"))) {
                busy = true;
                break;
            }
        }
        if (!busy) {
            return true;
        }
        QThread::msleep(100);
    }
    qCWarning(log_gstreamer_backend) << "V4L2 node still open" << timeoutMs << "ms after the pipeline was stopped";
    return false;
#else
    Q_UNUSED(timeoutMs);
    return true;
#endif
}

bool GStreamerBackendHandler::prerollStalled() const
{
#ifdef HAVE_GSTREAMER
    if (!m_pipeline) {
        return false;
    }
    GstState state = GST_STATE_VOID_PENDING;
    GstState pending = GST_STATE_VOID_PENDING;
    // A zero timeout only reads the current state; it never blocks the caller.
    const GstStateChangeReturn ret = gst_element_get_state(m_pipeline, &state, &pending, 0);
    if (ret != GST_STATE_CHANGE_ASYNC) {
        return false;
    }
    // ASYNC towards PAUSED is preroll, and preroll is exactly where a stalled
    // source sits forever. ASYNC towards PLAYING is normal for a live pipeline.
    return state <= GST_STATE_PAUSED && pending == GST_STATE_PAUSED;
#else
    return false;
#endif
}

bool GStreamerBackendHandler::prefersFrameRendering() const
{
    return m_preferFrameRendering || m_frameRenderingFallback
           || platformRequiresFrameRenderingFallback();
}

bool GStreamerBackendHandler::switchToFrameRendering(const QString& reason)
{
#ifdef HAVE_GSTREAMER
    if (m_isDestructing || !m_videoPane || m_frameRenderingFallback) {
        return false;
    }

    qCWarning(log_gstreamer_backend) << "Switching to QImage frame rendering:" << reason;

    m_frameRenderingFallback = true;
    m_capsFallbackExhausted = false;
    m_noFrameHealthTicks = 0;
    m_asyncStateTicks = 0;

    // Replaces the native overlay widget with the QGraphicsPixmapItem path the
    // FFmpeg backend already uses.
    if (!m_videoPane->isDirectFFmpegModeEnabled() || m_videoPane->isDirectGStreamerModeEnabled()) {
        m_videoPane->enableDirectFFmpegMode(true);
    }

    // Take the failing pipeline down completely first: its sink may be stuck and
    // still holding the device, which would starve the fakesink pipeline too.
    stopGStreamerPipeline();
    waitForV4l2NodeRelease(1500);

    return restartPipelineWithSink(QStringLiteral("fakesink"), 0);
#else
    Q_UNUSED(reason);
    return false;
#endif
}

bool GStreamerBackendHandler::retryWithNextSink()
{
#ifdef HAVE_GSTREAMER
    if (m_isDestructing || !m_pipeline || !m_inProcessRunner) {
        return false;
    }

    // A sink that instantiates and reaches PLAYING still may not render: on an X
    // server without the XVideo extension xvimagesink stops after the first frame
    // and nothing downstream sees a buffer again. Relaxing the caps cannot fix
    // that, so walk the candidate list instead and, once no display sink is left,
    // paint the decoded frames through VideoPane (the path FFmpeg already uses).
    const QStringList candidates = m_frameRenderingFallback
        ? QStringList{QStringLiteral("fakesink")}
        : Openterface::GStreamer::SinkSelector::candidateSinks(QGuiApplication::platformName());

    int next = 0;
    const int currentIdx = candidates.indexOf(m_selectedSink);
    if (currentIdx >= 0) {
        next = currentIdx + 1;
    }

    for (; next < candidates.size(); ++next) {
        const QString sink = candidates.at(next);
        if (sink == m_selectedSink) {
            continue;
        }
        qCWarning(log_gstreamer_backend) << "Sink" << m_selectedSink
                                         << "produced no frames; trying sink" << sink << "instead";
        m_capsFallbackExhausted = false;
        m_noFrameHealthTicks = 0;
        // Free the node before the next pipeline opens it: a sink blocked in its
        // render call keeps the source streaming and would starve the new one.
        stopGStreamerPipeline();
        waitForV4l2NodeRelease(1500);
        if (restartPipelineWithSink(sink, 0)) {
            return true;
        }
    }

    if (switchToFrameRendering(QStringLiteral("no display sink produced frames"))) {
        return true;
    }

    // Nothing worked. Stop retrying; the camera manager's frame-timeout watchdog
    // (and the switch rollback) takes over.
    qCWarning(log_gstreamer_backend) << "No remaining sink produced frames";
    m_capsFallbackExhausted = true;
    return false;
#else
    return false;
#endif
}

void GStreamerBackendHandler::stopGStreamerPipeline()
{
    qCDebug(log_gstreamer_backend) << "Stopping GStreamer pipeline";
    
    stopFrameRenderingFallback();
    m_healthCheckTimer->stop();
    m_pipelineRunning = false;
    
#ifdef HAVE_GSTREAMER
    if (m_pipeline) {
        if (m_inProcessRunner) {
            m_inProcessRunner->stop(m_pipeline);
        } else {
            // Use helper to set NULL and wait for state transition to avoid unref'ing playing elements
            QString err;
            if (!Openterface::GStreamer::GstHelpers::setPipelineStateWithTimeout(m_pipeline, GST_STATE_NULL, 2000, &err)) {
                qCWarning(log_gstreamer_backend) << "stopGStreamerPipeline: failed to set pipeline to NULL:" << err;
                // Try a direct set as a last resort
                gst_element_set_state(m_pipeline, GST_STATE_NULL);
            }
        }
        // Also clear cached overlay sink before unref'ing pipeline - do this unconditionally
        if (m_currentOverlaySink) {
            if (GST_IS_VIDEO_OVERLAY(m_currentOverlaySink))
                gst_video_overlay_set_window_handle(GST_VIDEO_OVERLAY(m_currentOverlaySink), 0);
            if (GST_IS_OBJECT(m_currentOverlaySink)) gst_object_unref(m_currentOverlaySink);
            m_currentOverlaySink = nullptr;
            qCDebug(log_gstreamer_backend) << "Cleared cached overlay sink";
        }
        // Detach any frame probe we may have installed
        detachFrameProbe();
        detachJpegResyncGuard();
        qCDebug(log_gstreamer_backend) << "GStreamer pipeline stopped";
    }
#else
    // If handler uses its own m_gstProcess keep the behaviour; otherwise use external runner
    if (m_gstProcess && m_gstProcess->state() == QProcess::Running) {
        m_gstProcess->terminate();
        if (!m_gstProcess->waitForFinished(3000)) {
            m_gstProcess->kill();
            qCDebug(log_gstreamer_backend) << "GStreamer process forcefully killed";
        } else {
            qCDebug(log_gstreamer_backend) << "GStreamer process terminated gracefully";
        }
    } else if (m_externalRunner && m_externalRunner->isRunning()) {
        m_externalRunner->stop();
    }
#endif
}

void GStreamerBackendHandler::onExternalRunnerStarted()
{
    qCDebug(log_gstreamer_backend) << "External GStreamer process started";
    m_pipelineRunning = true;
    m_healthCheckTimer->start(1000);
    // For external runner we can't attach pad probes (no in-process pipeline). Reset buffers counter for logging.
    m_frameCount.store(0, std::memory_order_relaxed);
    // Try to set up overlay when an external runner starts
    qCDebug(log_gstreamer_backend) << "Attempting overlay setup after external GStreamer runner started (sink:" << m_selectedSink << ")";
    setupVideoOverlayForCurrentPipeline();
}

void GStreamerBackendHandler::onExternalRunnerFailed(const QString& error)
{
    qCCritical(log_gstreamer_backend) << "External GStreamer runner failed:" << error;
    emit backendWarning(QString("External GStreamer failed: %1").arg(error));
    m_pipelineRunning = false;
}

void GStreamerBackendHandler::onExternalRunnerFinished(int exitCode, QProcess::ExitStatus status)
{
    Q_UNUSED(status)
    qCWarning(log_gstreamer_backend) << "External GStreamer process finished with code:" << exitCode;
    m_pipelineRunning = false;
    emit backendWarning("External GStreamer process stopped unexpectedly");
}

void GStreamerBackendHandler::onDeviceUnplugged(const DeviceInfo& device)
{
    qCInfo(log_gstreamer_backend) << "GStreamerBackendHandler: Device unplugged event received";
    qCInfo(log_gstreamer_backend) << "  Port Chain:" << device.portChain;
    qCInfo(log_gstreamer_backend) << "  Current device port chain:" << m_currentDevicePortChain;
    qCInfo(log_gstreamer_backend) << "  Current device path:" << m_currentDevicePath;
    qCInfo(log_gstreamer_backend) << "  Pipeline running:" << m_pipelineRunning;
    
    // Match by port chain like the serial port manager and FFmpeg backend do
    // This ensures we only stop the camera if the unplugged device is our current camera
    if (!m_currentDevicePortChain.isEmpty() && 
        m_currentDevicePortChain == device.portChain) {
        qCInfo(log_gstreamer_backend) << "  → Our current camera device was unplugged, stopping GStreamer pipeline";
        
        // Stop the pipeline immediately to avoid segfault from accessing destroyed hardware
        if (m_pipelineRunning) {
            QTimer::singleShot(0, this, [this]() {
                qCDebug(log_gstreamer_backend) << "Stopping GStreamer pipeline due to device unplug";
                stopCamera();
                m_currentDevicePortChain.clear();
                m_currentDevicePath.clear();
                emit backendWarning("Camera device was unplugged");
            });
        }
    } else {
        qCDebug(log_gstreamer_backend) << "  → Unplugged device is not our current camera, ignoring";
    }
}

void GStreamerBackendHandler::onDevicePluggedIn(const DeviceInfo& device)
{
    qCDebug(log_gstreamer_backend) << "GStreamerBackendHandler: New device plugged in event received";
    qCDebug(log_gstreamer_backend) << "  Port Chain:" << device.portChain;
    qCDebug(log_gstreamer_backend) << "  Has Camera:" << device.hasCameraDevice();
    // Note: We don't auto-restart the camera here - let the UI handle reconnection
}

void GStreamerBackendHandler::setVideoOutput(QWidget* widget)
{
    // Uninstall event filter from any previous widget
    uninstallVideoWidgetEventFilter();

    m_videoWidget = widget;
    m_graphicsVideoItem = nullptr;  // Clear graphics video item if widget is set

    if (!widget) return;

    qCDebug(log_gstreamer_backend) << "Configuring video widget for GStreamer overlay";

    // Essential widget attributes for video overlay
    widget->setAttribute(Qt::WA_NativeWindow, true);
    widget->setAttribute(Qt::WA_PaintOnScreen, true);
    widget->setAttribute(Qt::WA_NoSystemBackground, true);
    widget->setAttribute(Qt::WA_OpaquePaintEvent, true);

    // Set black background to avoid flicker
    widget->setStyleSheet("background-color: black;");

    // Ensure widget is visible (required for winId generation)
    if (!widget->isVisible()) {
        widget->show();
        qCDebug(log_gstreamer_backend) << "Made video widget visible for overlay setup";
    }

    // Force native window creation if needed
    if (widget->winId() == 0) {
        widget->createWinId();
        qCDebug(log_gstreamer_backend) << "Forced native window creation for video widget";
    }

    // Install event filter to track lifecycle events (show/winId/resize)
    installVideoWidgetEventFilter();

    // If pipeline exists, attempt overlay setup now
    if (m_pipeline) {
    setupVideoOverlayForCurrentPipeline();
    if (m_overlaySetupPending) completePendingOverlaySetup();
    }
}

void GStreamerBackendHandler::setVideoOutput(QGraphicsVideoItem* videoItem)
{
    // Uninstall event filter from previous graphics view
    if (m_graphicsVideoItem && m_graphicsVideoItem->scene()) {
        QList<QGraphicsView*> prevViews = m_graphicsVideoItem->scene()->views();
        if (!prevViews.isEmpty()) uninstallGraphicsViewEventFilter(prevViews.first());
    }

    m_graphicsVideoItem = videoItem;
    m_videoWidget = nullptr;
    m_videoPane = nullptr;

    if (!videoItem) return;

    qCDebug(log_gstreamer_backend) << "Configuring QGraphicsVideoItem as video output";

    // Install event filter on the first host view (if any)
    if (videoItem && videoItem->scene()) {
        QList<QGraphicsView*> views = videoItem->scene()->views();
        if (!views.isEmpty()) installGraphicsViewEventFilter(views.first());
    }

    // Trigger overlay setup if needed
    if (m_pipeline) setupVideoOverlayForCurrentPipeline();
}

bool GStreamerBackendHandler::embedVideoInWidget(QWidget* widget)
{
    return Openterface::GStreamer::VideoOverlayManager::embedVideoInWidget(m_pipeline, widget);
}

bool GStreamerBackendHandler::embedVideoInGraphicsView(QGraphicsView* view)
{
    return Openterface::GStreamer::VideoOverlayManager::embedVideoInGraphicsView(m_pipeline, view);
}

bool GStreamerBackendHandler::embedVideoInVideoPane(VideoPane* videoPane)
{
    return Openterface::GStreamer::VideoOverlayManager::embedVideoInVideoPane(m_pipeline, videoPane);
}

void GStreamerBackendHandler::setVideoOutput(VideoPane* videoPane)
{
    // Uninstall event filter from previous VideoPane overlay
    if (m_videoPane && m_videoPane->getOverlayWidget()) {
        QWidget* prevOv = m_videoPane->getOverlayWidget();
        prevOv->removeEventFilter(this);
        m_watchedObjects.remove(prevOv);
        if (QWidget* top = prevOv->window()) {
            if (top != prevOv) {
                top->removeEventFilter(this);
                m_watchedObjects.remove(top);
            }
        }
        qCDebug(log_gstreamer_backend) << "Removed event filter from previous VideoPane overlay widget (" << prevOv << ")";
    }

    m_videoPane = videoPane;
    m_videoWidget = nullptr;
    m_graphicsVideoItem = nullptr;

    if (!videoPane) return;

    if (platformRequiresFrameRenderingFallback()) {
        qCInfo(log_gstreamer_backend) << "Native video overlay unavailable on platform"
                                      << QGuiApplication::platformName()
                                      << "- delivering GStreamer frames through VideoPane QImage rendering";
        m_frameRenderingFallback = true;
        m_overlaySetupPending = false;
        // enableDirectFFmpegMode() tears down the GStreamer overlay widget and
        // activates the QGraphicsPixmapItem path shared with the FFmpeg backend.
        videoPane->enableDirectFFmpegMode(true);
        if (m_pipelineRunning) startFrameRenderingFallback();
        return;
    }

    qCDebug(log_gstreamer_backend) << "Configuring VideoPane as video output";
    // If the VideoPane exposes an overlay widget, install event filter
    if (QWidget* ov = videoPane->getOverlayWidget()) {
        ov->installEventFilter(this);
        m_watchedObjects.insert(ov);
        if (QWidget* top = ov->window()) {
            if (top != ov) {
                top->installEventFilter(this);
                m_watchedObjects.insert(top);
            }
        }
        if (!ov->isVisible()) ov->show();
        if (ov->winId() == 0) ov->createWinId();
        qCDebug(log_gstreamer_backend) << "Installed event filter on VideoPane overlay widget (" << ov << ") and top-level";
    }

    if (m_pipeline) setupVideoOverlayForCurrentPipeline();
}

void GStreamerBackendHandler::completePendingOverlaySetup()
{
    if (m_frameRenderingFallback) {
        m_overlaySetupPending = false;
        return;
    }

    qCDebug(log_gstreamer_backend) << "Completing pending overlay setup (pendingFlag=" << m_overlaySetupPending << ")";
    bool ok = Openterface::GStreamer::VideoOverlayManager::completePendingOverlaySetup(m_pipeline,
                                                                              m_videoWidget,
                                                                              m_graphicsVideoItem,
                                                                              m_videoPane,
                                                                              m_overlaySetupPending);
    qCDebug(log_gstreamer_backend) << "completePendingOverlaySetup result:" << ok << "pendingFlag now=" << m_overlaySetupPending;

#ifdef HAVE_GSTREAMER
    if (!ok && !m_frameRenderingFallback) {
        // The pipeline has no overlay-capable sink at all, so retrying will
        // never succeed. Switch to QImage rendering.
        GstElement* overlaySink = findOverlaySinkInPipeline();
        if (!overlaySink) {
            enableFrameRenderingFallback(QStringLiteral("pipeline has no GstVideoOverlay-capable sink"));
        } else {
            gst_object_unref(overlaySink);
        }
    }
#endif
}

void GStreamerBackendHandler::enableFrameRenderingFallback(const QString& reason)
{
    if (m_isDestructing || !m_videoPane) {
        return;
    }

    if (!m_frameRenderingFallback) {
        qCInfo(log_gstreamer_backend) << "GStreamer switching to QImage frame rendering:" << reason;
        m_frameRenderingFallback = true;
    }
    m_overlaySetupPending = false;

#ifdef HAVE_GSTREAMER
    // Detach any sink that was already pointed at the native overlay window,
    // otherwise it keeps drawing into a widget that is about to be destroyed.
    if (m_currentOverlaySink) {
        if (GST_IS_VIDEO_OVERLAY(m_currentOverlaySink)) {
            gst_video_overlay_set_window_handle(GST_VIDEO_OVERLAY(m_currentOverlaySink), 0);
        }
        gst_object_unref(m_currentOverlaySink);
        m_currentOverlaySink = nullptr;
    }
#endif

    // Replaces the native overlay widget with the QGraphicsPixmapItem path that
    // the FFmpeg backend already uses.
    if (!m_videoPane->isDirectFFmpegModeEnabled() || m_videoPane->isDirectGStreamerModeEnabled()) {
        m_videoPane->enableDirectFFmpegMode(true);
    }

    if (m_pipelineRunning) {
        startFrameRenderingFallback();
    }
}

void GStreamerBackendHandler::startFrameRenderingFallback()
{
#ifdef HAVE_GSTREAMER
    if (!m_frameRenderingFallback || !m_pipelineRunning || !m_videoPane || m_isDestructing) {
        return;
    }

    if (!m_captureAppSink && !createCaptureAppSink()) {
        qCWarning(log_gstreamer_backend) << "Frame rendering fallback unavailable: capture appsink creation failed";
        return;
    }

    if (!m_framePullTimer) {
        m_framePullTimer = new QTimer(this);
        m_framePullTimer->setTimerType(Qt::PreciseTimer);
        connect(m_framePullTimer, &QTimer::timeout, this, &GStreamerBackendHandler::pullFrameForDisplay);
    }

    if (!m_framePullTimer->isActive()) {
        const int fps = m_currentFramerate > 0 ? qBound(5, m_currentFramerate, 60) : 30;
        const int intervalMs = qMax(10, 1000 / fps);
        m_framePullTimer->start(intervalMs);
        qCInfo(log_gstreamer_backend) << "Started GStreamer QImage frame pull timer:" << fps
                                      << "fps (interval" << intervalMs << "ms)";
    }
#endif
}

void GStreamerBackendHandler::stopFrameRenderingFallback()
{
    if (m_framePullTimer && m_framePullTimer->isActive()) {
        m_framePullTimer->stop();
        qCDebug(log_gstreamer_backend) << "Stopped GStreamer QImage frame pull timer";
    }
}

void GStreamerBackendHandler::pullFrameForDisplay()
{
#ifdef HAVE_GSTREAMER
    if (!m_frameRenderingFallback || !m_pipelineRunning || !m_captureAppSink
        || !m_videoPane || m_isDestructing) {
        return;
    }

    // Non-blocking pull: the timer drives presentation, so a missing frame just
    // skips this tick instead of stalling the GUI thread.
    GstSample* sample = gst_app_sink_try_pull_sample(GST_APP_SINK(m_captureAppSink), 0);
    if (!sample) {
        return;
    }

    const QImage image = gstSampleToQImage(sample);
    gst_sample_unref(sample);
    if (image.isNull()) {
        return;
    }

    m_videoPane->updateVideoFrameFromImage(image);
    emit frameReceived();
#endif
}

bool GStreamerBackendHandler::setupVideoOverlay(GstElement* videoSink, WId windowId)
{
    return Openterface::GStreamer::VideoOverlayManager::setupVideoOverlay(static_cast<void*>(videoSink), windowId, m_currentResolution);
}

void GStreamerBackendHandler::setupVideoOverlayForCurrentPipeline()
{
    if (m_frameRenderingFallback) {
        m_overlaySetupPending = false;
        return;
    }

    if (!m_pipeline) {
        qCDebug(log_gstreamer_backend) << "No pipeline available for overlay setup";
        return;
    }

    WId windowId = getVideoWidgetWindowId();
    if (windowId != 0) {
        // Choose the target widget to pass into the overlay setup - prefer VideoPane overlay widget when available
        QWidget* targetWidget = nullptr;
        // Be defensive: check if m_videoPane still exists and is valid before accessing it
        if (m_videoPane) {
            QWidget* ov = m_videoPane->getOverlayWidget();
            if (ov) targetWidget = ov;
        }
        if (!targetWidget && m_videoWidget) {
            targetWidget = m_videoWidget;
        }

        qCDebug(log_gstreamer_backend) << "Attempting overlay setup for pipeline with windowId:" << windowId << "targetWidget:" << targetWidget << "graphicsItem:" << m_graphicsVideoItem;
        bool ok = Openterface::GStreamer::VideoOverlayManager::setupVideoOverlayForPipeline(m_pipeline, windowId, m_currentResolution, targetWidget, m_graphicsVideoItem);
        if (ok) {
            m_overlaySetupPending = false;
            qCDebug(log_gstreamer_backend) << "Overlay setup completed for current pipeline";
            // Cache the overlay sink for future render rectangle updates
            GstElement* overlay = findOverlaySinkInPipeline();
            if (overlay) {
                // Replace previous cached overlay sink if any
                if (m_currentOverlaySink && m_currentOverlaySink != overlay) {
                    if (GST_IS_VIDEO_OVERLAY(m_currentOverlaySink)) {
                        gst_video_overlay_set_window_handle(GST_VIDEO_OVERLAY(m_currentOverlaySink), 0);
                    }
                    if (GST_IS_OBJECT(m_currentOverlaySink)) gst_object_unref(m_currentOverlaySink);
                }
                m_currentOverlaySink = overlay;
                const GstElementFactory* f = gst_element_get_factory(overlay);
                const gchar* name = f ? gst_plugin_feature_get_name(GST_PLUGIN_FEATURE(f)) : "unknown";
                qCDebug(log_gstreamer_backend) << "Cached overlay sink for pipeline:" << (name ? name : "unknown");
            }
        } else {
            m_overlaySetupPending = true;
            qCWarning(log_gstreamer_backend) << "Failed to setup overlay for current pipeline - marking overlay as pending for retry";
            // Add sink type diagnostics for failed overlay
#ifdef HAVE_GSTREAMER
            GstElement* videoSink = gst_bin_get_by_name(GST_BIN(m_pipeline), "videosink");
            if (!videoSink) videoSink = gst_bin_get_by_interface(GST_BIN(m_pipeline), GST_TYPE_VIDEO_OVERLAY);
            if (videoSink) {
                const GstElementFactory* factory = gst_element_get_factory(videoSink);
                const gchar* sinkName = factory ? gst_plugin_feature_get_name(GST_PLUGIN_FEATURE(factory)) : "unknown";
                qCDebug(log_gstreamer_backend) << "Overlay failed for sink:" << (sinkName ? sinkName : "unknown");
                gst_object_unref(videoSink);
            }
#endif
            // A valid window handle was available but the sink could not embed
            // (no GstVideoOverlay support or an X11 error). Rendering frames as
            // QImages keeps the video visible instead of leaving a black pane.
            enableFrameRenderingFallback(QStringLiteral("native video overlay setup failed"));
        }
    } else {
        qCWarning(log_gstreamer_backend) << "No valid window ID available for overlay setup";
        m_overlaySetupPending = true; // Retry later
    }
}

GstElement* GStreamerBackendHandler::findOverlaySinkInPipeline() const
{
    if (!m_pipeline) return nullptr;

    GstElement* videoSink = gst_bin_get_by_name(GST_BIN(m_pipeline), "videosink");
    GstElement* overlaySink = nullptr;

    if (videoSink) {
        if (GST_IS_VIDEO_OVERLAY(videoSink)) {
            // videoSink itself supports overlay - return it directly
            // The caller takes ownership of the reference from gst_bin_get_by_name
            return videoSink;
        } else if (GST_IS_BIN(videoSink)) {
            // videoSink is a bin (like autovideosink), iterate to find overlay-capable child
            GstIterator* iter = gst_bin_iterate_sinks(GST_BIN(videoSink));
            GValue item = G_VALUE_INIT;
            while (gst_iterator_next(iter, &item) == GST_ITERATOR_OK) {
                GstElement* childSink = GST_ELEMENT(g_value_get_object(&item));
                if (childSink && GST_IS_VIDEO_OVERLAY(childSink)) {
                    overlaySink = childSink;
                    gst_object_ref(overlaySink);
                    g_value_unset(&item);
                    break;
                }
                g_value_unset(&item);
            }
            gst_iterator_free(iter);
        }
        gst_object_unref(videoSink);
    }

    // Fallback: search entire pipeline for any overlay-capable element
    if (!overlaySink) {
        overlaySink = gst_bin_get_by_interface(GST_BIN(m_pipeline), GST_TYPE_VIDEO_OVERLAY);
    }

    return overlaySink;
}

void GStreamerBackendHandler::refreshVideoOverlay()
{
    qCDebug(log_gstreamer_backend) << "Refreshing video overlay";
    setupVideoOverlayForCurrentPipeline();
    if (m_overlaySetupPending) completePendingOverlaySetup();
}

// Event filter helpers and lifecycle handling
void GStreamerBackendHandler::installVideoWidgetEventFilter()
{
    if (m_videoWidget) {
        // Install on the widget itself
        m_videoWidget->removeEventFilter(this);
        m_videoWidget->installEventFilter(this);
        m_watchedObjects.insert(m_videoWidget);
        // Also install on the top-level window, so we catch WinId changes associated with
        // the native window of the top-level (when the video widget is a child)
    if (QWidget* top = m_videoWidget->window()) {
            if (top != m_videoWidget) {
                top->removeEventFilter(this);
                top->installEventFilter(this);
                m_watchedObjects.insert(top);
                qCDebug(log_gstreamer_backend) << "Installed event filter on video widget top-level (" << top << ")";
            }
            qCDebug(log_gstreamer_backend) << "Installed event filter on video widget (" << m_videoWidget << ") class:" << m_videoWidget->metaObject()->className() << "winId:" << m_videoWidget->winId();
        }
    }
}

void GStreamerBackendHandler::uninstallVideoWidgetEventFilter()
{
    if (m_videoWidget) {
        // Remove from the widget itself
        m_videoWidget->removeEventFilter(this);
        m_watchedObjects.remove(m_videoWidget);
        // Also remove from the top-level window if present
        if (QWidget* top = m_videoWidget->window()) {
            if (top != m_videoWidget) {
                top->removeEventFilter(this);
                m_watchedObjects.remove(top);
            }
            qCDebug(log_gstreamer_backend) << "Removed event filter from video widget top-level (" << top << ")";
        }
        qCDebug(log_gstreamer_backend) << "Removed event filter from video widget (" << m_videoWidget << ")";
    }
}

void GStreamerBackendHandler::installGraphicsViewEventFilter(QGraphicsView* view)
{
    if (view) {
        view->removeEventFilter(this);
        view->installEventFilter(this);
        m_watchedObjects.insert(view);
        // Also install on top-level window to catch winId related events
        if (QWidget* top = view->window()) {
            if (top != view) {
                top->removeEventFilter(this);
                top->installEventFilter(this);
                m_watchedObjects.insert(top);
            }
        }
        qCDebug(log_gstreamer_backend) << "Installed event filter on graphics view (" << view << ") and top-level";
    }
}

void GStreamerBackendHandler::uninstallGraphicsViewEventFilter(QGraphicsView* view)
{
    if (view) {
        view->removeEventFilter(this);
        m_watchedObjects.remove(view);
        if (QWidget* top = view->window()) {
            if (top != view) {
                top->removeEventFilter(this);
                m_watchedObjects.remove(top);
            }
        }
        qCDebug(log_gstreamer_backend) << "Removed event filter from graphics view (" << view << ")";
    }
}

bool GStreamerBackendHandler::eventFilter(QObject *watched, QEvent *event)
{
    // CRITICAL: If handler is destructing OR application is shutting down, exit early
    // This prevents crashes and unnecessary operations during shutdown sequence
    if (m_isDestructing || g_applicationShuttingDown.loadAcquire() == 1) {
        return QObject::eventFilter(watched, event);
    }

    // Video widget events
    if (m_videoWidget && (watched == m_videoWidget || watched == m_videoWidget->window())) {
        switch (event->type()) {
            case QEvent::Show:
            case QEvent::WinIdChange:
            case QEvent::ShowToParent:
            {
                QWidget* target = m_videoWidget;
                WId wid = target ? target->winId() : 0;
                qCDebug(log_gstreamer_backend) << "Overlay trigger (video widget): target=" << target << "watched=" << watched << "event=" << qEventTypeName(event->type()) << "winId=" << wid;
                setupVideoOverlayForCurrentPipeline();
                if (m_overlaySetupPending) completePendingOverlaySetup();
                break;
            }
            case QEvent::Resize:
            {
                QResizeEvent* re = static_cast<QResizeEvent*>(event);
                if (re) {
                    QSize newSize = re->size();
                    qCDebug(log_gstreamer_backend) << "Video widget resize event: new size=" << newSize;

                    // Rebuild pipeline if the widget grew or shrank significantly compared
                    // to the size used at pipeline creation. Coalesce rapid resize events
                    // using a single timer so the pipeline is rebuilt only once after resize
                    // activity settles.
                    if (m_videoPane && m_videoPane->isDirectGStreamerModeEnabled() && m_pipelineRunning && !m_pipelineDisplaySize.isEmpty() &&
                        overlayPipelineSizeChangeRequiresRebuild(newSize)) {
                        qCDebug(log_gstreamer_backend) << "Video widget resize changed from" << m_pipelineDisplaySize << "to" << newSize << "- scheduling pipeline rebuild";
                        scheduleOverlayPipelineRebuild(500);
                        return true;
                    }

                    // One-shot rebuild after initial layout settles: if the pipeline was created
                    // with a size that doesn't match the actual widget now, rebuild once with the
                    // final size.
                    if (m_videoPane && m_videoPane->isDirectGStreamerModeEnabled() && m_pipelineRunning && !m_pipelineDisplaySize.isEmpty() &&
                        !m_postLayoutRebuildScheduled) {
                        m_postLayoutRebuildScheduled = true;
                        scheduleOverlayPipelineRebuild(1500);
                    }

                    updateVideoRenderRectangle(newSize);
                }
                break;
            }
            case QEvent::Destroy:
                qCDebug(log_gstreamer_backend) << "Video widget destroyed - removing event filters: target=" << m_videoWidget << "watched=" << watched;
                uninstallVideoWidgetEventFilter();
                break;
            default:
                break;
        }
    }

    // Graphics view events
    // If event is on the graphics view or its top-level window
    QGraphicsView* viewPtr = nullptr;
    if (m_graphicsVideoItem && m_graphicsVideoItem->scene()) {
        QList<QGraphicsView*> views = m_graphicsVideoItem->scene()->views();
        if (!views.isEmpty()) viewPtr = views.first();
    }
    if ((viewPtr && (watched == viewPtr || watched == viewPtr->window())) || qobject_cast<QGraphicsView*>(watched)) {
        QGraphicsView* view = qobject_cast<QGraphicsView*>(watched);
        if (!view) view = viewPtr;
        switch (event->type()) {
            case QEvent::Show:
            case QEvent::WinIdChange:
                qCDebug(log_gstreamer_backend) << "Overlay trigger (graphics view): targetView=" << view << "watched=" << watched << "event=" << qEventTypeName(event->type()) << "winId=" << (view ? view->winId() : 0);
                setupVideoOverlayForCurrentPipeline();
                if (m_overlaySetupPending) completePendingOverlaySetup();
                break;
            case QEvent::Resize:
            {
                QResizeEvent* re = static_cast<QResizeEvent*>(event);
                if (re) {
                    qCDebug(log_gstreamer_backend) << "Graphics view resize event: new size=" << re->size();
                    updateVideoRenderRectangle(re->size());
                }
                break;
            }
            case QEvent::Destroy:
                qCDebug(log_gstreamer_backend) << "Graphics view destroyed - removing event filters, view=" << view << "watched=" << watched;
                uninstallGraphicsViewEventFilter(view);
                break;
            default:
                break;
        }
    }

    // VideoPane overlay widget events
    // Be defensive: m_videoPane or its overlay widget might be destroyed
    if (!m_videoPane) {
        // VideoPane already destroyed, nothing to do
        return QObject::eventFilter(watched, event);
    }
    
    QWidget* ovWidget = m_videoPane->getOverlayWidget();
    if (ovWidget && (watched == ovWidget || watched == ovWidget->window())) {
        switch (event->type()) {
            case QEvent::Show:
            case QEvent::WinIdChange:
            {
                WId wid = ovWidget ? ovWidget->winId() : 0;
                qCDebug(log_gstreamer_backend) << "Overlay trigger (VideoPane overlay widget): targetOverlay=" << ovWidget << "watched=" << watched << "event=" << qEventTypeName(event->type()) << "winId=" << wid;
                setupVideoOverlayForCurrentPipeline();
                break;
            }
            case QEvent::Resize:
            {
                QResizeEvent* re = static_cast<QResizeEvent*>(event);
                if (re && ovWidget) {
                    qCDebug(log_gstreamer_backend) << "VideoPane overlay resize event: new size=" << re->size();

                    // If the pipeline was created before the window finished layout,
                    // the display size used for pipeline creation may be smaller than
                    // the actual widget now. Rebuild when the overlay grows or shrinks
                    // significantly, but coalesce rapid changes into a single rebuild.
                    if (m_videoPane && m_videoPane->isDirectGStreamerModeEnabled() && m_pipelineRunning && !m_pipelineDisplaySize.isEmpty()) {
                        QSize newSize = re->size();
                        if (overlayPipelineSizeChangeRequiresRebuild(newSize)) {
                            qCDebug(log_gstreamer_backend) << "Overlay resize changed from pipeline display size" << m_pipelineDisplaySize << "to" << newSize << "- scheduling pipeline rebuild";
                            scheduleOverlayPipelineRebuild(500);
                            return true;
                        }

                        if (!m_postLayoutRebuildScheduled) {
                            m_postLayoutRebuildScheduled = true;
                            scheduleOverlayPipelineRebuild(1500);
                        }
                    }

                    updateVideoRenderRectangle(re->size());
                }
                break;
            }
            case QEvent::Move:
            {
                QMoveEvent* me = static_cast<QMoveEvent*>(event);
                if (me && ovWidget) {
                    qCDebug(log_gstreamer_backend) << "VideoPane overlay move event: new pos=" << me->pos();
                    updateVideoRenderRectangle(ovWidget->size());
                }
                break;
            }
            case QEvent::Destroy:
            {
                qCDebug(log_gstreamer_backend) << "VideoPane overlay widget destroyed - removing event filters, overlay=" << ovWidget << "watched=" << watched;
                // Do NOT try to access m_videoPane again after widget is destroyed
                // Just remove the filter from the watched object directly
                if (watched && watched == ovWidget) {
                    watched->removeEventFilter(this);
                } else if (watched && ovWidget) {
                    // Remove from window if watched is the window
                    if (watched == ovWidget->window()) {
                        watched->removeEventFilter(this);
                    }
                }
                break;
            }
            default:
                break;
        }
    }

    return QObject::eventFilter(watched, event);
}

bool GStreamerBackendHandler::isValidWindowId(WId windowId) const
{
    if (windowId == 0) {
        qCWarning(log_gstreamer_backend) << "Window ID is 0 (invalid)";
        return false;
    }

#ifdef Q_OS_LINUX
    // Validate X11 window on Linux platforms
    Display* display = nullptr;
    
    // Try to get the X11 display from Qt
    if (QGuiApplication::platformName().contains("xcb")) {
        // For XCB platform, try to get X11 display
        // Note: QX11Info might not be available in all Qt builds
        try {
            display = XOpenDisplay(nullptr);
            if (!display) {
                qCWarning(log_gstreamer_backend) << "Could not open X11 display for window validation";
                return false;
            }
            
            // Check if the window exists
            XWindowAttributes attrs;
            int result = XGetWindowAttributes(display, static_cast<Window>(windowId), &attrs);
            
            if (result == 0) {
                qCWarning(log_gstreamer_backend) << "Window ID" << windowId << "is not a valid X11 window";
                if (display) XCloseDisplay(display);
                return false;
            }

            qCDebug(log_gstreamer_backend) << "Window ID" << windowId << "validated successfully (X11)";
            if (display) XCloseDisplay(display);
            return true;
            
        } catch (...) {
            qCWarning(log_gstreamer_backend) << "Exception during X11 window validation for window ID" << windowId;
            if (display) XCloseDisplay(display);
            return false;
        }
    } else {
        // For Wayland or other platforms, we can't validate X11 windows
        // Accept the window ID as valid since Qt provides it
        qCDebug(log_gstreamer_backend) << "Window ID" << windowId << "accepted on platform:" << QGuiApplication::platformName();
        return true;
    }
#else
    // On non-Linux platforms, assume the window ID is valid
    qCDebug(log_gstreamer_backend) << "Window ID validation skipped on non-Linux platform";
    return true;
#endif
}

void GStreamerBackendHandler::onPipelineMessage()
{
    // This would be connected to GStreamer bus signals in a full implementation
#ifdef HAVE_GSTREAMER
    // Handle GStreamer messages here
#endif
}

void GStreamerBackendHandler::checkPipelineHealth()
{
    if (!m_pipelineRunning) {
        return;
    }
    
#ifdef HAVE_GSTREAMER
    if (m_pipeline) {
        GstState state;
        GstState pending;
        // Wait up to 500ms for state change to complete
        GstStateChangeReturn ret = gst_element_get_state(m_pipeline, &state, &pending, 500 * GST_MSECOND);
        
        // Only report failure for actual failures, not async state changes
        if (ret == GST_STATE_CHANGE_FAILURE) {
            qCWarning(log_gstreamer_backend) << "GStreamer pipeline health check failed - state change failure";
            
            // Check for error messages on the bus (centralized helper)
            Openterface::GStreamer::GstHelpers::parseAndLogGstErrorMessage(m_bus, "HEALTH_CHECK");
            
            emit backendWarning("GStreamer pipeline has failed");
            m_pipelineRunning = false;
            m_healthCheckTimer->stop();
        } else if (ret == GST_STATE_CHANGE_SUCCESS && state != GST_STATE_PLAYING) {
            qCDebug(log_gstreamer_backend) << "GStreamer pipeline not in PLAYING state, current state:" << state << "pending:" << pending;
            // Don't emit warning immediately - pipeline might be transitioning
        } else if (ret == GST_STATE_CHANGE_ASYNC) {
            // Pipeline is still transitioning, this is normal - don't report as error
            qCDebug(log_gstreamer_backend) << "GStreamer pipeline state change in progress (ASYNC), current state:" << state;
            // ...but a transition that never completes is the symptom of source
            // caps no mode of the camera offers: the sink waits for a first
            // buffer forever, so the "no frames while PLAYING" ladder below never
            // runs. Relax the caps from here too, otherwise the only way out is
            // tearing the backend down.
            // A transition that never completes means the sink never prerolled:
            // it is waiting for a buffer the source cannot supply, or it cannot
            // render at all (xvimagesink into a foreign window that the FFmpeg
            // backend's QImage layer still covers answers exactly like this).
            // Relaxing the source caps cannot help there, so walk to the next
            // sink - and finally to QImage rendering - instead.
            //
            // The threshold is deliberately longer than the 4 s the camera
            // manager waits for its own recovery: on a backend switch that
            // recovery goes straight to QImage rendering, and racing it with a
            // second display sink only risks wedging the node twice.
            ++m_asyncStateTicks;
            if (m_asyncStateTicks >= 5 && !m_capsFallbackExhausted && retryWithNextSink()) {
                return;
            }
        } else if (ret == GST_STATE_CHANGE_SUCCESS && state == GST_STATE_PLAYING) {
            m_asyncStateTicks = 0;
            if (m_currentFramerate <= 0) {
                // The caller left the rate open; pick up what v4l2src settled on.
                updateNegotiatedModeFromPipeline();
            }
            qCDebug(log_gstreamer_backend) << "GStreamer pipeline health check: OK (PLAYING)";
            // Log realtime FPS measured via pad probe (frames counted since last health check tick)
            quint64 framesSinceLast = m_frameCount.exchange(0, std::memory_order_relaxed);
            qCDebug(log_gstreamer_backend) << "Realtime GStreamer FPS (last interval):" << framesSinceLast;
            emit fpsChanged(static_cast<double>(framesSinceLast));
            if (framesSinceLast > 0) {
                m_noFrameHealthTicks = 0;
                // Notify CameraManager that frames are flowing. GStreamer
                // renders via the X11 video overlay and never calls
                // VideoPane::updateVideoFrame(), so without this signal
                // the frame-timeout watchdog would falsely report
                // "no video signal".
                emit frameReceived();
            } else {
                ++m_noFrameHealthTicks;
                // A pipeline that stays PLAYING without producing buffers
                // usually means the source caps do not match any mode the
                // camera advertises. Relax them before the UI reports a lost
                // signal, then try the next sink: a sink that cannot render in
                // this session (xvimagesink without the XVideo extension) also
                // reports PLAYING while delivering nothing.
                if (m_noFrameHealthTicks >= 3 && !m_capsFallbackExhausted) {
                    if (m_selectedCapsProfile < 3 && retryWithRelaxedCaps()) {
                        return;
                    }
                    if (retryWithNextSink()) {
                        return;
                    }
                }
            }
        }
    }
#else
    if (m_gstProcess && m_gstProcess->state() != QProcess::Running) {
        qCWarning(log_gstreamer_backend) << "GStreamer process is not running";
        m_pipelineRunning = false;
        emit backendWarning("GStreamer process has stopped unexpectedly");
    }
#endif
}

// Enhanced methods based on working example from widgets_main.cpp
bool GStreamerBackendHandler::checkCameraAvailable(const QString& device)
{
    // Check if camera device file exists
    if (!QFile::exists(device)) {
        qCWarning(log_gstreamer_backend) << "Camera device file does not exist:" << device;
        return false;
    }
    
    // Try a basic device accessibility check first
    QFile deviceFile(device);
    if (!deviceFile.open(QIODevice::ReadOnly)) {
        qCWarning(log_gstreamer_backend) << "Camera device not accessible (permission denied?):" << device;
        qCWarning(log_gstreamer_backend) << "Error:" << deviceFile.errorString();
        return false;
    }
    // deviceFile.close();
    
    qCDebug(log_gstreamer_backend) << "Camera device is accessible:" << device;
    return true;
}

QSize GStreamerBackendHandler::getDisplaySizeForPipeline() const
{
    // Strategy: determine the preferred target size from the overlay widget,
    // then clamp it to the physical screen size for the screen that contains
    // that widget. This avoids creating a pipeline output larger than the
    // actual display and prevents X11 sinks from clipping or misrendering.

    QSize maxSize;
    QSize targetSize;
    QWidget* overlayWidget = nullptr;

    if (m_videoPane) {
        overlayWidget = m_videoPane->getOverlayWidget();
        if (overlayWidget && overlayWidget->width() > 0 && overlayWidget->height() > 0) {
            targetSize = overlayWidget->size();
            qCDebug(log_gstreamer_backend) << "[DISPLAYSIZE] overlay widget:" << targetSize;
        } else if (m_videoPane->width() > 0 && m_videoPane->height() > 0) {
            targetSize = m_videoPane->size();
            qCDebug(log_gstreamer_backend) << "[DISPLAYSIZE] VideoPane:" << targetSize;
        }
    }

    if (targetSize.isEmpty() && m_videoWidget && m_videoWidget->width() > 0 && m_videoWidget->height() > 0) {
        targetSize = m_videoWidget->size();
        qCDebug(log_gstreamer_backend) << "[DISPLAYSIZE] video widget:" << targetSize;
    }

    // Determine the physical screen bounds for the overlay widget, if available.
    qreal screenDpr = 1.0;
    QScreen* screen = nullptr;
    if (overlayWidget) {
        if (QWindow* windowHandle = overlayWidget->window() ? overlayWidget->window()->windowHandle() : nullptr) {
            screen = windowHandle->screen();
            if (screen) {
                QSize screenSize = screen->availableGeometry().size();
                screenDpr = screen->devicePixelRatio();
                maxSize = screenSize;
                qCDebug(log_gstreamer_backend) << "[DISPLAYSIZE] screen available geometry:" << screenSize
                                              << "devicePixelRatio:" << screenDpr;
                if (screenDpr > 1.0) {
                    QSize screenPhysical(qRound(screenSize.width() * screenDpr), qRound(screenSize.height() * screenDpr));
                    qCDebug(log_gstreamer_backend) << "[DISPLAYSIZE] screen physical geometry:" << screenPhysical;
                    if (!screenPhysical.isEmpty() && targetSize.width() > screenSize.width()) {
                        maxSize = screenPhysical;
                    }
                }
            }
        }
    }

    // Fallback to primary screen if the overlay widget does not have a screen yet.
    if (maxSize.isEmpty()) {
        if (QScreen* primary = QGuiApplication::primaryScreen()) {
            screen = primary;
            QSize screenSize = primary->availableGeometry().size();
            screenDpr = primary->devicePixelRatio();
            maxSize = screenSize;
            qCDebug(log_gstreamer_backend) << "[DISPLAYSIZE] primary screen available geometry:" << screenSize
                                          << "devicePixelRatio:" << screenDpr;
            if (screenDpr > 1.0) {
                QSize screenPhysical(qRound(screenSize.width() * screenDpr), qRound(screenSize.height() * screenDpr));
                qCDebug(log_gstreamer_backend) << "[DISPLAYSIZE] primary screen physical geometry:" << screenPhysical;
                if (!screenPhysical.isEmpty() && targetSize.width() > screenSize.width()) {
                    maxSize = screenPhysical;
                }
            }
        }
    }

    // If the overlay widget is partially off-screen, keep the full widget size for
    // pipeline output and rely on the render rectangle / X11 clipping to display the
    // visible portion. This avoids repeated pipeline rebuilds when the widget is
    // moved in and out of the visible screen region.
    if (overlayWidget && screen && !targetSize.isEmpty()) {
        QRect overlayGlobalRect(overlayWidget->mapToGlobal(QPoint(0, 0)), targetSize);
        QRect visibleRect = overlayGlobalRect.intersected(screen->availableGeometry());
        if (visibleRect.isValid() && visibleRect.size() != targetSize) {
            qCDebug(log_gstreamer_backend) << "[DISPLAYSIZE] overlay partially off-screen:" << overlayGlobalRect
                                           << "visible region:" << visibleRect
                                           << "keeping full widget size for pipeline output:" << targetSize;
        }
    }

#ifdef Q_OS_LINUX
    // Legacy fallback for environments where Qt screen geometry is unreliable.
    if (maxSize.isEmpty()) {
        Display* dpy = XOpenDisplay(nullptr);
        if (dpy) {
            int screen = DefaultScreen(dpy);
            int w = DisplayWidth(dpy, screen);
            int h = DisplayHeight(dpy, screen);
            XCloseDisplay(dpy);
            if (w > 0 && h > 0) {
                maxSize = QSize(w, h);
                qCDebug(log_gstreamer_backend) << "[DISPLAYSIZE] X screen max:" << maxSize;
            }
        }
    }
#endif

    // Clamp the target size to the available screen area to avoid pipeline output
    // larger than the display.
    if (!targetSize.isEmpty()) {
        if (!maxSize.isEmpty()) {
            QSize bounded = targetSize.boundedTo(maxSize);
            if (bounded != targetSize) {
                qCDebug(log_gstreamer_backend) << "[DISPLAYSIZE] overlay size" << targetSize
                                               << "exceeds screen size" << maxSize
                                               << "-> clamped to" << bounded;
            }
            targetSize = bounded;
        }
        return targetSize;
    }

    if (!maxSize.isEmpty()) {
        qCWarning(log_gstreamer_backend) << "[DISPLAYSIZE] No valid overlay/widget size available; falling back to screen size:" << maxSize;
    } else {
        qCWarning(log_gstreamer_backend) << "[DISPLAYSIZE] No valid overlay/widget size and no screen size available";
    }
    qCDebug(log_gstreamer_backend) << "[DISPLAYSIZE] No valid display size found, returning:" << maxSize;
    return maxSize;
}

void GStreamerBackendHandler::scheduleOverlayPipelineRebuild(int delayMs)
{
    if (!m_videoPane || !m_videoPane->isDirectGStreamerModeEnabled() || !m_pipelineRunning || m_pipelineDisplaySize.isEmpty() || !m_overlayRebuildTimer) {
        return;
    }

    if (m_overlayRebuildTimer->isActive()) {
        qCDebug(log_gstreamer_backend) << "Rescheduling overlay pipeline rebuild in" << delayMs << "ms";
    } else {
        qCDebug(log_gstreamer_backend) << "Scheduling overlay pipeline rebuild in" << delayMs << "ms";
    }
    m_overlayRebuildTimer->start(delayMs);
}

bool GStreamerBackendHandler::overlayPipelineSizeChangeRequiresRebuild(const QSize& newSize) const
{
    if (m_pipelineDisplaySize.isEmpty()) {
        return false;
    }
    return (newSize.width() > m_pipelineDisplaySize.width() + 20 ||
            newSize.height() > m_pipelineDisplaySize.height() + 20 ||
            newSize.width() + 20 < m_pipelineDisplaySize.width() ||
            newSize.height() + 20 < m_pipelineDisplaySize.height());
}

void GStreamerBackendHandler::handleOverlayResizeRebuildTimeout()
{
    if (m_isDestructing || m_currentDevicePath.isEmpty() || !m_pipelineRunning) {
        return;
    }

    // Skip rebuild if screenshot capture is in progress
    if (m_captureInProgress.load()) {
        qCDebug(log_gstreamer_backend) << "Overlay resize rebuild skipped: capture in progress";
        return;
    }

    if (!m_videoPane || !m_videoPane->getOverlayWidget()) {
        qCDebug(log_gstreamer_backend) << "Overlay resize rebuild skipped: no overlay widget available";
        return;
    }

    QSize currentOverlaySize = m_videoPane->getOverlayWidget()->size();
    if (currentOverlaySize.isEmpty()) {
        qCDebug(log_gstreamer_backend) << "Overlay resize rebuild skipped: current overlay size is empty";
        return;
    }

    if (!overlayPipelineSizeChangeRequiresRebuild(currentOverlaySize)) {
        qCDebug(log_gstreamer_backend) << "Overlay resize rebuild skipped: current overlay size" << currentOverlaySize << "matches pipeline display size" << m_pipelineDisplaySize;
        return;
    }

    qCDebug(log_gstreamer_backend) << "Overlay resize rebuild timer fired; rebuilding pipeline from" << m_pipelineDisplaySize << "to" << currentOverlaySize;
    stopGStreamerPipeline();
    cleanupGStreamer();
    if (createGStreamerPipeline(m_currentDevicePath, m_currentResolution, m_currentFramerate)) {
        startGStreamerPipeline();
    }
}

WId GStreamerBackendHandler::getVideoWidgetWindowId() const
{
    // Prefer VideoPane overlay widget if available
    if (m_videoPane) {
        if (QWidget* ov = m_videoPane->getOverlayWidget()) {
            if (!ov->isVisible()) {
                qCDebug(log_gstreamer_backend) << "VideoPane overlay widget not visible, making it visible";
                ov->show();
            }
            if (!ov->testAttribute(Qt::WA_NativeWindow)) {
                qCDebug(log_gstreamer_backend) << "Setting native window attribute for VideoPane overlay";
                ov->setAttribute(Qt::WA_NativeWindow, true);
                ov->setAttribute(Qt::WA_PaintOnScreen, true);
            }
            WId ovId = ov->winId();
            if (ovId == 0) {
                qCDebug(log_gstreamer_backend) << "VideoPane overlay window ID is 0 - forcing window creation";
                ov->createWinId();
                ovId = ov->winId();
            }
            qCDebug(log_gstreamer_backend) << "VideoPane overlay window ID:" << ovId;
            return ovId;
        }
    }

    if (m_videoWidget) {
        // Ensure widget is visible and has native window
        if (!m_videoWidget->isVisible()) {
            qCDebug(log_gstreamer_backend) << "Video widget not visible, making it visible";
            m_videoWidget->show();
        }
        
        // Force native window creation if needed
        if (!m_videoWidget->testAttribute(Qt::WA_NativeWindow)) {
            qCDebug(log_gstreamer_backend) << "Setting native window attribute for video widget";
            m_videoWidget->setAttribute(Qt::WA_NativeWindow, true);
            m_videoWidget->setAttribute(Qt::WA_PaintOnScreen, true);
        }
        
        WId windowId = m_videoWidget->winId();
        
        // Validate window ID and force creation if needed
        if (windowId == 0) {
            qCWarning(log_gstreamer_backend) << "Widget window ID is 0 - forcing window creation";
            m_videoWidget->createWinId();
            windowId = m_videoWidget->winId();
        }
        
        qCDebug(log_gstreamer_backend) << "Video widget window ID:" << windowId;
        return windowId;
    }
    
    if (m_graphicsVideoItem && m_graphicsVideoItem->scene()) {
        QList<QGraphicsView*> views = m_graphicsVideoItem->scene()->views();
        if (!views.isEmpty()) {
            QGraphicsView* view = views.first();
            
            // Ensure view is visible and has native window
            if (!view->isVisible()) {
                qCDebug(log_gstreamer_backend) << "Graphics view not visible, making it visible";
                view->show();
            }
            
            if (!view->testAttribute(Qt::WA_NativeWindow)) {
                qCDebug(log_gstreamer_backend) << "Setting native window attribute for graphics view";
                view->setAttribute(Qt::WA_NativeWindow, true);
                view->setAttribute(Qt::WA_PaintOnScreen, true);
            }
            
            WId windowId = view->winId();
            if (windowId == 0) {
                qCWarning(log_gstreamer_backend) << "Graphics view window ID is 0 - forcing window creation";
                view->createWinId();
                windowId = view->winId();
            }
            
            qCDebug(log_gstreamer_backend) << "Graphics view window ID:" << windowId;
            return windowId;
        }
    }
    
    return 0;
}

void GStreamerBackendHandler::connectToHotplugMonitor()
{
    qCDebug(log_gstreamer_backend) << "GStreamerBackendHandler: Connecting to hotplug monitor";
    
#ifdef HAVE_GSTREAMER
    // Get HotplugMonitor from DeviceManager
    DeviceManager& deviceManager = DeviceManager::getInstance();
    if (HotplugMonitor* monitor = deviceManager.getHotplugMonitor()) {
        m_hotplugMonitor = monitor;
        
        // Connect to device unplugging signal
        connect(m_hotplugMonitor, &HotplugMonitor::deviceUnplugged,
                this, &GStreamerBackendHandler::onDeviceUnplugged,
                Qt::AutoConnection);
        
        // Connect to new device plugged in signal
        connect(m_hotplugMonitor, &HotplugMonitor::newDevicePluggedIn,
                this, &GStreamerBackendHandler::onDevicePluggedIn,
                Qt::AutoConnection);
        
        qCDebug(log_gstreamer_backend) << "GStreamerBackendHandler successfully connected to hotplug monitor";
    } else {
        qCWarning(log_gstreamer_backend) << "Failed to get hotplug monitor from device manager";
    }
#else
    qCDebug(log_gstreamer_backend) << "GStreamer not available - hotplug monitoring unavailable";
#endif
}

void GStreamerBackendHandler::setCurrentDevicePortChain(const QString& portChain)
{
    m_currentDevicePortChain = portChain;
    qCDebug(log_gstreamer_backend) << "GStreamer: current device port chain set to" << portChain;
}

void GStreamerBackendHandler::setCurrentDevice(const QString& devicePath)
{
    m_currentDevicePath = devicePath;
    qCDebug(log_gstreamer_backend) << "GStreamer: current device set to" << devicePath;
}

bool GStreamerBackendHandler::initializeGStreamer()
{
#ifdef HAVE_GSTREAMER
    if (!gst_is_initialized()) {
        int argc = 0;
        char **argv = nullptr;
        gst_init(&argc, &argv);
        qCDebug(log_gstreamer_backend) << "GStreamer initialized in-process";
    }
    return true;
#else
    return false;
#endif
}

void GStreamerBackendHandler::cleanupGStreamer()
{
    qCDebug(log_gstreamer_backend) << "cleanupGStreamer invoked";

    stopFrameRenderingFallback();

#ifdef HAVE_GSTREAMER
    // Clean up capture appsink first
    destroyCaptureAppSink();
    
    if (m_pipeline) {
        // Detach any frame probe attached to this pipeline
        detachFrameProbe();
        detachJpegResyncGuard();
        // Clear any overlay sink cached
        if (m_currentOverlaySink) {
            if (GST_IS_VIDEO_OVERLAY(m_currentOverlaySink))
                gst_video_overlay_set_window_handle(GST_VIDEO_OVERLAY(m_currentOverlaySink), 0);
            if (GST_IS_OBJECT(m_currentOverlaySink)) gst_object_unref(m_currentOverlaySink);
            m_currentOverlaySink = nullptr;
            qCDebug(log_gstreamer_backend) << "Cleared cached overlay sink";
        }
        gst_element_set_state(m_pipeline, GST_STATE_NULL);
        // Wait for pipeline to reach NULL to avoid unreffing elements while still PLAYING
        GstState state, pending;
        gst_element_get_state(m_pipeline, &state, &pending, 2000 * GST_MSECOND);
        if (state != GST_STATE_NULL) {
            qCWarning(log_gstreamer_backend) << "cleanupGStreamer: pipeline did not reach NULL state in time";
        }
        if (m_bus) {
            gst_bus_remove_signal_watch(m_bus);
            gst_object_unref(m_bus);
            m_bus = nullptr;
        }
        gst_object_unref(m_pipeline);
        m_pipeline = nullptr;
    }
#endif
    // Ensure external process stopped
    if (m_gstProcess) {
        if (m_gstProcess->state() == QProcess::Running) {
            m_gstProcess->terminate();
            if (!m_gstProcess->waitForFinished(2000)) m_gstProcess->kill();
        }
        delete m_gstProcess;
        m_gstProcess = nullptr;
    }
}

void GStreamerBackendHandler::setResolutionAndFramerate(const QSize& resolution, int framerate)
{
    qCDebug(log_gstreamer_backend) << "Setting resolution and framerate:" << resolution << "fps:" << framerate;
    
    m_currentResolution = resolution;
    m_currentFramerate = framerate;
    
    // If we have a running pipeline and the parameters changed significantly, we might need to recreate it
    // For now, just store the values for the next pipeline creation
    qCDebug(log_gstreamer_backend) << "Resolution and framerate updated for next pipeline creation";
}

void GStreamerBackendHandler::updateVideoRenderRectangle(const QSize& widgetSize)
{
    // Calculate scaling based on viewport size vs original video resolution
    if (widgetSize.width() <= 0 || widgetSize.height() <= 0) {
        qCDebug(log_gstreamer_backend) << "Invalid widget size, using render rectangle at 0,0," << widgetSize.width() << widgetSize.height();
        updateVideoRenderRectangle(0, 0, widgetSize.width(), widgetSize.height());
        return;
    }

    QWidget* overlayWidget = nullptr;
    if (m_videoPane && m_videoPane->isDirectGStreamerModeEnabled()) {
        overlayWidget = m_videoPane->getOverlayWidget();
    }

    if (overlayWidget) {
        QRect overlayGlobalRect(overlayWidget->mapToGlobal(QPoint(0, 0)), overlayWidget->size());
        QScreen* screen = nullptr;
        if (QWindow* windowHandle = overlayWidget->window() ? overlayWidget->window()->windowHandle() : nullptr) {
            screen = windowHandle->screen();
        }
        if (!screen) {
            screen = QGuiApplication::primaryScreen();
        }

        QRect visibleGlobal;
        if (screen) {
            visibleGlobal = overlayGlobalRect.intersected(screen->availableGeometry());
        }

        if (visibleGlobal.isValid() && visibleGlobal.size() != overlayWidget->size()) {
            QPoint renderOffset = visibleGlobal.topLeft() - overlayGlobalRect.topLeft();
            QSize renderSize = visibleGlobal.size();
            qCDebug(log_gstreamer_backend) << "Using localized visible region render rectangle:" << QRect(renderOffset, renderSize)
                                           << "for overlay widget size:" << overlayWidget->size();
            updateVideoRenderRectangle(renderOffset.x(), renderOffset.y(), renderSize.width(), renderSize.height());
            return;
        }
    }

    // The pipeline output (videoscale add-borders=true) is already scaled and centered
    // to match the widget size passed at pipeline creation time. The render rectangle
    // should simply fill the entire widget — GstVideoOverlay will map the pipeline's
    // output to the widget's X window correctly.
    //
    // On X11 sinks (xvimagesink/ximagesink), gst_video_overlay_set_render_rectangle
    // CLIPS rather than scales, so we must NOT set a smaller rectangle than the widget.
    qCDebug(log_gstreamer_backend) << "Using full-widget render rectangle (pipeline handles centering):" << widgetSize;
    updateVideoRenderRectangle(0, 0, widgetSize.width(), widgetSize.height());
}

void GStreamerBackendHandler::updateVideoRenderRectangle(int x, int y, int width, int height)
{
    if (!m_pipeline || !m_pipelineRunning) {
        qCDebug(log_gstreamer_backend) << "Pipeline not running, cannot update render rectangle";
        return;
    }
    
    // Find the video sink element in the pipeline
    GstElement* videoSink = gst_bin_get_by_name(GST_BIN(m_pipeline), "videosink");
    GstElement* overlaySink = nullptr;

    if (videoSink) {
        // If the element itself supports overlay, use it directly
        if (GST_IS_VIDEO_OVERLAY(videoSink)) {
            overlaySink = videoSink;
        } else if (GST_IS_BIN(videoSink)) {
            // Some sinks like autovideosink are a bin; find overlay-capable child
            GstIterator* iter = gst_bin_iterate_sinks(GST_BIN(videoSink));
            GValue item = G_VALUE_INIT;
            while (gst_iterator_next(iter, &item) == GST_ITERATOR_OK) {
                GstElement* childSink = GST_ELEMENT(g_value_get_object(&item));
                if (childSink && GST_IS_VIDEO_OVERLAY(childSink)) {
                    overlaySink = childSink;
                    g_value_unset(&item);
                    break;
                }
                g_value_unset(&item);
            }
            gst_iterator_free(iter);
        }
    }

    if (!overlaySink) {
        // Fallback: find any overlay-capable element in pipeline
        overlaySink = gst_bin_get_by_interface(GST_BIN(m_pipeline), GST_TYPE_VIDEO_OVERLAY);
        if (!overlaySink) {
            // Try iterating all elements to find any which implements the overlay interface
            GstIterator* iter = gst_bin_iterate_elements(GST_BIN(m_pipeline));
            GValue val = G_VALUE_INIT;
            while (gst_iterator_next(iter, &val) == GST_ITERATOR_OK) {
                GstElement* el = GST_ELEMENT(g_value_get_object(&val));
                if (el && GST_IS_VIDEO_OVERLAY(el)) {
                    overlaySink = el;
                    g_value_unset(&val);
                    break;
                }
                g_value_unset(&val);
            }
            gst_iterator_free(iter);
        }
    }

    if (m_currentOverlaySink) {
        // Prefer cached overlay sink if present
        overlaySink = m_currentOverlaySink;
    }

    if (m_currentOverlaySink && GST_IS_VIDEO_OVERLAY(m_currentOverlaySink)) {
        overlaySink = m_currentOverlaySink;
    }

    if (!overlaySink) {
        overlaySink = gst_bin_get_by_interface(GST_BIN(m_pipeline), GST_TYPE_VIDEO_OVERLAY);
    }

    if (overlaySink && GST_IS_VIDEO_OVERLAY(overlaySink)) {
        // Bound the render rectangle to the visible screen size if possible.
        // Get the device pixel ratio (DPI scaling) from the overlay widget screen if available.
        // This handles OS-level display scaling (e.g., 150% scaling on Linux).
        qreal dpiScale = 1.0;
        if (m_videoPane && m_videoPane->isDirectGStreamerModeEnabled()) {
            if (QWidget* overlayWidget = m_videoPane->getOverlayWidget()) {
                if (QWindow* windowHandle = overlayWidget->window() ? overlayWidget->window()->windowHandle() : nullptr) {
                    if (QScreen* screen = windowHandle->screen()) {
                        dpiScale = screen->devicePixelRatio();
                        qCDebug(log_gstreamer_backend) << "DPI scale factor (overlay screen):" << dpiScale;
                    }
                }
            }
        }
        if (dpiScale == 1.0) {
            if (QScreen* screen = QGuiApplication::primaryScreen()) {
                dpiScale = screen->devicePixelRatio();
                qCDebug(log_gstreamer_backend) << "DPI scale factor (primary screen):" << dpiScale;
            }
        }
        
        // Scale render rectangle to account for OS display scaling
        int scaledX = (int)(x * dpiScale);
        int scaledY = (int)(y * dpiScale);
        int scaledWidth = (int)(width * dpiScale);
        int scaledHeight = (int)(height * dpiScale);
        
        gst_video_overlay_set_render_rectangle(GST_VIDEO_OVERLAY(overlaySink), scaledX, scaledY, scaledWidth, scaledHeight);
        // Force sink to re-render if supported, improving responsiveness to rectangle updates
        gst_video_overlay_expose(GST_VIDEO_OVERLAY(overlaySink));
        qCDebug(log_gstreamer_backend) << "Updated render rectangle to:" << scaledX << scaledY << scaledWidth << scaledHeight
                                       << "(before scaling:" << x << y << width << height << ", DPI scale:" << dpiScale << ")";
        // If overlaySink is different from videoSink (child), unref both appropriately
        if (overlaySink != videoSink && overlaySink != m_currentOverlaySink) gst_object_unref(overlaySink);
        if (videoSink) gst_object_unref(videoSink);
    } else {
        qCWarning(log_gstreamer_backend) << "Cannot update render rectangle: video sink not found or doesn't support overlay";
        if (videoSink) gst_object_unref(videoSink);
    }
}

// Frame probe management (only when building with GStreamer)
#ifdef HAVE_GSTREAMER
void GStreamerBackendHandler::attachFrameProbe()
{
    if (!m_pipeline) return;

    // Ensure we don't attach twice
    if (m_frameProbePad && m_frameProbeId) return;

    GstPad* sinkPad = nullptr;
    GstElement* q = gst_bin_get_by_name(GST_BIN(m_pipeline), "display-queue");
    if (q) {
        sinkPad = gst_element_get_static_pad(q, "src");
        gst_object_unref(q);
    }

    GstElement* videoSink = nullptr;
    if (!sinkPad) {
        videoSink = gst_bin_get_by_name(GST_BIN(m_pipeline), "videosink");
        if (!videoSink) {
            // Try to find any element that supports video overlay as a fallback
            videoSink = gst_bin_get_by_interface(GST_BIN(m_pipeline), GST_TYPE_VIDEO_OVERLAY);
        }

        if (!videoSink) {
            qCWarning(log_gstreamer_backend) << "attachFrameProbe: videosink element not found in pipeline";
            return;
        }

        sinkPad = gst_element_get_static_pad(videoSink, "sink");
    }

    if (!sinkPad) {
        qCWarning(log_gstreamer_backend) << "attachFrameProbe: sink pad not found on videosink/display-queue";
        if (videoSink) gst_object_unref(videoSink);
        return;
    }

    // Keep a reference to the pad while probe is installed to avoid dangling pointers
    gst_object_ref(sinkPad);
    m_frameProbePad = sinkPad;
    m_frameProbeId = gst_pad_add_probe(sinkPad, GST_PAD_PROBE_TYPE_BUFFER, (GstPadProbeCallback)GStreamerBackendHandler::gstreamer_frame_probe_cb, this, nullptr);
    if (m_frameProbeId == 0) {
        qCWarning(log_gstreamer_backend) << "attachFrameProbe: failed to add pad probe";
        gst_object_unref(m_frameProbePad);
        m_frameProbePad = nullptr;
    } else {
        qCDebug(log_gstreamer_backend) << "attachFrameProbe: Pad probe added for realtime FPS counting";
    }

    if (videoSink) gst_object_unref(videoSink);
}

void GStreamerBackendHandler::attachJpegResyncGuard()
{
#ifdef HAVE_GSTREAMER
    if (!m_pipeline || m_jpegGuardId) {
        return;
    }
    // Only needed when the build has no jpegparse to resynchronise on the JPEG
    // SOI marker. With jpegparse in the plugin set it already guarantees whole
    // frames and this guard would only add work.
    GstElementFactory* parseFactory = gst_element_factory_find("jpegparse");
    if (parseFactory) {
        gst_object_unref(parseFactory);
        return;
    }

    GstElement* source = nullptr;
    GstIterator* it = gst_bin_iterate_elements(GST_BIN(m_pipeline));
    GValue item = G_VALUE_INIT;
    gboolean done = FALSE;
    while (!done) {
        switch (gst_iterator_next(it, &item)) {
        case GST_ITERATOR_OK: {
            GstElement* el = GST_ELEMENT(g_value_get_object(&item));
            GstElementFactory* f = gst_element_get_factory(el);
            if (f && g_str_has_prefix(GST_OBJECT_NAME(f), "v4l2src")) {
                source = GST_ELEMENT(gst_object_ref(el));
                done = TRUE;
            }
            g_value_reset(&item);
            break;
        }
        case GST_ITERATOR_RESYNC:
            gst_iterator_resync(it);
            break;
        case GST_ITERATOR_ERROR:
        case GST_ITERATOR_DONE:
            done = TRUE;
            break;
        }
    }
    g_value_unset(&item);
    gst_iterator_free(it);

    if (!source) {
        qCDebug(log_gstreamer_backend) << "attachJpegResyncGuard: no v4l2src in the pipeline";
        return;
    }
    GstPad* srcPad = gst_element_get_static_pad(source, "src");
    gst_object_unref(source);
    if (!srcPad) {
        return;
    }

    m_jpegGuardDropped = 0;
    m_jpegGuardDone = false;
    gst_object_ref(srcPad);
    m_jpegGuardPad = srcPad;
    m_jpegGuardId = gst_pad_add_probe(srcPad, GST_PAD_PROBE_TYPE_BUFFER,
                                      (GstPadProbeCallback)GStreamerBackendHandler::jpeg_resync_probe_cb,
                                      this, nullptr);
    if (!m_jpegGuardId) {
        gst_object_unref(m_jpegGuardPad);
        m_jpegGuardPad = nullptr;
        qCWarning(log_gstreamer_backend) << "attachJpegResyncGuard: could not add the probe";
    } else {
        qCDebug(log_gstreamer_backend) << "attachJpegResyncGuard: watching the first source buffers";
    }
#endif
}

void GStreamerBackendHandler::detachJpegResyncGuard()
{
#ifdef HAVE_GSTREAMER
    if (m_jpegGuardPad && m_jpegGuardId) {
        gst_pad_remove_probe(m_jpegGuardPad, m_jpegGuardId);
    }
    m_jpegGuardId = 0;
    if (m_jpegGuardPad) {
        gst_object_unref(m_jpegGuardPad);
        m_jpegGuardPad = nullptr;
    }
#endif
}

#ifdef HAVE_GSTREAMER
GstPadProbeReturn GStreamerBackendHandler::jpeg_resync_probe_cb(GstPad* pad, GstPadProbeInfo* info,
                                                               gpointer user_data)
{
    Q_UNUSED(pad);
    auto* self = static_cast<GStreamerBackendHandler*>(user_data);
    if (!self || self->m_jpegGuardDone) {
        return GST_PAD_PROBE_OK;
    }

    GstBuffer* buffer = GST_PAD_PROBE_INFO_BUFFER(info);
    if (!buffer) {
        return GST_PAD_PROBE_OK;
    }
    GstMapInfo map;
    if (!gst_buffer_map(buffer, &map, GST_MAP_READ)) {
        return GST_PAD_PROBE_OK;
    }
    const gsize size = map.size;
    const bool complete = size >= 4 && map.data[0] == 0xFF && map.data[1] == 0xD8
                          && map.data[size - 2] == 0xFF && map.data[size - 1] == 0xD9;
    gst_buffer_unmap(buffer, &map);

    if (complete) {
        self->m_jpegGuardDone = true;
        if (self->m_jpegGuardDropped) {
            qCInfo(log_gstreamer_backend) << "JPEG resync: dropped" << self->m_jpegGuardDropped
                                          << "partial buffer(s) before the first whole frame";
        }
        return GST_PAD_PROBE_OK;
    }

    // A bridge starts streaming wherever it happens to be in the signal, so the
    // first buffer can be the tail of a frame. jpegdec does not resynchronise
    // without jpegparse: it keeps that partial data and waits for the rest of
    // the frame, which needs more buffers than the v4l2 pool holds - the source
    // then blocks forever in DQBUF with no error on the bus. Measured on the
    // Mint box: exactly three buffers produced, then silence, on roughly half of
    // the pipeline creations. Dropping the partial buffer hands it straight back
    // to the pool (GST_PAD_PROBE_DROP releases it) and lets the decoder start on
    // a whole frame. Give up after a few so a stream that never produces a whole
    // frame behaves as before instead of starving.
    if (++self->m_jpegGuardDropped > 10) {
        self->m_jpegGuardDone = true;
        qCWarning(log_gstreamer_backend) << "JPEG resync: no whole frame in the first buffers, giving up";
        return GST_PAD_PROBE_OK;
    }
    return GST_PAD_PROBE_DROP;
}
#endif

void GStreamerBackendHandler::detachFrameProbe()
{
    if (!m_frameProbePad) return;
    if (m_frameProbeId) {
        gst_pad_remove_probe(m_frameProbePad, m_frameProbeId);
        m_frameProbeId = 0;
    }
    gst_object_unref(m_frameProbePad);
    m_frameProbePad = nullptr;
    qCDebug(log_gstreamer_backend) << "detachFrameProbe: pad probe removed";
}
#endif

// No-op fallback if HAVE_GSTREAMER is not defined
#ifdef HAVE_GSTREAMER
void GStreamerBackendHandler::incrementFrameCount()
{
    m_frameCount.fetch_add(1, std::memory_order_relaxed);
}
#else
void GStreamerBackendHandler::incrementFrameCount() { Q_UNUSED(this); }
#endif

// ============================================================================
// Video Recording Implementation
// ============================================================================

bool GStreamerBackendHandler::startRecording(const QString& outputPath, const QString& format, int videoBitrate)
{
    if (!m_recordingManager) {
        qCWarning(log_gstreamer_backend) << "No RecordingManager available";
        emit recordingError("Recording subsystem not available");
        return false;
    }

    return m_recordingManager->startRecording(m_pipeline, outputPath, format, videoBitrate);
}

bool GStreamerBackendHandler::stopRecording()
{
    if (!m_recordingManager) {
        qCWarning(log_gstreamer_backend) << "No RecordingManager available";
        return false;
    }

    return m_recordingManager->stopRecording();
}

void GStreamerBackendHandler::pauseRecording()
{
    if (!m_recordingManager) {
        qCWarning(log_gstreamer_backend) << "No RecordingManager available";
        return;
    }

    m_recordingManager->pauseRecording();
}

void GStreamerBackendHandler::resumeRecording()
{
    if (!m_recordingManager) {
        qCWarning(log_gstreamer_backend) << "No RecordingManager available";
        return;
    }

    m_recordingManager->resumeRecording();
}

bool GStreamerBackendHandler::isRecording() const
{
    if (m_recordingManager) return m_recordingManager->isRecording();
    return false;
}

QString GStreamerBackendHandler::getCurrentRecordingPath() const
{
    if (m_recordingManager) return m_recordingManager->getCurrentRecordingPath();
    return QString();
}

qint64 GStreamerBackendHandler::getRecordingDuration() const
{
    if (m_recordingManager) return m_recordingManager->getRecordingDuration();
    return 0;
}

void GStreamerBackendHandler::setRecordingConfig(const RecordingConfig& config)
{
    // Pass minimal fields to the recording manager; RecordingConfig is maintained here for API compatibility
    if (m_recordingManager) {
        m_recordingManager->setRecordingConfig(config.videoCodec, config.format, config.videoBitrate);
    }
}

GStreamerBackendHandler::RecordingConfig GStreamerBackendHandler::getRecordingConfig() const
{
    // Return handler-local config if present — for now just return a default to preserve API
    RecordingConfig cfg;
    // We don't store a full copy in manager; return defaults. Future: sync config with manager.
    return cfg;
}

    // createRecordingBranch implementation moved into RecordingManager; no-op placeholder remains

void GStreamerBackendHandler::removeRecordingBranch()
{
    if (!m_recordingManager) {
        qCWarning(log_gstreamer_backend) << "No RecordingManager available";
        return;
    }

    m_recordingManager->stopRecording();
}

QString GStreamerBackendHandler::generateRecordingElements(const QString& outputPath, const QString& format, int /*videoBitrate*/) const
{
    // This method is kept for reference but not used in the new tee-based approach
    QString encoder, muxer;
    
    if (format.toLower() == "mp4") {
        encoder = "x264enc";
        muxer = "mp4mux";
    } else if (format.toLower() == "avi") {
        encoder = "jpegenc";
        muxer = "avimux";
    } else if (format.toLower() == "mkv") {
        encoder = "x264enc";
        muxer = "matroskamux";
    } else {
        encoder = "jpegenc";
        muxer = "avimux";
    }
    
    return QString("queue ! %1 ! %2 ! filesink location=%3").arg(encoder, muxer, outputPath);
}

// Recording implementation moved into RecordingManager; handler delegates to manager methods

// The detailed recording implementations were moved into RecordingManager.
// GStreamerBackendHandler now delegates recording management to m_recordingManager.

bool GStreamerBackendHandler::createSeparateRecordingPipeline(const QString& outputPath, const QString& format, int videoBitrate)
{
    qCDebug(log_gstreamer_backend) << "Delegating createSeparateRecordingPipeline to RecordingManager";
    if (!m_recordingManager) {
        qCWarning(log_gstreamer_backend) << "No RecordingManager available";
        return false;
    }

    return m_recordingManager->createSeparateRecordingPipeline(outputPath, format, videoBitrate);
    
}

// Recording process lifecycle is handled by RecordingManager now

bool GStreamerBackendHandler::initializeDirectFilesinkRecording()
{
    if (!m_recordingManager) {
        qCWarning(log_gstreamer_backend) << "No RecordingManager available for direct filesink recording";
        return false;
    }
    return m_recordingManager->initializeDirectFilesinkRecording(m_recordingConfig.outputPath, m_recordingConfig.format);
}

// Frame sample handling is now managed by RecordingManager (appsink callback moved there)

// Advanced recording methods
bool GStreamerBackendHandler::isPipelineReady() const
{
#ifdef HAVE_GSTREAMER
    return m_pipelineRunning && m_pipeline != nullptr;
#else
    return false;
#endif
}

bool GStreamerBackendHandler::supportsAdvancedRecording() const
{
    return true; // GStreamer backend supports advanced recording
}

bool GStreamerBackendHandler::startRecordingAdvanced(const QString& outputPath, const RecordingConfig& config)
{
    setRecordingConfig(config);
    return startRecording(outputPath, config.format, config.videoBitrate);
}

bool GStreamerBackendHandler::forceStopRecording()
{
#ifdef HAVE_GSTREAMER
    qCDebug(log_gstreamer_backend) << "Force stopping recording";
    m_recordingActive = false;
    m_recordingPaused = false;
    m_recordingOutputPath.clear();
    
    // Clean up recording elements if they exist
    if (m_recordingValve) {
        g_object_set(m_recordingValve, "drop", TRUE, NULL);
    }
    
    emit recordingStopped();
    return true;
#else
    return false;
#endif
}

QString GStreamerBackendHandler::getLastError() const
{
    return m_lastError;
}

bool GStreamerBackendHandler::isPaused() const
{
    return m_recordingPaused;
}

bool GStreamerBackendHandler::supportsRecordingStats() const
{
    return true; // GStreamer backend supports recording statistics
}

qint64 GStreamerBackendHandler::getRecordingFileSize() const
{
#ifdef HAVE_GSTREAMER
    if (m_recordingOutputPath.isEmpty() || !m_recordingActive) {
        return 0;
    }
    
    QFileInfo fileInfo(m_recordingOutputPath);
    return fileInfo.size();
#else
    return 0;
#endif
}

void GStreamerBackendHandler::takeImage(const QString& filePath)
{
#ifdef HAVE_GSTREAMER
    if (!m_pipeline || !m_pipelineRunning) {
        qCWarning(log_gstreamer_backend) << "Pipeline is not running";
        return;
    }

    // Set capture protection flag to prevent pipeline rebuilds during capture
    m_captureInProgress.store(true);
    auto captureGuard = qScopeGuard([this]() { m_captureInProgress.store(false); });

    // Create capture appsink if it doesn't exist
    if (!m_captureAppSink) {
        if (!createCaptureAppSink()) {
            qCWarning(log_gstreamer_backend) << "Failed to create capture appsink";
            return;
        }
    }

    // Get the latest sample from the pipeline
    GstSample* sample = getLatestSampleFromPipeline();
    if (!sample) {
        qCWarning(log_gstreamer_backend) << "Failed to get sample from pipeline";
        return;
    }

    // Convert GStreamer sample to QImage
    QImage image = gstSampleToQImage(sample);
    gst_sample_unref(sample);

    if (image.isNull()) {
        qCWarning(log_gstreamer_backend) << "Failed to convert GStreamer sample to QImage";
        return;
    }

    // Save the image to file as JPEG
    if (!image.save(filePath, "JPG", 85)) {
        qCWarning(log_gstreamer_backend) << "Failed to save image to" << filePath;
        return;
    }

    qCDebug(log_gstreamer_backend) << "Image captured and saved to" << filePath;
#else
    qCWarning(log_gstreamer_backend) << "GStreamer not compiled in";
#endif
}

void GStreamerBackendHandler::takeAreaImage(const QString& filePath, const QRect& captureArea)
{
#ifdef HAVE_GSTREAMER
    if (!m_pipeline || !m_pipelineRunning) {
        qCWarning(log_gstreamer_backend) << "Pipeline is not running";
        return;
    }

    // Set capture protection flag to prevent pipeline rebuilds during capture
    m_captureInProgress.store(true);
    auto captureGuard = qScopeGuard([this]() { m_captureInProgress.store(false); });

    // Create capture appsink if it doesn't exist
    if (!m_captureAppSink) {
        if (!createCaptureAppSink()) {
            qCWarning(log_gstreamer_backend) << "Failed to create capture appsink";
            return;
        }
    }

    // Get the latest sample from the pipeline
    GstSample* sample = getLatestSampleFromPipeline();
    if (!sample) {
        qCWarning(log_gstreamer_backend) << "Failed to get sample from pipeline";
        return;
    }

    // Convert GStreamer sample to QImage
    QImage fullImage = gstSampleToQImage(sample);
    gst_sample_unref(sample);

    if (fullImage.isNull()) {
        qCWarning(log_gstreamer_backend) << "Failed to convert GStreamer sample to QImage";
        return;
    }

    // Extract the specified area from the image
    QImage areaImage = fullImage.copy(captureArea);
    if (areaImage.isNull()) {
        qCWarning(log_gstreamer_backend) << "Failed to extract area from image";
        return;
    }

    // Save the area image to file as JPEG
    if (!areaImage.save(filePath, "JPG", 85)) {
        qCWarning(log_gstreamer_backend) << "Failed to save area image to" << filePath;
        return;
    }

    qCDebug(log_gstreamer_backend) << "Area image captured and saved to" << filePath;
#else
    qCWarning(log_gstreamer_backend) << "GStreamer not compiled in";
#endif
}

QImage GStreamerBackendHandler::getLatestOriginalFrame()
{
#ifdef HAVE_GSTREAMER
    if (!m_pipeline || !m_pipelineRunning) {
        qCDebug(log_gstreamer_backend) << "GStreamer getLatestOriginalFrame: pipeline not running";
        return QImage();
    }

    // Set capture protection flag to prevent pipeline rebuilds during capture
    m_captureInProgress.store(true);
    auto captureGuard = qScopeGuard([this]() { m_captureInProgress.store(false); });

    // Ensure capture appsink exists (lazy init, same as takeImage)
    if (!m_captureAppSink) {
        qCDebug(log_gstreamer_backend) << "GStreamer getLatestOriginalFrame: creating capture appsink (lazy init)";
        if (!createCaptureAppSink()) {
            qCWarning(log_gstreamer_backend) << "GStreamer getLatestOriginalFrame: failed to create capture appsink";
            return QImage();
        }
    }

    qint64 startTime = QDateTime::currentMSecsSinceEpoch();
    GstSample* sample = getLatestSampleFromPipeline();
    if (!sample) {
        qCDebug(log_gstreamer_backend) << "GStreamer getLatestOriginalFrame: no sample from pipeline after"
                                       << (QDateTime::currentMSecsSinceEpoch() - startTime) << "ms";
        return QImage();
    }

    QImage image = gstSampleToQImage(sample);
    gst_sample_unref(sample);
    if (image.isNull()) {
        qCWarning(log_gstreamer_backend) << "GStreamer getLatestOriginalFrame: failed to convert sample";
        return QImage();
    }

    qint64 totalTime = QDateTime::currentMSecsSinceEpoch() - startTime;
    qCDebug(log_gstreamer_backend) << "GStreamer getLatestOriginalFrame: captured"
                                   << image.width() << "x" << image.height()
                                   << "in" << totalTime << "ms";
    return image;
#else
    return QImage();
#endif
}

#ifdef HAVE_GSTREAMER
GstSample* GStreamerBackendHandler::getLatestSampleFromPipeline()
{
    if (!m_captureAppSink) {
        qCDebug(log_gstreamer_backend) << "getLatestSampleFromPipeline: captureAppSink is null";
        return nullptr;
    }

    // Use a timeout that balances responsiveness with reliability.
    // The capture runs on the main thread (via BlockingQueuedConnection from
    // worker threads), so blocking too long stalls the GUI and video display.
    // However, 50ms can be too short when the pipeline is under load or when
    // the first sample needs to propagate through the capture branch.
    // 150ms gives enough time for the pipeline to produce a frame at 30fps
    // (33ms per frame) plus some headroom for initial buffer propagation,
    // while still being short enough to keep the GUI responsive.
    GstSample* sample = gst_app_sink_try_pull_sample(GST_APP_SINK(m_captureAppSink), 150 * GST_MSECOND);
    if (!sample) {
        qCWarning(log_gstreamer_backend) << "getLatestSampleFromPipeline: no sample after 150ms timeout";
    }
    return sample; // Returns nullptr if no sample available or on error
}

QImage GStreamerBackendHandler::gstSampleToQImage(GstSample* sample)
{
    if (!sample) {
        return QImage();
    }
    
    GstBuffer* buffer = gst_sample_get_buffer(sample);
    GstCaps* caps = gst_sample_get_caps(sample);
    
    if (!buffer || !caps) {
        return QImage();
    }
    
    // Get the video info from the buffer
    GstVideoInfo videoInfo;
    if (!gst_video_info_from_caps(&videoInfo, caps)) {
        return QImage();
    }
    
    // Map the buffer to get access to its data
    GstMapInfo mapInfo;
    if (!gst_buffer_map(buffer, &mapInfo, GST_MAP_READ)) {
        return QImage();
    }
    
    // Convert the GStreamer buffer to QImage based on the format
    QImage image;
    int width = videoInfo.width;
    int height = videoInfo.height;

    qCDebug(log_gstreamer_backend) << "gstSampleToQImage: format=" << GST_VIDEO_INFO_FORMAT(&videoInfo)
                                    << "size=" << width << "x" << height;

    // GStreamer buffers are not necessarily tightly packed: rowstride may be
    // larger than width * bytes-per-pixel. Honour it or the image is skewed.
    const int rowStride = videoInfo.stride[0] > 0 ? videoInfo.stride[0] : 0;

    // Handle common video formats
    if (GST_VIDEO_INFO_FORMAT(&videoInfo) == GST_VIDEO_FORMAT_RGB) {
        image = rowStride > 0
            ? QImage(mapInfo.data, width, height, rowStride, QImage::Format_RGB888).copy()
            : QImage(mapInfo.data, width, height, QImage::Format_RGB888).copy();
    } else if (GST_VIDEO_INFO_FORMAT(&videoInfo) == GST_VIDEO_FORMAT_BGR) {
        image = rowStride > 0
            ? QImage(mapInfo.data, width, height, rowStride, QImage::Format_RGB888).copy()
            : QImage(mapInfo.data, width, height, QImage::Format_RGB888).copy();
        image = image.rgbSwapped(); // Convert BGR to RGB
    } else if (GST_VIDEO_INFO_FORMAT(&videoInfo) == GST_VIDEO_FORMAT_RGBA) {
        image = rowStride > 0
            ? QImage(mapInfo.data, width, height, rowStride, QImage::Format_RGBA8888).copy()
            : QImage(mapInfo.data, width, height, QImage::Format_RGBA8888).copy();
    } else if (GST_VIDEO_INFO_FORMAT(&videoInfo) == GST_VIDEO_FORMAT_BGRA) {
        image = rowStride > 0
            ? QImage(mapInfo.data, width, height, rowStride, QImage::Format_RGBA8888).copy()
            : QImage(mapInfo.data, width, height, QImage::Format_RGBA8888).copy();
        image = image.rgbSwapped(); // Convert BGRA to RGBA
    } else if (GST_VIDEO_INFO_FORMAT(&videoInfo) == GST_VIDEO_FORMAT_I420) {
        // For I420/YUV420, convert to RGB
        image = QImage(width, height, QImage::Format_RGB32);
        
        uint8_t* data = mapInfo.data;
        int ySize = width * height;
        int uvSize = (width / 2) * (height / 2);
        
        uint8_t* yPlane = data;
        uint8_t* uPlane = data + ySize;
        uint8_t* vPlane = uPlane + uvSize;
        
        uint32_t* rgb = reinterpret_cast<uint32_t*>(image.bits());
        
        for (int y = 0; y < height; ++y) {
            for (int x = 0; x < width; ++x) {
                int yIndex = y * width + x;
                int uvIndex = (y / 2) * (width / 2) + (x / 2);
                
                uint8_t yVal = yPlane[yIndex];
                uint8_t uVal = uPlane[uvIndex];
                uint8_t vVal = vPlane[uvIndex];
                
                // YUV to RGB conversion using standard formula
                int r = yVal + (1404 * (vVal - 128)) / 1000;
                int g = yVal - (344 * (uVal - 128) + 714 * (vVal - 128)) / 1000;
                int b = yVal + (1772 * (uVal - 128)) / 1000;
                
                // Clamp values to [0, 255]
                r = qBound(0, r, 255);
                g = qBound(0, g, 255);
                b = qBound(0, b, 255);
                
                rgb[yIndex] = qRgb(r, g, b);
            }
        }
    } else {
        qCWarning(log_gstreamer_backend) << "Unsupported video format for image capture";
    }
    
    gst_buffer_unmap(buffer, &mapInfo);
    
    return image;
}

bool GStreamerBackendHandler::createCaptureAppSink()
{
    if (!m_pipeline) {
        qCWarning(log_gstreamer_backend) << "Pipeline not initialized";
        return false;
    }

    if (m_captureAppSink) {
        return true; // Already created
    }

    // Create the appsink element
    m_captureAppSink = gst_element_factory_make("appsink", "capture_appsink");
    if (!m_captureAppSink) {
        qCWarning(log_gstreamer_backend) << "Failed to create appsink element";
        return false;
    }

    // Configure the appsink
    g_object_set(m_captureAppSink,
                 "emit-signals", FALSE,
                 "max-buffers", 1,
                 "drop", TRUE,
                 "sync", FALSE,
                 NULL);

    // Get the tee element
    GstElement* tee = gst_bin_get_by_name(GST_BIN(m_pipeline), "t");
    if (!tee) {
        qCWarning(log_gstreamer_backend) << "Could not find tee element in pipeline";
        gst_object_unref(m_captureAppSink);
        m_captureAppSink = nullptr;
        return false;
    }

    // Create all elements before adding to pipeline
    m_captureVideoConvert = gst_element_factory_make("videoconvert", "capture_videoconvert");
    if (!m_captureVideoConvert) {
        qCWarning(log_gstreamer_backend) << "Failed to create capture videoconvert";
        gst_object_unref(m_captureAppSink);
        gst_object_unref(tee);
        m_captureAppSink = nullptr;
        return false;
    }

    m_captureCapsFilter = gst_element_factory_make("capsfilter", "capture_capsfilter");
    if (!m_captureCapsFilter) {
        qCWarning(log_gstreamer_backend) << "Failed to create capture capsfilter";
        gst_object_unref(m_captureVideoConvert);
        gst_object_unref(m_captureAppSink);
        gst_object_unref(tee);
        m_captureVideoConvert = nullptr;
        m_captureAppSink = nullptr;
        return false;
    }

    // Set caps to force RGB format
    GstCaps* caps = gst_caps_from_string("video/x-raw,format=RGB");
    g_object_set(m_captureCapsFilter, "caps", caps, NULL);
    gst_caps_unref(caps);

    m_captureQueue = gst_element_factory_make("queue", "capture-queue");
    if (!m_captureQueue) {
        qCWarning(log_gstreamer_backend) << "Failed to create capture queue";
        gst_object_unref(m_captureCapsFilter);
        gst_object_unref(m_captureVideoConvert);
        gst_object_unref(m_captureAppSink);
        gst_object_unref(tee);
        m_captureCapsFilter = nullptr;
        m_captureVideoConvert = nullptr;
        m_captureAppSink = nullptr;
        return false;
    }

    // Configure the queue
    g_object_set(m_captureQueue,
                 "max-size-buffers", 2,
                 "leaky", 2, // GST_QUEUE_LEAK_DOWNSTREAM
                 NULL);

    // Add all elements to pipeline
    gst_bin_add(GST_BIN(m_pipeline), m_captureAppSink);
    gst_bin_add(GST_BIN(m_pipeline), m_captureVideoConvert);
    gst_bin_add(GST_BIN(m_pipeline), m_captureCapsFilter);
    gst_bin_add(GST_BIN(m_pipeline), m_captureQueue);

    // gst_bin_add() sinks the floating reference returned by
    // gst_element_factory_make(), so after the calls above the bin is the only
    // owner. destroyCaptureAppSink() does gst_bin_remove() + gst_object_unref()
    // for each element, which is only balanced if we hold a reference of our
    // own -- without this, the second unref frees an element the bin still
    // owns and the next teardown crashes inside g_object_unref().
    gst_object_ref(m_captureAppSink);
    gst_object_ref(m_captureVideoConvert);
    gst_object_ref(m_captureCapsFilter);
    gst_object_ref(m_captureQueue);

    // Link tee -> videoconvert -> capsfilter -> queue -> appsink
    bool linkOk = true;
    if (!gst_element_link(tee, m_captureVideoConvert)) {
        qCWarning(log_gstreamer_backend) << "Failed to link tee to capture videoconvert";
        linkOk = false;
    } else if (!gst_element_link(m_captureVideoConvert, m_captureCapsFilter)) {
        qCWarning(log_gstreamer_backend) << "Failed to link capture videoconvert to capsfilter";
        linkOk = false;
    } else if (!gst_element_link(m_captureCapsFilter, m_captureQueue)) {
        qCWarning(log_gstreamer_backend) << "Failed to link capture capsfilter to queue";
        linkOk = false;
    } else if (!gst_element_link(m_captureQueue, m_captureAppSink)) {
        qCWarning(log_gstreamer_backend) << "Failed to link capture queue to appsink";
        linkOk = false;
    }

    if (!linkOk) {
        gst_object_unref(tee);
        destroyCaptureAppSink();
        return false;
    }

    // Sync state with parent
    gst_element_sync_state_with_parent(m_captureVideoConvert);
    gst_element_sync_state_with_parent(m_captureCapsFilter);
    gst_element_sync_state_with_parent(m_captureQueue);
    gst_element_sync_state_with_parent(m_captureAppSink);

    gst_object_unref(tee);
    qCDebug(log_gstreamer_backend) << "Capture appsink linked: tee -> videoconvert -> capsfilter -> queue -> appsink";
    return true;
}

void GStreamerBackendHandler::destroyCaptureAppSink()
{
    // IMPORTANT: Pipeline must be stopped before removing capture elements.
    // Removing elements from a PLAYING pipeline can cause refcounting issues
    // and crashes. If the pipeline is still running, just clear our pointers
    // and let the pipeline cleanup handle the elements.
    if (m_pipeline && GST_IS_BIN(m_pipeline)) {
        // Check if pipeline is still running — if so, skip element removal
        // to avoid race conditions with the streaming thread.
        GstState state, pending;
        GstStateChangeReturn ret = gst_element_get_state(m_pipeline, &state, &pending, 0);
        bool pipelineRunning = (ret != GST_STATE_CHANGE_FAILURE)
                            && (state == GST_STATE_PLAYING || state == GST_STATE_PAUSED);

        if (pipelineRunning) {
            qCDebug(log_gstreamer_backend) << "destroyCaptureAppSink: pipeline still running,"
                                            << "deferring element cleanup to pipeline stop";
            // Just clear pointers — elements will be destroyed with the pipeline
            m_captureCapsFilter = nullptr;
            m_captureVideoConvert = nullptr;
            m_captureQueue = nullptr;
            m_captureAppSink = nullptr;
            return;
        }

        if (m_captureCapsFilter) {
            gst_bin_remove(GST_BIN(m_pipeline), m_captureCapsFilter);
            gst_object_unref(m_captureCapsFilter);
            m_captureCapsFilter = nullptr;
        }

        if (m_captureVideoConvert) {
            gst_bin_remove(GST_BIN(m_pipeline), m_captureVideoConvert);
            gst_object_unref(m_captureVideoConvert);
            m_captureVideoConvert = nullptr;
        }

        if (m_captureQueue) {
            gst_bin_remove(GST_BIN(m_pipeline), m_captureQueue);
            gst_object_unref(m_captureQueue);
            m_captureQueue = nullptr;
        }

        if (m_captureAppSink) {
            gst_bin_remove(GST_BIN(m_pipeline), m_captureAppSink);
            gst_object_unref(m_captureAppSink);
            m_captureAppSink = nullptr;
        }
    } else {
        // Fallback cleanup if pipeline is gone — only unref if we own the reference.
        // Elements owned by a (now-destroyed) pipeline don't need explicit unref.
        if (m_captureCapsFilter) {
            gst_object_unref(m_captureCapsFilter);
            m_captureCapsFilter = nullptr;
        }

        if (m_captureVideoConvert) {
            gst_object_unref(m_captureVideoConvert);
            m_captureVideoConvert = nullptr;
        }

        if (m_captureQueue) {
            gst_object_unref(m_captureQueue);
            m_captureQueue = nullptr;
        }

        if (m_captureAppSink) {
            gst_object_unref(m_captureAppSink);
            m_captureAppSink = nullptr;
        }
    }
}
#endif

// end of file