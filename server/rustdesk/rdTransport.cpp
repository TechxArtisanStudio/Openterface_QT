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

#include "rdTransport.h"
#include "rdCrypto.h"

#include <QMutexLocker>
#include <cstring>

#ifdef Q_OS_WIN
#include <winsock2.h>
#include <ws2tcpip.h>
typedef SOCKET rsock_t;
static const rsock_t kBadSock = INVALID_SOCKET;
static void ensureNet()
{
    static bool done = []() {
        WSADATA d;
        WSAStartup(MAKEWORD(2, 2), &d);
        return true;
    }();
    Q_UNUSED(done);
}
static QString socketErrorString()
{
    return QStringLiteral("wsa error %1").arg((int)WSAGetLastError());
}
static void closeRaw(rsock_t s) { ::closesocket(s); }
#else
#include <arpa/inet.h>
#include <cerrno>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/types.h>
#include <unistd.h>
typedef int rsock_t;
static const rsock_t kBadSock = -1;
static void ensureNet() {}
static QString socketErrorString() { return QString::fromLocal8Bit(std::strerror(errno)); }
static void closeRaw(rsock_t s) { ::close(s); }
#endif

namespace rd {
namespace net {

namespace {

void setNoDelay(rsock_t s)
{
    int yes = 1;
    ::setsockopt(s, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&yes), sizeof(yes));
#ifdef SO_NOSIGPIPE
    ::setsockopt(s, SOL_SOCKET, SO_NOSIGPIPE, reinterpret_cast<const char*>(&yes), sizeof(yes));
#endif
}

bool setBlocking(rsock_t s, bool blocking)
{
#ifdef Q_OS_WIN
    u_long mode = blocking ? 0 : 1;
    return ::ioctlsocket(s, FIONBIO, &mode) == 0;
#else
    int flags = ::fcntl(s, F_GETFL, 0);
    if (flags < 0) return false;
    if (blocking) flags &= ~O_NONBLOCK;
    else flags |= O_NONBLOCK;
    return ::fcntl(s, F_SETFL, flags) == 0;
#endif
}

} // namespace

qintptr tcpListen(const QString& bindAddress, quint16 port, QString* error)
{
    ensureNet();
    const QString b = bindAddress.trimmed();

    struct sockaddr_in a4;
    struct sockaddr_in6 a6;
    std::memset(&a4, 0, sizeof(a4));
    std::memset(&a6, 0, sizeof(a6));
    a4.sin_family = AF_INET;
    a4.sin_port = htons(port);
    a4.sin_addr.s_addr = htonl(INADDR_ANY);
    a6.sin6_family = AF_INET6;
    a6.sin6_port = htons(port);
    a6.sin6_addr = in6addr_any;

    int family = AF_INET;
    const void* addrPtr = &a4;
    socklen_t addrLen = sizeof(a4);

    if (!b.isEmpty() && b != QStringLiteral("0.0.0.0") && b != QStringLiteral("*")) {
        if (::inet_pton(AF_INET, b.toLatin1().constData(), &a4.sin_addr) == 1) {
            family = AF_INET;
            addrPtr = &a4;
            addrLen = sizeof(a4);
        } else if (::inet_pton(AF_INET6, b.toLatin1().constData(), &a6.sin6_addr) == 1) {
            family = AF_INET6;
            addrPtr = &a6;
            addrLen = sizeof(a6);
        } else {
            if (error) *error = QStringLiteral("invalid bind address: %1").arg(b);
            return -1;
        }
    }

    rsock_t s = ::socket(family, SOCK_STREAM, 0);
    if (s == kBadSock) {
        if (error) *error = QStringLiteral("socket failed: %1").arg(socketErrorString());
        return -1;
    }
    int yes = 1;
    ::setsockopt(s, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&yes), sizeof(yes));
#ifdef SO_NOSIGPIPE
    ::setsockopt(s, SOL_SOCKET, SO_NOSIGPIPE, reinterpret_cast<const char*>(&yes), sizeof(yes));
#endif
    if (::bind(s, reinterpret_cast<const struct sockaddr*>(addrPtr), addrLen) != 0) {
        if (error) *error = QStringLiteral("bind failed on port %1: %2").arg(port).arg(socketErrorString());
        closeRaw(s);
        return -1;
    }
    if (::listen(s, 16) != 0) {
        if (error) *error = QStringLiteral("listen failed: %1").arg(socketErrorString());
        closeRaw(s);
        return -1;
    }
    return (qintptr)s;
}

qintptr tcpAccept(qintptr listenFd, QString* peer, int timeoutMs)
{
    if (listenFd == Transport::kInvalidFd) return -1;
    rsock_t ls = (rsock_t)listenFd;
    fd_set rfds;
    FD_ZERO(&rfds);
    FD_SET(ls, &rfds);
    struct timeval tv;
    tv.tv_sec = timeoutMs / 1000;
    tv.tv_usec = (timeoutMs % 1000) * 1000;
    const int rc = ::select((int)ls + 1, &rfds, nullptr, nullptr, &tv);
    if (rc <= 0) return -1; // timeout or interrupted
    struct sockaddr_storage ss;
    socklen_t slen = sizeof(ss);
    rsock_t cs = ::accept(ls, reinterpret_cast<struct sockaddr*>(&ss), &slen);
    if (cs == kBadSock) return -1;
    setNoDelay(cs);
    if (peer) {
        char host[NI_MAXHOST] = {0};
        char serv[NI_MAXSERV] = {0};
        if (::getnameinfo(reinterpret_cast<struct sockaddr*>(&ss), slen, host, sizeof(host), serv, sizeof(serv),
                          NI_NUMERICHOST | NI_NUMERICSERV) == 0) {
            *peer = QStringLiteral("%1:%2").arg(QString::fromLatin1(host), QString::fromLatin1(serv));
        }
    }
    return (qintptr)cs;
}

qintptr tcpConnect(const QString& host, quint16 port, int timeoutMs, QString* error)
{
    ensureNet();
    if (host.isEmpty()) {
        if (error) *error = QStringLiteral("empty host");
        return -1;
    }
    struct addrinfo hints;
    std::memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    struct addrinfo* res = nullptr;
    const QByteArray hostBytes = host.toLatin1();
    const QByteArray portBytes = QByteArray::number((int)port);
    const int gai = ::getaddrinfo(hostBytes.constData(), portBytes.constData(), &hints, &res);
    if (gai != 0 || !res) {
        if (error) *error = QStringLiteral("resolve failed for %1").arg(host);
        return -1;
    }

    rsock_t connected = kBadSock;
    QString lastErr;
    for (struct addrinfo* ai = res; ai != nullptr && connected == kBadSock; ai = ai->ai_next) {
        rsock_t s = ::socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
        if (s == kBadSock) continue;
        setBlocking(s, false);
        const int rc = ::connect(s, ai->ai_addr, (int)ai->ai_addrlen);
        bool ok = false;
        if (rc == 0) {
            ok = true;
        } else {
#ifdef Q_OS_WIN
            const int inProgress = (WSAGetLastError() == WSAEWOULDBLOCK);
#else
            const int inProgress = (errno == EINPROGRESS);
#endif
            if (inProgress) {
                fd_set wfds;
                FD_ZERO(&wfds);
                FD_SET(s, &wfds);
                struct timeval tv;
                tv.tv_sec = timeoutMs / 1000;
                tv.tv_usec = (timeoutMs % 1000) * 1000;
                const int sel = ::select((int)s + 1, nullptr, &wfds, nullptr, &tv);
                if (sel > 0) {
                    int soErr = 0;
                    socklen_t len = sizeof(soErr);
                    ::getsockopt(s, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&soErr), &len);
                    ok = (soErr == 0);
                    if (!ok) lastErr = QStringLiteral("connect error %1").arg(soErr);
                } else {
                    lastErr = QStringLiteral("connect timeout");
                }
            } else {
                lastErr = socketErrorString();
            }
        }
        if (ok) {
            setBlocking(s, true);
            setNoDelay(s);
            connected = s;
        } else {
            closeRaw(s);
        }
    }
    ::freeaddrinfo(res);
    if (connected == kBadSock) {
        if (error) *error = lastErr.isEmpty() ? QStringLiteral("connect failed") : lastErr;
        return -1;
    }
    return (qintptr)connected;
}

qintptr udpOpen(QString* error)
{
    ensureNet();
    rsock_t s = ::socket(AF_INET, SOCK_DGRAM, 0);
    if (s == kBadSock) {
        if (error) *error = socketErrorString();
        return -1;
    }
    return (qintptr)s;
}

bool udpSendTo(qintptr fd, const QString& host, quint16 port, const QByteArray& data)
{
    if (fd == Transport::kInvalidFd) return false;
    struct addrinfo hints;
    std::memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_DGRAM;
    struct addrinfo* res = nullptr;
    const QByteArray hostBytes = host.toLatin1();
    const QByteArray portBytes = QByteArray::number((int)port);
    if (::getaddrinfo(hostBytes.constData(), portBytes.constData(), &hints, &res) != 0 || !res) return false;
    const int n = (int)::sendto((rsock_t)fd, data.constData(), (int)data.size(), 0, res->ai_addr, (int)res->ai_addrlen);
    ::freeaddrinfo(res);
    return n == data.size();
}

int udpRecvFrom(qintptr fd, char* buf, int len, int timeoutMs)
{
    if (fd == Transport::kInvalidFd) return -1;
    rsock_t s = (rsock_t)fd;
    fd_set rfds;
    FD_ZERO(&rfds);
    FD_SET(s, &rfds);
    struct timeval tv;
    tv.tv_sec = timeoutMs / 1000;
    tv.tv_usec = (timeoutMs % 1000) * 1000;
    const int sel = ::select((int)s + 1, &rfds, nullptr, nullptr, &tv);
    if (sel == 0) return 0;
    if (sel < 0) return -1;
    const int n = (int)::recvfrom(s, buf, len, 0, nullptr, nullptr);
    return n < 0 ? -1 : n;
}

void closeSocket(qintptr fd)
{
    if (fd == Transport::kInvalidFd) return;
    closeRaw((rsock_t)fd);
}

quint16 localPort(qintptr fd)
{
    if (fd == Transport::kInvalidFd) return 0;
    struct sockaddr_storage ss;
    socklen_t len = sizeof(ss);
    if (::getsockname((rsock_t)fd, reinterpret_cast<struct sockaddr*>(&ss), &len) != 0) return 0;
    if (ss.ss_family == AF_INET) return ntohs(reinterpret_cast<struct sockaddr_in*>(&ss)->sin_port);
    if (ss.ss_family == AF_INET6) return ntohs(reinterpret_cast<struct sockaddr_in6*>(&ss)->sin6_port);
    return 0;
}

bool parseHostPort(const QString& raw, int defaultPort, QString* host, int* port)
{
    QString s = raw.trimmed();
    if (s.startsWith(QStringLiteral("tcp://"))) s = s.mid(6);
    if (s.startsWith(QStringLiteral("ws://"))) s = s.mid(5);
    if (s.startsWith(QStringLiteral("wss://"))) s = s.mid(6);
    while (s.endsWith('/')) s.chop(1);
    if (host) *host = QString();
    if (port) *port = defaultPort;
    if (s.isEmpty()) return false;
    if (s.startsWith('[')) {
        const int end = s.indexOf(']');
        if (end > 0) {
            if (host) *host = s.mid(1, end - 1);
            if (port && end + 2 < s.size() && s.at(end + 1) == ':') {
                bool ok = false;
                const int p = s.mid(end + 2).toInt(&ok);
                if (ok) *port = p;
            }
            return true;
        }
    }
    const int idx = s.lastIndexOf(':');
    if (idx > 0 && s.indexOf(':') == idx) {
        bool ok = false;
        const int p = s.mid(idx + 1).toInt(&ok);
        if (ok) {
            if (host) *host = s.left(idx);
            if (port) *port = p;
            return true;
        }
    }
    if (host) *host = s;
    return true;
}

} // namespace net

// ===========================================================================
// Transport
// ===========================================================================

namespace {

QByteArray buildHeader(int len)
{
    int headerLen;
    uint64_t bits;
    if (len <= 0x3F) {
        headerLen = 1;
        bits = (uint64_t)len << 2;
    } else if (len <= 0x3FFF) {
        headerLen = 2;
        bits = ((uint64_t)len << 2) | 1ULL;
    } else if (len <= 0x3FFFFF) {
        headerLen = 3;
        bits = ((uint64_t)len << 2) | 2ULL;
    } else {
        headerLen = 4;
        bits = ((uint64_t)len << 2) | 3ULL;
    }
    QByteArray h(headerLen, '\0');
    for (int i = 0; i < headerLen; ++i) h[i] = (char)((bits >> (8 * i)) & 0xFF);
    return h;
}

QByteArray nonceFor(uint64_t seq)
{
    QByteArray nonce(24, '\0');
    for (int i = 0; i < 8; ++i) nonce[i] = (char)((seq >> (8 * i)) & 0xFF);
    return nonce;
}

} // namespace

Transport::Transport(qintptr fd, const QString& peer)
    : m_fd(fd), m_peer(peer)
{
    // Keep the kernel send buffer small (~2 video frames) so a slow relay/link
    // backs up into the server's send queue immediately and adaptive bitrate can
    // react instead of buffering seconds of video.
    if (m_fd != kInvalidFd) {
        int sz = 64 * 1024;
        ::setsockopt((rsock_t)m_fd, SOL_SOCKET, SO_SNDBUF, reinterpret_cast<const char*>(&sz), sizeof(sz));
    }
}

Transport::~Transport()
{
    close();
}

void Transport::close()
{
    qintptr fd = m_fd;
    m_fd = kInvalidFd;
    if (fd != kInvalidFd) {
        // shutdown() wakes a reader blocked in recv() on another thread before
        // the descriptor is released (plain close() would leave it blocked).
#ifdef Q_OS_WIN
        ::shutdown((SOCKET)fd, SD_BOTH);
#else
        ::shutdown((rsock_t)fd, SHUT_RDWR);
#endif
        net::closeSocket(fd);
    }
}

void Transport::setSoTimeoutMs(int ms)
{
    if (m_fd == kInvalidFd) return;
    rsock_t s = (rsock_t)m_fd;
#ifdef Q_OS_WIN
    DWORD tv = (DWORD)ms;
    ::setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&tv), sizeof(tv));
#else
    struct timeval tv;
    tv.tv_sec = ms / 1000;
    tv.tv_usec = (ms % 1000) * 1000;
        ::setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
#endif
}

void Transport::setSendTimeoutMs(int ms)
{
    if (m_fd == kInvalidFd) return;
    rsock_t s = (rsock_t)m_fd;
#ifdef Q_OS_WIN
    DWORD tv = (DWORD)ms;
    ::setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&tv), sizeof(tv));
#else
    struct timeval tv;
    tv.tv_sec = ms / 1000;
    tv.tv_usec = (ms % 1000) * 1000;
    ::setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
#endif
}

void Transport::enableEncryption(const QByteArray& sessionKey32)
{
    if (sessionKey32.size() != 32) return;
    QMutexLocker lock(&m_writeLock);
    m_key = sessionKey32;
}

bool Transport::readExact(char* buf, int len)
{
    int got = 0;
    while (got < len) {
        const int n = (int)::recv((rsock_t)m_fd, buf + got, len - got, 0);
        if (n <= 0) return false;
        got += n;
    }
    return true;
}

bool Transport::writeAll(const char* buf, int len)
{
    int sent = 0;
    while (sent < len) {
#ifdef MSG_NOSIGNAL
        const int n = (int)::send((rsock_t)m_fd, buf + sent, len - sent, MSG_NOSIGNAL);
#else
        const int n = (int)::send((rsock_t)m_fd, buf + sent, len - sent, 0);
#endif
        if (n <= 0) return false;
        sent += n;
    }
    return true;
}

bool Transport::writeFrame(const QByteArray& payload)
{
    QMutexLocker lock(&m_writeLock);
    if (m_fd == kInvalidFd) return false;
    QByteArray frame = payload;
    if (!m_key.isEmpty()) {
        ++m_txCounter;
        frame = crypto::secretboxSeal(m_key, nonceFor(m_txCounter), payload);
    }
    const QByteArray header = buildHeader(frame.size());
    if (!writeAll(header.constData(), header.size())) return false;
    if (!frame.isEmpty() && !writeAll(frame.constData(), frame.size())) return false;
    return true;
}

int Transport::readFrame(QByteArray* out, QString* error)
{
    if (!out) return -1;
    out->clear();
    if (m_fd == kInvalidFd) {
        if (error) *error = QStringLiteral("closed");
        return -1;
    }
    char b0 = 0;
    const int first = (int)::recv((rsock_t)m_fd, &b0, 1, 0);
    if (first == 0) return 0; // clean EOF
    if (first < 0) {
        if (error) *error = QStringLiteral("receive failed: %1").arg(socketErrorString());
        return -1;
    }
    const int headerLen = ((uint8_t)b0 & 0x03) + 1;
    uint64_t header = (uint8_t)b0;
    if (headerLen > 1) {
        char rest[3];
        if (!readExact(rest, headerLen - 1)) {
            if (error) *error = QStringLiteral("truncated frame header");
            return -1;
        }
        for (int i = 1; i < headerLen; ++i) header |= ((uint64_t)(uint8_t)rest[i - 1]) << (8 * i);
    }
    const uint64_t length = header >> 2;
    if (length == 0) return 1;
    if (length > 16ULL * 1024 * 1024) {
        if (error) *error = QStringLiteral("frame too large: %1").arg(length);
        return -1;
    }
    QByteArray raw((int)length, '\0');
    if (!readExact(raw.data(), (int)length)) {
        if (error) *error = QStringLiteral("truncated frame payload");
        return -1;
    }
    if (!m_key.isEmpty() && raw.size() > 1) {
        ++m_rxCounter;
        bool ok = false;
        const QByteArray plain = crypto::secretboxOpen(m_key, nonceFor(m_rxCounter), raw, &ok);
        if (!ok) {
            if (error) *error = QStringLiteral("frame decryption failed (counter %1)").arg(m_rxCounter);
            return -1;
        }
        *out = plain;
        return 1;
    }
    *out = raw;
    return 1;
}

} // namespace rd
