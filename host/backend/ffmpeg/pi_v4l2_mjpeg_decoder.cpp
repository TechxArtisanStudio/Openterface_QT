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

#include "pi_v4l2_mjpeg_decoder.h"

#include <QtGlobal>

#ifdef Q_OS_LINUX

#include <QDebug>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <linux/videodev2.h>

#ifndef V4L2_PIX_FMT_BGR4
#define V4L2_PIX_FMT_BGR4 v4l2_fourcc('B', 'G', 'R', '4')
#endif

namespace {

int xioctl(int fd, unsigned long req, void* arg)
{
    int r;
    do {
        r = ::ioctl(fd, req, arg);
    } while (r == -1 && errno == EINTR);
    return r;
}

bool setPlaneFormat(int fd, v4l2_buf_type type, quint32 pixfmt, int w, int h,
                    int* outStride, int* outW, int* outH, int* outSize)
{
    v4l2_format f;
    std::memset(&f, 0, sizeof(f));
    f.type = type;
    f.fmt.pix_mp.width = static_cast<quint32>(w);
    f.fmt.pix_mp.height = static_cast<quint32>(h);
    f.fmt.pix_mp.pixelformat = pixfmt;
    f.fmt.pix_mp.field = V4L2_FIELD_NONE;
    f.fmt.pix_mp.num_planes = 1;
    if (xioctl(fd, VIDIOC_S_FMT, &f) < 0) {
        return false;
    }
    if (outStride) *outStride = static_cast<int>(f.fmt.pix_mp.plane_fmt[0].bytesperline);
    if (outW) *outW = static_cast<int>(f.fmt.pix_mp.width);
    if (outH) *outH = static_cast<int>(f.fmt.pix_mp.height);
    if (outSize) *outSize = static_cast<int>(f.fmt.pix_mp.plane_fmt[0].sizeimage);
    return true;
}

bool queueBuffer(int fd, v4l2_buf_type type, unsigned index, size_t length, size_t used)
{
    v4l2_buffer b;
    v4l2_plane pl[VIDEO_MAX_PLANES];
    std::memset(&b, 0, sizeof(b));
    std::memset(pl, 0, sizeof(pl));
    b.type = type;
    b.memory = V4L2_MEMORY_MMAP;
    b.index = index;
    b.length = 1;
    b.m.planes = pl;
    pl[0].length = static_cast<quint32>(length);
    pl[0].bytesused = static_cast<quint32>(used);
    return xioctl(fd, VIDIOC_QBUF, &b) == 0;
}

} // namespace

PiV4l2MjpegDecoder::PiV4l2MjpegDecoder() = default;
PiV4l2MjpegDecoder::~PiV4l2MjpegDecoder() { close(); }

bool PiV4l2MjpegDecoder::open(const QString& device)
{
    close();
    m_device = device;
    const QByteArray path = device.toLocal8Bit();
    m_fd = ::open(path.constData(), O_RDWR | O_NONBLOCK);
    if (m_fd < 0) {
        return false;
    }
    struct stat st;
    if (::fstat(m_fd, &st) != 0 || !S_ISCHR(st.st_mode)) {
        ::close(m_fd);
        m_fd = -1;
        return false;
    }
    return true;
}

void PiV4l2MjpegDecoder::releaseBuffers()
{
    if (m_fd < 0) return;
    if (m_streaming) {
        v4l2_buf_type t = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
        xioctl(m_fd, VIDIOC_STREAMOFF, &t);
        t = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE;
        xioctl(m_fd, VIDIOC_STREAMOFF, &t);
        m_streaming = false;
    }
    for (unsigned i = 0; i < m_inCount; ++i) {
        if (m_inMem[i] && m_inMem[i] != MAP_FAILED) ::munmap(m_inMem[i], m_inLen[i]);
        m_inMem[i] = nullptr;
        m_inBusy[i] = false;
    }
    for (unsigned i = 0; i < m_outCount; ++i) {
        if (m_outMem[i] && m_outMem[i] != MAP_FAILED) ::munmap(m_outMem[i], m_outLen[i]);
        m_outMem[i] = nullptr;
    }
    const unsigned hadIn = m_inCount;
    const unsigned hadOut = m_outCount;
    m_inCount = 0;
    m_outCount = 0;
    m_inFlight = 0;
    v4l2_requestbuffers rb;
    std::memset(&rb, 0, sizeof(rb));
    rb.memory = V4L2_MEMORY_MMAP;
    rb.count = 0;
    if (hadIn) {
        rb.type = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE;
        xioctl(m_fd, VIDIOC_REQBUFS, &rb);
    }
    if (hadOut) {
        rb.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
        xioctl(m_fd, VIDIOC_REQBUFS, &rb);
    }
    m_frameW = m_frameH = m_capW = m_capH = m_capStride = 0;
}

void PiV4l2MjpegDecoder::close()
{
    releaseBuffers();
    if (m_fd >= 0) {
        ::close(m_fd);
        m_fd = -1;
    }
    m_latest = QImage();
}

bool PiV4l2MjpegDecoder::parseJpegSize(const uchar* data, int size, int* w, int* h)
{
    if (!data || size < 4 || data[0] != 0xFF || data[1] != 0xD8) {
        return false;
    }
    int i = 2;
    while (i + 9 < size) {
        if (data[i] != 0xFF) {
            ++i;
            continue;
        }
        const uchar marker = data[i + 1];
        if (marker == 0xFF) { ++i; continue; }
        if (marker == 0xD8 || marker == 0xD9 || (marker >= 0xD0 && marker <= 0xD7)) {
            i += 2;
            continue;
        }
        if (i + 4 > size) break;
        const int segLen = (data[i + 2] << 8) | data[i + 3];
        if (marker >= 0xC0 && marker <= 0xCF && marker != 0xC4 && marker != 0xC8
            && marker != 0xCC) {
            if (i + 9 > size) return false;
            *h = (data[i + 5] << 8) | data[i + 6];
            *w = (data[i + 7] << 8) | data[i + 8];
            return *w > 0 && *h > 0;
        }
        if (marker == 0xDA) break;
        i += 2 + segLen;
    }
    return false;
}

bool PiV4l2MjpegDecoder::configure(int width, int height)
{
    releaseBuffers();
    if (m_fd < 0) return false;

    int inW = 0, inH = 0, inStride = 0, inSize = 0;
    if (!setPlaneFormat(m_fd, V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE, V4L2_PIX_FMT_MJPEG,
                        width, height, &inStride, &inW, &inH, &inSize)) {
        qWarning() << "Pi MJPEG decoder: S_FMT OUTPUT failed:" << strerror(errno);
        return false;
    }
    if (inW != width || inH != height) {
        qWarning() << "Pi MJPEG decoder: OUTPUT format adjusted to"
                                      << inW << "x" << inH;
        return false;
    }

    int capW = 0, capH = 0, capStride = 0, capSize = 0;
    if (!setPlaneFormat(m_fd, V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE, V4L2_PIX_FMT_BGR4,
                        width, height, &capStride, &capW, &capH, &capSize)) {
        qWarning() << "Pi MJPEG decoder: S_FMT CAPTURE failed:" << strerror(errno);
        return false;
    }
    (void)capSize; // mmap length covers the full driver-allocated buffer

    auto initQueue = [this](v4l2_buf_type type, unsigned nbufs,
                            void* mem[], size_t len[], unsigned* count) -> bool {
        v4l2_requestbuffers rb;
        std::memset(&rb, 0, sizeof(rb));
        rb.count = nbufs;
        rb.type = type;
        rb.memory = V4L2_MEMORY_MMAP;
        if (xioctl(m_fd, VIDIOC_REQBUFS, &rb) < 0) return false;
        for (unsigned i = 0; i < rb.count; ++i) {
            v4l2_buffer b;
            v4l2_plane pl[VIDEO_MAX_PLANES];
            std::memset(&b, 0, sizeof(b));
            std::memset(pl, 0, sizeof(pl));
            b.type = type;
            b.memory = V4L2_MEMORY_MMAP;
            b.index = i;
            b.length = 1;
            b.m.planes = pl;
            if (xioctl(m_fd, VIDIOC_QUERYBUF, &b) < 0) return false;
            len[i] = pl[0].length;
            mem[i] = ::mmap(nullptr, pl[0].length, PROT_READ | PROT_WRITE,
                            MAP_SHARED, m_fd, pl[0].m.mem_offset);
            if (mem[i] == MAP_FAILED) {
                mem[i] = nullptr;
                return false;
            }
        }
        *count = rb.count;
        return true;
    };

    if (!initQueue(V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE, 4, m_inMem, m_inLen, &m_inCount)
        || !initQueue(V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE, 4, m_outMem, m_outLen, &m_outCount)) {
        qWarning() << "Pi MJPEG decoder: buffer allocation failed:" << strerror(errno);
        releaseBuffers();
        return false;
    }

    // bcm2835-codec decoder order: STREAMON on OUTPUT enables the MMAL output
    // port, then the capture buffers are queued and CAPTURE is started.
    v4l2_buf_type t = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE;
    if (xioctl(m_fd, VIDIOC_STREAMON, &t) < 0) {
        qWarning() << "Pi MJPEG decoder: STREAMON output failed:" << strerror(errno);
        releaseBuffers();
        return false;
    }
    for (unsigned i = 0; i < m_outCount; ++i) {
        if (!queueBuffer(m_fd, V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE, i, m_outLen[i], 0)) {
            qWarning() << "Pi MJPEG decoder: QBUF capture failed:" << strerror(errno);
            releaseBuffers();
            return false;
        }
    }
    t = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
    if (xioctl(m_fd, VIDIOC_STREAMON, &t) < 0) {
        qWarning() << "Pi MJPEG decoder: STREAMON capture failed:" << strerror(errno);
        releaseBuffers();
        return false;
    }

    m_frameW = width;
    m_frameH = height;
    m_capW = capW;
    m_capH = capH;
    m_capStride = capStride;
    m_streaming = true;
    m_inFlight = 0;
    m_latest = QImage();
    qInfo() << "Pi MJPEG decoder configured" << width << "x" << height
                               << "-> BGR4" << capW << "x" << capH << "stride" << capStride;
    return true;
}

void PiV4l2MjpegDecoder::drain(int* decodedCount)
{
    if (m_fd < 0) return;

    // Collect decoded capture buffers.
    for (;;) {
        v4l2_buffer b;
        v4l2_plane pl[VIDEO_MAX_PLANES];
        std::memset(&b, 0, sizeof(b));
        std::memset(pl, 0, sizeof(pl));
        b.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
        b.memory = V4L2_MEMORY_MMAP;
        b.length = 1;
        b.m.planes = pl;
        if (xioctl(m_fd, VIDIOC_DQBUF, &b) < 0) {
            break; // EAGAIN: nothing completed
        }
        const unsigned idx = b.index;
        const size_t used = pl[0].bytesused;
        if (idx < m_outCount && (b.flags & V4L2_BUF_FLAG_ERROR) == 0 && used > 0) {
            const uchar* src = static_cast<const uchar*>(m_outMem[idx]);
            QImage img(m_frameW, m_frameH, QImage::Format_RGB32);
            if (!img.isNull()) {
                const int rowBytes = m_frameW * 4;
                for (int y = 0; y < m_frameH; ++y) {
                    std::memcpy(img.scanLine(y), src + static_cast<size_t>(y) * m_capStride,
                                static_cast<size_t>(rowBytes));
                }
                m_latest = img;
                ++m_decoded;
                if (decodedCount) ++(*decodedCount);
            }
        }
        queueBuffer(m_fd, V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE, idx, m_outLen[idx], 0);
    }

    // Reclaim consumed input buffers.
    for (;;) {
        v4l2_buffer b;
        v4l2_plane pl[VIDEO_MAX_PLANES];
        std::memset(&b, 0, sizeof(b));
        std::memset(pl, 0, sizeof(pl));
        b.type = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE;
        b.memory = V4L2_MEMORY_MMAP;
        b.length = 1;
        b.m.planes = pl;
        if (xioctl(m_fd, VIDIOC_DQBUF, &b) < 0) {
            break;
        }
        if (b.index < m_inCount) {
            m_inBusy[b.index] = false;
            if (m_inFlight > 0) --m_inFlight;
        }
    }
}

PiV4l2MjpegDecoder::Result PiV4l2MjpegDecoder::submit(const uchar* jpeg, int size,
                                                      QImage& outFrame, quint64* newFrames)
{
    if (m_fd < 0) {
        return Result::Error;
    }
    int w = 0, h = 0;
    if (!parseJpegSize(jpeg, size, &w, &h)) {
        // Not something we can hand to the hardware decoder; leave it to the
        // software path for this frame (not fatal).
        return Result::Pending;
    }
    if (!m_streaming || w != m_frameW || h != m_frameH) {
        if (!configure(w, h)) {
            return Result::Error;
        }
    }

    int decodedNow = 0;
    drain(&decodedNow);

    // Queue the new JPEG into a free OUTPUT buffer (drop the frame when the
    // decoder is not keeping up, so latency stays bounded).
    unsigned freeIdx = m_inCount;
    for (unsigned i = 0; i < m_inCount; ++i) {
        if (!m_inBusy[i]) { freeIdx = i; break; }
    }
    if (freeIdx < m_inCount && static_cast<size_t>(size) <= m_inLen[freeIdx]) {
        std::memcpy(m_inMem[freeIdx], jpeg, static_cast<size_t>(size));
        if (queueBuffer(m_fd, V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE, freeIdx, m_inLen[freeIdx],
                        static_cast<size_t>(size))) {
            m_inBusy[freeIdx] = true;
            ++m_inFlight;
        } else {
            qWarning() << "Pi MJPEG decoder: QBUF output failed:" << strerror(errno);
            return Result::Error;
        }
    }

    // Opportunistically drain again: the VPU may have completed a frame while
    // we were queueing (or in response to the queue operation itself).
    drain(&decodedNow);

    if (newFrames) *newFrames = static_cast<quint64>(decodedNow);
    if (!m_latest.isNull()) {
        outFrame = m_latest;
        return Result::Frame;
    }
    return Result::Pending;
}

#else // !Q_OS_LINUX

PiV4l2MjpegDecoder::PiV4l2MjpegDecoder() = default;
PiV4l2MjpegDecoder::~PiV4l2MjpegDecoder() = default;

bool PiV4l2MjpegDecoder::open(const QString& device)
{
    m_device = device;
    return false;
}
void PiV4l2MjpegDecoder::close() {}
void PiV4l2MjpegDecoder::releaseBuffers() {}
bool PiV4l2MjpegDecoder::configure(int, int) { return false; }
void PiV4l2MjpegDecoder::drain(int*) {}
bool PiV4l2MjpegDecoder::parseJpegSize(const uchar*, int, int*, int*) { return false; }

PiV4l2MjpegDecoder::Result PiV4l2MjpegDecoder::submit(const uchar*, int, QImage&, quint64*)
{
    return Result::Error;
}

#endif // Q_OS_LINUX
