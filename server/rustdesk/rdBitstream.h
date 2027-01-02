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

#ifndef RD_BITSTREAM_H
#define RD_BITSTREAM_H

#include <QByteArray>

// H.264/H.265 bitstream helpers used before wrapping encoded frames into
// EncodedVideoFrame messages. RustDesk's H.264/H.265 frames are Annex-B byte
// streams whose keyframes carry parameter sets (SPS/PPS, plus VPS for H.265).

namespace rd {
namespace bitstream {

bool isAnnexB(const QByteArray& data);
QByteArray toAnnexB(const QByteArray& data);
bool containsParameterSets(int codecId, const QByteArray& annexB);
bool containsIdr(int codecId, const QByteArray& annexB);

} // namespace bitstream
} // namespace rd

#endif // RD_BITSTREAM_H
