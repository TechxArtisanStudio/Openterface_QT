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

#ifndef VNC_FRAMEBUFFER_H
#define VNC_FRAMEBUFFER_H

#include <QImage>
#include <QRect>
#include <QSize>
#include <QVector>

/**
 * Keeps the latest target frame as QImage::Format_RGB32 and tracks which
 * 32x32 tiles changed since the last time clients were updated.
 *
 * This is the Qt counterpart of the 32x32 dirty-tile differencing used by the
 * Openterface Android VNC server (vnc_server_jni.c).
 */
class VncFramebuffer {
public:
    VncFramebuffer();

    void reset();

    bool hasFrame() const { return !m_frame.isNull(); }
    QSize size() const { return m_frame.size(); }
    const QImage& frame() const { return m_frame; }

    /**
     * Feed a new source frame (any QImage format).
     * Returns true if the frame is new/resized or any tile changed.
     */
    bool updateFromImage(const QImage& source);

    bool isFullDirty() const { return m_fullDirty; }

    int tilesX() const { return m_tilesX; }
    int tilesY() const { return m_tilesY; }
    const QVector<quint8>& dirtyFlags() const { return m_dirty; }

    /// Dirty rectangles in pixel coordinates, merged across tile rows.
    /// Does not clear the dirty flags.
    QVector<QRect> dirtyRects() const;

    /// Merge a per-client tile dirty map into pixel rectangles.
    static QVector<QRect> mergeDirtyRects(const QVector<quint8>& flags,
                                          int tilesX, int tilesY,
                                          const QSize& frameSize);

    /// Clear all dirty flags (call after every pending client was served).
    void clearDirty();

private:
    QImage m_frame;              // Format_RGB32
    int m_tilesX = 0;
    int m_tilesY = 0;
    QVector<quint8> m_dirty;     // one flag per 32x32 tile
    bool m_fullDirty = true;
};

#endif // VNC_FRAMEBUFFER_H
