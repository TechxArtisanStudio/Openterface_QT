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

#include "rdBitstream.h"
#include "rdCodecNegotiator.h"

namespace rd {
namespace bitstream {

namespace {

bool hasStartCodeAt(const QByteArray& data, int off)
{
    const int n = data.size();
    if (off >= 0 && off + 3 <= n && data[off] == 0 && data[off + 1] == 0 && data[off + 2] == 1) return true;
    if (off >= 0 && off + 4 <= n && data[off] == 0 && data[off + 1] == 0 && data[off + 2] == 0 && data[off + 3] == 1) return true;
    return false;
}

// Iterate NAL units of an Annex-B stream. Visitor returns true to stop.
template <typename Visitor>
void scanNals(const QByteArray& data, Visitor visitor)
{
    const int n = data.size();
    if (n < 4) return;
    const uint8_t* d = reinterpret_cast<const uint8_t*>(data.constData());
    int pos = 0;
    int nalStart = -1;
    while (pos + 3 < n) {
        int scLen = 0;
        if (d[pos] == 0 && d[pos + 1] == 0) {
            if (d[pos + 2] == 1) scLen = 3;
            else if (pos + 3 < n && d[pos + 2] == 0 && d[pos + 3] == 1) scLen = 4;
        }
        if (scLen > 0) {
            if (nalStart >= 0 && pos > nalStart) {
                if (visitor(d, nalStart, pos)) return;
            }
            nalStart = pos + scLen;
            pos = nalStart;
        } else {
            ++pos;
        }
    }
    if (nalStart >= 0 && nalStart < n) {
        visitor(d, nalStart, n);
    }
}

inline int h264Type(const uint8_t* d, int nalStart) { return d[nalStart] & 0x1F; }
inline int h265Type(const uint8_t* d, int nalStart) { return (d[nalStart] >> 1) & 0x3F; }

} // namespace

bool isAnnexB(const QByteArray& data)
{
    return hasStartCodeAt(data, 0);
}

QByteArray toAnnexB(const QByteArray& data)
{
    if (data.isEmpty()) return data;
    if (isAnnexB(data)) return data;
    // Treat as AVCC (4-byte big-endian NAL lengths).
    QByteArray out;
    out.reserve(data.size() + 16);
    int pos = 0;
    const int n = data.size();
    const uint8_t* d = reinterpret_cast<const uint8_t*>(data.constData());
    while (pos + 4 <= n) {
        const uint32_t len = ((uint32_t)d[pos] << 24) | ((uint32_t)d[pos + 1] << 16)
                           | ((uint32_t)d[pos + 2] << 8) | (uint32_t)d[pos + 3];
        if (len == 0 || (uint64_t)pos + 4 + len > (uint64_t)n) return data;
        out.append('\0');
        out.append('\0');
        out.append('\0');
        out.append('\1');
        out.append(data.constData() + pos + 4, (int)len);
        pos += 4 + (int)len;
    }
    if (pos != n || out.isEmpty()) return data;
    return out;
}

bool containsParameterSets(int codecId, const QByteArray& annexB)
{
    if (annexB.isEmpty()) return false;
    bool sps = false, pps = false, vps = false;
    const bool hevc = (codecId == codec::CODEC_H265);
    scanNals(annexB, [&](const uint8_t* d, int s, int) {
        const int type = hevc ? h265Type(d, s) : h264Type(d, s);
        if (hevc) {
            if (type == 32) vps = true;
            else if (type == 33) sps = true;
            else if (type == 34) pps = true;
            return vps && sps && pps;
        }
        if (type == 7) sps = true;
        else if (type == 8) pps = true;
        return sps && pps;
    });
    return sps && pps && (!hevc || vps);
}

bool containsIdr(int codecId, const QByteArray& annexB)
{
    if (annexB.isEmpty()) return false;
    bool idr = false;
    const bool hevc = (codecId == codec::CODEC_H265);
    scanNals(annexB, [&](const uint8_t* d, int s, int) {
        const int type = hevc ? h265Type(d, s) : h264Type(d, s);
        if (hevc) {
            if (type == 19 || type == 20 || type == 21) idr = true;
        } else if (type == 5) {
            idr = true;
        }
        return idr;
    });
    return idr;
}

} // namespace bitstream
} // namespace rd
