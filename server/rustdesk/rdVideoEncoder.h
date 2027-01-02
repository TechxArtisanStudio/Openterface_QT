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

#ifndef RD_VIDEO_ENCODER_H
#define RD_VIDEO_ENCODER_H

#include <QByteArray>
#include <QImage>
#include <QString>
#include <functional>
#include <memory>

namespace rd {

// GStreamer-based video encoder for the RustDesk EncodedVideoFrame stream.
//
// Produces VP8 raw frames or H.264/H.265 Annex-B access units. H.264/H.265
// parameter sets are repeated in front of every keyframe (h264parse/h265parse
// config-interval=-1) so a remote decoder can start from any IDR frame without
// out-of-band configuration. Mirrors the Android RdVideoEncoder interface:
// encode a raw frame, change the target bitrate at runtime (ABR), request a
// keyframe, and receive encoded frames through the FrameListener callback
// (invoked from a GStreamer streaming thread, not from the caller's thread).
class VideoEncoder {
public:
    using FrameListener = std::function<void(const QByteArray& data, bool keyFrame, qint64 ptsMs)>;

    VideoEncoder(int codec, int srcWidth, int srcHeight, int maxWidth, int maxHeight,
                 int fps, int bitrate, int gopSeconds, bool preferHardware, FrameListener listener);
    ~VideoEncoder();

    // True when a GStreamer encoder element for the codec is installed.
    // allowHardware=false ignores the V4L2 hardware H.264 encoder, matching
    // the "hardware H.264" option of the server.
    static bool isEncoderAvailable(int codec, bool allowHardware = true);

    // Build the pipeline and start encoding. Returns false with a message in
    // `error` when no encoder candidate could be started.
    bool start(QString* error = nullptr);
    void encode(const QImage& frame, qint64 ptsMs);
    void setBitrate(int bitrate);
    void requestKeyFrame();
    void release();

    bool isStarted() const;
    int codec() const { return m_codec; }
    int width() const { return m_width; }
    int height() const { return m_height; }
    int fps() const { return m_fps; }
    int bitrate() const { return m_bitrate; }
    QString encoderName() const;

private:
    struct Impl;
    std::unique_ptr<Impl> d;

    int m_codec = 0;
    int m_srcWidth = 0;
    int m_srcHeight = 0;
    int m_width = 0;
    int m_height = 0;
    int m_fps = 15;
    int m_bitrate = 0;
    int m_gopSeconds = 3;
    bool m_preferHardware = true;
    FrameListener m_listener;
};

} // namespace rd

#endif // RD_VIDEO_ENCODER_H
