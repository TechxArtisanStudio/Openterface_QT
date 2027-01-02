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

#ifndef RD_RELAY_IDENTITY_H
#define RD_RELAY_IDENTITY_H

#include <QByteArray>
#include <QString>

// Persistent RustDesk relay identity (device ID, registration UUID and the
// Ed25519 signing key registered at hbbs via RegisterPk). Stored through
// GlobalSetting (rustdesk/deviceId, rustdesk/uuidHex, rustdesk/signSeedHex).

namespace rd {

struct RelayIdentity {
    QString id;
    QByteArray uuid;
    QByteArray signSeed;
    QByteArray signPk;
};

namespace identity {

RelayIdentity ensure(const QString& requestedId);
QString peekId();
QByteArray regenerateUuid();
QString regenerateId();
QString toHex(const QByteArray& bytes);
QByteArray fromHex(const QString& hex);

} // namespace identity
} // namespace rd

#endif // RD_RELAY_IDENTITY_H
