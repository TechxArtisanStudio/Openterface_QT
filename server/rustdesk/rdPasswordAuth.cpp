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

#include "rdPasswordAuth.h"
#include "rdCrypto.h"

#include <QMutexLocker>
#include <QRandomGenerator>

namespace rd {

void PasswordAuth::configure(const QString& permanentPassword)
{
    QMutexLocker lock(&m_mutex);
    m_permanent = permanentPassword;
    rotateTemporaryLocked();
}

QString PasswordAuth::rotateTemporary()
{
    QMutexLocker lock(&m_mutex);
    return rotateTemporaryLocked();
}

QString PasswordAuth::rotateTemporaryLocked()
{
    QString s;
    s.reserve(6);
    for (int i = 0; i < 6; ++i) s.append(QChar('0' + QRandomGenerator::global()->bounded(10)));
    m_temporary = s;
    return m_temporary;
}

void PasswordAuth::clear()
{
    QMutexLocker lock(&m_mutex);
    m_permanent.clear();
    m_temporary.clear();
}

QString PasswordAuth::temporaryPassword() const
{
    QMutexLocker lock(&m_mutex);
    return m_temporary;
}

QString PasswordAuth::permanentPassword() const
{
    QMutexLocker lock(&m_mutex);
    return m_permanent;
}

bool PasswordAuth::hasPermanentPassword() const
{
    QMutexLocker lock(&m_mutex);
    return !m_permanent.isEmpty();
}

QByteArray PasswordAuth::hashPassword(const QString& password, const QString& salt, const QString& challenge)
{
    const QByteArray h1 = crypto::sha256((password + salt).toUtf8());
    return crypto::sha256(h1 + challenge.toUtf8());
}

bool PasswordAuth::hashEquals(const QString& password, const QString& salt, const QString& challenge,
                              const QByteArray& received)
{
    return crypto::constantTimeEquals(hashPassword(password, salt, challenge), received);
}

int PasswordAuth::verify(const QByteArray& received, const QString& salt, const QString& challenge)
{
    QMutexLocker lock(&m_mutex);
    if (received.size() != 32) return MATCH_NONE;
    if (!m_temporary.isEmpty() && hashEquals(m_temporary, salt, challenge, received)) {
        rotateTemporaryLocked();
        return MATCH_TEMPORARY;
    }
    if (!m_permanent.isEmpty() && hashEquals(m_permanent, salt, challenge, received)) {
        return MATCH_PERMANENT;
    }
    return MATCH_NONE;
}

bool PasswordAuth::isEmptyPasswordHash(const QByteArray& received, const QString& salt, const QString& challenge)
{
    if (received.size() != 32) return true;
    return crypto::constantTimeEquals(hashPassword(QString(), salt, challenge), received);
}

} // namespace rd
