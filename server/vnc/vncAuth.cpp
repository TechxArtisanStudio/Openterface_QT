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

#include "vncAuth.h"
#include "d3des.h"

namespace VncAuth {

QByteArray encryptChallenge(const QString& password, const QByteArray& challenge16)
{
    // Key is the password truncated/padded to 8 bytes (raw bytes, no NUL terminator).
    const QByteArray pw = password.toUtf8();
    unsigned char key[8] = {0, 0, 0, 0, 0, 0, 0, 0};
    const int n = qMin(pw.size(), 8);
    for (int i = 0; i < n; ++i) {
        key[i] = static_cast<unsigned char>(pw.at(i));
    }

    QByteArray out = challenge16.left(16);
    out.resize(16);
    if (out.size() < 16) {
        out.append(QByteArray(16 - out.size(), '\0'));
    }

    unsigned char *buf = reinterpret_cast<unsigned char *>(out.data());
    rfbDesKey(key, EN0);
    for (int block = 0; block < 2; ++block) {
        rfbDes(buf + block * 8, buf + block * 8);
    }
    return out;
}

bool verifyResponse(const QString& password,
                    const QByteArray& challenge16,
                    const QByteArray& response16)
{
    if (challenge16.size() != 16 || response16.size() != 16) {
        return false;
    }
    const QByteArray expected = encryptChallenge(password, challenge16);
    unsigned char diff = 0;
    for (int i = 0; i < 16; ++i) {
        diff |= static_cast<unsigned char>(expected.at(i) ^ response16.at(i));
    }
    return diff == 0;
}

} // namespace VncAuth
