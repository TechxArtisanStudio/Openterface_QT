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

#ifndef PI_JPEG_ENCODER_H
#define PI_JPEG_ENCODER_H

#include <QByteArray>
#include <QImage>
#include <QString>
#include <QtGlobal>

/**
 * Raspberry Pi hardware JPEG encoder backed by the bcm2835-codec-encode_image
 * V4L2 memory-to-memory device (/dev/video31).
 *
 * Input is the app's native QImage::Format_RGB32 layout (BGRA bytes), which
 * the driver accepts as V4L2_PIX_FMT_BGR4 without any pixel conversion.
 * Output is a baseline JPEG of the configured frame size.
 *
 * The encoder is configured for one frame size at a time; encoding a frame of
 * a different size reconfigures the device (costly, ~30+ ms) so callers should
 * only use it for full-frame updates. On non-Linux builds (or when the device
 * is missing) the class reports itself unavailable and encode() returns false.
 */
class PiJpegEncoder {
public:
    PiJpegEncoder();
    ~PiJpegEncoder();
    PiJpegEncoder(const PiJpegEncoder&) = delete;
    PiJpegEncoder& operator=(const PiJpegEncoder&) = delete;

    /// Open the V4L2 device. Returns false when unavailable (never throws).
    bool open(const QString& device = QStringLiteral("/dev/video31"));
    void close();
    bool isOpen() const { return m_fd >= 0 && !m_failed; }
    bool failed() const { return m_failed; }
    QString devicePath() const { return m_device; }

    /**
     * Encode a complete RGB32 frame to JPEG.
     * @param rgb32     Source frame (must be QImage::Format_RGB32)
     * @param quality   JPEG quality 1..95
     * @param jpegOut   Receives the encoded JPEG bytes on success
     */
    bool encode(const QImage& rgb32, int quality, QByteArray& jpegOut);

    quint64 frames() const { return m_frames; }
    qint64 lastMs() const { return m_lastMs; }
    qint64 totalMs() const { return m_totalMs; }

private:
    bool configure(int width, int height);
    void releaseBuffers();

    int m_fd = -1;
    QString m_device;
    bool m_failed = false;

    bool m_streaming = false;
    int m_w = 0;
    int m_h = 0;
    int m_stride = 0;

    // input (OUTPUT queue, BGR4) and output (CAPTURE queue, JPEG) buffers
    void* m_inMem[2] = {nullptr, nullptr};
    size_t m_inLen[2] = {0, 0};
    unsigned m_inCount = 0;
    void* m_outMem[2] = {nullptr, nullptr};
    size_t m_outLen[2] = {0, 0};
    unsigned m_outCount = 0;
    unsigned m_inNext = 0;

    int m_quality = -1;
    quint64 m_frames = 0;
    qint64 m_lastMs = 0;
    qint64 m_totalMs = 0;
};

#endif // PI_JPEG_ENCODER_H
