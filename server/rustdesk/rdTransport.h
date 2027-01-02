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

#ifndef RD_TRANSPORT_H
#define RD_TRANSPORT_H

#include <QByteArray>
#include <QMutex>
#include <QString>
#include <QtGlobal>

// RustDesk TCP length-prefixed framing (hbb_common::bytes_codec::BytesCodec):
// header is 1..4 bytes little-endian: (payload_length << 2) | (header_length - 1).
// When secretbox encryption is enabled (after the relay handshake) every frame
// payload is sealed with XSalsa20-Poly1305 using the frame counter (little
// endian in the first 8 bytes of a zero-filled 24-byte nonce) as nonce.
//
// Sockets are plain blocking OS sockets (POSIX / Winsock) so the server can run
// its session I/O on dedicated std::threads without depending on the Qt event
// loop.

namespace rd {

namespace net {

// Returns false on failure. Bind address "" or "0.0.0.0" listens on all interfaces.
qintptr tcpListen(const QString& bindAddress, quint16 port, QString* error = nullptr);
// Returns a connected socket or -1 on timeout/close. `peer` receives "ip:port".
qintptr tcpAccept(qintptr listenFd, QString* peer = nullptr, int timeoutMs = 500);
qintptr tcpConnect(const QString& host, quint16 port, int timeoutMs = 10000, QString* error = nullptr);
qintptr udpOpen(QString* error = nullptr);
bool udpSendTo(qintptr fd, const QString& host, quint16 port, const QByteArray& data);
// Returns bytes received, 0 on timeout, -1 on error/closed.
int udpRecvFrom(qintptr fd, char* buf, int len, int timeoutMs);
void closeSocket(qintptr fd);
quint16 localPort(qintptr fd);
// Parse "host", "host:port", "[v6]:port" or "tcp://host:port" (also ws:// / wss://).
bool parseHostPort(const QString& raw, int defaultPort, QString* host, int* port);

} // namespace net

class Transport {
public:
    static const qintptr kInvalidFd = (qintptr)-1;

    explicit Transport(qintptr fd, const QString& peer = QString());
    ~Transport();

    qintptr fd() const { return m_fd; }
    bool isValid() const { return m_fd != kInvalidFd; }
    QString peerAddress() const { return m_peer; }

    void setSoTimeoutMs(int ms);
    void setSendTimeoutMs(int ms);
    void enableEncryption(const QByteArray& sessionKey32);
    bool isEncrypted() const { return !m_key.isEmpty(); }

    bool writeFrame(const QByteArray& payload);
    // 1 = frame read into out, 0 = clean EOF, -1 = error/timeout (error string set).
    int readFrame(QByteArray* out, QString* error = nullptr);
    void close();

private:
    bool readExact(char* buf, int len);
    bool writeAll(const char* buf, int len);

    qintptr m_fd = kInvalidFd;
    QString m_peer;
    QByteArray m_key;
    uint64_t m_txCounter = 0;
    uint64_t m_rxCounter = 0;
    QMutex m_writeLock;
};

} // namespace rd

#endif // RD_TRANSPORT_H
