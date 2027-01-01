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

#ifndef RD_CRYPTO_H
#define RD_CRYPTO_H

#include <QByteArray>
#include <QPair>

// Self-contained cryptographic primitives required by the RustDesk secure
// (relay) channel. These are the NaCl subset used by RustDesk: SHA-256/512,
// XSalsa20-Poly1305 (secretbox), HSalsa20, X25519 (crypto_box) and Ed25519
// signing (RFC 8032). Implemented in plain C++ with no external crypto
// dependency so the server builds on every platform the app targets.

namespace rd {
namespace crypto {

QByteArray randomBytes(int n);
bool constantTimeEquals(const QByteArray& a, const QByteArray& b);

QByteArray sha256(const QByteArray& data);
QByteArray sha512(const QByteArray& data);

QByteArray hsalsa20(const QByteArray& key32, const QByteArray& in16);
QByteArray poly1305(const QByteArray& key32, const QByteArray& data);

// secretbox_seal: returns 16-byte MAC followed by ciphertext.
QByteArray secretboxSeal(const QByteArray& key32, const QByteArray& nonce24, const QByteArray& plaintext);
// secretbox_open: returns plaintext, or empty with *ok=false when the MAC fails.
QByteArray secretboxOpen(const QByteArray& key32, const QByteArray& nonce24, const QByteArray& sealed, bool* ok = nullptr);

// RFC 7748 X25519 scalar multiplication.
QByteArray x25519(const QByteArray& scalar32, const QByteArray& u32);

QPair<QByteArray, QByteArray> boxKeypair(); // { publicKey, secretKey }
QByteArray boxPublicFromSecret(const QByteArray& sk32);
QByteArray boxBeforenm(const QByteArray& pk32, const QByteArray& sk32);
QByteArray boxSeal(const QByteArray& pk32, const QByteArray& nonce24, const QByteArray& plaintext, const QByteArray& sk32);
QByteArray boxOpen(const QByteArray& pk32, const QByteArray& nonce24, const QByteArray& ciphertext, const QByteArray& sk32, bool* ok = nullptr);

// Ed25519 (RFC 8032) public key and detached signature.
QByteArray ed25519PublicKey(const QByteArray& seed32);
QByteArray ed25519Sign(const QByteArray& seed32, const QByteArray& message);

QByteArray concat(const QByteArray& a, const QByteArray& b);

} // namespace crypto
} // namespace rd

#endif // RD_CRYPTO_H
