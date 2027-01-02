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

#ifndef VNC_PIXEL_FORMAT_H
#define VNC_PIXEL_FORMAT_H

#include <QByteArray>
#include <QtGlobal>

/**
 * RFB PIXEL_FORMAT description plus helpers.
 *
 * The server's native framebuffer is QImage::Format_RGB32 (0xFFRRGGBB), which
 * on little-endian hosts has the byte layout B,G,R,X — exactly RFB 32bpp
 * little-endian truecolour with shifts R=16,G=8,B=0. Clients that request a
 * different 32bpp truecolour layout (max 255 per channel) are supported by
 * repacking the frame; anything else keeps the native layout.
 */
struct VncPixelFormat {
    quint8  bitsPerPixel = 32;
    quint8  depth        = 24;
    bool    bigEndian    = false;
    bool    trueColour   = true;
    quint16 redMax       = 255;
    quint16 greenMax     = 255;
    quint16 blueMax      = 255;
    quint8  redShift     = 16;
    quint8  greenShift   = 8;
    quint8  blueShift    = 0;

    static VncPixelFormat native() { return VncPixelFormat(); }

    bool isNative() const
    {
        return bitsPerPixel == 32 && depth == 24 && !bigEndian && trueColour
            && redMax == 255 && greenMax == 255 && blueMax == 255
            && redShift == 16 && greenShift == 8 && blueShift == 0;
    }

    /// True when the server can produce pixels in this format.
    bool isSupported() const
    {
        if (bitsPerPixel != 32 || !trueColour) return false;
        if (redMax != 255 || greenMax != 255 || blueMax != 255) return false;
        const int r = redShift / 8, g = greenShift / 8, b = blueShift / 8;
        if ((redShift | greenShift | blueShift) & 0x07) return false;
        if (r > 3 || g > 3 || b > 3) return false;
        if (r == g || g == b || r == b) return false;
        const int mn = qMin(r, qMin(g, b));
        const int mx = qMax(r, qMax(g, b));
        return (mx - mn) == 2; // the three colour bytes are contiguous
    }

    /// Byte offset (inside the 4-byte pixel, in client byte order) of the first
    /// of the 3 colour bytes.  Used for ZRLE CPIXELs.
    int cpxOffset() const
    {
        const int used = redShift / 8 + greenShift / 8 + blueShift / 8;
        const int unusedValuePos = 6 - used; // 0+1+2+3 = 6
        const int memIdx = bigEndian ? (3 - unusedValuePos) : unusedValuePos;
        return memIdx == 3 ? 0 : 1;
    }

    /// Serialize to the 16-byte RFB wire format.
    QByteArray toBytes() const
    {
        QByteArray out;
        out.reserve(16);
        out.append(static_cast<char>(bitsPerPixel));
        out.append(static_cast<char>(depth));
        out.append(static_cast<char>(bigEndian ? 1 : 0));
        out.append(static_cast<char>(trueColour ? 1 : 0));
        out.append(static_cast<char>((redMax >> 8) & 0xFF));
        out.append(static_cast<char>(redMax & 0xFF));
        out.append(static_cast<char>((greenMax >> 8) & 0xFF));
        out.append(static_cast<char>(greenMax & 0xFF));
        out.append(static_cast<char>((blueMax >> 8) & 0xFF));
        out.append(static_cast<char>(blueMax & 0xFF));
        out.append(static_cast<char>(redShift));
        out.append(static_cast<char>(greenShift));
        out.append(static_cast<char>(blueShift));
        out.append(3, '\0');
        return out;
    }

    /// Parse a 16-byte RFB PIXEL_FORMAT.
    static bool fromBytes(const char *data, VncPixelFormat *out)
    {
        if (!data || !out) return false;
        const auto *p = reinterpret_cast<const uchar *>(data);
        VncPixelFormat f;
        f.bitsPerPixel = p[0];
        f.depth        = p[1];
        f.bigEndian    = p[2] != 0;
        f.trueColour   = p[3] != 0;
        f.redMax       = static_cast<quint16>((p[4] << 8) | p[5]);
        f.greenMax     = static_cast<quint16>((p[6] << 8) | p[7]);
        f.blueMax      = static_cast<quint16>((p[8] << 8) | p[9]);
        f.redShift     = p[10];
        f.greenShift   = p[11];
        f.blueShift    = p[12];
        *out = f;
        return true;
    }

    /// Convert a 0xFFRRGGBB pixel into the client's 32-bit pixel value.
    static quint32 packRgb32(quint32 rgb, const VncPixelFormat& f)
    {
        const quint32 r = (rgb >> 16) & 0xFF;
        const quint32 g = (rgb >> 8) & 0xFF;
        const quint32 b = rgb & 0xFF;
        return (r << f.redShift) | (g << f.greenShift) | (b << f.blueShift);
    }

    /// Write a packed pixel value in the client's byte order.
    static void writePixel(uchar *dst, quint32 value, const VncPixelFormat& f)
    {
        if (f.bigEndian) {
            dst[0] = static_cast<uchar>(value >> 24);
            dst[1] = static_cast<uchar>(value >> 16);
            dst[2] = static_cast<uchar>(value >> 8);
            dst[3] = static_cast<uchar>(value);
        } else {
            dst[0] = static_cast<uchar>(value);
            dst[1] = static_cast<uchar>(value >> 8);
            dst[2] = static_cast<uchar>(value >> 16);
            dst[3] = static_cast<uchar>(value >> 24);
        }
    }
};

#endif // VNC_PIXEL_FORMAT_H
