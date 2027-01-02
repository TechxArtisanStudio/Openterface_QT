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

#ifndef FFMPEG_FRAME_PROCESSOR_H
#define FFMPEG_FRAME_PROCESSOR_H

#include <QImage>
#include <QMutex>
#include <QDateTime>
#include <QElapsedTimer>
#include <memory>
#include "ffmpegutils.h"

class PiV4l2MjpegDecoder;

#ifdef HAVE_FFMPEG
extern "C" {
#include <libavcodec/avcodec.h>
#include <libswscale/swscale.h>
}
#endif

#ifdef HAVE_LIBJPEG_TURBO
#include <turbojpeg.h>
#endif

/**
 * @brief Manages FFmpeg frame processing and decoding operations
 * 
 * This class encapsulates all frame processing logic including:
 * - Hardware-accelerated decoding
 * - TurboJPEG fast MJPEG decoding
 * - FFmpeg software decoding
 * - Frame format conversion
 * - Frame dropping for responsiveness
 * - Latest frame storage for image capture
 */
class FFmpegFrameProcessor {
public:
    FFmpegFrameProcessor();
    ~FFmpegFrameProcessor();

    // Frame processing pipeline (returns QImage for thread safety)
    QImage ProcessPacketToImage(AVPacket* packet, AVCodecContext* codec_context, 
                                bool is_recording, const QSize& targetSize = QSize());
    
    // Latest frame access (thread-safe)
    QImage GetLatestFrame() const;
    QImage GetLatestOriginalFrame() const;
    QSize GetNativeJpegSize() const;
    
    // Configuration
    void SetFrameDropThreshold(int display_threshold_ms, int recording_threshold_ms);
    void SetScalingQuality(const QString &quality);

    /**
     * MJPEG decoder selection:
     *   "auto"     - probe the Raspberry Pi hardware decoder (V4L2 M2M,
     *                /dev/video10) and keep it only while it keeps up with the
     *                actual input frame rate (>= 90% of it); otherwise
     *                transparently use TurboJPEG. The probe runs again when
     *                the stream geometry changes or capture is restarted, so
     *                e.g. 1080p falls back to TurboJPEG while 720p uses the VPU.
     *   "v4l2m2m"  - always use the hardware decoder when available.
     *   "software" - TurboJPEG / FFmpeg software decode only.
     */
    void SetMjpegDecoderMode(const QString& mode);
    QString mjpegDecoderMode() const;
    QString mjpegDecoderStatus() const;
    
#ifdef HAVE_LIBJPEG_TURBO
    // TurboJPEG fast MJPEG decoding
    QImage DecodeMJPEGWithTurboJPEG(AVPacket* packet, const QSize& targetSize, tjhandle handle);
#endif
    void StopCaptureGracefully();
    void StartCapture();
    void ResetFrameCount();
    
    // Statistics
    int GetFrameCount() const { return frame_count_; }
    int GetDroppedFrames() const { return dropped_frames_; }
    
    // Cleanup
    void Cleanup();

private:
    // Internal frame conversion methods (QImage-based)
    QImage ConvertFrameToImage(AVFrame* frame, const QSize& targetSize = QSize());
    QImage ConvertRgbFrameDirectlyToImage(AVFrame* frame);
    QImage ConvertWithScalingToImage(AVFrame* frame, const QSize& targetSize = QSize());
    
    // FFmpeg decoding implementation (extracted from main processing logic)
    QImage ProcessWithFFmpegDecoding(AVPacket* packet, AVCodecContext* codec_context, 
                                     bool is_recording, const QSize& targetSize = QSize());

    // Raspberry Pi hardware MJPEG decode (V4L2 M2M). Returns a null image when
    // the hardware path is disabled, unavailable, or still warming up.
    QImage DecodeMJPEGWithV4l2(AVPacket* packet);
    void ResetMjpegProbeLocked();   // caller must hold m_mjpegMutex
    
    // Frame dropping logic
    bool ShouldDropFrame(bool is_recording);
    
    // Helper methods
    bool IsHardwareDecoder(const AVCodecContext* codec_context) const;
    void UpdateScalingContext(int width, int height, AVPixelFormat format, const QSize& targetSize = QSize());
    void CleanupScalingContext();
    void ApplySharpeningFilter(uint8_t *buffer, int width, int height);
    
    // Frame conversion resources
    SwsContext* sws_context_;
    AvFramePtr temp_frame_;
    AvFramePtr frame_rgb_;
    
    // Scaling context tracking
    int last_width_;
    int last_height_;
    AVPixelFormat last_format_;
    int last_scaling_algorithm_;
    int last_target_width_;     // Thread-safe target width tracking
    int last_target_height_;    // Thread-safe target height tracking
    int scaling_algorithm_;
    
    // Frame dropping configuration
    int frame_drop_threshold_display_;
    int frame_drop_threshold_recording_;
    qint64 last_process_time_;
    int dropped_frames_;
    QElapsedTimer last_process_timer_;   // high-resolution timer to avoid ms rounding issues

    // Statistics
    int frame_count_;
    int startup_frames_to_skip_;
    
    // Latest frame storage (thread-safe)
    mutable QMutex mutex_;
    QImage latest_frame_;
    QImage latest_original_frame_;  // Original resolution frame before scaling
    QSize native_jpeg_size_;         // True JPEG dimensions from header (unaffected by DCT scaling)
    
    // Thread control
    bool stop_requested_;

    // Pi hardware MJPEG decoder state. The mode can be changed at runtime from
    // the GUI/MCP thread while the capture thread is decoding, so everything
    // below is guarded by m_mjpegMutex.
    mutable QMutex m_mjpegMutex;
    QString m_mjpegMode = QStringLiteral("auto");
    std::unique_ptr<PiV4l2MjpegDecoder> m_hwDec;
    bool m_hwDecDisabled = false;      // disabled after an error, or by the auto probe
    bool m_hwDecRejectedSlow = false;  // auto: disabled because v4l2m2m could not keep up
    QSize m_hwDecProbeSize;            // stream size the current probe/decision applies to
    QString m_hwDecRejectReason;       // human-readable reason when v4l2m2m is not used
    bool m_hwDecProbeDone = false;
    bool m_hwDecProbeStarted = false;  // first frame produced; measuring throughput now
    QElapsedTimer m_hwDecProbeTimer;
    int m_hwDecProbeFrames = 0;        // hardware frames produced in the probe window
    int m_hwDecProbeInputs = 0;        // input frames submitted while probing
    int m_hwDecProbeInputBase = 0;     // input count at the start of the measuring window
    QImage m_hwDecLastFrame;

#ifdef HAVE_LIBJPEG_TURBO
    tjhandle turbojpeg_handle_;
    
    // Thread-safe TurboJPEG handle access
    tjhandle GetThreadLocalTurboJPEGHandle();
#endif
};

#endif // FFMPEG_FRAME_PROCESSOR_H
