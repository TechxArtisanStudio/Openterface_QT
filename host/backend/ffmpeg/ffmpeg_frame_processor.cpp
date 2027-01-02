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

#include "ffmpeg_frame_processor.h"
#include "pi_v4l2_mjpeg_decoder.h"
#include <QLoggingCategory>
#include <QDebug>
#include <QThread>
#include <cstring>
#include <vector>
#include <algorithm>

extern "C" {
#include <libavutil/imgutils.h>
#include <libavutil/pixdesc.h>
}

Q_DECLARE_LOGGING_CATEGORY(log_ffmpeg_backend)

FFmpegFrameProcessor::FFmpegFrameProcessor()
    : sws_context_(nullptr)
    , last_width_(-1)
    , last_height_(-1)
    , last_format_(AV_PIX_FMT_NONE)
    , last_scaling_algorithm_(-1)
    , last_target_width_(-1)
    , last_target_height_(-1)
    , scaling_algorithm_(SWS_BILINEAR)
    , frame_drop_threshold_display_(8)     // allow ~8.33ms (120fps) intervals to pass reliably - adjusted to exactly 8.33ms for 120fps support
    , frame_drop_threshold_recording_(33)  // Restore: ~30fps capable (drop if >33ms processing)
    , last_process_time_(0)
    , dropped_frames_(0)
    , frame_count_(0)
    , startup_frames_to_skip_(0)           // Don't skip startup frames for MJPEG
    , stop_requested_(false)
#ifdef HAVE_LIBJPEG_TURBO
    , turbojpeg_handle_(nullptr)
#endif
{
#ifdef HAVE_LIBJPEG_TURBO
    // Initialize TurboJPEG decompressor with multi-threading support
    turbojpeg_handle_ = tjInitDecompress();
    if (!turbojpeg_handle_) {
        qCWarning(log_ffmpeg_backend) << "Failed to initialize TurboJPEG decompressor";
    } else {
        // Enable multi-threading by setting number of CPU cores
        int num_threads = QThread::idealThreadCount();
        if (num_threads > 1) {
            qCDebug(log_ffmpeg_backend) << "TurboJPEG initialized with" << num_threads << "thread support";
        }
        qCDebug(log_ffmpeg_backend) << "TurboJPEG decompressor initialized successfully";
    }
#endif

    // Start high-resolution process timer used for frame pacing decisions
    last_process_timer_.start();

    // Initialize startup frame skip from environment variable
    if (startup_frames_to_skip_ == -1) {
        QByteArray skipFramesEnv = qgetenv("OPENTERFACE_SKIP_STARTUP_FRAMES");
        if (!skipFramesEnv.isEmpty()) {
            bool ok = false;
            int skipCount = skipFramesEnv.toInt(&ok);
            if (ok && skipCount >= 0) {
                startup_frames_to_skip_ = skipCount;
                qCDebug(log_ffmpeg_backend) << "Startup frames to skip set to" << startup_frames_to_skip_ 
                                           << "from environment variable";
            }
        }
        
        // Default to 0 if not set (hardware acceleration doesn't need this)
        if (startup_frames_to_skip_ == -1) {
            startup_frames_to_skip_ = 0;
        }
    }
}

FFmpegFrameProcessor::~FFmpegFrameProcessor()
{
    Cleanup();
}

void FFmpegFrameProcessor::Cleanup()
{
    QMutexLocker locker(&mutex_);
    CleanupScalingContext();
    
#ifdef HAVE_LIBJPEG_TURBO
    if (turbojpeg_handle_) {
        tjDestroy(turbojpeg_handle_);
        turbojpeg_handle_ = nullptr;
    }
#endif
    
    if (temp_frame_) {
        AV_FRAME_RESET(temp_frame_);
    }
    
    if (frame_rgb_) {
        AV_FRAME_RESET(frame_rgb_);
    }
}

void FFmpegFrameProcessor::StopCaptureGracefully()
{
    stop_requested_ = true;
}

void FFmpegFrameProcessor::StartCapture()
{
    stop_requested_ = false;
    QMutexLocker locker(&m_mjpegMutex);
    if (m_mjpegMode == QLatin1String("auto")) {
        // New capture session: the camera may come back at a different
        // resolution (or a different KVM source), so let the auto probe
        // decide again instead of reusing the previous session's verdict.
        if (m_hwDec) {
            m_hwDec->close();
            m_hwDec.reset();
        }
        ResetMjpegProbeLocked();
    }
}

void FFmpegFrameProcessor::SetFrameDropThreshold(int display_threshold_ms, int recording_threshold_ms)
{
    frame_drop_threshold_display_ = display_threshold_ms;
    frame_drop_threshold_recording_ = recording_threshold_ms;
}

void FFmpegFrameProcessor::SetScalingQuality(const QString &quality)
{
    int new_algorithm;
    if (quality == "fast") {
        new_algorithm = SWS_FAST_BILINEAR;
    } else if (quality == "balanced") {
        new_algorithm = SWS_SPLINE;  // Better quality than bilinear
    } else if (quality == "quality") {
        new_algorithm = SWS_LANCZOS;  // High quality
    } else if (quality == "best") {
        new_algorithm = SWS_LANCZOS;  // Best quality
    } else {
        new_algorithm = SWS_LANCZOS; // Default to high quality
    }
    
    // Thread-safe update of scaling algorithm
    {
        QMutexLocker locker(&mutex_);
        if (scaling_algorithm_ != new_algorithm) {
            scaling_algorithm_ = new_algorithm;
            // Don't cleanup scaling context immediately - let it be recreated lazily
            // when UpdateScalingContext is called next time. This prevents crashes
            // when changing settings while capture is running.
            last_width_ = -1;  // Force recreation on next use
            last_height_ = -1;
            last_format_ = AV_PIX_FMT_NONE;
            last_scaling_algorithm_ = -1;
            qCDebug(log_ffmpeg_backend) << "Scaling quality changed to:" << quality 
                                       << "(algorithm:" << scaling_algorithm_ << ")";
        }
    }
}

void FFmpegFrameProcessor::ResetFrameCount()
{
    frame_count_ = 0;
    dropped_frames_ = 0;
    last_process_time_ = 0;
    last_process_timer_.restart();
}

QImage FFmpegFrameProcessor::GetLatestFrame() const
{
    QMutexLocker locker(&mutex_);
    return latest_frame_.copy();
}

QImage FFmpegFrameProcessor::GetLatestOriginalFrame() const
{
    QMutexLocker locker(&mutex_);
    return latest_original_frame_.copy();
}

QSize FFmpegFrameProcessor::GetNativeJpegSize() const
{
    QMutexLocker locker(&mutex_);
    return native_jpeg_size_;
}

bool FFmpegFrameProcessor::ShouldDropFrame(bool is_recording)
{
    // Use high-resolution elapsed time (microsecond precision) to avoid millisecond rounding errors.
    qint64 elapsed_us = last_process_timer_.nsecsElapsed() / 1000; // microseconds since last restart
    qint64 threshold_us = (is_recording ? frame_drop_threshold_recording_ : frame_drop_threshold_display_) * 1000LL;

    if (elapsed_us < threshold_us) {
        ++dropped_frames_;
        return true;
    }

    // Restart the timer to measure the next interval from the end of this processing step.
    last_process_timer_.restart();
    last_process_time_ = QDateTime::currentMSecsSinceEpoch();

    // Log dropped frames occasionally
    if (dropped_frames_ > 0 && frame_count_ % 1000 == 0) {
        qCDebug(log_ffmpeg_backend) << "Dropped" << dropped_frames_
                                   << "frames for responsiveness (last 1000 frames)";
        dropped_frames_ = 0;
    }

    return false;
}

bool FFmpegFrameProcessor::IsHardwareDecoder(const AVCodecContext* codec_context) const
{
    if (!codec_context || !codec_context->codec) {
        return false;
    }
    
    const char* codec_name = codec_context->codec->name;
    return (strstr(codec_name, "_cuvid") != nullptr || 
            strstr(codec_name, "_qsv") != nullptr ||
            strstr(codec_name, "_nvdec") != nullptr);
}


QImage FFmpegFrameProcessor::ProcessPacketToImage(AVPacket* packet, AVCodecContext* codec_context, 
                                                   bool is_recording, const QSize& targetSize)
{
    if (stop_requested_) {
        return QImage();
    }
    
    if (!packet || !codec_context) {
        return QImage();
    }
    
    // Validate packet data
    if (packet->size <= 0 || !packet->data) {
        return QImage();
    }
    
    // Frame dropping for responsiveness
    if (ShouldDropFrame(is_recording)) {
        return QImage();
    }
    
    // PRIORITY 1: Hardware acceleration decoding (highest priority)
    // Check if codec is a hardware decoder before attempting decode
    bool is_hardware_decoder = IsHardwareDecoder(codec_context);
    if (is_hardware_decoder) {
        qCDebug(log_ffmpeg_backend) << "Using hardware decoder:" << codec_context->codec->name;
        // Proceed directly to FFmpeg hardware decoding
        return ProcessWithFFmpegDecoding(packet, codec_context, is_recording, targetSize);
    }
    
#ifdef HAVE_LIBJPEG_TURBO
    // PRIORITY 2a: Raspberry Pi hardware MJPEG decoder (V4L2 M2M, /dev/video10)
    if (codec_context->codec_id == AV_CODEC_ID_MJPEG) {
        QImage hwResult = DecodeMJPEGWithV4l2(packet);
        if (!hwResult.isNull()) {
            frame_count_++;
            if (frame_count_ > startup_frames_to_skip_) {
                QMutexLocker locker(&mutex_);
                latest_frame_ = hwResult;
                latest_original_frame_ = hwResult;
            }
            return hwResult;
        }
    }
#endif

#ifdef HAVE_LIBJPEG_TURBO
    // PRIORITY 2: TurboJPEG acceleration (for MJPEG only, when no hardware acceleration)
    if (codec_context->codec_id == AV_CODEC_ID_MJPEG) {
        tjhandle handle = GetThreadLocalTurboJPEGHandle();
        if (handle) {
            QImage turbojpeg_result = DecodeMJPEGWithTurboJPEG(packet, targetSize, handle);
            if (!turbojpeg_result.isNull()) {
                // qCDebug(log_ffmpeg_backend) << "Successfully decoded with TurboJPEG acceleration";
                // Don't scale here — the display layer (VideoPane) handles aspect-ratio-
                // preserving fit with centering (letterboxing/pillarboxing).  Scaling to
                // a narrow target with KeepAspectRatio would shrink the video unnecessarily.

                // Update frame count and store frames.  QImage is implicitly
                // shared (copy-on-write), so plain assignment is enough — the
                // same approach the FFmpeg path below already uses.  The two
                // deep copies here cost 2 x ~6 MB of memcpy per 1080p frame.
                frame_count_++;
                if (frame_count_ > startup_frames_to_skip_) {
                    QMutexLocker locker(&mutex_);
                    latest_frame_ = turbojpeg_result;
                    latest_original_frame_ = turbojpeg_result;
                }

                return turbojpeg_result;
            }
        }
        qCDebug(log_ffmpeg_backend) << "TurboJPEG failed, falling back to CPU decode";
    }
#endif
    
    // PRIORITY 3: CPU direct decoding (fallback when no acceleration available)
    qCDebug(log_ffmpeg_backend) << "Using CPU decoder:" << codec_context->codec->name;
    return ProcessWithFFmpegDecoding(packet, codec_context, is_recording, targetSize);
}

QImage FFmpegFrameProcessor::ProcessWithFFmpegDecoding(AVPacket* packet, AVCodecContext* codec_context,
                                                      bool /*is_recording*/, const QSize& targetSize)
{
    if (!temp_frame_) {
        temp_frame_ = make_av_frame();
        if (!temp_frame_) {
            return QImage();
        }
    }

    // libavdevice can hand back a frame whose buffers are owned by the capture
    // device (the AVBufferRef release callback then lives in libavdevice and
    // dereferences the device context). Holding that reference until the backend
    // is destroyed - which happens long after CloseDevice() - is a use-after-free:
    // it surfaced as "general protection fault ... in libavdevice.so" inside
    // av_frame_free when a capture-mode change rebuilt the backend, and only on
    // some runs because it depends on which frame is in flight at teardown.
    // Drop the buffer references at the end of every decode and keep only the
    // reusable AVFrame struct. avcodec_receive_frame() unrefs the frame before
    // filling it anyway, so this costs nothing on the hot path.
    struct FrameRefGuard {
        AVFrame* frame;
        ~FrameRefGuard() { if (frame) av_frame_unref(frame); }
    } frame_ref_guard{AV_FRAME_RAW(temp_frame_)};

    // Send packet to decoder
    int ret = avcodec_send_packet(codec_context, packet);
    if (ret < 0) {
        char errbuf[AV_ERROR_MAX_STRING_SIZE];
        av_strerror(ret, errbuf, AV_ERROR_MAX_STRING_SIZE);
        qCWarning(log_ffmpeg_backend) << "avcodec_send_packet failed:" << QString::fromUtf8(errbuf)
                                      << "packet size:" << packet->size;
        return QImage();
    }

    // Receive frame from decoder
    ret = avcodec_receive_frame(codec_context, AV_FRAME_RAW(temp_frame_));
    if (ret < 0) {
        if (ret != AVERROR(EAGAIN) && ret != AVERROR_EOF) {
            char errbuf[AV_ERROR_MAX_STRING_SIZE];
            av_strerror(ret, errbuf, AV_ERROR_MAX_STRING_SIZE);
            qCWarning(log_ffmpeg_backend) << "avcodec_receive_frame failed:" << QString::fromUtf8(errbuf);
        }
        return QImage();
    }
    
    // Validate frame data
    if (!AV_FRAME_RAW(temp_frame_)->data[0] || 
        AV_FRAME_RAW(temp_frame_)->width <= 0 || 
        AV_FRAME_RAW(temp_frame_)->height <= 0) {
        return QImage();
    }
    
    // Handle hardware frames
    AVFrame* frame_to_convert = AV_FRAME_RAW(temp_frame_);
    AvFramePtr sw_frame;
    
    bool is_hardware_frame = (AV_FRAME_RAW(temp_frame_)->format == AV_PIX_FMT_QSV ||
                             AV_FRAME_RAW(temp_frame_)->format == AV_PIX_FMT_CUDA);
    
    if (is_hardware_frame) {
        sw_frame = make_av_frame();
        if (!sw_frame) {
            return QImage();
        }
        
        ret = av_hwframe_transfer_data(AV_FRAME_RAW(sw_frame), AV_FRAME_RAW(temp_frame_), 0);
        if (ret < 0) {
            return QImage();
        }
        
        av_frame_copy_props(AV_FRAME_RAW(sw_frame), AV_FRAME_RAW(temp_frame_));
        frame_to_convert = AV_FRAME_RAW(sw_frame);
    }
    
    // Determine if we need both original and scaled images
    int frame_width = frame_to_convert->width;
    int frame_height = frame_to_convert->height;
    QSize frameSize(frame_width, frame_height);
    bool needOriginal = targetSize.isValid() && !targetSize.isEmpty() && targetSize != frameSize;
    
    QImage result;
    QImage originalResult;
    
    if (needOriginal) {
        // OPTIMIZATION: Convert NV12→RGB once at full resolution, then use Qt's
        // fast RGB rescaler for the display-size copy.  This avoids running the
        // comparatively expensive sws_scale (YUV→RGB) twice on the same frame.
        originalResult = ConvertFrameToImage(frame_to_convert, QSize());  // full-res RGB
        result = originalResult.scaled(targetSize, Qt::IgnoreAspectRatio, // pure RGB resize
                                       Qt::SmoothTransformation);
    } else {
        // Only need one version (either scaled or original)
        result = ConvertFrameToImage(frame_to_convert, targetSize.isValid() ? targetSize : QSize());
        originalResult = result;  // Same image serves as both
    }
    
    if (sw_frame) {
        AV_FRAME_RESET(sw_frame);
    }
    
    // Update statistics and store latest frames
    if (!result.isNull()) {
        frame_count_++;
        
        // Skip startup frames if configured
        if (frame_count_ <= startup_frames_to_skip_) {
            return QImage();
        }
        
        // Store frames.  QImage uses Qt's COW (copy-on-write) ref-counting which is
        // thread-safe for shared ownership, so no redundant deep copy is needed here.
        // The mutex protects the assignment of the pointer/ref-count itself.
        {
            QMutexLocker locker(&mutex_);
            latest_frame_ = result;          // Frame for display (COW shared, deep copy on first write)
            latest_original_frame_ = originalResult;  // Original frame for screenshots
        }
    }
    
    return result;  // result is a freshly-allocated QImage; no extra deep copy needed
}

QImage FFmpegFrameProcessor::ConvertFrameToImage(AVFrame* frame, const QSize& targetSize)
{
    if (!frame) {
        return QImage();
    }
    
    int width = frame->width;
    int height = frame->height;
    AVPixelFormat format = static_cast<AVPixelFormat>(frame->format);
    
    // Validate frame
    if (width <= 0 || height <= 0 || !frame->data[0] || frame->linesize[0] <= 0) {
        return QImage();
    }
    
    // OPTIMIZATION: Skip conversion entirely if frame already matches target
    // If requested target is larger than source, clamp it to source size
    QSize effectiveTarget = targetSize;
    if (effectiveTarget.isValid()) {
        if (effectiveTarget.width() > width || effectiveTarget.height() > height) {
            qCDebug(log_ffmpeg_backend) << "Requested target" << targetSize << "is larger than source"
                                       << width << "x" << height << "- clamping to source size";
            effectiveTarget = QSize(width, height);
        }
    }

    // OPTIMIZATION: Skip conversion entirely if frame already matches (effective) target
    if (effectiveTarget.isValid() && 
        frame->width == effectiveTarget.width() && 
        frame->height == effectiveTarget.height() &&
        (format == AV_PIX_FMT_RGB24 || format == AV_PIX_FMT_BGR24)) {
        // Direct copy without scaling - FASTEST PATH
        return ConvertRgbFrameDirectlyToImage(frame);
    }

    // Try fast path for RGB formats only if no scaling needed
    if ((format == AV_PIX_FMT_RGB24 || format == AV_PIX_FMT_BGR24 || 
         format == AV_PIX_FMT_RGBA || format == AV_PIX_FMT_BGRA ||
         format == AV_PIX_FMT_BGR0 || format == AV_PIX_FMT_RGB0) &&
        (!effectiveTarget.isValid() || (effectiveTarget.width() == width && effectiveTarget.height() == height))) {
        return ConvertRgbFrameDirectlyToImage(frame);  // Already returns deep copy
    }

    // Use scaling for other formats or when target size is specified
    return ConvertWithScalingToImage(frame, effectiveTarget);  // Already returns deep copy
}

QImage FFmpegFrameProcessor::ConvertRgbFrameDirectlyToImage(AVFrame* frame) {
    AVPixelFormat format = static_cast<AVPixelFormat>(frame->format);
    int width = frame->width;
    int height = frame->height;

    // Allocate a new QImage with its own memory
    QImage image(width, height, QImage::Format_RGB888);
    if (image.isNull()) {
        return QImage();
    }

    if (format == AV_PIX_FMT_RGB24) {
        // Direct copy
        for (int y = 0; y < height; ++y) {
            memcpy(image.scanLine(y), frame->data[0] + y * frame->linesize[0], width * 3);
        }
    } else if (format == AV_PIX_FMT_BGR24) {
        // BGR to RGB conversion during copy
        for (int y = 0; y < height; ++y) {
            const uint8_t* src = frame->data[0] + y * frame->linesize[0];
            uint8_t* dst = image.scanLine(y);
            for (int x = 0; x < width; ++x) {
                dst[x*3+0] = src[x*3+2]; // R = B
                dst[x*3+1] = src[x*3+1]; // G = G
                dst[x*3+2] = src[x*3+0]; // B = R
            }
        }
    }
    return image; // Fully independent
}

QImage FFmpegFrameProcessor::ConvertWithScalingToImage(AVFrame* frame, const QSize& targetSize)
{
    int width = frame->width;
    int height = frame->height;
    AVPixelFormat format = static_cast<AVPixelFormat>(frame->format);
    
    // Determine target dimensions
    int targetWidth = targetSize.isValid() ? targetSize.width() : width;
    int targetHeight = targetSize.isValid() ? targetSize.height() : height;

    // If requested target is larger than source, clamp to source (default) size
    if (targetWidth > width || targetHeight > height) {
        qCDebug(log_ffmpeg_backend) << "Requested scaling to" << targetWidth << "x" << targetHeight
                                   << "is larger than source" << width << "x" << height
                                   << "- clamping to source size";
        targetWidth = width;
        targetHeight = height;
    }
    
    // Update scaling context if needed
    UpdateScalingContext(width, height, format, QSize(targetWidth, targetHeight));
    
    // CRITICAL FIX: Allocate image BEFORE locking mutex to reduce lock time
    // OPTIMIZATION: Use ARGB32 (32-bit aligned, 4 bytes/pixel) instead of RGB888
    // (24-bit unaligned, 3 bytes/pixel).  sws_scale writes BGRA which maps directly
    // to QImage::Format_ARGB32 on little-endian platforms (BGRA bytes = 0xAARRGGBB).
    // 32-bit alignment lets SIMD gather/scatter operate on natural word boundaries.
    QImage image(targetWidth, targetHeight, QImage::Format_ARGB32);
    if (image.isNull()) {
        return QImage();
    }
    
    // Prepare output buffers
    uint8_t* rgb_data[1] = { image.bits() };
    int rgb_linesize[1] = { static_cast<int>(image.bytesPerLine()) };
    
    // CRITICAL FIX: Hold mutex for entire sws_scale operation to prevent context from being freed
    int scale_result;
    {
        QMutexLocker locker(&mutex_);
        
        // CRITICAL FIX: Check again after acquiring lock (context might have been freed)
        if (!sws_context_) {
            qCWarning(log_ffmpeg_backend) << "Scaling context was freed during operation";
            return QImage();
        }
        
        scale_result = sws_scale(sws_context_, frame->data, frame->linesize, 
                                 0, height, rgb_data, rgb_linesize);
    }
    
    if (scale_result < 0 || scale_result != targetHeight) {
        qCWarning(log_ffmpeg_backend) << "sws_scale failed: result=" << scale_result 
                                     << "expected=" << targetHeight;
        return QImage();
    }
    
    return image;  // image was constructed fresh above with its own storage; no copy needed
}

#ifdef HAVE_LIBJPEG_TURBO
QImage FFmpegFrameProcessor::DecodeMJPEGWithTurboJPEG(AVPacket* packet, const QSize& targetSize, tjhandle handle)
{
    if (!handle || !packet || !packet->data || packet->size <= 0) {
        return QImage();
    }
    
    int width, height, subsamp, colorspace;
    
    // Get image info from JPEG header
    if (tjDecompressHeader3(handle, packet->data, packet->size, 
                           &width, &height, &subsamp, &colorspace) < 0) {
        qCWarning(log_ffmpeg_backend) << "TurboJPEG header decode failed:" << tjGetErrorStr();
        return QImage();
    }
    
    // Store native dimensions before any DCT scaling is applied
    {
        QMutexLocker locker(&mutex_);
        native_jpeg_size_ = QSize(width, height);
    }
    
    // Determine target size for scaling
    int target_width = width;
    int target_height = height;

    if (targetSize.isValid() && !targetSize.isEmpty()) {
        // TurboJPEG supports built-in DCT scaling at discrete ratios:
        // 1/8, 1/4, 1/2, 1x, 2x, 4x, 8x.
        //
        // CRITICAL: Only use DCT downscaling when BOTH dimensions exceed the target.
        // Using qMin(scale_x, scale_y) on mismatched aspect ratios causes one
        // dimension to be unnecessarily shrunk. For example, a 960x540 image
        // targeting a 1315x262 viewport has scale_x=1.37, scale_y=0.49.
        // qMin picks 0.49 → 1/2 DCT scale → 480x270, making the width half
        // of what the viewport can display, leaving large black bars.
        //
        // Instead: only DCT-downscale when the image is strictly larger than
        // the target in both dimensions. Otherwise decode at full resolution
        // and let the caller's Qt rescaler handle the final fit.
        bool widthExceeds = targetSize.width() < width;
        bool heightExceeds = targetSize.height() < height;

        if (widthExceeds && heightExceeds) {
            // Both dimensions need shrinking — pick the DCT scale based on the
            // more aggressive ratio (the dimension that needs the most reduction).
            double scale_x = static_cast<double>(targetSize.width()) / width;
            double scale_y = static_cast<double>(targetSize.height()) / height;
            double scale = qMin(scale_x, scale_y);

            if (scale <= 0.125) {
                target_width = width / 8;
                target_height = height / 8;
            } else if (scale <= 0.25) {
                target_width = width / 4;
                target_height = height / 4;
            } else if (scale <= 0.5) {
                target_width = width / 2;
                target_height = height / 2;
            }
        }
        // else: keep original size — caller will handle final scaling
    }
    
    // Create QImage for output
    QImage image(target_width, target_height, QImage::Format_RGB888);
    if (image.isNull()) {
        return QImage();
    }
    
    // Decompress directly to QImage buffer
    if (tjDecompress2(handle, packet->data, packet->size,
                     image.bits(), target_width, image.bytesPerLine(),
                     target_height, TJPF_RGB, TJFLAG_FASTDCT) < 0) {
        qCWarning(log_ffmpeg_backend) << "TurboJPEG decompress failed:" << tjGetErrorStr();
        return QImage();
    }
    
    // qCDebug(log_ffmpeg_backend) << "TurboJPEG decoded MJPEG:" << width << "x" << height
    //                            << "to" << target_width << "x" << target_height;
    qCDebug(log_ffmpeg_backend) << "TurboJPEG decoded: native" << width << "x" << height
                               << "-> decoded" << target_width << "x" << target_height
                               << "(DCT scale applied:" << (target_width != width || target_height != height) << ")";
    
    return image;
}
#endif

void FFmpegFrameProcessor::SetMjpegDecoderMode(const QString& mode)
{
    QMutexLocker locker(&m_mjpegMutex);
    const QString m = mode.trimmed().toLower();
    const QString norm = (m == QLatin1String("v4l2m2m") || m == QLatin1String("hardware"))
        ? QStringLiteral("v4l2m2m")
        : (m == QLatin1String("software") ? QStringLiteral("software") : QStringLiteral("auto"));
    if (norm == m_mjpegMode) {
        return;
    }
    m_mjpegMode = norm;
    if (m_hwDec) {
        m_hwDec->close();
    }
    m_hwDec.reset();
    ResetMjpegProbeLocked();
    m_hwDecDisabled = (norm == QLatin1String("software"));
    qCInfo(log_ffmpeg_backend) << "MJPEG decoder mode set to:" << norm;
}

void FFmpegFrameProcessor::ResetMjpegProbeLocked()
{
    m_hwDecProbeDone = false;
    m_hwDecProbeStarted = false;
    m_hwDecProbeTimer.invalidate();
    m_hwDecProbeFrames = 0;
    m_hwDecProbeInputs = 0;
    m_hwDecProbeInputBase = 0;
    m_hwDecRejectedSlow = false;
    m_hwDecProbeSize = QSize();
    m_hwDecRejectReason.clear();
    m_hwDecDisabled = false;
    m_hwDecLastFrame = QImage();
}

QString FFmpegFrameProcessor::mjpegDecoderMode() const
{
    QMutexLocker locker(&m_mjpegMutex);
    return m_mjpegMode;
}

QString FFmpegFrameProcessor::mjpegDecoderStatus() const
{
    QMutexLocker locker(&m_mjpegMutex);
    if (m_mjpegMode == QLatin1String("software")) {
        return QStringLiteral("software (TurboJPEG)");
    }
    if (m_mjpegMode == QLatin1String("auto") && !m_hwDecProbeDone && !m_hwDecDisabled) {
        return QStringLiteral("auto (probing v4l2m2m)");
    }
    if (m_hwDec && m_hwDec->isOpen()) {
        return QStringLiteral("hardware (v4l2m2m %1)").arg(m_hwDec->devicePath());
    }
    if (m_hwDecDisabled) {
        if (!m_hwDecRejectReason.isEmpty()) {
            return QStringLiteral("software (TurboJPEG; %1)").arg(m_hwDecRejectReason);
        }
        return QStringLiteral("software (TurboJPEG; hardware unavailable or too slow)");
    }
    return QStringLiteral("auto (not initialised)");
}

QImage FFmpegFrameProcessor::DecodeMJPEGWithV4l2(AVPacket* packet)
{
#ifdef Q_OS_LINUX
    if (!packet || !packet->data || packet->size <= 0) {
        return QImage();
    }
    // Serialise against SetMjpegDecoderMode()/mjpegDecoderStatus() on other
    // threads: the decoder object can be closed and replaced at any time.
    QMutexLocker locker(&m_mjpegMutex);
    if (m_mjpegMode == QLatin1String("software")) {
        return QImage();
    }
    if (m_mjpegMode == QLatin1String("auto")) {
        // The VPU's JPEG throughput depends strongly on the frame size and on
        // how detailed the frame is (on a CM4: ~11 fps for the camera's 1080p
        // 4:2:2 stream, ~80 fps at 720p). Whenever the stream geometry changes
        // - camera reopened at another resolution, target display mode changed
        // - throw away the previous verdict and probe again for the new stream.
        int jw = 0, jh = 0;
        const bool haveSize = PiV4l2MjpegDecoder::parseJpegSize(packet->data, packet->size, &jw, &jh)
                              && jw > 0 && jh > 0;
        if (m_hwDecProbeSize.isValid() && haveSize && QSize(jw, jh) != m_hwDecProbeSize) {
            qCInfo(log_ffmpeg_backend) << "MJPEG stream is now" << jw << "x" << jh
                                       << "(was" << m_hwDecProbeSize
                                       << ") - re-evaluating hardware decoder";
            if (m_hwDec) {
                m_hwDec->close();
                m_hwDec.reset();
            }
            ResetMjpegProbeLocked();
        }
    }
    if (m_hwDecDisabled) {
        return QImage();
    }
    if (!m_hwDec) {
        m_hwDec = std::make_unique<PiV4l2MjpegDecoder>();
        QString device = QString::fromLocal8Bit(qgetenv("OPF_MJPEG_DEC_DEV"));
        if (device.isEmpty()) {
            device = QStringLiteral("/dev/video10");
        }
        if (!m_hwDec->open(device)) {
            qCInfo(log_ffmpeg_backend) << "Pi MJPEG hardware decoder not available on" << device
                                       << "- using TurboJPEG";
            m_hwDec.reset();
            m_hwDecDisabled = true;
            m_hwDecRejectReason = QStringLiteral("v4l2m2m unavailable on %1").arg(device);
            return QImage();
        }
        qCInfo(log_ffmpeg_backend) << "Pi MJPEG hardware decoder opened:" << device
                                   << "(mode" << m_mjpegMode << ")";
    }

    const bool probing = (m_mjpegMode == QLatin1String("auto") && !m_hwDecProbeDone);
    if (probing) {
        ++m_hwDecProbeInputs;
        if (!m_hwDecProbeStarted && !m_hwDecProbeTimer.isValid()) {
            // Warm-up deadline: if the decoder produces nothing at all within
            // 3 s it is not usable for this stream.
            m_hwDecProbeTimer.start();
        }
    }

    QImage frame;
    quint64 newFrames = 0;
    const PiV4l2MjpegDecoder::Result res = m_hwDec->submit(packet->data, packet->size,
                                                           frame, &newFrames);
    if (res == PiV4l2MjpegDecoder::Result::Error) {
        qCWarning(log_ffmpeg_backend) << "Pi MJPEG hardware decoder error - falling back to TurboJPEG";
        m_hwDec->close();
        m_hwDec.reset();
        m_hwDecDisabled = true;
        m_hwDecRejectedSlow = false;
        m_hwDecRejectReason = QStringLiteral("v4l2m2m device error");
        m_hwDecLastFrame = QImage();
        return QImage();
    }
    if (newFrames > 0 && !frame.isNull()) {
        m_hwDecLastFrame = frame;
    }

    if (probing) {
        auto rejectSlow = [this](const QString& reason) {
            qCInfo(log_ffmpeg_backend)
                << "Pi MJPEG hardware decoder cannot keep up (" << reason
                << ") - using TurboJPEG";
            m_hwDec->close();
            m_hwDec.reset();
            m_hwDecDisabled = true;
            m_hwDecRejectedSlow = true;
            m_hwDecRejectReason = reason;
            m_hwDecLastFrame = QImage();
        };

        if (!m_hwDecProbeStarted) {
            if (!m_hwDecLastFrame.isNull()) {
                // First frame is out: start measuring steady-state throughput.
                // Warm-up / pipeline fill time is excluded.
                m_hwDecProbeStarted = true;
                m_hwDecProbeTimer.restart();
                m_hwDecProbeInputBase = m_hwDecProbeInputs;
                m_hwDecProbeFrames = 0;
            } else if (m_hwDecProbeTimer.elapsed() >= 3000) {
                int jw = 0, jh = 0;
                const bool haveSize = PiV4l2MjpegDecoder::parseJpegSize(packet->data, packet->size, &jw, &jh);
                rejectSlow(QStringLiteral("v4l2m2m produced no frame in 3 s%1")
                               .arg(haveSize ? QStringLiteral(" @%1x%2").arg(jw).arg(jh) : QString()));
                m_hwDecProbeSize = haveSize ? QSize(jw, jh) : QSize();
                return QImage();
            }
        } else {
            m_hwDecProbeFrames += static_cast<int>(newFrames);
            const qint64 elapsed = m_hwDecProbeTimer.elapsed();
            if (elapsed >= 1500) {
                const int inputs = qMax(1, m_hwDecProbeInputs - m_hwDecProbeInputBase);
                const double hwFps = m_hwDecProbeFrames * 1000.0 / static_cast<double>(elapsed);
                const double inFps = inputs * 1000.0 / static_cast<double>(elapsed);
                // Judge the hardware against the stream it actually has to
                // sustain, not against a fixed number: keep v4l2m2m only if it
                // delivers essentially the input frame rate (>= 90% of it,
                // otherwise the capture loop visibly drops frames and latency
                // grows). One frame is allowed to still be in flight in the
                // VPU pipeline at the end of the window, which matters for
                // low frame rate streams.
                const bool keepsUp = (m_hwDecProbeFrames + 1) >= static_cast<int>(inputs * 0.9);
                if (!keepsUp) {
                    int jw = 0, jh = 0;
                    const bool haveSize = PiV4l2MjpegDecoder::parseJpegSize(packet->data, packet->size, &jw, &jh);
                    rejectSlow(QStringLiteral("v4l2m2m %1 fps vs %2 fps input%3")
                                   .arg(QString::number(hwFps, 'f', 1),
                                        QString::number(inFps, 'f', 1),
                                        haveSize ? QStringLiteral(" @%1x%2").arg(jw).arg(jh) : QString()));
                    m_hwDecProbeSize = haveSize ? QSize(jw, jh) : QSize();
                    return QImage();
                }
                qCInfo(log_ffmpeg_backend) << "Pi MJPEG hardware decoder active ("
                                           << QString::number(hwFps, 'f', 1) << "fps, input"
                                           << QString::number(inFps, 'f', 1) << "fps)";
                m_hwDecProbeDone = true;
                int jw = 0, jh = 0;
                if (PiV4l2MjpegDecoder::parseJpegSize(packet->data, packet->size, &jw, &jh)) {
                    m_hwDecProbeSize = QSize(jw, jh);
                }
            }
        }
    }
    if (m_hwDecLastFrame.isNull()) {
        return QImage(); // first frame still in flight: software path covers it
    }
    return m_hwDecLastFrame;
#else
    Q_UNUSED(packet);
    return QImage();
#endif
}

void FFmpegFrameProcessor::UpdateScalingContext(int width, int height, AVPixelFormat format, const QSize& targetSize)
{
    QMutexLocker locker(&mutex_);
    
    // Determine target dimensions
    int targetWidth = targetSize.isValid() ? targetSize.width() : width;
    int targetHeight = targetSize.isValid() ? targetSize.height() : height;

    // If requested target is larger than source, clamp to source size
    if (targetWidth > width || targetHeight > height) {
        qCDebug(log_ffmpeg_backend) << "Clamping requested scaling target" << targetSize
                                   << "to source size" << width << "x" << height;
        targetWidth = width;
        targetHeight = height;
    }
    
    // CRITICAL FIX: Use member variables instead of static to prevent race conditions
    if (sws_context_ && width == last_width_ && height == last_height_ && format == last_format_ && 
        scaling_algorithm_ == last_scaling_algorithm_ && targetWidth == last_target_width_ && targetHeight == last_target_height_) {
        return; // Context is still valid
    }
    
    CleanupScalingContext();
    
    // CRITICAL FIX: Update member variables (protected by mutex)
    last_target_width_ = targetWidth;
    last_target_height_ = targetHeight;
    
    const char* format_name = av_get_pix_fmt_name(format);
    const char* algorithm_name = "unknown";
    if (scaling_algorithm_ == SWS_LANCZOS) algorithm_name = "LANCZOS (high quality)";
    else if (scaling_algorithm_ == SWS_SPLINE) algorithm_name = "SPLINE (balanced)";
    else if (scaling_algorithm_ == SWS_BICUBIC) algorithm_name = "BICUBIC (standard)";
    else if (scaling_algorithm_ == SWS_BILINEAR) algorithm_name = "BILINEAR (fast)";
    
    qCInfo(log_ffmpeg_backend) << "Creating scaling context:" 
                               << width << "x" << height 
                               << "to" << targetWidth << "x" << targetHeight
                               << "from format" << format << "(" << (format_name ? format_name : "unknown") << ")"
                               << "to BGRA (32-bit aligned, AV_PIX_FMT_BGRA → QImage::Format_ARGB32)"
                               << "with algorithm" << algorithm_name;
    
    // OPTIMIZATION: Choose scaling algorithm based on performance needs
    int scaling_flags;
    
    // Select the fastest algorithm that is correct for the operation:
    //  - Format-only conversion with no geometry change (common NV12→BGRA path):
    //    SWS_POINT — nearest-neighbour at 1:1 is identical in quality to any other
    //    filter and avoids the multi-tap coefficient arithmetic entirely.
    //  - Actual spatial downscale/upscale:
    //    SWS_BILINEAR — visually indistinguishable from bicubic for ≤2× ratio
    //    changes typical on a KVM display widget, and ~3× faster.
    bool sameSize = (!targetSize.isValid() ||
                    (targetSize.width() == width && targetSize.height() == height));
    if (sameSize) {
        scaling_flags = SWS_POINT;
        qCDebug(log_ffmpeg_backend) << "Using point sampling (format-only conversion, no resize)";
    } else {
        scaling_flags = SWS_BILINEAR;
        qCDebug(log_ffmpeg_backend) << "Using bilinear scaling (resize to"
                                   << targetWidth << "x" << targetHeight << ")";
    }
    
    sws_context_ = sws_getContext(
        width, height, format,
        targetWidth, targetHeight, AV_PIX_FMT_BGRA,  // 32-bit aligned; faster SIMD than RGB24
        scaling_flags,
        nullptr, nullptr, nullptr
    );
    
    if (!sws_context_) {
        qCCritical(log_ffmpeg_backend) << "Failed to create scaling context";
        return;
    }
    
    qCInfo(log_ffmpeg_backend) << "Scaling context created successfully";
    
    // ============ CRITICAL: Set color space for MJPEG quality ============
    // MJPEG uses YUVJ (full range YUV), not limited range YUV
    int src_range = 1;  // Full range input (1 = full, 0 = limited)
    int dst_range = 1;  // Full range output
    
    // Get color coefficients for ITU709
    const int* coeffs = sws_getCoefficients(SWS_CS_ITU709);
    
    int ret = sws_setColorspaceDetails(
        sws_context_,
        coeffs,              // Input coefficients
        src_range,           // Input range
        coeffs,              // Output coefficients
        dst_range,           // Output range
        0,                   // Brightness
        1 << 16,             // Contrast (1.0 in fixed point)
        1 << 16              // Saturation (1.0 in fixed point)
    );
    
    if (ret < 0) {
        qCWarning(log_ffmpeg_backend) << "Failed to set color space details for scaling context";
    } else {
        qCInfo(log_ffmpeg_backend) << "Color space: ITU709, Full range input→output";
    }
    
    last_width_ = width;
    last_height_ = height;
    last_format_ = format;
    last_scaling_algorithm_ = scaling_algorithm_;
    
    qCInfo(log_ffmpeg_backend) << "Successfully created scaling context with quality color space";
}

void FFmpegFrameProcessor::ApplySharpeningFilter(uint8_t *buffer, int width, int height)
{
    // DISABLED: Sharpening filter is TOO EXPENSIVE for real-time processing
    // Per-pixel operations on 1920x1080 = ~6M pixel operations per frame
    // At 30fps this becomes 180M operations/sec = PERFORMANCE KILLER!
    // This was causing FPS to drop from 30fps to 15fps
    //
    // Quality improvements come from decoder optimization:
    // 1. Multi-threaded MJPEG decompression (12 threads on 12-core CPU)
    // 2. Disabled fast mode (full IDCT + loop filters)
    // 3. Full-range YUV output (YUVJ420P)
    // 4. Large buffer (256MB for 60fps streams)
    
    (void)buffer;
    (void)width;
    (void)height;
}

void FFmpegFrameProcessor::CleanupScalingContext()
{
    if (sws_context_) {
        sws_freeContext(sws_context_);
        sws_context_ = nullptr;
    }
    
    last_width_ = -1;
    last_height_ = -1;
    last_format_ = AV_PIX_FMT_NONE;
    last_scaling_algorithm_ = -1;
}

#ifdef HAVE_LIBJPEG_TURBO
tjhandle FFmpegFrameProcessor::GetThreadLocalTurboJPEGHandle()
{
    // Use thread-local storage for TurboJPEG handles to enable multi-threading
    thread_local tjhandle local_handle = nullptr;
    
    if (!local_handle) {
        local_handle = tjInitDecompress();
        if (!local_handle) {
            qCWarning(log_ffmpeg_backend) << "Failed to initialize thread-local TurboJPEG handle";
            return nullptr;
        }
        
        qCDebug(log_ffmpeg_backend) << "Created thread-local TurboJPEG handle for thread ID:"
                                   << QThread::currentThreadId();
    }
    
    return local_handle;
}
#endif

