#ifndef MF_CAPTURE_MANAGER_H
#define MF_CAPTURE_MANAGER_H

#include <QObject>
#include <QThread>
#include <QImage>
#include <QMutex>
#include <QSize>
#include <QString>
#include <atomic>

// Forward declarations
struct IMFMediaSource;
struct IMFSourceReader;
class MfFrameProcessor;

class MfCaptureThread : public QThread {
    Q_OBJECT

public:
    explicit MfCaptureThread(QObject* parent = nullptr);
    void setRunning(bool running);
    void setSourceReader(IMFSourceReader* reader);
    void setFrameProcessor(MfFrameProcessor* processor);
    // When set, the thread checks this flag before converting a sample: while
    // the GUI still has an unconsumed frame pending, the sample is dropped
    // without decoding/scaling it. Keeps latency bounded and avoids burning CPU
    // on frames nobody will see.
    void setBackpressureFlag(std::atomic<bool>* flag);

signals:
    void frameReady(const QImage& frame);
    void captureError(const QString& error);
    void deviceDisconnected();

protected:
    void run() override;

private:
    IMFSourceReader* sourceReader_;
    MfFrameProcessor* frameProcessor_;
    std::atomic<bool> running_;
    std::atomic<bool>* backpressureFlag_;
};

class MfCaptureManager : public QObject {
    Q_OBJECT

public:
    explicit MfCaptureManager(QObject* parent = nullptr);
    ~MfCaptureManager();

    bool initialize(const QString& deviceSymbolicLink, const QSize& resolution, int framerate);
    bool startCapture();
    void stopCapture();
    bool isCapturing() const;

    // Human-readable reason for the last initialize()/startCapture() failure.
    // Empty when the last call succeeded (or no failure has been recorded yet).
    QString lastError() const { return lastError_; }

    // Actual mode handed back by Media Foundation after negotiation (what the
    // device is really producing, which may differ from what was requested).
    QSize negotiatedResolution() const { return negotiatedResolution_; }
    QString negotiatedFormat() const { return negotiatedFormat_; }
    double negotiatedFramerate() const { return negotiatedFramerate_; }

signals:
    void frameReady(const QImage& frame);
    void captureError(const QString& error);
    void deviceDisconnected();

private:
    void cleanupMediaFoundation();
    // Runs on the capture thread. Keeps only the newest frame and posts at most
    // one delivery to the manager's (main) thread — latest-frame backpressure.
    void onFrameFromThread(const QImage& frame);
    void deliverPendingFrame();

    IMFMediaSource* mediaSource_;
    IMFSourceReader* sourceReader_;
    MfCaptureThread* captureThread_;
    MfFrameProcessor* frameProcessor_;
    QSize resolution_;
    int framerate_;
    bool initialized_;
    QString lastError_;

    // COM / Media Foundation are process-wide per-thread resources. Only
    // release them if this manager actually acquired them, so cleanup stays
    // balanced when initialize() fails early or is never called at all
    // (e.g. RPC_E_CHANGED_MODE means COM was already initialized elsewhere).
    bool comInitialized_ = false;
    bool mfStarted_ = false;

    QSize negotiatedResolution_;
    QString negotiatedFormat_;
    double negotiatedFramerate_;

    QMutex frameMutex_;
    QImage pendingFrame_;
    std::atomic<bool> framePending_;
};

#endif // MF_CAPTURE_MANAGER_H
