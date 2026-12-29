#ifndef MFBACKENDHANDLER_H
#define MFBACKENDHANDLER_H

#include "host/multimediabackend.h"
#include <QMediaCaptureSession>
#include <QGraphicsVideoItem>
#include <QCameraFormat>
#include <QSize>
#include <QMetaObject>
#include <QTimer>
#include <QImage>
#include <QMutex>
#include <atomic>
#include <memory>

// Forward declarations
class MfCaptureManager;
class MfDeviceEnumerator;
class VideoPane;

class MfBackendHandler : public MultimediaBackendHandler
{
    Q_OBJECT

public:
    explicit MfBackendHandler(QObject* parent = nullptr);
    ~MfBackendHandler() override;

    MultimediaBackendType getBackendType() const override { return MultimediaBackendType::MediaFoundation; }
    QString getBackendName() const override { return "Media Foundation"; }
    bool isBackendAvailable() const override;

    QSize captureResolution() const override;
    int captureFramerate() const override;
    QString captureFormatName() const override;

    void startCamera() override;
    void stopCamera() override;
    void cleanupCamera() override;

    bool startRecording(const QString& outputPath, const QString& format = "mp4", int videoBitrate = 2000000) override;
    bool stopRecording() override;
    bool isRecording() const override;

    QStringList getAvailableHardwareAccelerations() const override;

    void setVideoOutput(QGraphicsVideoItem* videoOutput);
    void setVideoOutput(VideoPane* videoPane);
    void setDevicePath(const QString& devicePath);
    void setResolution(const QSize& resolution);
    void setFramerate(int framerate);

    // True after startCamera() opened the device and started the capture
    // thread; false before start, after a failed start, and after
    // stopCamera()/cleanupCamera(). startCamera() is void (base interface),
    // so CameraManager uses this to avoid reporting an active camera on failure.
    bool isCaptureActive() const { return captureActive_; }

    // Media Foundation is the only backend that hands frames over as QImage
    // only, so the handler is the single place that owns the latest frame.
    // CameraManager asks for it when a screenshot / has_frame probe arrives.
    QImage latestFrame() const;

signals:
    void frameReadyImage(const QImage& frame);

private slots:
    void onFrameReady(const QImage& frame);
    void onCaptureError(const QString& error);
    void onDeviceDisconnected();
    void onFpsTimerTick();

private:
    bool setupCaptureSession();
    void connectToVideoOutput();

    MfCaptureManager* captureManager_;
    MfDeviceEnumerator* deviceEnumerator_;
    QGraphicsVideoItem* graphicsVideoItem_;
    VideoPane* videoPane_;
    QMetaObject::Connection m_videoOutputConnection;
    QString devicePath_;
    QString deviceSymbolicLink_;
    QSize resolution_;
    int framerate_;
    bool isRecording_;
    bool captureActive_ = false;

    // FPS tracking. onFrameReady runs on the capture thread, so the counter
    // must be atomic. The timer fires on the main thread to read and reset it.
    QTimer* fpsTimer_ = nullptr;
    std::atomic<qint64> frameCounter_{0};

    // Last frame handed to onFrameReady. Guarded because the MCP tool handlers
    // and the capture thread can both touch it.
    mutable QMutex m_frameMutex;
    QImage m_lastFrame;
};

#endif // MFBACKENDHANDLER_H
