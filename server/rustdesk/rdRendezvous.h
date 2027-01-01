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

#ifndef RD_RENDEZVOUS_H
#define RD_RENDEZVOUS_H

#include <QByteArray>
#include <QList>
#include <QString>
#include <QStringList>

// Typed encoders/decoders for the RustDesk rendezvous protocol
// (rustdesk hbb_common protos/rendezvous.proto, hbbs compatible).
// Impersonates the controlled (server) peer: registers with an ID server
// (hbbs) over UDP, answers PunchHole / FetchLocalAddr / RequestRelay by
// asking for a relay (hbbr) session through RelayResponse + RequestRelay.

namespace rd {
namespace rendezvous {

// RendezvousMessage.oneof union field numbers
constexpr int M_REGISTER_PEER = 6;
constexpr int M_REGISTER_PEER_RESPONSE = 7;
constexpr int M_PUNCH_HOLE_REQUEST = 8;
constexpr int M_PUNCH_HOLE = 9;
constexpr int M_PUNCH_HOLE_SENT = 10;
constexpr int M_PUNCH_HOLE_RESPONSE = 11;
constexpr int M_FETCH_LOCAL_ADDR = 12;
constexpr int M_LOCAL_ADDR = 13;
constexpr int M_CONFIGURE_UPDATE = 14;
constexpr int M_REGISTER_PK = 15;
constexpr int M_REGISTER_PK_RESPONSE = 16;
constexpr int M_REQUEST_RELAY = 18;
constexpr int M_RELAY_RESPONSE = 19;

// RegisterPkResponse.result enum
constexpr int PK_OK = 0;
constexpr int PK_UUID_MISMATCH = 2;
constexpr int PK_ID_EXISTS = 3;
constexpr int PK_TOO_FREQUENT = 4;
constexpr int PK_INVALID_ID_FORMAT = 5;
constexpr int PK_NOT_SUPPORT = 6;
constexpr int PK_SERVER_ERROR = 7;
constexpr int PK_NOT_DEPLOYED = 8;

struct Incoming {
    int type = 0;
    QByteArray raw;

    // RegisterPeerResponse
    bool requestPk = false;

    // RegisterPkResponse
    int pkResult = 0;
    int keepAlive = 0;

    // PunchHole / FetchLocalAddr / RequestRelay
    QByteArray socketAddr;
    QString relayServer;
    int natType = 0;
    bool forceRelay = false;

    // RequestRelay / RelayResponse
    QString id;
    QString uuid;
    QString licenceKey;
    bool secure = false;
    int connType = 0;
    QByteArray pk;

    // PunchHoleResponse
    int failure = 0;
    QString otherFailure;
    bool isLocal = false;

    // RelayResponse
    QString refuseReason;
    QString version;

    // ConfigUpdate
    int serial = 0;
    QStringList rendezvousServers;
};

bool parse(const QByteArray& data, Incoming* out);

QByteArray encodeRegisterPeer(const QString& id, int serial);
QByteArray encodeRegisterPk(const QString& id, const QByteArray& uuid, const QByteArray& pk);
QByteArray encodeRelayResponse(const QByteArray& socketAddr, const QString& uuid,
                               const QString& relayServer, const QString& id, const QString& version);
QByteArray encodeRequestRelay(const QString& licenceKey, const QString& uuid, const QString& id);
QString newUuidV4();

} // namespace rendezvous
} // namespace rd

#endif // RD_RENDEZVOUS_H
