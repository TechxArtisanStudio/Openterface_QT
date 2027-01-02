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

#include "rdRendezvousClient.h"
#include "rdTransport.h"

#include <QDebug>
#include <QMutexLocker>
#include <QThread>
#include <chrono>

namespace rd {

namespace {

constexpr int kRegIntervalMs = 15000;
constexpr int kUdpTimeoutMs = 500;
constexpr int kConnectTimeoutMs = 5000;
const char* const kClientVersion = "1.4.6";

long long nowMs()
{
    using namespace std::chrono;
    return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}

void sleepInterruptible(std::atomic<bool>& running, int totalMs)
{
    int waited = 0;
    while (running.load() && waited < totalMs) {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        waited += 100;
    }
}

} // namespace

RendezvousClient::RendezvousClient(RendezvousHost* host, const QString& deviceId, const QByteArray& uuid,
                                   const QByteArray& signSeed, const QByteArray& signPk,
                                   const QString& idServer, const QString& relayServer, const QString& key)
    : m_host(host), m_key(key.trimmed()), m_signSeed(signSeed), m_signPk(signPk),
      m_deviceId(deviceId), m_uuid(uuid)
{
    QString hostName;
    int port = kRendezvousPort;
    net::parseHostPort(idServer, kRendezvousPort, &hostName, &port);
    m_serverHost = hostName;
    m_serverPort = port;
    m_relayServerCfg = relayServer.trimmed();
}

RendezvousClient::~RendezvousClient()
{
    stop();
}

QString RendezvousClient::deviceId() const
{
    QMutexLocker lock(&m_idMutex);
    return m_deviceId;
}

void RendezvousClient::start()
{
    if (m_running.exchange(true)) return;
    m_thread = std::thread([this]() { runLoop(); });
}

void RendezvousClient::stop()
{
    if (!m_running.exchange(false)) {
        if (m_thread.joinable()) m_thread.join();
        reapWorkers(true);
        return;
    }
    const qintptr fd = m_udp.exchange(-1);
    if (fd != Transport::kInvalidFd) net::closeSocket(fd);
    if (m_thread.joinable()) m_thread.join();
    reapWorkers(true);
}

void RendezvousClient::reapWorkers(bool joinAll)
{
    std::vector<Worker> toJoin;
    {
        QMutexLocker lock(&m_workersMutex);
        for (auto it = m_workers.begin(); it != m_workers.end();) {
            if (joinAll || (it->done && it->done->load())) {
                toJoin.push_back(std::move(*it));
                it = m_workers.erase(it);
            } else {
                ++it;
            }
        }
    }
    for (Worker& w : toJoin) {
        if (w.th.joinable()) w.th.join();
    }
}

void RendezvousClient::runLoop()
{
    while (m_running.load()) {
        QString err;
        const qintptr udp = net::udpOpen(&err);
        if (udp == Transport::kInvalidFd) {
            m_host->onRelayState(false, QStringLiteral("ID server error: %1").arg(err));
            sleepInterruptible(m_running, 3000);
            continue;
        }
        m_udp.store(udp);
        qInfo().noquote() << "RustDesk rendezvous: registering id=" << deviceId()
                          << "server=" << m_serverHost << ":" << m_serverPort;
        m_host->onRelayState(false, QStringLiteral("Connecting to %1:%2").arg(m_serverHost).arg(m_serverPort));
        m_lastRegisterSentMs = 0;
        sendRegisterPeer();
        m_lastRegisterSentMs = nowMs();

        QByteArray buf(65536, '\0');
        while (m_running.load()) {
            const long long now = nowMs();
            if (now - m_lastRegisterSentMs >= kRegIntervalMs) {
                sendRegisterPeer();
                m_lastRegisterSentMs = now;
            }
            const long long retry = m_nextPkRetryAtMs.load();
            if (retry > 0 && now >= retry) {
                m_nextPkRetryAtMs.store(0);
                sendRegisterPk();
            }
            reapWorkers(false);
            const int n = net::udpRecvFrom(udp, buf.data(), buf.size(), kUdpTimeoutMs);
            if (n <= 0) continue;
            if (!m_running.load()) break;
            rendezvous::Incoming msg;
            if (!rendezvous::parse(QByteArray(buf.constData(), n), &msg)) continue;
            handle(msg);
        }

        const qintptr cur = m_udp.exchange(-1);
        if (cur != Transport::kInvalidFd) net::closeSocket(cur);
        if (!m_running.load()) break;
        sleepInterruptible(m_running, 3000);
    }
}

void RendezvousClient::handle(const rendezvous::Incoming& msg)
{
    switch (msg.type) {
    case rendezvous::M_REGISTER_PEER_RESPONSE:
        if (msg.requestPk) {
            sendRegisterPk();
        } else {
            m_host->onRelayState(true, QStringLiteral("Online"));
        }
        break;
    case rendezvous::M_REGISTER_PK_RESPONSE:
        onRegisterPkResponse(msg);
        break;
    case rendezvous::M_PUNCH_HOLE:
    case rendezvous::M_FETCH_LOCAL_ADDR:
        if (!msg.socketAddr.isEmpty()) {
            qInfo().noquote() << "RustDesk rendezvous: PunchHole/FetchLocalAddr, requesting relay (relay_server="
                              << msg.relayServer << ")";
            spawnRelayWorker(msg.socketAddr, msg.relayServer, rendezvous::newUuidV4(), true, true);
        }
        break;
    case rendezvous::M_REQUEST_RELAY:
        if (!msg.socketAddr.isEmpty() && !msg.uuid.isEmpty()) {
            qInfo().noquote() << "RustDesk rendezvous: RequestRelay uuid=" << msg.uuid
                              << "secure=" << msg.secure;
            spawnRelayWorker(msg.socketAddr, msg.relayServer, msg.uuid, false, msg.secure);
        }
        break;
    case rendezvous::M_CONFIGURE_UPDATE:
        qInfo().noquote() << "RustDesk rendezvous: ConfigUpdate serial=" << msg.serial
                          << "servers=" << msg.rendezvousServers.join(',');
        break;
    default:
        break;
    }
}

void RendezvousClient::onRegisterPkResponse(const rendezvous::Incoming& msg)
{
    const long long now = nowMs();
    switch (msg.pkResult) {
    case rendezvous::PK_OK: {
        m_uuidMismatchCount = 0;
        qInfo().noquote() << "RustDesk rendezvous: RegisterPk OK for id=" << deviceId();
        sendRegisterPeer();
        m_lastRegisterSentMs = now;
        break;
    }
    case rendezvous::PK_UUID_MISMATCH:
        ++m_uuidMismatchCount;
        if (m_uuidMismatchCount == 1) {
            const QByteArray fresh = m_host->regenerateUuid();
            {
                QMutexLocker lock(&m_idMutex);
                m_uuid = fresh;
            }
            sendRegisterPk();
        } else if (m_uuidMismatchCount == 2) {
            const QString freshId = m_host->regenerateId();
            const QByteArray freshUuid = m_host->regenerateUuid();
            {
                QMutexLocker lock(&m_idMutex);
                m_deviceId = freshId;
                m_uuid = freshUuid;
            }
            sendRegisterPeer();
            m_lastRegisterSentMs = now;
        } else {
            qWarning().noquote() << "RustDesk rendezvous: ID registration rejected repeatedly for id="
                                 << deviceId();
            m_host->onRelayState(false, QStringLiteral("ID rejected by server"));
        }
        break;
    case rendezvous::PK_TOO_FREQUENT:
        m_nextPkRetryAtMs.store(now + 6000);
        break;
    default:
        qWarning().noquote() << "RustDesk rendezvous: RegisterPk failed result=" << msg.pkResult
                             << "for id=" << deviceId();
        m_host->onRelayState(false, QStringLiteral("Registration failed (%1)").arg(msg.pkResult));
        break;
    }
}

void RendezvousClient::sendRegisterPeer()
{
    const QString id = deviceId();
    if (id.isEmpty()) return;
    sendUdp(rendezvous::encodeRegisterPeer(id, 0));
}

void RendezvousClient::sendRegisterPk()
{
    QString id;
    QByteArray u;
    {
        QMutexLocker lock(&m_idMutex);
        id = m_deviceId;
        u = m_uuid;
    }
    if (id.isEmpty() || u.isEmpty()) return;
    sendUdp(rendezvous::encodeRegisterPk(id, u, m_signPk));
}

void RendezvousClient::sendUdp(const QByteArray& payload)
{
    const qintptr fd = m_udp.load();
    if (fd == Transport::kInvalidFd) return;
    if (!net::udpSendTo(fd, m_serverHost, (quint16)m_serverPort, payload)) {
        qWarning() << "RustDesk rendezvous: UDP send failed";
    }
}

void RendezvousClient::spawnRelayWorker(const QByteArray& socketAddr, const QString& relayServer,
                                        const QString& relayUuid, bool initiate, bool secure)
{
    auto done = std::make_shared<std::atomic<bool>>(false);
    QMutexLocker lock(&m_workersMutex);
    Worker w;
    w.done = done;
    w.th = std::thread([this, socketAddr, relayServer, relayUuid, initiate, secure, done]() {
        runRelayWorker(socketAddr, relayServer, relayUuid, initiate, secure);
        done->store(true);
    });
    m_workers.push_back(std::move(w));
}

void RendezvousClient::runRelayWorker(QByteArray socketAddr, QString relayServer, QString relayUuid,
                                      bool initiate, bool secure)
{
    QString err;
    const qintptr sigFd = net::tcpConnect(m_serverHost, (quint16)m_serverPort, kConnectTimeoutMs, &err);
    if (sigFd == Transport::kInvalidFd) {
        qWarning().noquote() << "RustDesk relay setup failed (hbbs connect):" << err;
        m_host->onRelayState(false, QStringLiteral("Relay setup failed: %1").arg(err));
        return;
    }
    {
        Transport sig(sigFd);
        const QByteArray respMsg = initiate
            ? rendezvous::encodeRelayResponse(socketAddr, relayUuid, relayServer, deviceId(),
                                              QString::fromLatin1(kClientVersion))
            : rendezvous::encodeRelayResponse(socketAddr, QString(), QString(), QString(),
                                              QString::fromLatin1(kClientVersion));
        if (!sig.writeFrame(respMsg)) {
            qWarning() << "RustDesk relay setup failed: could not send RelayResponse";
            return;
        }
    }

    QString rs = !relayServer.isEmpty() ? relayServer
               : (!m_relayServerCfg.isEmpty() ? m_relayServerCfg
               : (m_serverHost + QStringLiteral(":") + QString::number(kRelayPort)));
    QString host;
    int port = kRelayPort;
    net::parseHostPort(rs, kRelayPort, &host, &port);
    const qintptr relayFd = net::tcpConnect(host, (quint16)port, kConnectTimeoutMs, &err);
    if (relayFd == Transport::kInvalidFd) {
        qWarning().noquote() << "RustDesk relay setup failed (hbbr connect):" << err;
        m_host->onRelayState(false, QStringLiteral("Relay connect failed: %1").arg(err));
        return;
    }
    auto transport = std::make_unique<Transport>(relayFd);
    const QByteArray req = rendezvous::encodeRequestRelay(m_key, relayUuid, initiate ? deviceId() : QString());
    if (!transport->writeFrame(req)) {
        qWarning() << "RustDesk relay setup failed: could not send RequestRelay";
        return;
    }
    qInfo().noquote() << "RustDesk relay paired request sent to" << host << ":" << port
                      << "uuid=" << relayUuid << "initiate=" << initiate << "secure=" << secure;
    if (!m_running.load()) return;
    m_host->onRelayTransport(std::move(transport), secure);
}

} // namespace rd
