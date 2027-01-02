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

#include "rdRendezvous.h"
#include "rdProtobuf.h"
#include "rdCrypto.h"

namespace rd {
namespace rendezvous {

bool parse(const QByteArray& data, Incoming* m)
{
    if (!m) return false;
    *m = Incoming();
    m->raw = data;
    QList<Field> top;
    if (!rd::parse(data, &top)) return false;
    for (const Field& f : top) {
        if (f.wireType != WT_LEN || !f.hasBytes) continue;
        QList<Field> fs;
        const bool ok = rd::parse(f.bytes, &fs);
        switch (f.number) {
        case M_REGISTER_PEER_RESPONSE:
            m->type = M_REGISTER_PEER_RESPONSE;
            if (ok) for (const Field& x : fs) if (x.number == 2) m->requestPk = x.varint != 0;
            break;
        case M_PUNCH_HOLE:
            m->type = M_PUNCH_HOLE;
            if (ok) for (const Field& x : fs) {
                switch (x.number) {
                case 1: m->socketAddr = x.bytes; break;
                case 2: m->relayServer = x.asString(); break;
                case 3: m->natType = (int)x.varint; break;
                case 5: m->forceRelay = x.varint != 0; break;
                default: break;
                }
            }
            break;
        case M_FETCH_LOCAL_ADDR:
            m->type = M_FETCH_LOCAL_ADDR;
            if (ok) for (const Field& x : fs) {
                switch (x.number) {
                case 1: m->socketAddr = x.bytes; break;
                case 2: m->relayServer = x.asString(); break;
                default: break;
                }
            }
            break;
        case M_CONFIGURE_UPDATE:
            m->type = M_CONFIGURE_UPDATE;
            if (ok) for (const Field& x : fs) {
                if (x.number == 1) m->serial = (int)x.varint;
                else if (x.number == 2) m->rendezvousServers.append(x.asString());
            }
            break;
        case M_REGISTER_PK_RESPONSE:
            m->type = M_REGISTER_PK_RESPONSE;
            if (ok) for (const Field& x : fs) {
                switch (x.number) {
                case 1: m->pkResult = (int)x.varint; break;
                case 2: m->keepAlive = (int)x.varint; break;
                default: break;
                }
            }
            break;
        case M_REQUEST_RELAY:
            m->type = M_REQUEST_RELAY;
            if (ok) for (const Field& x : fs) {
                switch (x.number) {
                case 1: m->id = x.asString(); break;
                case 2: m->uuid = x.asString(); break;
                case 3: m->socketAddr = x.bytes; break;
                case 4: m->relayServer = x.asString(); break;
                case 5: m->secure = x.varint != 0; break;
                case 6: m->licenceKey = x.asString(); break;
                case 7: m->connType = (int)x.varint; break;
                default: break;
                }
            }
            break;
        case M_RELAY_RESPONSE:
            m->type = M_RELAY_RESPONSE;
            if (ok) for (const Field& x : fs) {
                switch (x.number) {
                case 1: m->socketAddr = x.bytes; break;
                case 2: m->uuid = x.asString(); break;
                case 3: m->relayServer = x.asString(); break;
                case 4: m->id = x.asString(); break;
                case 5: m->pk = x.bytes; break;
                case 6: m->refuseReason = x.asString(); break;
                case 7: m->version = x.asString(); break;
                default: break;
                }
            }
            break;
        case M_PUNCH_HOLE_RESPONSE:
            m->type = M_PUNCH_HOLE_RESPONSE;
            if (ok) for (const Field& x : fs) {
                switch (x.number) {
                case 1: m->socketAddr = x.bytes; break;
                case 2: m->pk = x.bytes; break;
                case 3: m->failure = (int)x.varint; break;
                case 4: m->relayServer = x.asString(); break;
                case 5: m->natType = (int)x.varint; break;
                case 6: m->isLocal = x.varint != 0; break;
                case 7: m->otherFailure = x.asString(); break;
                default: break;
                }
            }
            break;
        default:
            if (m->type == 0) m->type = f.number;
            break;
        }
    }
    return true;
}

QByteArray encodeRegisterPeer(const QString& id, int serial)
{
    Writer rp;
    rp.string(1, id).varint(2, (uint64_t)serial);
    Writer w;
    w.message(M_REGISTER_PEER, rp);
    return w.toByteArray();
}

QByteArray encodeRegisterPk(const QString& id, const QByteArray& uuid, const QByteArray& pk)
{
    Writer rk;
    rk.string(1, id).bytes(2, uuid).bytes(3, pk);
    Writer w;
    w.message(M_REGISTER_PK, rk);
    return w.toByteArray();
}

QByteArray encodeRelayResponse(const QByteArray& socketAddr, const QString& uuid,
                               const QString& relayServer, const QString& id, const QString& version)
{
    Writer rr;
    if (!socketAddr.isEmpty()) rr.bytes(1, socketAddr);
    if (!uuid.isEmpty()) rr.string(2, uuid);
    if (!relayServer.isEmpty()) rr.string(3, relayServer);
    if (!id.isEmpty()) rr.string(4, id);
    if (!version.isEmpty()) rr.string(7, version);
    Writer w;
    w.message(M_RELAY_RESPONSE, rr);
    return w.toByteArray();
}

QByteArray encodeRequestRelay(const QString& licenceKey, const QString& uuid, const QString& id)
{
    Writer rf;
    if (!id.isEmpty()) rf.string(1, id);
    if (!uuid.isEmpty()) rf.string(2, uuid);
    if (!licenceKey.isEmpty()) rf.string(6, licenceKey);
    Writer w;
    w.message(M_REQUEST_RELAY, rf);
    return w.toByteArray();
}

QString newUuidV4()
{
    QByteArray b = crypto::randomBytes(16);
    b[6] = (char)((b[6] & 0x0F) | 0x40);
    b[8] = (char)((b[8] & 0x3F) | 0x80);
    QString s;
    s.reserve(36);
    const QString hex = QString::fromLatin1(b.toHex());
    for (int i = 0; i < 16; ++i) {
        if (i == 4 || i == 6 || i == 8 || i == 10) s.append('-');
        s.append(hex.mid(i * 2, 2));
    }
    return s;
}

} // namespace rendezvous
} // namespace rd
