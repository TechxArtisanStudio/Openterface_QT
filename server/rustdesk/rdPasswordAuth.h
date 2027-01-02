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

#ifndef RD_PASSWORD_AUTH_H
#define RD_PASSWORD_AUTH_H

#include <QMutex>
#include <QString>

// Access-password verification for the RustDesk-compatible server.
//
// Mirrors the official RustDesk model: the controlled side may have a permanent
// (user-configured) password and always has a one-time/temporary password.
// A login succeeds when its password hash matches either one; a login matching
// the one-time password immediately rotates it.
//
// Password hash on the wire (RustDesk connection.rs validate_one_password):
//   h1   = SHA-256(password UTF-8 || salt UTF-8)
//   hash = SHA-256(h1 || challenge UTF-8)

namespace rd {

class PasswordAuth {
public:
    static constexpr int MATCH_NONE = 0;
    static constexpr int MATCH_PERMANENT = 1;
    static constexpr int MATCH_TEMPORARY = 2;

    void configure(const QString& permanentPassword);
    QString rotateTemporary();
    void clear();

    QString temporaryPassword() const;
    QString permanentPassword() const;
    bool hasPermanentPassword() const;

    // Verifies a LoginRequest password hash against the one-time password first,
    // then the permanent password. A temporary match rotates the one-time password.
    int verify(const QByteArray& received, const QString& salt, const QString& challenge);

    static QByteArray hashPassword(const QString& password, const QString& salt, const QString& challenge);
    static bool isEmptyPasswordHash(const QByteArray& received, const QString& salt, const QString& challenge);

private:
    QString rotateTemporaryLocked();
    static bool hashEquals(const QString& password, const QString& salt, const QString& challenge,
                           const QByteArray& received);

    mutable QMutex m_mutex;
    QString m_permanent;
    QString m_temporary;
};

} // namespace rd

#endif // RD_PASSWORD_AUTH_H
