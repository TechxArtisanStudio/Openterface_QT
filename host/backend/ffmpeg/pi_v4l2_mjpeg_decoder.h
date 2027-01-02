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

#ifndef PI_V4L2_MJPEG_DECODER_H
#define PI_V4L2_MJPEG_DECODER_H

#include <QImage>
#include <QString>
#include <QtGlobal>

/**
 * Raspberry Pi hardware MJPEG decoder backed by the bcm2835-codec-decode
 * V4L2 memory-to-memory device (/dev/video10).
 *
 * The decoder is a stateful, pipelined stream decoder: each submit() queues
 * one JPEG frame and returns a decoded frame when one has completed (normally
 * one frame behind the input, because the VPU needs the start of the next
 * frame to finish the current one). Decoding happens asynchronously in the
 * VPU; submit() never blocks - it only drains already completed buffers.
 *
 * Output is QImage::Format_RGB32 (V4L2_PIX_FMT_BGR4), so no colour conversion
 * is needed. The device only supports one stream configuration at a time; a
 * change of JPEG resolution reconfigures both queues.
 */
class PiV4l2MjpegDecoder {
public:
    enum class Result {
        Frame,    // outFrame holds the latest decoded frame
        Pending,  // frame queued (or none available yet), no frame ready
        Error,    // fatal device error - close() and fall back to software
    };

    PiV4l2MjpegDecoder();
    ~PiV4l2MjpegDecoder();
    PiV4l2MjpegDecoder(const PiV4l2MjpegDecoder&) = delete;
    PiV4l2MjpegDecoder& operator=(const PiV4l2MjpegDecoder&) = delete;

    bool open(const QString& device = QStringLiteral("/dev/video10"));
    void close();
    bool isOpen() const { return m_fd >= 0; }
    QString devicePath() const { return m_device; }

    /**
     * Queue one JPEG frame and collect completed output.
     * @param jpeg         JPEG bytes
     * @param size         JPEG length
     * @param outFrame     Receives the latest decoded frame when Result::Frame
     * @param newFrames    Incremented by the number of frames decoded in this call
     */
    Result submit(const uchar* jpeg, int size, QImage& outFrame, quint64* newFrames = nullptr);

    /** Parse the frame dimensions from a JPEG header (SOF marker). */
    static bool parseJpegSize(const uchar* data, int size, int* w, int* h);

    quint64 framesDecoded() const { return m_decoded; }
    QSize frameSize() const { return QSize(m_frameW, m_frameH); }

private:
    bool configure(int width, int height);
    void releaseBuffers();
    void drain(int* decodedCount);

    int m_fd = -1;
    QString m_device;
    bool m_streaming = false;

    int m_frameW = 0;   // JPEG dimensions
    int m_frameH = 0;
    int m_capW = 0;     // CAPTURE buffer geometry (height is 16-aligned by driver)
    int m_capH = 0;
    int m_capStride = 0;

    void* m_inMem[4] = {nullptr, nullptr, nullptr, nullptr};
    size_t m_inLen[4] = {0, 0, 0, 0};
    unsigned m_inCount = 0;
    bool m_inBusy[4] = {false, false, false, false};

    void* m_outMem[4] = {nullptr, nullptr, nullptr, nullptr};
    size_t m_outLen[4] = {0, 0, 0, 0};
    unsigned m_outCount = 0;

    QImage m_latest;
    quint64 m_decoded = 0;
    int m_inFlight = 0;
};

#endif // PI_V4L2_MJPEG_DECODER_H
