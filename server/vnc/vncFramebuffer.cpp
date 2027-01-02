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

#include "vncFramebuffer.h"
#include "vncConstants.h"

#include <cstring>

VncFramebuffer::VncFramebuffer() = default;

void VncFramebuffer::reset()
{
    m_frame = QImage();
    m_tilesX = 0;
    m_tilesY = 0;
    m_dirty.clear();
    m_fullDirty = true;
}

bool VncFramebuffer::updateFromImage(const QImage& source)
{
    if (source.isNull()) {
        return false;
    }

    const QImage rgb = (source.format() == QImage::Format_RGB32)
                           ? source
                           : source.convertToFormat(QImage::Format_RGB32);
    if (rgb.isNull()) {
        return false;
    }

    const int ts = Vnc::kTileSize;
    const int w = rgb.width();
    const int h = rgb.height();

    // New frame or resolution change: everything is dirty.
    if (m_frame.isNull() || m_frame.size() != rgb.size()) {
        m_frame = rgb;
        m_tilesX = (w + ts - 1) / ts;
        m_tilesY = (h + ts - 1) / ts;
        m_dirty.fill(1, m_tilesX * m_tilesY);
        m_fullDirty = true;
        return true;
    }

    bool anyChanged = false;
    for (int ty = 0; ty < m_tilesY; ++ty) {
        const int y0 = ty * ts;
        const int y1 = qMin(h, y0 + ts);
        for (int tx = 0; tx < m_tilesX; ++tx) {
            const int idx = ty * m_tilesX + tx;
            if (m_dirty[idx]) {
                anyChanged = true; // already dirty from an earlier tick
                continue;
            }
            const int x0 = tx * ts;
            const int x1 = qMin(w, x0 + ts);
            const int rowBytes = (x1 - x0) * 4;
            bool changed = false;
            for (int y = y0; y < y1; ++y) {
                const uchar* n = rgb.constScanLine(y) + x0 * 4;
                const uchar* o = m_frame.constScanLine(y) + x0 * 4;
                if (std::memcmp(n, o, static_cast<size_t>(rowBytes)) != 0) {
                    changed = true;
                    break;
                }
            }
            if (changed) {
                m_dirty[idx] = 1;
                anyChanged = true;
            }
        }
    }

    m_frame = rgb;
    return anyChanged;
}

QVector<QRect> VncFramebuffer::dirtyRects() const
{
    if (m_frame.isNull()) {
        return {};
    }
    if (m_fullDirty) {
        return { QRect(0, 0, m_frame.width(), m_frame.height()) };
    }
    return mergeDirtyRects(m_dirty, m_tilesX, m_tilesY, m_frame.size());
}

QVector<QRect> VncFramebuffer::mergeDirtyRects(const QVector<quint8>& flags,
                                               int tilesX, int tilesY,
                                               const QSize& frameSize)
{
    QVector<QRect> rects;
    if (flags.size() < tilesX * tilesY || tilesX <= 0 || tilesY <= 0) {
        return rects;
    }
    const int ts = Vnc::kTileSize;
    const int w = frameSize.width();
    const int h = frameSize.height();

    // Indices into rects that belong to the previous tile row and may be
    // extended vertically by the current row.
    QVector<int> open;
    for (int ty = 0; ty < tilesY; ++ty) {
        QVector<int> nextOpen;
        int tx = 0;
        while (tx < tilesX) {
            if (!flags[ty * tilesX + tx]) {
                ++tx;
                continue;
            }
            const int start = tx;
            while (tx < tilesX && flags[ty * tilesX + tx]) {
                ++tx;
            }
            const int x0 = start * ts;
            const int x1 = qMin(w, tx * ts);
            const int y0 = ty * ts;
            const int y1 = qMin(h, y0 + ts);

            bool extended = false;
            for (int idx : open) {
                QRect& r = rects[idx];
                if (r.x() == x0 && r.width() == (x1 - x0) && r.bottom() + 1 == y0) {
                    r.setBottom(y1 - 1);
                    nextOpen.append(idx);
                    extended = true;
                    break;
                }
            }
            if (!extended) {
                rects.append(QRect(x0, y0, x1 - x0, y1 - y0));
                nextOpen.append(rects.size() - 1);
            }
        }
        open = nextOpen;
    }
    return rects;
}

void VncFramebuffer::clearDirty()
{
    m_dirty.fill(0);
    m_fullDirty = false;
}
