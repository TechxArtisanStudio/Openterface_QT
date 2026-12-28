#include "mf_frame_processor.h"

#include <QDebug>
#include <QLoggingCategory>

Q_DECLARE_LOGGING_CATEGORY(log_multimedia_backend)

MfFrameProcessor::MfFrameProcessor()
    : width_(0)
    , height_(0)
    , swsContext_(nullptr)
#ifdef HAVE_LIBJPEG_TURBO
    , tjHandle_(nullptr)
#endif
    , failureLogCount_(0)
{
}

MfFrameProcessor::~MfFrameProcessor()
{
    cleanup();
}

bool MfFrameProcessor::initialize(int width, int height, const QString& inputFormat)
{
    cleanup();

    width_ = width;
    height_ = height;
    inputFormat_ = inputFormat;
    failureLogCount_ = 0;

    const bool isMjpeg = (inputFormat_ == "MJPG" || inputFormat_ == "MJPEG");
    const bool isRgb24 = (inputFormat_ == "RGB24");

    // RGB24 needs no conversion (single copy into an owned QImage).
    // MJPEG is decoded straight into a QImage by TurboJPEG (or Qt's JPEG
    // decoder as a fallback), so no sws context is needed either.
    if (!isRgb24 && !isMjpeg) {
        AVPixelFormat srcFormat;
        if (inputFormat == "NV12") {
            srcFormat = AV_PIX_FMT_NV12;
        } else if (inputFormat == "YUY2" || inputFormat == "YUYV") {
            srcFormat = AV_PIX_FMT_YUYV422;
        } else if (inputFormat == "RGB32") {
            srcFormat = AV_PIX_FMT_RGB32;
        } else {
            // Default to NV12 (most common MF output format)
            srcFormat = AV_PIX_FMT_NV12;
            qCWarning(log_multimedia_backend) << "Unknown input format:" << inputFormat
                                              << "— defaulting to NV12";
        }

#ifdef HAVE_FFMPEG
        // Output BGR24 — matches MFVideoFormat_RGB24's byte layout (B, G, R) and
        // QImage::Format_BGR888. Keeping the output in BGR throughout avoids an
        // unnecessary byte-swap pass on the fast path.
        // SWS_FAST_BILINEAR: this is a 1:1 size conversion (only pixel format
        // conversion, no scaling), so the quality difference to bilinear is
        // negligible while it is noticeably cheaper on low-power CPUs.
        swsContext_ = sws_getContext(
            width_, height_, srcFormat,
            width_, height_, AV_PIX_FMT_BGR24,
            SWS_FAST_BILINEAR, nullptr, nullptr, nullptr
        );

        if (!swsContext_) {
            qCCritical(log_multimedia_backend) << "Failed to create sws context for"
                                               << width_ << "x" << height_ << inputFormat_;
            return false;
        }
#else
        qCCritical(log_multimedia_backend) << "FFmpeg not available for frame conversion";
        return false;
#endif
    }

    if (isMjpeg) {
#ifdef HAVE_LIBJPEG_TURBO
        tjHandle_ = tjInitDecompress();
        if (!tjHandle_) {
            qCWarning(log_multimedia_backend) << "TurboJPEG init failed, falling back to Qt JPEG decoder";
        }
#else
        qCWarning(log_multimedia_backend) << "TurboJPEG not available, MJPEG uses Qt JPEG decoder";
#endif
    }

    qCInfo(log_multimedia_backend) << "MfFrameProcessor initialized:"
                                   << width_ << "x" << height_
                                   << "input:" << inputFormat_;
    return true;
}

QImage MfFrameProcessor::processFrame(const uchar* data, int dataSize)
{
    if (!data || dataSize <= 0) {
        return QImage();
    }

#ifdef HAVE_LIBJPEG_TURBO
    // MJPEG pass-through path: the SourceReader delivers the JPEG frames as-is
    // (the only way UVC bridge chips expose 1080p60 over USB 2.0). Decode
    // straight into a BGR888 QImage — no intermediate buffer, no extra copy.
    if (inputFormat_ == "MJPG" || inputFormat_ == "MJPEG") {
        if (tjHandle_) {
            int w = 0, h = 0, subsamp = 0, colorspace = 0;
            if (tjDecompressHeader3(tjHandle_, data, static_cast<unsigned long>(dataSize),
                                    &w, &h, &subsamp, &colorspace) == 0
                && w > 0 && h > 0) {
                QImage image(w, h, QImage::Format_BGR888);
                if (!image.isNull()
                    && tjDecompress2(tjHandle_, data, static_cast<unsigned long>(dataSize),
                                     image.bits(), w, image.bytesPerLine(), h,
                                     TJPF_BGR, TJFLAG_FASTDCT | TJFLAG_FASTUPSAMPLE) == 0) {
                    return image;
                }
            }
            if (failureLogCount_++ < 3) {
                qCWarning(log_multimedia_backend) << "TurboJPEG decode failed:"
                                                  << tjGetErrorStr()
                                                  << "size" << dataSize;
            }
        }
    }
#endif

    if (inputFormat_ == "MJPG" || inputFormat_ == "MJPEG") {
        // Fallback when TurboJPEG is unavailable or failed: Qt's own JPEG
        // decoder. Convert to BGR888 so the rest of the pipeline sees the same
        // layout as the fast paths.
        QImage decoded = QImage::fromData(data, dataSize, "JPG");
        if (!decoded.isNull()) {
            return decoded.convertToFormat(QImage::Format_BGR888);
        }
        if (failureLogCount_++ < 3) {
            qCWarning(log_multimedia_backend) << "JPEG decode failed for MJPEG frame, size"
                                              << dataSize;
        }
        return QImage();
    }

#ifdef HAVE_FFMPEG
    // Fast path: MF's MFVideoFormat_RGB24 stores bytes in BGR order (B, G, R)
    // per the Windows bitmap convention. QImage::Format_BGR888 matches that
    // layout exactly, so no byte reordering is needed — just copy.
    // (If we used Format_RGB888 here, red and blue would be swapped: red
    // objects would appear purple/cyan.)
    if (inputFormat_ == "RGB24") {
        const int expected = width_ * height_ * 3;
        if (dataSize < expected) {
            if (failureLogCount_++ < 3) {
                qCWarning(log_multimedia_backend) << "RGB24 buffer too small:"
                                                  << dataSize << "<" << expected;
            }
            return QImage();
        }
        // Construct QImage over the source buffer, then .copy() into our
        // owned memory so it outlives the MF buffer lock.
        return QImage(data, width_, height_, width_ * 3, QImage::Format_BGR888).copy();
    }

    if (!swsContext_) {
        if (failureLogCount_++ < 3) {
            qCWarning(log_multimedia_backend) << "sws context null for format" << inputFormat_;
        }
        return QImage();
    }

    // Convert straight into the QImage's own buffer: the previous path scaled
    // into rgbBuffer_ and then called QImage(...).copy(), copying every frame
    // twice (6 MB extra per 1080p frame).
    QImage image(width_, height_, QImage::Format_BGR888);
    if (image.isNull()) {
        return QImage();
    }

    uint8_t* dstSlice[1] = { image.bits() };
    int dstStride[1] = { static_cast<int>(image.bytesPerLine()) };

    if (inputFormat_ == "NV12") {
        // NV12 is a 2-plane format:
        //   Plane 0: Y samples,      stride = width, size = width * height
        //   Plane 1: interleaved UV, stride = width, size = width * height/2
        // Total size = width * height * 3/2.
        // The MF sample buffer is contiguous, so the UV plane starts at
        // data + width*height.
        const int ySize = width_ * height_;
        if (dataSize < ySize + ySize / 2) {
            if (failureLogCount_++ < 3) {
                qCWarning(log_multimedia_backend) << "NV12 buffer too small:"
                                                  << dataSize << "<" << (ySize + ySize / 2);
            }
            return QImage();
        }
        const uint8_t* srcSlice[2] = { data, data + ySize };
        int srcStride[2] = { width_, width_ };

        sws_scale(swsContext_,
                  srcSlice, srcStride,
                  0, height_,
                  dstSlice, dstStride);
    } else {
        // Single-plane formats (YUY2, RGB32, etc.)
        const uint8_t* srcSlice[1] = { data };
        int srcStride[1] = { 0 };

        if (inputFormat_ == "YUY2" || inputFormat_ == "YUYV") {
            srcStride[0] = width_ * 2;
        } else if (inputFormat_ == "RGB32") {
            srcStride[0] = width_ * 4;
        } else {
            srcStride[0] = width_;
        }

        sws_scale(swsContext_,
                  srcSlice, srcStride,
                  0, height_,
                  dstSlice, dstStride);
    }

    // sws_scale output is BGR24 (matches MFVideoFormat_RGB24 convention)
    return image;
#else
    Q_UNUSED(dataSize);
    return QImage();
#endif
}

void MfFrameProcessor::cleanup()
{
#ifdef HAVE_LIBJPEG_TURBO
    if (tjHandle_) {
        tjDestroy(tjHandle_);
        tjHandle_ = nullptr;
    }
#endif

#ifdef HAVE_FFMPEG
    if (swsContext_) {
        sws_freeContext(swsContext_);
        swsContext_ = nullptr;
    }
#endif

    width_ = 0;
    height_ = 0;
    failureLogCount_ = 0;
}
