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

#include "piJpegEncoder.h"

#include <QDebug>
#include <QElapsedTimer>

#include "log/opflogging.h"

OPF_LOGGING_CATEGORY(log_server_vnc_jpeg, "opf.server.vnc.jpeg")

#ifdef Q_OS_LINUX

#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <poll.h>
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

} // namespace

PiJpegEncoder::PiJpegEncoder() = default;
PiJpegEncoder::~PiJpegEncoder() { close(); }

bool PiJpegEncoder::open(const QString& device)
{
    close();
    m_failed = false;
    m_device = device;
    const QByteArray path = device.toLocal8Bit();
    m_fd = ::open(path.constData(), O_RDWR | O_NONBLOCK);
    if (m_fd < 0) {
        qCInfo(log_server_vnc_jpeg) << "hardware JPEG encoder unavailable:" << device
                                    << strerror(errno);
        return false;
    }
    struct stat st;
    if (::fstat(m_fd, &st) != 0 || !S_ISCHR(st.st_mode)) {
        qCInfo(log_server_vnc_jpeg) << device << "is not a V4L2 character device";
        ::close(m_fd);
        m_fd = -1;
        return false;
    }
    qCInfo(log_server_vnc_jpeg) << "hardware JPEG encoder opened:" << device;
    return true;
}

void PiJpegEncoder::releaseBuffers()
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
    }
    for (unsigned i = 0; i < m_outCount; ++i) {
        if (m_outMem[i] && m_outMem[i] != MAP_FAILED) ::munmap(m_outMem[i], m_outLen[i]);
        m_outMem[i] = nullptr;
    }
    const unsigned inCount = m_inCount;
    const unsigned outCount = m_outCount;
    m_inCount = 0;
    m_outCount = 0;
    v4l2_requestbuffers rb;
    std::memset(&rb, 0, sizeof(rb));
    rb.memory = V4L2_MEMORY_MMAP;
    rb.count = 0;
    if (inCount) {
        rb.type = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE;
        xioctl(m_fd, VIDIOC_REQBUFS, &rb);
    }
    if (outCount) {
        rb.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
        xioctl(m_fd, VIDIOC_REQBUFS, &rb);
    }
    m_w = m_h = m_stride = 0;
}

void PiJpegEncoder::close()
{
    releaseBuffers();
    if (m_fd >= 0) {
        ::close(m_fd);
        m_fd = -1;
    }
    m_streaming = false;
    m_quality = -1;
    m_inNext = 0;
}

bool PiJpegEncoder::configure(int width, int height)
{
    releaseBuffers();
    if (m_fd < 0) return false;

    int inW = 0, inH = 0, inStride = 0, inSize = 0;
    if (!setPlaneFormat(m_fd, V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE, V4L2_PIX_FMT_BGR4,
                        width, height, &inStride, &inW, &inH, &inSize)) {
        qCWarning(log_server_vnc_jpeg) << "S_FMT OUTPUT failed:" << strerror(errno);
        return false;
    }
    if (inW != width || inStride < width * 4) {
        // The driver adjusts unsupported widths (e.g. <32) to a different
        // value; the JPEG would then not match the VNC rectangle.
        qCWarning(log_server_vnc_jpeg) << "encoder adjusted frame" << width << "x" << height
                                       << "to" << inW << "x" << inH << "- unsupported size";
        return false;
    }

    int capW = 0, capH = 0, capStride = 0, capSize = 0;
    if (!setPlaneFormat(m_fd, V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE, V4L2_PIX_FMT_JPEG,
                        width, height, &capStride, &capW, &capH, &capSize)) {
        qCWarning(log_server_vnc_jpeg) << "S_FMT CAPTURE failed:" << strerror(errno);
        return false;
    }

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

    if (!initQueue(V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE, 2, m_inMem, m_inLen, &m_inCount)
        || !initQueue(V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE, 2, m_outMem, m_outLen, &m_outCount)) {
        qCWarning(log_server_vnc_jpeg) << "buffer allocation failed:" << strerror(errno);
        releaseBuffers();
        return false;
    }

    for (unsigned i = 0; i < m_outCount; ++i) {
        v4l2_buffer b;
        v4l2_plane pl[VIDEO_MAX_PLANES];
        std::memset(&b, 0, sizeof(b));
        std::memset(pl, 0, sizeof(pl));
        b.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
        b.memory = V4L2_MEMORY_MMAP;
        b.index = i;
        b.length = 1;
        b.m.planes = pl;
        pl[0].length = m_outLen[i];
        if (xioctl(m_fd, VIDIOC_QBUF, &b) < 0) {
            qCWarning(log_server_vnc_jpeg) << "QBUF capture failed:" << strerror(errno);
            releaseBuffers();
            return false;
        }
    }

    v4l2_buf_type t = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
    if (xioctl(m_fd, VIDIOC_STREAMON, &t) < 0) {
        qCWarning(log_server_vnc_jpeg) << "STREAMON capture failed:" << strerror(errno);
        releaseBuffers();
        return false;
    }
    t = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE;
    if (xioctl(m_fd, VIDIOC_STREAMON, &t) < 0) {
        qCWarning(log_server_vnc_jpeg) << "STREAMON output failed:" << strerror(errno);
        releaseBuffers();
        return false;
    }

    m_w = width;
    m_h = height;
    m_stride = inStride;
    m_streaming = true;
    m_quality = -1;
    m_inNext = 0;
    qCInfo(log_server_vnc_jpeg) << "encoder configured" << width << "x" << height
                                << "input stride" << inStride;
    return true;
}

bool PiJpegEncoder::encode(const QImage& rgb32, int quality, QByteArray& jpegOut)
{
    if (m_fd < 0 || m_failed) return false;
    if (rgb32.isNull() || rgb32.format() != QImage::Format_RGB32) return false;
    const int w = rgb32.width();
    const int h = rgb32.height();
    if (w <= 0 || h <= 0) return false;

    QElapsedTimer timer;
    timer.start();

    if (!m_streaming || w != m_w || h != m_h) {
        if (!configure(w, h)) {
            m_failed = true;
            return false;
        }
    }

    quality = qBound(1, quality, 95);
    if (quality != m_quality) {
        v4l2_control ctl;
        std::memset(&ctl, 0, sizeof(ctl));
        ctl.id = V4L2_CID_JPEG_COMPRESSION_QUALITY;
        ctl.value = quality;
        if (xioctl(m_fd, VIDIOC_S_CTRL, &ctl) < 0) {
            qCWarning(log_server_vnc_jpeg) << "quality control failed:" << strerror(errno);
            m_failed = true;
            return false;
        }
        m_quality = quality;
    }

    // Fill the next input buffer (row-strided copy from the QImage).
    const unsigned ii = m_inNext % m_inCount;
    uchar* dst = static_cast<uchar*>(m_inMem[ii]);
    for (int y = 0; y < h; ++y) {
        std::memcpy(dst + static_cast<size_t>(y) * m_stride,
                    rgb32.constScanLine(y), static_cast<size_t>(w) * 4);
    }
    m_inNext = (ii + 1) % qMax(1u, m_inCount);

    v4l2_buffer b;
    v4l2_plane pl[VIDEO_MAX_PLANES];
    std::memset(&b, 0, sizeof(b));
    std::memset(pl, 0, sizeof(pl));
    b.type = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE;
    b.memory = V4L2_MEMORY_MMAP;
    b.index = ii;
    b.length = 1;
    b.m.planes = pl;
    pl[0].length = static_cast<quint32>(m_inLen[ii]);
    pl[0].bytesused = static_cast<quint32>(static_cast<size_t>(m_stride) * h);
    if (xioctl(m_fd, VIDIOC_QBUF, &b) < 0) {
        qCWarning(log_server_vnc_jpeg) << "QBUF input failed:" << strerror(errno);
        m_failed = true;
        return false;
    }

    // Wait for the encoded JPEG to come back (bounded).
    const int timeoutMs = qBound(50, 20 + (w * h) / 60000, 500);
    pollfd pfd;
    pfd.fd = m_fd;
    pfd.events = POLLIN;
    pfd.revents = 0;
    const int pr = ::poll(&pfd, 1, timeoutMs);
    if (pr <= 0) {
        qCWarning(log_server_vnc_jpeg) << "encode poll" << (pr == 0 ? "timeout" : "error")
                                       << "for" << w << "x" << h;
        m_failed = true;
        return false;
    }

    unsigned ci = 0;
    size_t used = 0;
    std::memset(&b, 0, sizeof(b));
    std::memset(pl, 0, sizeof(pl));
    b.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
    b.memory = V4L2_MEMORY_MMAP;
    b.length = 1;
    b.m.planes = pl;
    if (xioctl(m_fd, VIDIOC_DQBUF, &b) < 0) {
        qCWarning(log_server_vnc_jpeg) << "DQBUF capture failed:" << strerror(errno);
        m_failed = true;
        return false;
    }
    ci = b.index;
    used = pl[0].bytesused;
    if (ci >= m_outCount || used == 0 || used > m_outLen[ci]) {
        qCWarning(log_server_vnc_jpeg) << "invalid JPEG buffer" << ci << used;
        m_failed = true;
        return false;
    }
    jpegOut = QByteArray(static_cast<const char*>(m_outMem[ci]), static_cast<int>(used));

    // Return the capture buffer and the consumed input buffer to their queues.
    std::memset(&b, 0, sizeof(b));
    std::memset(pl, 0, sizeof(pl));
    b.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
    b.memory = V4L2_MEMORY_MMAP;
    b.index = ci;
    b.length = 1;
    b.m.planes = pl;
    pl[0].length = static_cast<quint32>(m_outLen[ci]);
    xioctl(m_fd, VIDIOC_QBUF, &b);

    unsigned inReturned = 0;
    size_t inUsed = 0;
    std::memset(&b, 0, sizeof(b));
    std::memset(pl, 0, sizeof(pl));
    b.type = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE;
    b.memory = V4L2_MEMORY_MMAP;
    b.length = 1;
    b.m.planes = pl;
    if (xioctl(m_fd, VIDIOC_DQBUF, &b) == 0) {
        inReturned = b.index;
        inUsed = pl[0].bytesused;
        (void)inReturned;
        (void)inUsed;
    }

    m_lastMs = timer.elapsed();
    m_totalMs += m_lastMs;
    ++m_frames;
    return true;
}

#else // !Q_OS_LINUX

PiJpegEncoder::PiJpegEncoder() = default;
PiJpegEncoder::~PiJpegEncoder() = default;

bool PiJpegEncoder::open(const QString& device)
{
    m_device = device;
    m_failed = true;
    return false;
}

void PiJpegEncoder::close() {}
void PiJpegEncoder::releaseBuffers() {}

bool PiJpegEncoder::configure(int, int) { return false; }

bool PiJpegEncoder::encode(const QImage&, int, QByteArray&) { return false; }

#endif // Q_OS_LINUX
