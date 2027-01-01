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

#include "vncEncoding.h"
#include "vncConstants.h"

#include <QVarLengthArray>

namespace VncEncoding {

namespace {

inline void appendU32(QByteArray& out, quint32 v)
{
    out.append(static_cast<char>((v >> 24) & 0xFF));
    out.append(static_cast<char>((v >> 16) & 0xFF));
    out.append(static_cast<char>((v >> 8) & 0xFF));
    out.append(static_cast<char>(v & 0xFF));
}

inline void appendPixel4(QByteArray& out, quint32 key)
{
    // The key was produced by memcpy() from the pixel memory, so its in-memory
    // byte order is already the client's byte order.
    out.append(reinterpret_cast<const char*>(&key), 4);
}

inline void appendCpx3(QByteArray& out, quint32 key, int cpxOffset)
{
    const uchar* b = reinterpret_cast<const uchar*>(&key);
    out.append(reinterpret_cast<const char*>(b + cpxOffset), 3);
}

} // namespace

// ===========================================================================
// Raw
// ===========================================================================

void appendRaw(QByteArray& out, const VncPixelBuffer& fb, const QRect& rect)
{
    const int w = rect.width();
    const int h = rect.height();
    for (int yy = 0; yy < h; ++yy) {
        const uchar* p = fb.pixel(rect.x(), rect.y() + yy);
        out.append(reinterpret_cast<const char*>(p), w * 4);
    }
}

// ===========================================================================
// Hextile
// ===========================================================================

void appendHextile(QByteArray& out, const VncPixelBuffer& fb, const QRect& rect)
{
    const int x0 = rect.x();
    const int y0 = rect.y();
    const int rw = rect.width();
    const int rh = rect.height();

    struct SubRect {
        int x, y, w;
        quint32 colour;
    };

    for (int ty = 0; ty < rh; ty += 16) {
        const int th = qMin(16, rh - ty);
        for (int tx = 0; tx < rw; tx += 16) {
            const int tw = qMin(16, rw - tx);
            const int px = x0 + tx;
            const int py = y0 + ty;

            const quint32 bg = fb.pixelKey(px, py);

            bool solid = true;
            for (int yy = 0; yy < th && solid; ++yy) {
                for (int xx = 0; xx < tw; ++xx) {
                    if (fb.pixelKey(px + xx, py + yy) != bg) {
                        solid = false;
                        break;
                    }
                }
            }
            if (solid) {
                // BackgroundSpecified only -> a solid tile.
                out.append(static_cast<char>(2));
                appendPixel4(out, bg);
                continue;
            }

            // Collect maximal horizontal runs of non-background pixels. Runs of
            // the same colour that touch vertically stay separate; this keeps
            // the encoder simple while still producing few subrects for text
            // and UI content.
            QVarLengthArray<SubRect, 32> subs;
            bool allSameFg = true;
            quint32 fg = 0;
            bool haveFg = false;
            for (int yy = 0; yy < th; ++yy) {
                int xx = 0;
                while (xx < tw) {
                    const quint32 c = fb.pixelKey(px + xx, py + yy);
                    if (c == bg) {
                        ++xx;
                        continue;
                    }
                    const int runStart = xx;
                    while (xx < tw && fb.pixelKey(px + xx, py + yy) == c) {
                        ++xx;
                    }
                    subs.append({runStart, yy, xx - runStart, c});
                    if (!haveFg) {
                        fg = c;
                        haveFg = true;
                    } else if (c != fg) {
                        allSameFg = false;
                    }
                }
            }

            if (subs.isEmpty() || subs.size() > 255) {
                // Fallback: raw tile.
                out.append(static_cast<char>(1));
                for (int yy = 0; yy < th; ++yy) {
                    const uchar* p = fb.pixel(px, py + yy);
                    out.append(reinterpret_cast<const char*>(p), tw * 4);
                }
                continue;
            }

            const bool coloured = !allSameFg;
            quint8 subenc = 2; // BackgroundSpecified
            if (!coloured) subenc |= 4; // ForegroundSpecified
            subenc |= 8;                // AnySubrects
            if (coloured) subenc |= 16; // SubrectsColoured

            out.append(static_cast<char>(subenc));
            appendPixel4(out, bg);
            if (!coloured) {
                appendPixel4(out, fg);
            }
            out.append(static_cast<char>(subs.size() & 0xFF));
            for (const SubRect& s : subs) {
                if (coloured) {
                    appendPixel4(out, s.colour);
                }
                out.append(static_cast<char>(((s.x & 0x0F) << 4) | (s.y & 0x0F)));
                out.append(static_cast<char>(((s.w - 1) & 0x0F) << 4)); // height is always 1
            }
        }
    }
}

#ifdef OPF_VNC_HAVE_ZLIB

// ===========================================================================
// Zlib stream
// ===========================================================================

ZlibStream::~ZlibStream()
{
    reset();
}

void ZlibStream::reset()
{
    if (m_initialized) {
        deflateEnd(&m_zs);
        m_initialized = false;
    }
    std::memset(&m_zs, 0, sizeof(m_zs));
}

bool ZlibStream::deflateSyncFlush(const char* data, int len, QByteArray& out)
{
    if (!m_initialized) {
        std::memset(&m_zs, 0, sizeof(m_zs));
        // Level 3: good compression with low CPU cost on ARM KVM hosts.
        if (deflateInit(&m_zs, 3) != Z_OK) {
            return false;
        }
        m_initialized = true;
    }

    m_zs.next_in = reinterpret_cast<Bytef*>(const_cast<char*>(data));
    m_zs.avail_in = static_cast<uInt>(len);

    char chunk[16384];
    do {
        m_zs.next_out = reinterpret_cast<Bytef*>(chunk);
        m_zs.avail_out = sizeof(chunk);
        const int rc = deflate(&m_zs, Z_SYNC_FLUSH);
        if (rc != Z_OK && rc != Z_BUF_ERROR) {
            return false;
        }
        const int produced = static_cast<int>(sizeof(chunk) - m_zs.avail_out);
        if (produced > 0) {
            out.append(chunk, produced);
        }
    } while (m_zs.avail_out == 0);
    return true;
}

// ===========================================================================
// Zlib encoding (type 6)
// ===========================================================================

bool appendZlib(QByteArray& out, ZlibStream& stream, const VncPixelBuffer& fb, const QRect& rect)
{
    const int w = rect.width();
    const int h = rect.height();

    QByteArray raw;
    raw.reserve(w * h * 4);
    for (int yy = 0; yy < h; ++yy) {
        const uchar* p = fb.pixel(rect.x(), rect.y() + yy);
        raw.append(reinterpret_cast<const char*>(p), w * 4);
    }

    QByteArray compressed;
    if (!stream.deflateSyncFlush(raw.constData(), raw.size(), compressed)) {
        return false;
    }
    appendU32(out, static_cast<quint32>(compressed.size()));
    out.append(compressed);
    return true;
}

// ===========================================================================
// ZRLE encoding (type 16)
// ===========================================================================

namespace {

constexpr int kPaletteMaxSize = 127;
constexpr int kPaletteHashSize = 4096;

struct ZrlePaletteHelper {
    quint32 palette[kPaletteMaxSize];
    quint8  index[kPaletteMaxSize + kPaletteHashSize];
    quint32 key[kPaletteMaxSize + kPaletteHashSize];
    int     size = 0;

    static int hash(quint32 pix) { return static_cast<int>((pix ^ (pix >> 17)) & 4095u); }

    void init()
    {
        std::memset(index, 255, sizeof(index));
        size = 0;
    }

    void insert(quint32 pix)
    {
        if (size < kPaletteMaxSize) {
            int i = hash(pix);
            while (index[i] != 255 && key[i] != pix) {
                ++i;
            }
            if (index[i] != 255) {
                return; // already present
            }
            index[i] = static_cast<quint8>(size);
            key[i] = pix;
            palette[size] = pix;
        }
        ++size; // size may exceed the palette limit -> palette disabled
    }

    int lookup(quint32 pix) const
    {
        int i = hash(pix);
        while (index[i] != 255 && key[i] != pix) {
            ++i;
        }
        return index[i] != 255 ? index[i] : 0;
    }
};

void encodeZrleTile(QByteArray& out, const VncPixelBuffer& fb, int x, int y, int w, int h)
{
    const int n = w * h;
    QVarLengthArray<quint32, 4096> pix(n);
    for (int yy = 0; yy < h; ++yy) {
        for (int xx = 0; xx < w; ++xx) {
            pix[yy * w + xx] = fb.pixelKey(x + xx, y + yy);
        }
    }

    ZrlePaletteHelper ph;
    ph.init();

    int runs = 0;
    int singlePixels = 0;
    {
        int i = 0;
        while (i < n) {
            const quint32 p = pix[i++];
            if (i >= n || pix[i] != p) {
                ++singlePixels;
            } else {
                while (i < n && pix[i] == p) {
                    ++i;
                }
                ++runs;
            }
            ph.insert(p);
        }
    }

    // Solid tile.
    if (ph.size == 1) {
        out.append(static_cast<char>(1));
        appendCpx3(out, ph.palette[0], fb.cpxOffset);
        return;
    }

    static const int bitsPerPackedPixel[16] = {
        0, 1, 2, 2, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4
    };

    constexpr int kCpxBytes = 3; // 32bpp depth 24 -> 3-byte CPIXEL
    bool useRle = false;
    bool usePalette = false;

    int estimatedBytes = n * kCpxBytes; // raw
    const int plainRleBytes = (kCpxBytes + 1) * (runs + singlePixels);
    if (plainRleBytes < estimatedBytes) {
        useRle = true;
        estimatedBytes = plainRleBytes;
    }

    if (ph.size < 128) {
        const int paletteRleBytes = kCpxBytes * ph.size + 2 * runs + singlePixels;
        if (paletteRleBytes < estimatedBytes) {
            useRle = true;
            usePalette = true;
            estimatedBytes = paletteRleBytes;
        }
        if (ph.size < 17) {
            const int packedBytes = kCpxBytes * ph.size
                                  + (n * bitsPerPackedPixel[ph.size - 1]) / 8;
            if (packedBytes < estimatedBytes) {
                useRle = false;
                usePalette = true;
                estimatedBytes = packedBytes;
            }
        }
    }

    if (!usePalette) {
        ph.size = 0;
    }

    out.append(static_cast<char>((useRle ? 128 : 0) | (ph.size & 0x7F)));

    for (int i = 0; i < ph.size; ++i) {
        appendCpx3(out, ph.palette[i], fb.cpxOffset);
    }

    if (useRle) {
        int p = 0;
        while (p < n) {
            const quint32 v = pix[p];
            const int start = p;
            while (p < n && pix[p] == v) {
                ++p;
            }
            int len = p - start;
            if (len <= 2 && usePalette) {
                const int index = ph.lookup(v);
                if (len == 2) {
                    out.append(static_cast<char>(index));
                }
                out.append(static_cast<char>(index));
                continue;
            }
            if (usePalette) {
                out.append(static_cast<char>(ph.lookup(v) | 128));
            } else {
                appendCpx3(out, v, fb.cpxOffset);
            }
            len -= 1;
            while (len >= 255) {
                out.append(static_cast<char>(255));
                len -= 255;
            }
            out.append(static_cast<char>(len));
        }
    } else if (usePalette) {
        // Packed palette pixels: MSB first, each row padded to a byte boundary.
        const int bppp = bitsPerPackedPixel[ph.size - 1];
        int p = 0;
        for (int yy = 0; yy < h; ++yy) {
            int nbits = 0;
            quint8 byte = 0;
            for (int xx = 0; xx < w; ++xx) {
                const int index = ph.lookup(pix[p++]);
                byte = static_cast<quint8>((byte << bppp) | index);
                nbits += bppp;
                if (nbits >= 8) {
                    out.append(static_cast<char>(byte));
                    nbits = 0;
                    byte = 0;
                }
            }
            if (nbits > 0) {
                byte = static_cast<quint8>(byte << (8 - nbits));
                out.append(static_cast<char>(byte));
            }
        }
    } else {
        // Raw CPIXELs.
        for (int k = 0; k < n; ++k) {
            appendCpx3(out, pix[k], fb.cpxOffset);
        }
    }
}

} // namespace

bool appendZrle(QByteArray& out, ZlibStream& stream, const VncPixelBuffer& fb, const QRect& rect)
{
    QByteArray tiles;
    const int x0 = rect.x();
    const int y0 = rect.y();
    const int rw = rect.width();
    const int rh = rect.height();

    for (int ty = 0; ty < rh; ty += Vnc::kZrleTileHeight) {
        const int th = qMin(Vnc::kZrleTileHeight, rh - ty);
        for (int tx = 0; tx < rw; tx += Vnc::kZrleTileWidth) {
            const int tw = qMin(Vnc::kZrleTileWidth, rw - tx);
            encodeZrleTile(tiles, fb, x0 + tx, y0 + ty, tw, th);
        }
    }

    QByteArray compressed;
    if (!stream.deflateSyncFlush(tiles.constData(), tiles.size(), compressed)) {
        return false;
    }
    appendU32(out, static_cast<quint32>(compressed.size()));
    out.append(compressed);
    return true;
}

#endif // OPF_VNC_HAVE_ZLIB

} // namespace VncEncoding
