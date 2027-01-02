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

#include "rdRelayIdentity.h"
#include "rdCrypto.h"
#include "ui/globalsetting.h"

#include <QMutex>
#include <QRandomGenerator>

namespace rd {
namespace identity {

namespace {

QMutex g_identityMutex;

QString randomNumericId()
{
    QString s;
    s.reserve(9);
    s.append(QChar('1' + QRandomGenerator::global()->bounded(9)));
    for (int i = 1; i < 9; ++i) s.append(QChar('0' + QRandomGenerator::global()->bounded(10)));
    return s;
}

} // namespace

QString toHex(const QByteArray& bytes)
{
    return QString::fromLatin1(bytes.toHex());
}

QByteArray fromHex(const QString& hex)
{
    QString s = hex.trimmed();
    if (s.isEmpty() || (s.size() & 1) != 0) return QByteArray();
    bool ok = false;
    const QByteArray out = QByteArray::fromHex(s.toLatin1());
    Q_UNUSED(ok);
    return out;
}

RelayIdentity ensure(const QString& requestedId)
{
    QMutexLocker lock(&g_identityMutex);
    GlobalSetting& s = GlobalSetting::instance();

    QString id = s.getRustDeskDeviceId();
    const QString req = requestedId.trimmed();
    if (req.size() >= 6) {
        if (req != id) s.setRustDeskDeviceId(req);
        id = req;
    }
    if (id.size() < 6) {
        id = randomNumericId();
        s.setRustDeskDeviceId(id);
    }
    QByteArray uuid = fromHex(s.getRustDeskUuidHex());
    if (uuid.size() != 16) {
        uuid = crypto::randomBytes(16);
        s.setRustDeskUuidHex(toHex(uuid));
    }
    QByteArray seed = fromHex(s.getRustDeskSignSeedHex());
    if (seed.size() != 32) {
        seed = crypto::randomBytes(32);
        s.setRustDeskSignSeedHex(toHex(seed));
    }
    RelayIdentity out;
    out.id = id;
    out.uuid = uuid;
    out.signSeed = seed;
    out.signPk = crypto::ed25519PublicKey(seed);
    return out;
}

QString peekId()
{
    QMutexLocker lock(&g_identityMutex);
    return GlobalSetting::instance().getRustDeskDeviceId();
}

QByteArray regenerateUuid()
{
    QMutexLocker lock(&g_identityMutex);
    const QByteArray uuid = crypto::randomBytes(16);
    GlobalSetting::instance().setRustDeskUuidHex(toHex(uuid));
    return uuid;
}

QString regenerateId()
{
    QMutexLocker lock(&g_identityMutex);
    const QString id = randomNumericId();
    GlobalSetting::instance().setRustDeskDeviceId(id);
    return id;
}

} // namespace identity
} // namespace rd
