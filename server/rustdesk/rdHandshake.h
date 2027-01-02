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

#ifndef RD_HANDSHAKE_H
#define RD_HANDSHAKE_H

#include <QByteArray>
#include <QString>

namespace rd {

class Transport;

// RustDesk secure-connection handshake (server / controlled side).
//
//   B -> A : Message.signed_id = SignedId { Ed25519_sign(IdPk { id, ephemeral box pk }) }
//   A -> B : Message.public_key = PublicKey { asymmetric = A ephemeral box pk,
//                                             symmetric  = box(sealed 32-byte session key) }
//   B opens the box with its ephemeral secret key and enables secretbox encryption.
//
// A peer that declines encryption sends an empty Message or a PublicKey with an
// empty asymmetric_value; in that case the transport stays plaintext and
// sessionKeyOut is cleared.
namespace handshake {

bool serverHandshake(Transport& transport, const QString& deviceId, const QByteArray& signSeed,
                     QByteArray* sessionKeyOut, QString* error = nullptr);

} // namespace handshake
} // namespace rd

#endif // RD_HANDSHAKE_H
