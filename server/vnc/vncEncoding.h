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

#ifndef VNC_ENCODING_H
#define VNC_ENCODING_H

#include <QByteArray>
#include <QRect>
#include <QtGlobal>
#include <cstring>

#ifdef OPF_VNC_HAVE_ZLIB
#include <zlib.h>
#endif

/**
 * A 4-bytes-per-pixel view of the framebuffer in the client's pixel format.
 * For the native format the buffer points directly into the QImage bits;
 * otherwise it points at a repacked copy owned by the client connection.
 */
struct VncPixelBuffer {
    const uchar* bits = nullptr;
    int stride = 0;
    int width  = 0;
    int height = 0;
    int bpp    = 4;
    int cpxOffset = 0; // offset of the 3 colour bytes inside a 4-byte pixel

    const uchar* pixel(int x, int y) const
    {
        return bits + static_cast<qsizetype>(y) * stride + static_cast<qsizetype>(x) * bpp;
    }

    /// 32-bit identity key for a pixel (byte order preserved from memory).
    quint32 pixelKey(int x, int y) const
    {
        quint32 v = 0;
        std::memcpy(&v, pixel(x, y), 4);
        return v;
    }
};

namespace VncEncoding {

/// Raw encoding (type 0): uncompressed pixel rows.
void appendRaw(QByteArray& out, const VncPixelBuffer& fb, const QRect& rect);

/// Hextile encoding (type 5): 16x16 tiles, solid/background/foreground/subrects.
void appendHextile(QByteArray& out, const VncPixelBuffer& fb, const QRect& rect);

#ifdef OPF_VNC_HAVE_ZLIB

/// Per-connection zlib stream (one for Zlib encoding, one for ZRLE).
class ZlibStream {
public:
    ZlibStream() = default;
    ~ZlibStream();
    ZlibStream(const ZlibStream&) = delete;
    ZlibStream& operator=(const ZlibStream&) = delete;

    void reset();

    /// Compress data and flush with Z_SYNC_FLUSH, appending the output to out.
    bool deflateSyncFlush(const char* data, int len, QByteArray& out);

private:
    z_stream m_zs {};
    bool m_initialized = false;
};

/// Zlib encoding (type 6): raw rect data compressed with the connection stream.
bool appendZlib(QByteArray& out, ZlibStream& stream, const VncPixelBuffer& fb, const QRect& rect);

/// ZRLE encoding (type 16): 64x64 tiles, CPIXELs, compressed with the stream.
bool appendZrle(QByteArray& out, ZlibStream& stream, const VncPixelBuffer& fb, const QRect& rect);

#endif // OPF_VNC_HAVE_ZLIB

} // namespace VncEncoding

#endif // VNC_ENCODING_H
