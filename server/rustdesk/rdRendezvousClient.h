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

#ifndef RD_RENDEZVOUS_CLIENT_H
#define RD_RENDEZVOUS_CLIENT_H

#include <QMutex>
#include <QString>
#include <atomic>
#include <memory>
#include <thread>
#include <vector>

#include "rdRendezvous.h"

namespace rd {

class Transport;

// Host callbacks invoked from the rendezvous client's worker threads.
class RendezvousHost {
public:
    virtual ~RendezvousHost() = default;
    // A relay transport is ready; the server must run a session on it.
    virtual void onRelayTransport(std::unique_ptr<Transport> transport, bool secure) = 0;
    // Registration/online state changed.
    virtual void onRelayState(bool registered, const QString& detail) = 0;
    // hbbs reported UUID mismatch; return a fresh registration UUID.
    virtual QByteArray regenerateUuid() = 0;
    // hbbs rejected the current ID; return a fresh device ID.
    virtual QString regenerateId() = 0;
};

// RustDesk rendezvous (ID server / hbbs) client for the controlled peer.
//
// - Registers a stable device ID + Ed25519 public key over UDP (RegisterPeer /
//   RegisterPk) and keeps it alive every 15 s.
// - Reacts to PunchHole, FetchLocalAddr and RequestRelay instructions from hbbs
//   by requesting a relay session: sends RelayResponse to hbbs over a fresh TCP
//   connection, then connects to the relay server (hbbr) and hands the framed
//   transport to the server for the secure handshake.
class RendezvousClient {
public:
    static constexpr int kRendezvousPort = 21116;
    static constexpr int kRelayPort = 21117;

    RendezvousClient(RendezvousHost* host, const QString& deviceId, const QByteArray& uuid,
                     const QByteArray& signSeed, const QByteArray& signPk,
                     const QString& idServer, const QString& relayServer, const QString& key);
    ~RendezvousClient();

    void start();
    void stop();
    bool isRunning() const { return m_running.load(); }
    QString deviceId() const;

private:
    struct Worker {
        std::thread th;
        std::shared_ptr<std::atomic<bool>> done;
    };

    void runLoop();
    void handle(const rendezvous::Incoming& msg);
    void onRegisterPkResponse(const rendezvous::Incoming& msg);
    void sendRegisterPeer();
    void sendRegisterPk();
    void sendUdp(const QByteArray& payload);
    void spawnRelayWorker(const QByteArray& socketAddr, const QString& relayServer,
                          const QString& relayUuid, bool initiate, bool secure);
    void runRelayWorker(QByteArray socketAddr, QString relayServer, QString relayUuid,
                        bool initiate, bool secure);
    void reapWorkers(bool joinAll);

    RendezvousHost* m_host = nullptr;
    QString m_serverHost;
    int m_serverPort = kRendezvousPort;
    QString m_relayServerCfg;
    QString m_key;
    QByteArray m_signSeed;
    QByteArray m_signPk;

    mutable QMutex m_idMutex;
    QString m_deviceId;
    QByteArray m_uuid;

    std::atomic<bool> m_running{false};
    std::atomic<qintptr> m_udp{-1};
    std::thread m_thread;
    std::atomic<long long> m_nextPkRetryAtMs{0};
    long long m_lastRegisterSentMs = 0;
    int m_uuidMismatchCount = 0; // run-loop thread only

    QMutex m_workersMutex;
    std::vector<Worker> m_workers;
};

} // namespace rd

#endif // RD_RENDEZVOUS_CLIENT_H
