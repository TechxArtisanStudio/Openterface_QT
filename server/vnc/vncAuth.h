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

#ifndef VNC_AUTH_H
#define VNC_AUTH_H

#include <QByteArray>
#include <QString>

/**
 * VNC authentication (security type 2).
 *
 * The server sends a 16-byte challenge; the client encrypts it with DES-ECB
 * using the password padded/truncated to 8 bytes as the key (with the usual
 * VNC bit-reversed key bytes, as implemented by d3des.c).
 */
namespace VncAuth {

/// Encrypt a 16-byte challenge with the given password (VNC DES).
QByteArray encryptChallenge(const QString& password, const QByteArray& challenge16);

/// Constant-time comparison of the client's response with the expected one.
bool verifyResponse(const QString& password,
                    const QByteArray& challenge16,
                    const QByteArray& response16);

} // namespace VncAuth

#endif // VNC_AUTH_H
