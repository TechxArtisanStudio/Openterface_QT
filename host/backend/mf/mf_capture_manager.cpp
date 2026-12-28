#include "mf_capture_manager.h"
#include "mf_frame_processor.h"

#ifdef Q_OS_WIN
#include <windows.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>

#pragma comment(lib, "mf.lib")
#pragma comment(lib, "mfplat.lib")
#pragma comment(lib, "mfuuid.lib")
#pragma comment(lib, "mfreadwrite.lib")
#pragma comment(lib, "ole32.lib")
#endif

#include <QDebug>
#include <QLoggingCategory>

#include <algorithm>
#include <cmath>
#include <vector>

Q_DECLARE_LOGGING_CATEGORY(log_multimedia_backend)

#ifdef Q_OS_WIN
namespace {

// MinGW-w64 v9 headers (the GCC 11.2 toolchain bundled with Qt 6.6.3 on
// Windows) declare MFVideoFormat_NV12/I420 but not MFVideoFormat_NV21, so
// spell out the subtype GUID instead of relying on the SDK name.
const GUID kSubtypeNV21 = {
    0x3132564e, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71}
};

QString mfSubtypeName(const GUID& subtype)
{
    if (IsEqualGUID(subtype, MFVideoFormat_RGB24)) return QStringLiteral("RGB24");
    if (IsEqualGUID(subtype, MFVideoFormat_RGB32)) return QStringLiteral("RGB32");
    if (IsEqualGUID(subtype, MFVideoFormat_NV12))  return QStringLiteral("NV12");
    if (IsEqualGUID(subtype, MFVideoFormat_YUY2))  return QStringLiteral("YUY2");
    if (IsEqualGUID(subtype, MFVideoFormat_MJPG))  return QStringLiteral("MJPG");
    if (IsEqualGUID(subtype, MFVideoFormat_H264))  return QStringLiteral("H264");
    if (IsEqualGUID(subtype, kSubtypeNV21))        return QStringLiteral("NV21");
    if (IsEqualGUID(subtype, MFVideoFormat_I420))  return QStringLiteral("I420");
    return QStringLiteral("unknown");
}

// Subtypes the frame processor can actually consume.
bool mfSubtypeSupported(const GUID& subtype)
{
    return IsEqualGUID(subtype, MFVideoFormat_RGB24)
        || IsEqualGUID(subtype, MFVideoFormat_RGB32)
        || IsEqualGUID(subtype, MFVideoFormat_NV12)
        || IsEqualGUID(subtype, MFVideoFormat_YUY2)
        || IsEqualGUID(subtype, MFVideoFormat_MJPG);
}

// Tie-break for equal frame rate: prefer a format that needs no JPEG decode,
// and among raw formats prefer the one with the cheapest conversion.
int mfSubtypePriority(const GUID& subtype)
{
    if (IsEqualGUID(subtype, MFVideoFormat_NV12)) return 5;
    if (IsEqualGUID(subtype, MFVideoFormat_YUY2)) return 4;
    if (IsEqualGUID(subtype, MFVideoFormat_RGB32)) return 3;
    if (IsEqualGUID(subtype, MFVideoFormat_RGB24)) return 3;
    if (IsEqualGUID(subtype, MFVideoFormat_MJPG)) return 2;
    return 0;
}

// Media Foundation symbolic links carry an interface GUID suffix that differs
// between DirectShow-style paths ({65e8773d...}) and the MF device enumerator
// ({e5323777...}), so compare only the device instance part (everything before
// "#{"), case-insensitively.
QString mfDeviceInstanceKey(const QString& path)
{
    QString key = path.trimmed();
    key.replace(QLatin1Char('/'), QLatin1Char('\\'));
    const int guidPos = key.indexOf(QStringLiteral("#{"));
    if (guidPos >= 0) {
        key.truncate(guidPos);
    }
    return key.toLower();
}

// Same identification rules CameraManager uses for Openterface devices on the
// Qt/FFmpeg paths (friendly name markers), extended to the USB VID/PID embedded
// in the symbolic link because MF often reports the generic UVC product string
// ("USB2.0 HD UVC WebCam") instead of the Openterface name.
bool mfDeviceLooksLikeOpenterface(const QString& name, const QString& link)
{
    static const QString kMarkers[] = {
        QStringLiteral("openterface"),
        QStringLiteral("macrosilicon"),
        QStringLiteral("345f"),
        QStringLiteral("534d"),
    };
    const QString text = name + QLatin1Char('\n') + link;
    for (const QString& marker : kMarkers) {
        if (text.contains(marker, Qt::CaseInsensitive)) {
            return true;
        }
    }
    return false;
}

double mfRatioToDouble(UINT32 num, UINT32 den)
{
    if (num == 0 || den == 0) return 0.0;
    return static_cast<double>(num) / static_cast<double>(den);
}

// Score used to rank native modes by frame rate: highest rate up to ~60 fps
// wins; modes above 60 fps are only used when nothing <= 60 exists (and then
// the lowest such rate wins, to keep CPU load reasonable). Unknown fps ranks
// last.
double mfFpsScore(double fps)
{
    if (fps <= 0.0) return -1.0;
    if (fps <= 60.5) return 1000.0 + fps;
    return 1000.0 - (fps - 60.0);
}

HRESULT mfMakeMediaType(const GUID& subtype, const QSize& size,
                        UINT32 fpsNum, UINT32 fpsDen, IMFMediaType** out)
{
    IMFMediaType* mediaType = nullptr;
    HRESULT hr = MFCreateMediaType(&mediaType);
    if (FAILED(hr)) return hr;

    hr = mediaType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    if (SUCCEEDED(hr)) hr = mediaType->SetGUID(MF_MT_SUBTYPE, subtype);
    if (SUCCEEDED(hr) && size.isValid() && size.width() > 0 && size.height() > 0) {
        hr = MFSetAttributeSize(mediaType, MF_MT_FRAME_SIZE,
                                static_cast<UINT32>(size.width()),
                                static_cast<UINT32>(size.height()));
    }
    if (SUCCEEDED(hr) && fpsNum > 0 && fpsDen > 0) {
        hr = MFSetAttributeRatio(mediaType, MF_MT_FRAME_RATE, fpsNum, fpsDen);
    }
    if (SUCCEEDED(hr)) {
        hr = MFSetAttributeRatio(mediaType, MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
    }
    if (FAILED(hr)) {
        mediaType->Release();
        return hr;
    }
    *out = mediaType;
    return S_OK;
}

} // namespace
#endif

// MfCaptureThread implementation

MfCaptureThread::MfCaptureThread(QObject* parent)
    : QThread(parent)
    , sourceReader_(nullptr)
    , frameProcessor_(nullptr)
    , running_(false)
    , backpressureFlag_(nullptr)
{
}

void MfCaptureThread::setRunning(bool running)
{
    running_ = running;
}

void MfCaptureThread::setSourceReader(IMFSourceReader* reader)
{
    sourceReader_ = reader;
}

void MfCaptureThread::setFrameProcessor(MfFrameProcessor* processor)
{
    frameProcessor_ = processor;
}

void MfCaptureThread::setBackpressureFlag(std::atomic<bool>* flag)
{
    backpressureFlag_ = flag;
}

void MfCaptureThread::run()
{
#ifndef Q_OS_WIN
    qCWarning(log_multimedia_backend) << "Media Foundation capture thread not available on non-Windows";
    return;
#else
    qCInfo(log_multimedia_backend) << "Media Foundation capture thread started";

    if (!sourceReader_ || !frameProcessor_) {
        qCCritical(log_multimedia_backend) << "Source reader or frame processor not set";
        emit captureError("Source reader or frame processor not set");
        return;
    }

    int consecutiveFailures = 0;
    const int maxConsecutiveFailures = 20;
    int framesProcessed = 0;
    int framesSkipped = 0;

    while (running_.load()) {
        DWORD streamIndex = 0;
        DWORD flags = 0;
        LONGLONG timeStamp = 0;
        IMFSample* sample = nullptr;

        HRESULT hr = sourceReader_->ReadSample(
            MF_SOURCE_READER_FIRST_VIDEO_STREAM,
            0,
            &streamIndex,
            &flags,
            &timeStamp,
            &sample
        );

        if (FAILED(hr)) {
            qCWarning(log_multimedia_backend) << "ReadSample failed:" << Qt::hex << hr;
            consecutiveFailures++;
            if (consecutiveFailures >= maxConsecutiveFailures) {
                emit captureError("Too many consecutive read failures");
                emit deviceDisconnected();
                break;
            }
            msleep(10);
            continue;
        }

        if (flags & MF_SOURCE_READERF_ENDOFSTREAM) {
            qCInfo(log_multimedia_backend) << "End of stream reached";
            break;
        }

        if (flags & MF_SOURCE_READERF_STREAMTICK) {
            qCDebug(log_multimedia_backend) << "Stream tick received (gap in stream)";
            continue;
        }

        if (!sample) {
            consecutiveFailures++;
            continue;
        }

        consecutiveFailures = 0;

        // Latest-frame backpressure: if the main thread still hasn't consumed
        // the previous frame, drop this sample before decoding/scaling it.
        if (backpressureFlag_ && backpressureFlag_->load(std::memory_order_acquire)) {
            framesSkipped++;
            sample->Release();
            if (framesSkipped % 300 == 0) {
                qCDebug(log_multimedia_backend) << "Dropped" << framesSkipped
                                                << "stale frames (GUI still busy)";
            }
            continue;
        }

        // Get the first buffer from the sample
        IMFMediaBuffer* buffer = nullptr;
        hr = sample->GetBufferByIndex(0, &buffer);
        if (SUCCEEDED(hr) && buffer) {
            BYTE* data = nullptr;
            DWORD maxLength = 0;
            DWORD currentLength = 0;

            hr = buffer->Lock(&data, &maxLength, &currentLength);
            if (SUCCEEDED(hr) && data && currentLength > 0) {
                QImage image = frameProcessor_->processFrame(data, currentLength);
                if (!image.isNull()) {
                    emit frameReady(image);
                    framesProcessed++;
                }

                buffer->Unlock();
            }

            buffer->Release();
        }

        sample->Release();

        if (framesProcessed % 60 == 0 && framesProcessed > 0) {
            qCInfo(log_multimedia_backend) << "Frames processed:" << framesProcessed
                                           << "skipped:" << framesSkipped;
        }
    }

    qCInfo(log_multimedia_backend) << "Media Foundation capture thread finished, processed"
                                   << framesProcessed << "frames, skipped" << framesSkipped;
#endif
}

// MfCaptureManager implementation

MfCaptureManager::MfCaptureManager(QObject* parent)
    : QObject(parent)
    , mediaSource_(nullptr)
    , sourceReader_(nullptr)
    , captureThread_(nullptr)
    , frameProcessor_(nullptr)
    , framerate_(30)
    , initialized_(false)
    , negotiatedFramerate_(0.0)
    , framePending_(false)
{
}

MfCaptureManager::~MfCaptureManager()
{
    stopCapture();
    cleanupMediaFoundation();
}

bool MfCaptureManager::initialize(const QString& deviceSymbolicLink, const QSize& resolution, int framerate)
{
#ifndef Q_OS_WIN
    Q_UNUSED(deviceSymbolicLink);
    Q_UNUSED(resolution);
    Q_UNUSED(framerate);
    qCWarning(log_multimedia_backend) << "Media Foundation is only available on Windows";
    return false;
#else
    qCInfo(log_multimedia_backend) << "Initializing Media Foundation capture:"
                                   << deviceSymbolicLink
                                   << resolution << "@" << framerate;

    resolution_ = resolution;
    framerate_ = framerate;
    negotiatedResolution_ = QSize();
    negotiatedFormat_.clear();
    negotiatedFramerate_ = 0.0;
    lastError_.clear();

    // Release anything left over from a previous initialize() call so the
    // COM/MF reference counts below start from a clean, balanced state.
    cleanupMediaFoundation();

    HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (FAILED(hr) && hr != RPC_E_CHANGED_MODE) {
        qCCritical(log_multimedia_backend) << "Failed to initialize COM:" << Qt::hex << hr;
        lastError_ = QStringLiteral("Failed to initialize COM");
        return false;
    }
    // S_FALSE means COM was already initialized on this thread with the same
    // apartment model and still has to be balanced by CoUninitialize().
    // RPC_E_CHANGED_MODE means this call did not initialize COM and must not
    // release it either.
    comInitialized_ = SUCCEEDED(hr);

    hr = MFStartup(MF_VERSION, MFSTARTUP_NOSOCKET);
    if (FAILED(hr)) {
        qCCritical(log_multimedia_backend) << "Failed to start Media Foundation:" << Qt::hex << hr;
        lastError_ = QStringLiteral("Failed to start Media Foundation");
        cleanupMediaFoundation();
        return false;
    }
    mfStarted_ = true;

    // Activate the media source for the requested symbolic link.
    //
    // MFEnumDeviceSources ignores MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_SYMBOLIC_LINK
    // and returns every video capture device, so activating activates[0] opened
    // whatever Windows enumerates first (typically the built-in laptop webcam)
    // instead of the selected Openterface device. Enumerate all devices and pick
    // the one whose symbolic link matches the requested device instance.
    IMFAttributes* attributes = nullptr;
    hr = MFCreateAttributes(&attributes, 1);
    if (FAILED(hr)) {
        qCCritical(log_multimedia_backend) << "Failed to create activation attributes:" << Qt::hex << hr;
        lastError_ = QStringLiteral("Failed to create Media Foundation attributes");
        cleanupMediaFoundation();
        return false;
    }

    hr = attributes->SetGUID(
        MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE,
        MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_GUID
    );
    if (FAILED(hr)) {
        qCCritical(log_multimedia_backend) << "Failed to set source type:" << Qt::hex << hr;
        lastError_ = QStringLiteral("Failed to set Media Foundation source type");
        attributes->Release();
        cleanupMediaFoundation();
        return false;
    }

    UINT32 count = 0;
    IMFActivate** activates = nullptr;
    hr = MFEnumDeviceSources(attributes, &activates, &count);
    if (FAILED(hr)) {
        qCCritical(log_multimedia_backend) << "Failed to enumerate video devices:" << Qt::hex << hr;
        lastError_ = QStringLiteral("Failed to enumerate Media Foundation video devices");
        attributes->Release();
        cleanupMediaFoundation();
        return false;
    }
    if (count == 0 || !activates) {
        qCCritical(log_multimedia_backend) << "No Media Foundation video devices found";
        lastError_ = QStringLiteral("No Media Foundation video devices found");
        if (activates) {
            CoTaskMemFree(activates);
        }
        attributes->Release();
        cleanupMediaFoundation();
        return false;
    }

    const QString requestedKey = mfDeviceInstanceKey(deviceSymbolicLink);
    int matchedIndex = -1;
    int preferredIndex = -1;
    QString matchedName;
    QString selectedLink;
    QString preferredName;
    QString preferredLink;
    QString firstDeviceName;
    QString firstDeviceLink;
    for (UINT32 i = 0; i < count; ++i) {
        if (!activates[i]) {
            continue;
        }

        QString link;
        wchar_t* linkPtr = nullptr;
        UINT32 linkLength = 0;
        if (SUCCEEDED(activates[i]->GetAllocatedString(
                MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_SYMBOLIC_LINK,
                &linkPtr, &linkLength)) && linkPtr) {
            link = QString::fromWCharArray(linkPtr);
            CoTaskMemFree(linkPtr);
        }

        QString name;
        wchar_t* namePtr = nullptr;
        UINT32 nameLength = 0;
        if (SUCCEEDED(activates[i]->GetAllocatedString(
                MF_DEVSOURCE_ATTRIBUTE_FRIENDLY_NAME,
                &namePtr, &nameLength)) && namePtr) {
            name = QString::fromWCharArray(namePtr);
            CoTaskMemFree(namePtr);
        }

        // Per-device enumeration is debug-level; only the chosen device is
        // logged at info level below (and the full list shows up in debug logs
        // when a match fails and needs diagnosis).
        qCDebug(log_multimedia_backend) << "Media Foundation video device" << i << ":"
                                        << name << "->" << link;

        if (i == 0) {
            firstDeviceName = name;
            firstDeviceLink = link;
        }

        if (preferredIndex < 0 && mfDeviceLooksLikeOpenterface(name, link)) {
            preferredIndex = static_cast<int>(i);
            preferredName = name;
            preferredLink = link;
        }

        if (matchedIndex < 0 && !requestedKey.isEmpty()
            && mfDeviceInstanceKey(link) == requestedKey) {
            matchedIndex = static_cast<int>(i);
            matchedName = name;
            selectedLink = link;
        }
    }

    if (matchedIndex < 0 && requestedKey.isEmpty()) {
        // No device was requested (DeviceManager had no camera path). Prefer
        // an identifiable Openterface capture device over MF's enumeration
        // order, which on laptops starts with the built-in webcam. Only fall
        // back to the sole device when there is nothing to choose between.
        if (preferredIndex >= 0) {
            matchedIndex = preferredIndex;
            matchedName = preferredName;
            selectedLink = preferredLink;
            qCWarning(log_multimedia_backend)
                << "No device symbolic link requested, using preferred Openterface device"
                << matchedName << "->" << selectedLink;
        } else if (count == 1) {
            matchedIndex = 0;
            matchedName = firstDeviceName;
            selectedLink = firstDeviceLink;
            qCWarning(log_multimedia_backend)
                << "No device symbolic link requested, using the only Media Foundation video device"
                << matchedName << "->" << selectedLink;
        }
    }

    if (matchedIndex < 0) {
        if (!requestedKey.isEmpty()) {
            qCCritical(log_multimedia_backend)
                << "Requested video device not found in Media Foundation enumeration:"
                << deviceSymbolicLink;
            lastError_ = QStringLiteral("Requested video device not found: %1").arg(deviceSymbolicLink);
        } else {
            qCCritical(log_multimedia_backend)
                << "No Openterface video device identified among" << count
                << "Media Foundation video devices";
            lastError_ = QStringLiteral("No Openterface video device found among %1 Media Foundation device(s)")
                             .arg(count);
        }
        for (UINT32 i = 0; i < count; i++) {
            if (activates[i]) activates[i]->Release();
        }
        CoTaskMemFree(activates);
        attributes->Release();
        cleanupMediaFoundation();
        return false;
    }

    qCInfo(log_multimedia_backend) << "Opening Media Foundation video device" << matchedIndex
                                   << ":" << matchedName << "->" << selectedLink;

    hr = activates[matchedIndex]->ActivateObject(IID_PPV_ARGS(&mediaSource_));
    if (FAILED(hr)) {
        qCCritical(log_multimedia_backend) << "Failed to activate media source:" << Qt::hex << hr;
        lastError_ = QStringLiteral("Failed to activate video device %1").arg(matchedName);
        for (UINT32 i = 0; i < count; i++) {
            if (activates[i]) activates[i]->Release();
        }
        CoTaskMemFree(activates);
        attributes->Release();
        cleanupMediaFoundation();
        return false;
    }

    for (UINT32 i = 0; i < count; i++) {
        if (activates[i]) activates[i]->Release();
    }
    CoTaskMemFree(activates);
    attributes->Release();

    // Create source reader
    hr = MFCreateSourceReaderFromMediaSource(mediaSource_, nullptr, &sourceReader_);
    if (FAILED(hr)) {
        qCCritical(log_multimedia_backend) << "Failed to create source reader:" << Qt::hex << hr;
        lastError_ = QStringLiteral("Failed to create Media Foundation source reader");
        cleanupMediaFoundation();
        return false;
    }

    // Enumerate the native modes once. The previous negotiation tried
    // "subtype x mode" in a fixed order: if RGB24@requested-fps failed, the
    // next attempt was RGB24@auto, which the device happily accepts at its
    // default 30 fps — and the loop stopped before NV12/YUY2/MJPG at the
    // requested rate were ever tried. It also never allowed MJPEG, which is
    // the only format bridge chips like MS2109 use for 1080p60 over USB 2.0.
    // Here we read the real mode list, rank it (requested resolution first,
    // then highest fps up to 60, then cheapest format) and pin the
    // SourceReader output to the chosen native mode.
    struct NativeMode {
        GUID subtype = GUID_NULL;
        QSize size;
        UINT32 fpsNum = 0;
        UINT32 fpsDen = 0;
        QString formatName;

        double fps() const { return mfRatioToDouble(fpsNum, fpsDen); }
    };

    std::vector<NativeMode> nativeModes;
    {
        IMFMediaType* nativeType = nullptr;
        for (DWORD idx = 0; idx < 256; ++idx) {
            if (FAILED(sourceReader_->GetNativeMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM, idx, &nativeType))
                || !nativeType) {
                break;
            }

            GUID major = GUID_NULL;
            GUID subtype = GUID_NULL;
            if (SUCCEEDED(nativeType->GetGUID(MF_MT_MAJOR_TYPE, &major))
                && IsEqualGUID(major, MFMediaType_Video)
                && SUCCEEDED(nativeType->GetGUID(MF_MT_SUBTYPE, &subtype))) {
                UINT32 w = 0, h = 0;
                UINT32 num = 0, den = 0;
                MFGetAttributeSize(nativeType, MF_MT_FRAME_SIZE, &w, &h);
                MFGetAttributeRatio(nativeType, MF_MT_FRAME_RATE, &num, &den);

                const QString name = mfSubtypeName(subtype);
                qCInfo(log_multimedia_backend) << "Native media type" << idx << ":"
                                               << name << QSize(static_cast<int>(w), static_cast<int>(h))
                                               << "@" << num << "/" << den
                                               << "(" << mfRatioToDouble(num, den) << "fps)";

                if (w > 0 && h > 0 && mfSubtypeSupported(subtype)) {
                    NativeMode mode;
                    mode.subtype = subtype;
                    mode.size = QSize(static_cast<int>(w), static_cast<int>(h));
                    mode.fpsNum = num;
                    mode.fpsDen = den;
                    mode.formatName = name;
                    nativeModes.push_back(mode);
                }
            }
            nativeType->Release();
            nativeType = nullptr;
        }
    }

    bool typeSet = false;

    if (!nativeModes.empty()) {
        // Keep only exact requested-resolution modes if the device offers them.
        // If it does not, fall back to the largest available resolution (the
        // old "auto size" behaviour) rather than mixing resolutions and
        // picking a tiny 60 fps mode over a 1080p one.
        std::vector<NativeMode> pool;
        if (resolution.isValid() && resolution.width() > 0 && resolution.height() > 0) {
            for (const auto& mode : nativeModes) {
                if (mode.size == resolution) pool.push_back(mode);
            }
        }
        if (pool.empty()) {
            QSize largest(0, 0);
            qint64 largestArea = -1;
            for (const auto& mode : nativeModes) {
                const qint64 area = static_cast<qint64>(mode.size.width()) * mode.size.height();
                if (area > largestArea) {
                    largestArea = area;
                    largest = mode.size;
                }
            }
            for (const auto& mode : nativeModes) {
                if (mode.size == largest) pool.push_back(mode);
            }
        }

        std::stable_sort(pool.begin(), pool.end(), [](const NativeMode& a, const NativeMode& b) {
            const double sa = mfFpsScore(a.fps());
            const double sb = mfFpsScore(b.fps());
            if (std::abs(sa - sb) > 1e-6) return sa > sb;

            const int pa = mfSubtypePriority(a.subtype);
            const int pb = mfSubtypePriority(b.subtype);
            if (pa != pb) return pa > pb;

            const qint64 areaA = static_cast<qint64>(a.size.width()) * a.size.height();
            const qint64 areaB = static_cast<qint64>(b.size.width()) * b.size.height();
            return areaA > areaB;
        });

        for (const auto& cand : pool) {
            IMFMediaType* mediaType = nullptr;
            hr = mfMakeMediaType(cand.subtype, cand.size, cand.fpsNum, cand.fpsDen, &mediaType);
            if (FAILED(hr) || !mediaType) {
                continue;
            }

            hr = sourceReader_->SetCurrentMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM, nullptr, mediaType);
            mediaType->Release();
            if (FAILED(hr)) {
                qCDebug(log_multimedia_backend) << "Native mode rejected:" << cand.formatName
                                                << cand.size << "@" << cand.fpsNum << "/" << cand.fpsDen
                                                << Qt::hex << hr;
                continue;
            }

            // Verify what the reader actually took. Accepting a different mode
            // silently is exactly how the old code ended up at 30 fps.
            IMFMediaType* current = nullptr;
            if (SUCCEEDED(sourceReader_->GetCurrentMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM, &current))
                && current) {
                GUID major = GUID_NULL, subtype = GUID_NULL;
                UINT32 w = 0, h = 0, num = 0, den = 0;
                current->GetGUID(MF_MT_MAJOR_TYPE, &major);
                current->GetGUID(MF_MT_SUBTYPE, &subtype);
                MFGetAttributeSize(current, MF_MT_FRAME_SIZE, &w, &h);
                MFGetAttributeRatio(current, MF_MT_FRAME_RATE, &num, &den);
                current->Release();

                const double gotFps = mfRatioToDouble(num, den);
                const bool sizeOk = (w == static_cast<UINT32>(cand.size.width())
                                     && h == static_cast<UINT32>(cand.size.height()));
                const bool subtypeOk = IsEqualGUID(subtype, cand.subtype);
                const bool fpsOk = (cand.fps() <= 0.0) || (std::abs(gotFps - cand.fps()) < 0.05);
                if (IsEqualGUID(major, MFMediaType_Video) && sizeOk && subtypeOk && fpsOk) {
                    typeSet = true;
                    negotiatedResolution_ = QSize(static_cast<int>(w), static_cast<int>(h));
                    negotiatedFormat_ = mfSubtypeName(subtype);
                    negotiatedFramerate_ = gotFps;
                    qCInfo(log_multimedia_backend) << "Media type set successfully:" << negotiatedFormat_
                                                   << negotiatedResolution_ << "@"
                                                   << num << "/" << den;
                    break;
                }
                qCWarning(log_multimedia_backend) << "Negotiated mode mismatch, tried"
                                                  << cand.formatName << cand.size
                                                  << "@" << cand.fpsNum << "/" << cand.fpsDen
                                                  << "got" << mfSubtypeName(subtype) << QSize(w, h)
                                                  << "@" << num << "/" << den;
            }
        }
    }

    // Fallback for readers that do not enumerate native types (or when the
    // pinned native modes were all rejected): step down from the requested
    // mode, trying the requested frame rate across all formats first, then
    // auto frame rate across all formats, then auto size. Include MJPG so
    // bridge chips can still reach their high-rate mode.
    if (!typeSet) {
        struct FormatEntry {
            GUID subtype;
            const char* name;
        };
        const FormatEntry formats[] = {
            { MFVideoFormat_RGB24, "RGB24" },
            { MFVideoFormat_NV12,  "NV12"  },
            { MFVideoFormat_YUY2,  "YUY2"  },
            { MFVideoFormat_MJPG,  "MJPG"  },
        };

        struct ModeEntry {
            QSize size;
            int fps;
            const char* label;
        };
        const ModeEntry modes[] = {
            { resolution, framerate, "requested size and fps" },
            { resolution, 0,         "requested size, auto fps" },
            { QSize(),    0,         "auto size and fps" },
        };

        IMFMediaType* mediaType = nullptr;
        if (FAILED(MFCreateMediaType(&mediaType)) || !mediaType) {
            qCCritical(log_multimedia_backend) << "Failed to create media type";
            lastError_ = QStringLiteral("Failed to create Media Foundation media type");
            cleanupMediaFoundation();
            return false;
        }
        mediaType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);

        // Modes outer, formats inner: never drop to "auto fps" on the first
        // format before the requested fps was tried on the others.
        for (const auto& mode : modes) {
            for (const auto& entry : formats) {
                mediaType->SetGUID(MF_MT_SUBTYPE, entry.subtype);
                if (mode.size.isValid() && mode.size.width() > 0 && mode.size.height() > 0) {
                    MFSetAttributeSize(mediaType, MF_MT_FRAME_SIZE,
                                       static_cast<UINT32>(mode.size.width()),
                                       static_cast<UINT32>(mode.size.height()));
                } else {
                    mediaType->DeleteItem(MF_MT_FRAME_SIZE);
                }
                if (mode.fps > 0) {
                    MFSetAttributeRatio(mediaType, MF_MT_FRAME_RATE, static_cast<UINT32>(mode.fps), 1);
                } else {
                    mediaType->DeleteItem(MF_MT_FRAME_RATE);
                }
                MFSetAttributeRatio(mediaType, MF_MT_PIXEL_ASPECT_RATIO, 1, 1);

                hr = sourceReader_->SetCurrentMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM, nullptr, mediaType);
                if (SUCCEEDED(hr)) {
                    typeSet = true;
                    qCInfo(log_multimedia_backend) << "Media type set successfully:" << entry.name
                                                   << "(" << mode.label << ")";
                    break;
                }
                qCDebug(log_multimedia_backend) << "Media type rejected:" << entry.name
                                                << "(" << mode.label << ")" << Qt::hex << hr;
            }
            if (typeSet) break;
        }
        mediaType->Release();

        if (!typeSet) {
            qCCritical(log_multimedia_backend) << "Failed to set any media type";
            lastError_ = QStringLiteral("No supported capture format accepted by the video device");
            cleanupMediaFoundation();
            return false;
        }
    }

    // Read back the negotiated type: the frame processor must know the truth,
    // not what we asked for.
    {
        IMFMediaType* current = nullptr;
        if (FAILED(sourceReader_->GetCurrentMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM, &current)) || !current) {
            qCCritical(log_multimedia_backend) << "Failed to read back negotiated media type";
            lastError_ = QStringLiteral("Failed to read back negotiated capture format");
            cleanupMediaFoundation();
            return false;
        }

        GUID major = GUID_NULL, subtype = GUID_NULL;
        UINT32 w = 0, h = 0, num = 0, den = 0;
        current->GetGUID(MF_MT_MAJOR_TYPE, &major);
        current->GetGUID(MF_MT_SUBTYPE, &subtype);
        MFGetAttributeSize(current, MF_MT_FRAME_SIZE, &w, &h);
        MFGetAttributeRatio(current, MF_MT_FRAME_RATE, &num, &den);
        current->Release();

        if (!IsEqualGUID(major, MFMediaType_Video) || w == 0 || h == 0 || !mfSubtypeSupported(subtype)) {
            qCCritical(log_multimedia_backend) << "Negotiated media type is not supported:"
                                               << mfSubtypeName(subtype) << QSize(w, h);
            lastError_ = QStringLiteral("Negotiated capture format is not supported");
            cleanupMediaFoundation();
            return false;
        }

        negotiatedResolution_ = QSize(static_cast<int>(w), static_cast<int>(h));
        negotiatedFormat_ = mfSubtypeName(subtype);
        negotiatedFramerate_ = mfRatioToDouble(num, den);

        qCInfo(log_multimedia_backend) << "Negotiated capture mode:"
                                       << negotiatedResolution_
                                       << negotiatedFormat_
                                       << "@" << num << "/" << den
                                       << "(" << negotiatedFramerate_ << "fps)";
    }

    // Initialize frame processor with the ACTUAL format MF is producing.
    // This is critical — passing the wrong format to sws_scale causes
    // color corruption / invalid images.
    frameProcessor_ = new MfFrameProcessor();
    if (!frameProcessor_->initialize(negotiatedResolution_.width(), negotiatedResolution_.height(),
                                     negotiatedFormat_)) {
        qCCritical(log_multimedia_backend) << "Failed to initialize frame processor for"
                                           << negotiatedFormat_;
        lastError_ = QStringLiteral("Failed to initialize frame converter for %1").arg(negotiatedFormat_);
        cleanupMediaFoundation();
        return false;
    }

    // Create capture thread
    captureThread_ = new MfCaptureThread(this);
    captureThread_->setSourceReader(sourceReader_);
    captureThread_->setFrameProcessor(frameProcessor_);

    initialized_ = true;
    qCInfo(log_multimedia_backend) << "Media Foundation capture initialized successfully";
    return true;
#endif
}

bool MfCaptureManager::startCapture()
{
    lastError_.clear();
    if (!initialized_ || !captureThread_) {
        qCCritical(log_multimedia_backend) << "Capture not initialized";
        lastError_ = QStringLiteral("Capture is not initialized");
        return false;
    }

    {
        QMutexLocker locker(&frameMutex_);
        pendingFrame_ = QImage();
    }
    framePending_.store(false, std::memory_order_release);

    // Direct connection: onFrameFromThread runs on the capture thread and only
    // stores the newest frame; delivery to the GUI happens once per pending
    // frame via a queued call, so a slow GUI cannot build up a backlog.
    connect(captureThread_, &MfCaptureThread::frameReady,
            this, &MfCaptureManager::onFrameFromThread, Qt::DirectConnection);
    connect(captureThread_, &MfCaptureThread::captureError,
            this, &MfCaptureManager::captureError);
    connect(captureThread_, &MfCaptureThread::deviceDisconnected,
            this, &MfCaptureManager::deviceDisconnected);

    captureThread_->setBackpressureFlag(&framePending_);
    captureThread_->setRunning(true);
    captureThread_->start();

    qCInfo(log_multimedia_backend) << "Media Foundation capture started";
    return true;
}

void MfCaptureManager::stopCapture()
{
    if (captureThread_ && captureThread_->isRunning()) {
        captureThread_->setRunning(false);
        captureThread_->wait(3000);
        if (captureThread_->isRunning()) {
            captureThread_->requestInterruption();
            captureThread_->wait(1000);
        }

        disconnect(captureThread_, nullptr, this, nullptr);
    }

    {
        QMutexLocker locker(&frameMutex_);
        pendingFrame_ = QImage();
    }
    framePending_.store(false, std::memory_order_release);

    qCInfo(log_multimedia_backend) << "Media Foundation capture stopped";
}

void MfCaptureManager::onFrameFromThread(const QImage& frame)
{
    if (frame.isNull()) {
        return;
    }

    {
        QMutexLocker locker(&frameMutex_);
        // Always keep the newest frame; an older pending one is discarded.
        pendingFrame_ = frame;
    }

    if (!framePending_.exchange(true, std::memory_order_acq_rel)) {
        QMetaObject::invokeMethod(this, [this]() { deliverPendingFrame(); },
                                  Qt::QueuedConnection);
    }
}

void MfCaptureManager::deliverPendingFrame()
{
    QImage frame;
    {
        QMutexLocker locker(&frameMutex_);
        frame.swap(pendingFrame_);
    }
    framePending_.store(false, std::memory_order_release);

    if (!frame.isNull()) {
        emit frameReady(frame);
    }
}

bool MfCaptureManager::isCapturing() const
{
    return captureThread_ && captureThread_->isRunning();
}

void MfCaptureManager::cleanupMediaFoundation()
{
#ifndef Q_OS_WIN
    return;
#else
    if (sourceReader_) {
        sourceReader_->Release();
        sourceReader_ = nullptr;
    }

    if (mediaSource_) {
        mediaSource_->Shutdown();
        mediaSource_->Release();
        mediaSource_ = nullptr;
    }

    delete frameProcessor_;
    frameProcessor_ = nullptr;

    // Only release what this manager successfully acquired. MFStartup and
    // CoInitializeEx calls must be balanced individually: RPC_E_CHANGED_MODE
    // (or a failed startup) means one of them was never acquired here.
    if (mfStarted_) {
        MFShutdown();
        mfStarted_ = false;
    }
    if (comInitialized_) {
        CoUninitialize();
        comInitialized_ = false;
    }

    initialized_ = false;
#endif
}
