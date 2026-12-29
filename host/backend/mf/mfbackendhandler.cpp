#include "mfbackendhandler.h"
#include "mf_capture_manager.h"
#include "mf_device_enumerator.h"
#include "ui/videopane.h"
#include "ui/globalsetting.h"

#include <QLoggingCategory>
#include <QThread>

Q_DECLARE_LOGGING_CATEGORY(log_multimedia_backend)

namespace {

// Mirrors the identification rules used by CameraManager on the Qt/FFmpeg
// paths (Openterface / MACROSILICON / 345F descriptions), plus the USB VIDs
// embedded in the symbolic link because MF often reports the generic UVC
// product string ("USB2.0 HD UVC WebCam") as the friendly name.
bool mfInfoLooksLikeOpenterface(const MfDeviceInfo& info)
{
    const QString text = info.friendlyName + QLatin1Char('\n') + info.symbolicLink;
    return text.contains(QStringLiteral("openterface"), Qt::CaseInsensitive)
        || text.contains(QStringLiteral("macrosilicon"), Qt::CaseInsensitive)
        || text.contains(QStringLiteral("345f"), Qt::CaseInsensitive)
        || text.contains(QStringLiteral("534d"), Qt::CaseInsensitive);
}

// Choose the Openterface capture device when one can be identified. A single
// device is used even when its name is generic; otherwise an ambiguous list
// returns -1 instead of guessing (guessing is what opened the laptop webcam).
int mfPickPreferredDevice(const QList<MfDeviceInfo>& devices)
{
    for (int i = 0; i < devices.size(); ++i) {
        if (mfInfoLooksLikeOpenterface(devices[i])) {
            return i;
        }
    }
    return devices.size() == 1 ? 0 : -1;
}

} // namespace

MfBackendHandler::MfBackendHandler(QObject* parent)
    : MultimediaBackendHandler(parent)
    , captureManager_(nullptr)
    , deviceEnumerator_(nullptr)
    , graphicsVideoItem_(nullptr)
    , videoPane_(nullptr)
    , resolution_(1920, 1080)
    , framerate_(30)
    , isRecording_(false)
{
    deviceEnumerator_ = new MfDeviceEnumerator();
}

MfBackendHandler::~MfBackendHandler()
{
    cleanupCamera();
}

bool MfBackendHandler::isBackendAvailable() const
{
#ifdef Q_OS_WIN
    return true;
#else
    return false;
#endif
}

QSize MfBackendHandler::captureResolution() const
{
    return captureManager_ ? captureManager_->negotiatedResolution() : QSize();
}

int MfBackendHandler::captureFramerate() const
{
    if (!captureManager_) return 0;
    const double fps = captureManager_->negotiatedFramerate();
    return fps > 0.0 ? static_cast<int>(fps + 0.5) : 0;
}

QString MfBackendHandler::captureFormatName() const
{
    return captureManager_ ? captureManager_->negotiatedFormat() : QString();
}

void MfBackendHandler::setVideoOutput(QGraphicsVideoItem* videoOutput)
{
    disconnect(m_videoOutputConnection);
    m_videoOutputConnection = QMetaObject::Connection{};

    graphicsVideoItem_ = videoOutput;
    videoPane_ = nullptr;

    if (graphicsVideoItem_) {
        qCWarning(log_multimedia_backend) << "QGraphicsVideoItem not supported for Media Foundation backend; use VideoPane instead";
    }
}

void MfBackendHandler::setVideoOutput(VideoPane* videoPane)
{
    disconnect(m_videoOutputConnection);
    m_videoOutputConnection = QMetaObject::Connection{};

    videoPane_ = videoPane;
    graphicsVideoItem_ = nullptr;

    if (videoPane_) {
        qCDebug(log_multimedia_backend) << "VideoPane set for Media Foundation direct rendering";
        m_videoOutputConnection = connect(this, &MfBackendHandler::frameReadyImage,
                videoPane_, &VideoPane::updateVideoFrameFromImage,
                Qt::AutoConnection);
    }
}

void MfBackendHandler::setDevicePath(const QString& devicePath)
{
    devicePath_ = devicePath;
}

void MfBackendHandler::setResolution(const QSize& resolution)
{
    resolution_ = resolution;
}

void MfBackendHandler::setFramerate(int framerate)
{
    framerate_ = framerate;
}

void MfBackendHandler::startCamera()
{
    qCInfo(log_multimedia_backend) << "Media Foundation backend: starting camera";

    captureActive_ = false;
    // Never reuse a symbolic link from a previous start: after a replug a stale
    // link would either match nothing or point at the wrong device.
    deviceSymbolicLink_.clear();

    if (devicePath_.isEmpty()) {
        // Auto-select a device
        const QList<MfDeviceInfo> devices = deviceEnumerator_->enumerateVideoDevices();
        if (devices.isEmpty()) {
            qCCritical(log_multimedia_backend) << "No Media Foundation video capture devices found";
            emit backendError(QStringLiteral("No Media Foundation video capture devices found"));
            return;
        }
        const int preferred = mfPickPreferredDevice(devices);
        if (preferred < 0) {
            qCCritical(log_multimedia_backend)
                << "No Openterface camera identified among" << devices.size()
                << "Media Foundation video capture devices";
            emit backendError(QStringLiteral("No Openterface camera identified among %1 Media Foundation video devices")
                                  .arg(devices.size()));
            return;
        }
        deviceSymbolicLink_ = devices[preferred].symbolicLink;
        qCInfo(log_multimedia_backend) << "Auto-selected device:" << devices[preferred].friendlyName;
    } else if (devicePath_.startsWith("video=")) {
        // Device path is a DirectShow-style name -- look up by friendly name
        const QString targetName = devicePath_.mid(6).trimmed();
        const QList<MfDeviceInfo> devices = deviceEnumerator_->enumerateVideoDevices();
        int matched = -1;
        for (int i = 0; i < devices.size(); ++i) {
            if (devices[i].friendlyName.trimmed().compare(targetName, Qt::CaseInsensitive) == 0) {
                matched = i;
                break;
            }
        }
        if (matched < 0) {
            // Qt's camera description can differ slightly from the MF friendly
            // name. Prefer an identifiable Openterface device over guessing the
            // first entry in MF's enumeration order.
            matched = mfPickPreferredDevice(devices);
            if (matched >= 0) {
                qCWarning(log_multimedia_backend)
                    << "Could not match device name" << targetName
                    << "- using" << devices[matched].friendlyName << "instead";
            }
        }
        if (matched < 0) {
            qCCritical(log_multimedia_backend)
                << "Could not match Media Foundation video device:" << targetName;
            emit backendError(QStringLiteral("Could not find Media Foundation video device \"%1\"").arg(targetName));
            return;
        }
        deviceSymbolicLink_ = devices[matched].symbolicLink;
        qCInfo(log_multimedia_backend) << "Resolved device name to symbolic link:" << deviceSymbolicLink_;
    } else {
        // Assume it's already a symbolic link
        deviceSymbolicLink_ = devicePath_;
    }

    if (!setupCaptureSession()) {
        const QString detail = captureManager_ ? captureManager_->lastError() : QString();
        qCCritical(log_multimedia_backend) << "Failed to set up Media Foundation capture session:"
                                           << (detail.isEmpty() ? QStringLiteral("unknown error") : detail);
        emit backendError(detail.isEmpty()
                              ? QStringLiteral("Failed to set up Media Foundation capture session")
                              : QStringLiteral("Failed to set up Media Foundation capture session: %1").arg(detail));
        return;
    }

    if (!captureManager_->startCapture()) {
        const QString detail = captureManager_->lastError();
        qCCritical(log_multimedia_backend) << "Failed to start Media Foundation capture:"
                                           << (detail.isEmpty() ? QStringLiteral("unknown error") : detail);
        emit backendError(detail.isEmpty()
                              ? QStringLiteral("Failed to start Media Foundation capture")
                              : QStringLiteral("Failed to start Media Foundation capture: %1").arg(detail));
        return;
    }

    captureActive_ = true;

    // Start FPS timer — fires every 1s, emits fpsChanged with the frame count
    // from the previous interval. The capture thread increments frameCounter_
    // in onFrameReady; this timer (main thread) reads and resets it.
    if (!fpsTimer_) {
        fpsTimer_ = new QTimer(this);
        fpsTimer_->setInterval(1000);
        connect(fpsTimer_, &QTimer::timeout, this, &MfBackendHandler::onFpsTimerTick);
    }
    frameCounter_.store(0, std::memory_order_relaxed);
    fpsTimer_->start();

    qCInfo(log_multimedia_backend) << "Media Foundation camera started successfully";
}

void MfBackendHandler::stopCamera()
{
    qCInfo(log_multimedia_backend) << "Media Foundation backend: stopping camera";

    captureActive_ = false;

    if (fpsTimer_) {
        fpsTimer_->stop();
    }
    frameCounter_.store(0, std::memory_order_relaxed);
    emit fpsChanged(0.0);

    {
        QMutexLocker locker(&m_frameMutex);
        m_lastFrame = QImage();
    }

    if (captureManager_) {
        captureManager_->stopCapture();
    }
}

void MfBackendHandler::cleanupCamera()
{
    qCInfo(log_multimedia_backend) << "Media Foundation backend: cleaning up camera";

    captureActive_ = false;

    if (fpsTimer_) {
        fpsTimer_->stop();
    }
    frameCounter_.store(0, std::memory_order_relaxed);

    {
        QMutexLocker locker(&m_frameMutex);
        m_lastFrame = QImage();
    }

    if (captureManager_) {
        captureManager_->stopCapture();
        captureManager_->deleteLater();
        captureManager_ = nullptr;
    }

    disconnect(m_videoOutputConnection);
    m_videoOutputConnection = QMetaObject::Connection{};
    graphicsVideoItem_ = nullptr;
    videoPane_ = nullptr;
}

bool MfBackendHandler::setupCaptureSession()
{
    if (captureManager_) {
        cleanupCamera();
    }

    captureManager_ = new MfCaptureManager(this);

    connect(captureManager_, &MfCaptureManager::frameReady,
            this, &MfBackendHandler::onFrameReady);
    connect(captureManager_, &MfCaptureManager::captureError,
            this, &MfBackendHandler::onCaptureError);
    connect(captureManager_, &MfCaptureManager::deviceDisconnected,
            this, &MfBackendHandler::onDeviceDisconnected);

    if (!captureManager_->initialize(deviceSymbolicLink_, resolution_, framerate_)) {
        qCCritical(log_multimedia_backend) << "Failed to initialize capture manager";
        return false;
    }

    return true;
}

bool MfBackendHandler::startRecording(const QString& outputPath, const QString& format, int videoBitrate)
{
    Q_UNUSED(outputPath);
    Q_UNUSED(format);
    Q_UNUSED(videoBitrate);
    qCWarning(log_multimedia_backend) << "Recording not yet implemented for Media Foundation backend";
    return false;
}

bool MfBackendHandler::stopRecording()
{
    if (isRecording_) {
        isRecording_ = false;
        return true;
    }
    return false;
}

bool MfBackendHandler::isRecording() const
{
    return isRecording_;
}

QStringList MfBackendHandler::getAvailableHardwareAccelerations() const
{
    return QStringList() << "cpu";
}

void MfBackendHandler::onFrameReady(const QImage& frame)
{
    frameCounter_.fetch_add(1, std::memory_order_relaxed);

    if (!frame.isNull()) {
        {
            QMutexLocker locker(&m_frameMutex);
            m_lastFrame = frame;
        }
        // The base class signal keeps CameraManager's frame-alive timestamp and
        // the frame-timeout watchdog happy (Media Foundation renders outside the
        // Qt graphics path, exactly like the GStreamer overlay case).
        emit frameReceived();
    }

    emit frameReadyImage(frame);
}

QImage MfBackendHandler::latestFrame() const
{
    QMutexLocker locker(&m_frameMutex);
    return m_lastFrame;
}

void MfBackendHandler::onFpsTimerTick()
{
    // exchange() atomically reads and resets the counter in one operation,
    // so frames that arrive between the read and the next tick aren't lost.
    const qint64 frames = frameCounter_.exchange(0, std::memory_order_relaxed);
    // Timer interval is 1000 ms, so frames == fps directly.
    emit fpsChanged(static_cast<double>(frames));
}

void MfBackendHandler::onCaptureError(const QString& error)
{
    qCWarning(log_multimedia_backend) << "Media Foundation capture error:" << error;
    captureActive_ = false;
    emit backendError(error);
}

void MfBackendHandler::onDeviceDisconnected()
{
    qCWarning(log_multimedia_backend) << "Media Foundation device disconnected";
    emit backendWarning("Device disconnected");
    stopCamera();
}
