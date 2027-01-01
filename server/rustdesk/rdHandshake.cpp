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

#include "rdHandshake.h"
#include "rdTransport.h"
#include "rdMessages.h"
#include "rdProtobuf.h"
#include "rdCrypto.h"

#include <QList>

namespace rd {
namespace handshake {

bool serverHandshake(Transport& transport, const QString& deviceId, const QByteArray& signSeed,
                     QByteArray* sessionKeyOut, QString* error)
{
    if (sessionKeyOut) sessionKeyOut->clear();

    const QPair<QByteArray, QByteArray> box = crypto::boxKeypair();
    const QByteArray ourPk = box.first;
    const QByteArray ourSk = box.second;

    if (!transport.writeFrame(msg::encodeSignedIdMessage(deviceId, ourPk, signSeed))) {
        if (error) *error = QStringLiteral("failed to send signed id");
        return false;
    }

    QByteArray resp;
    QString readErr;
    const int rr = transport.readFrame(&resp, &readErr);
    if (rr == 0) {
        if (error) *error = QStringLiteral("peer closed connection during handshake");
        return false;
    }
    if (rr < 0) {
        if (error) *error = QStringLiteral("handshake read failed: %1").arg(readErr);
        return false;
    }
    if (resp.isEmpty()) {
        // Peer sent an empty Message: it could not verify our signature and
        // continues without encryption.
        return true;
    }

    QList<Field> top;
    if (!parse(resp, &top)) {
        if (error) *error = QStringLiteral("malformed handshake message");
        return false;
    }
    bool sawPublicKey = false;
    QByteArray asymmetric;
    QByteArray symmetric;
    for (const Field& f : top) {
        if (f.number == msg::U_PUBLIC_KEY && f.wireType == WT_LEN && f.hasBytes) {
            sawPublicKey = true;
            QList<Field> pkFields;
            if (parse(f.bytes, &pkFields)) {
                for (const Field& p : pkFields) {
                    if (p.number == 1) asymmetric = p.bytes;
                    else if (p.number == 2) symmetric = p.bytes;
                }
            }
        }
    }
    if (!sawPublicKey) {
        if (error) *error = QStringLiteral("unexpected handshake message");
        return false;
    }
    if (asymmetric.isEmpty()) {
        // Peer could not validate our signed pk and asked to fall back.
        return true;
    }
    if (asymmetric.size() != 32) {
        if (error) *error = QStringLiteral("invalid handshake public key length %1").arg(asymmetric.size());
        return false;
    }
    if (symmetric.isEmpty()) {
        if (error) *error = QStringLiteral("missing encrypted session key");
        return false;
    }
    QByteArray zeroNonce(24, '\0');
    bool ok = false;
    const QByteArray key = crypto::boxOpen(asymmetric, zeroNonce, symmetric, ourSk, &ok);
    if (!ok) {
        if (error) *error = QStringLiteral("handshake session key decryption failed");
        return false;
    }
    if (key.size() != 32) {
        if (error) *error = QStringLiteral("invalid session key length %1").arg(key.size());
        return false;
    }
    transport.enableEncryption(key);
    if (sessionKeyOut) *sessionKeyOut = key;
    return true;
}

} // namespace handshake
} // namespace rd
