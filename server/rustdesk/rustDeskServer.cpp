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

#include "rustDeskServer.h"

#include "rdCodecNegotiator.h"
#include "rdHandshake.h"
#include "rdInputRouter.h"
#include "rdMessages.h"
#include "rdPasswordAuth.h"
#include "rdRelayIdentity.h"
#include "rdRendezvousClient.h"
#include "rdTransport.h"
#include "rdVideoEncoder.h"

#include "host/HostManager.h"
#include "server/client/remoteclientmanager.h"
#include "host/cameramanager.h"
#include "target/MouseManager.h"

#include <QDebug>
#include <QElapsedTimer>
#include <QJsonObject>
#include <QLoggingCategory>
#include <QMutex>
#include <QMutexLocker>
#include <QRandomGenerator>
#include <QThread>
#include <QTimer>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

#ifndef Q_OS_WIN
#include <arpa/inet.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#include <sys/socket.h>
#endif

Q_LOGGING_CATEGORY(lcRustDesk, "opf.server.rustdesk")

namespace {

constexpr int kVideoWidthLimit = 1920;
constexpr int kVideoHeightLimit = 1080;
constexpr int kSendQueueLimit = 3;
constexpr long long kAbTickNs = 500000000LL;
constexpr int kAbMinBitrate = 600000;
constexpr double kAbBackoff = 0.85;
constexpr const char* kAlphanum = "ABCDEFGHJKLMNPQRSTUVWXYZ23456789";

QString randomAlnum(int len)
{
    QString s;
    s.reserve(len);
    const int n = static_cast<int>(std::strlen(kAlphanum));
    for (int i = 0; i < len; ++i) {
        s.append(QLatin1Char(kAlphanum[QRandomGenerator::global()->bounded(n)]));
    }
    return s;
}

long long nowNs()
{
    using namespace std::chrono;
    return duration_cast<nanoseconds>(steady_clock::now().time_since_epoch()).count();
}

QString detectLocalIpAddress()
{
#ifndef Q_OS_WIN
    struct ifaddrs* ifap = nullptr;
    if (::getifaddrs(&ifap) == 0 && ifap) {
        QString fallback;
        for (struct ifaddrs* ifa = ifap; ifa; ifa = ifa->ifa_next) {
            if (!ifa->ifa_addr || ifa->ifa_addr->sa_family != AF_INET) continue;
            if (!(ifa->ifa_flags & IFF_UP) || (ifa->ifa_flags & IFF_LOOPBACK)) continue;
            const auto* sin = reinterpret_cast<const struct sockaddr_in*>(ifa->ifa_addr);
            char buf[INET_ADDRSTRLEN] = {0};
            if (::inet_ntop(AF_INET, &sin->sin_addr, buf, sizeof(buf))) {
                const QString ip = QString::fromLatin1(buf);
                if (!ip.startsWith(QLatin1String("169.254."))) {
                    ::freeifaddrs(ifap);
                    return ip;
                }
                if (fallback.isEmpty()) fallback = ip;
            }
        }
        ::freeifaddrs(ifap);
        if (!fallback.isEmpty()) return fallback;
    }
#endif
    return QStringLiteral("127.0.0.1");
}

int parseQuality(const QString& q)
{
    const QString s = q.trimmed().toLower();
    if (s == QLatin1String("low")) return rd::codec::QUALITY_LOW;
    if (s == QLatin1String("best") || s == QLatin1String("high")) return rd::codec::QUALITY_BEST;
    return rd::codec::QUALITY_BALANCED;
}

int parseCodecPref(const QString& c)
{
    const QString s = c.trimmed().toLower();
    if (s == QLatin1String("vp8")) return rd::codec::CODEC_VP8;
    if (s == QLatin1String("h264") || s == QLatin1String("h.264")) return rd::codec::CODEC_H264;
    if (s == QLatin1String("h265") || s == QLatin1String("h.265")) return rd::codec::CODEC_H265;
    return rd::codec::CODEC_NONE; // auto
}

} // namespace

// ---------------------------------------------------------------------------
// Impl (also implements the rendezvous host callbacks)
// ---------------------------------------------------------------------------

struct RustDeskServer::Impl : public rd::RendezvousHost {
    struct Session;

    explicit Impl(RustDeskServer* server) : q(server) {}
    ~Impl() override;

    RustDeskServer* q = nullptr;
    CameraManager* cameraManager = nullptr;

    std::mutex lifecycleMutex;

    // ---- configuration / state -------------------------------------------
    std::atomic<bool> running{false};
    quint16 port = 21118;
    QString bindAddress;
    int fps = 20;
    int gopSeconds = 3;
    int serverImageQuality = rd::codec::QUALITY_BALANCED;
    int configuredCodec = rd::codec::CODEC_NONE;
    std::atomic<bool> hardwareH264{true};
    std::atomic<int> sourceWidth{1920};
    std::atomic<int> sourceHeight{1080};
    std::atomic<int> encodedWidth{1920};
    std::atomic<int> encodedHeight{1080};
    std::atomic<int> activeCodec{rd::codec::CODEC_NONE};
    std::atomic<int> activeBitrate{0};
    std::atomic<int> activeQuality{rd::codec::QUALITY_BALANCED};
    int activeGopSeconds = 3;
    std::atomic<int> encoderGeneration{0};
    std::atomic<bool> hasH264{false};
    std::atomic<bool> hasH265{false};
    std::atomic<int> authorizedCount{0};
    std::atomic<int> liveSessions{0};
    std::atomic<quint64> framesSent{0};
    QElapsedTimer uptime;

    rd::PasswordAuth passwordAuth;
    std::unique_ptr<rd::InputRouter> input; // main thread only

    qintptr listenFd = rd::Transport::kInvalidFd;
    std::thread acceptThread;
    QTimer* frameTimer = nullptr;

    // ---- encoder ----------------------------------------------------------
    mutable std::mutex encoderMutex;
    std::shared_ptr<rd::VideoEncoder> encoder;
    QString activeEncoderName;  // guarded by encoderMutex

    // ---- sessions ---------------------------------------------------------
    mutable std::mutex sessionsMutex;
    std::vector<std::shared_ptr<Session>> sessions;

    // ---- sender thread + bounded send queue -------------------------------
    struct EncodedFrame {
        int generation = 0;
        int codec = 0;
        QByteArray data;
        bool keyFrame = false;
        qint64 ptsMs = 0;
    };
    std::mutex sendQueueMutex;
    std::condition_variable sendQueueCv;
    std::deque<EncodedFrame> sendQueue;
    bool senderStop = false;
    std::thread senderThread;

    // ---- adaptive bitrate -------------------------------------------------
    std::mutex abMutex;
    int autoBitrate = 0;
    long long abWindowStartNs = 0;
    long long abWindowBytes = 0;
    long long abWindowWriteNs = 0;
    long long abWindowFrames = 0;
    long long abHoldUntilNs = 0;
    std::atomic<long long> abDroppedFrames{0};

    // ---- relay ------------------------------------------------------------
    mutable std::mutex relayStateMutex;
    std::unique_ptr<rd::RendezvousClient> rendezvousClient;
    bool relayRegistered = false;
    QString relayDetail;
    QString relayDeviceId;
    QByteArray signSeed;
    QString relayIdServer;
    QString relayServerCfg;

    // ---- signal helpers (thread-safe: queued to the QObject's thread) -----
    template <typename F>
    void post(F&& fn)
    {
        QMetaObject::invokeMethod(q, std::forward<F>(fn), Qt::QueuedConnection);
    }

    void postLog(const QString& msg)
    {
        post([this, msg]() {
            qCDebug(lcRustDesk).noquote() << msg;
            Q_EMIT q->logMessage(msg);
        });
    }

    void postClientConnected(const QString& info)
    {
        post([this, info]() { Q_EMIT q->clientConnected(info); });
    }

    void postClientDisconnected(const QString& info)
    {
        post([this, info]() { Q_EMIT q->clientDisconnected(info); });
    }

    void postRelayState(bool registered, const QString& detail)
    {
        post([this, registered, detail]() { Q_EMIT q->relayStateChanged(registered, detail); });
    }

    // ---- lifecycle --------------------------------------------------------
    bool start(const RustDeskServerConfig& cfg);
    void stop();

    // ---- video ------------------------------------------------------------
    void onFrameTick();
    void onEncodedFrame(int generation, int codecId, const QByteArray& data, bool keyFrame, qint64 ptsMs);
    void senderLoop();
    void deliverEncodedFrame(const EncodedFrame& f);
    void noteDelivered(long long bytes, long long writeNs);
    int ensureEncoderForSessions();
    void releaseEncoderLocked();
    void requestKeyFrame();
    bool supportsCodec(int codecId) const;
    QVector<int> candidatesForClients(const QList<rd::codec::Client>& clients) const;

    // ---- sessions ---------------------------------------------------------
    void spawnSession(std::unique_ptr<rd::Transport> transport, bool doHandshake);
    void removeSession(const Session* session);
    void acceptLoop(qintptr lfd);
    void releaseAllInput();

    // ---- relay ------------------------------------------------------------
    void startRelay(const RustDeskServerConfig& cfg);
    void onRelayTransport(std::unique_ptr<rd::Transport> transport, bool secure) override;
    void onRelayState(bool registered, const QString& detail) override;
    QByteArray regenerateUuid() override;
    QString regenerateId() override;
    bool relayIdentityForHandshake(QString* id, QByteArray* seed) const;
    QString relayDeviceIdNow() const;
};

// ---------------------------------------------------------------------------
// Session
// ---------------------------------------------------------------------------

struct RustDeskServer::Impl::Session : std::enable_shared_from_this<RustDeskServer::Impl::Session> {
    Impl* server = nullptr;
    std::unique_ptr<rd::Transport> transport;
    bool doHandshake = false;
    std::mutex writeLock;
    QString salt;
    QString challenge;
    std::atomic<bool> authorized{false};
    std::atomic<bool> closed{false};
    std::atomic<bool> done{false};
    bool passwordRequested = false; // session thread only
    QString clientInfo;             // session thread only
    std::atomic<bool> abilityVp8{true};
    std::atomic<bool> abilityH264{false};
    std::atomic<bool> abilityH265{false};
    std::atomic<int> clientImageQuality{rd::codec::QUALITY_NOTSET};

    Session(Impl* srv, std::unique_ptr<rd::Transport> t, bool hs)
        : server(srv), transport(std::move(t)), doHandshake(hs),
          salt(QStringLiteral("op") + randomAlnum(6)), challenge(randomAlnum(6))
    {
    }

    ~Session() = default;

    void run();
    void handle(const rd::msg::Incoming& msg);
    void send(const QByteArray& payload);
    bool supportsCodec(int codecId) const;
    void applyImageQuality(const rd::msg::Incoming& msg);
    void applySupportedDecoding(const rd::msg::Incoming& msg);
    rd::codec::Client negotiationClient() const;
    void close();
};

// ---------------------------------------------------------------------------
// Construction / lifecycle
// ---------------------------------------------------------------------------

RustDeskServer::RustDeskServer(QObject* parent)
    : QObject(parent), d(new Impl(this))
{
}

RustDeskServer::~RustDeskServer()
{
    d->stop();
}

RustDeskServer::Impl::~Impl()
{
    if (frameTimer) {
        frameTimer->stop();
        delete frameTimer;
        frameTimer = nullptr;
    }
}

void RustDeskServer::setCameraManager(CameraManager* cameraManager)
{
    d->cameraManager = cameraManager;
}

bool RustDeskServer::start(const RustDeskServerConfig& config)
{
    return d->start(config);
}

void RustDeskServer::stop()
{
    d->stop();
}

bool RustDeskServer::Impl::start(const RustDeskServerConfig& cfg)
{
    std::lock_guard<std::mutex> life(lifecycleMutex);
    if (running.load()) return true;

    if (cfg.relayEnabled && cfg.idServer.trimmed().isEmpty()) {
        Q_EMIT q->errorOccurred(QStringLiteral("ID server address is required for relay mode"));
        return false;
    }

    port = cfg.port > 0 ? cfg.port : 21118;
    bindAddress = cfg.bindAddress.trimmed().isEmpty() ? QStringLiteral("0.0.0.0") : cfg.bindAddress.trimmed();
    passwordAuth.configure(cfg.password == nullptr ? QString() : cfg.password);
    fps = cfg.fps > 0 ? cfg.fps : 15;
    gopSeconds = rd::codec::clampGop(cfg.gopSeconds);
    serverImageQuality = rd::codec::normalizeQuality(parseQuality(cfg.quality));
    configuredCodec = parseCodecPref(cfg.codec);
    hardwareH264.store(cfg.hardwareH264);
    const int sw = cfg.width > 0 ? cfg.width : 1920;
    const int sh = cfg.height > 0 ? cfg.height : 1080;
    sourceWidth.store(sw);
    sourceHeight.store(sh);
    int encW = 1920, encH = 1080;
    rd::codec::encodeSize(sw, sh, kVideoWidthLimit, kVideoHeightLimit, &encW, &encH);
    encodedWidth.store(encW);
    encodedHeight.store(encH);
    activeCodec.store(rd::codec::CODEC_NONE);
    activeBitrate.store(0);
    activeQuality.store(serverImageQuality);
    activeGopSeconds = gopSeconds;
    {
        std::lock_guard<std::mutex> lk(encoderMutex);
        activeEncoderName.clear();
    }
    hasH264.store(rd::VideoEncoder::isEncoderAvailable(rd::codec::CODEC_H264, cfg.hardwareH264));
    hasH265.store(rd::VideoEncoder::isEncoderAvailable(rd::codec::CODEC_H265));
    authorizedCount.store(0);
    liveSessions.store(0);
    framesSent.store(0);
    encoderGeneration.store(0);
    {
        std::lock_guard<std::mutex> lk(abMutex);
        autoBitrate = 0;
        abWindowStartNs = abWindowBytes = abWindowWriteNs = abWindowFrames = abHoldUntilNs = 0;
        abDroppedFrames.store(0);
    }

    input = std::make_unique<rd::InputRouter>();
    input->setFramebufferSize(encW, encH);

    QString listenErr;
    listenFd = rd::net::tcpListen(bindAddress, port, &listenErr);
    if (listenFd == rd::Transport::kInvalidFd) {
        const QString msg = QStringLiteral("Failed to start RustDesk server on %1:%2: %3")
                                .arg(bindAddress).arg(port).arg(listenErr);
        qCWarning(lcRustDesk).noquote() << msg;
        input.reset();
        passwordAuth.clear();
        Q_EMIT q->errorOccurred(msg);
        stop();
        return false;
    }

    bool codecPrefOk = true;
    if (configuredCodec == rd::codec::CODEC_H264 && !hasH264.load()) codecPrefOk = false;
    if (configuredCodec == rd::codec::CODEC_H265 && !hasH265.load()) codecPrefOk = false;
    if (!codecPrefOk) {
        postLog(QStringLiteral("RustDesk: configured codec %1 is not available on this device, falling back to auto")
                    .arg(rd::codec::codecName(configuredCodec)));
        configuredCodec = rd::codec::CODEC_NONE;
    }

    {
        std::lock_guard<std::mutex> lk(sendQueueMutex);
        senderStop = false;
        sendQueue.clear();
    }
    uptime.start();
    running.store(true);
    senderThread = std::thread([this]() { senderLoop(); });

    if (!frameTimer) {
        frameTimer = new QTimer(q);
        QObject::connect(frameTimer, &QTimer::timeout, q, [this]() { onFrameTick(); });
    }
    frameTimer->start(qMax(1, 1000 / qMax(1, fps)));

    const qintptr lfd = listenFd;
    acceptThread = std::thread([this, lfd]() { acceptLoop(lfd); });

    QString codecs;
    if (hasH265.load()) codecs += QStringLiteral("H.265/");
    if (hasH264.load()) codecs += QStringLiteral("H.264/");
    codecs += QStringLiteral("VP8");
    qCDebug(lcRustDesk).noquote() << "RustDesk server started on" << bindAddress + ":" + QString::number(port)
                                  << "video=" << encW << "x" << encH << "@" << fps
                                  << "gop=" << gopSeconds << "s"
                                  << "quality=" << rd::codec::qualityName(serverImageQuality)
                                  << "codecs=" << codecs
                                  << "auth=" << (passwordAuth.hasPermanentPassword() ? "permanent+one-time" : "one-time only");
    Q_EMIT q->logMessage(QStringLiteral("RustDesk server started on %1:%2 (video %3x%4@%5, codecs %6)")
                             .arg(bindAddress).arg(port).arg(encW).arg(encH).arg(fps).arg(codecs));
    Q_EMIT q->runningChanged(true);

    if (cfg.relayEnabled) startRelay(cfg);
    return true;
}

void RustDeskServer::Impl::stop()
{
    std::lock_guard<std::mutex> life(lifecycleMutex);
    const bool wasRunning = running.exchange(false);
    if (!wasRunning && listenFd == rd::Transport::kInvalidFd && frameTimer == nullptr) return;

    if (frameTimer) frameTimer->stop();

    // Stop rendezvous first (joins its workers, so no new relay sessions can
    // appear after this point).
    std::unique_ptr<rd::RendezvousClient> rc;
    {
        std::lock_guard<std::mutex> lk(relayStateMutex);
        rc = std::move(rendezvousClient);
        relayRegistered = false;
        relayDetail.clear();
        signSeed.clear();
    }
    if (rc) {
        rc->stop();
        rc.reset();
    }

    if (listenFd != rd::Transport::kInvalidFd) {
        rd::net::closeSocket(listenFd);
        listenFd = rd::Transport::kInvalidFd;
    }
    if (acceptThread.joinable()) acceptThread.join();

    std::vector<std::shared_ptr<Session>> snapshot;
    {
        std::lock_guard<std::mutex> lk(sessionsMutex);
        snapshot = sessions;
    }
    for (const auto& s : snapshot) {
        if (s) s->close();
    }
    QElapsedTimer wait;
    wait.start();
    for (;;) {
        bool allDone = true;
        for (const auto& s : snapshot) {
            if (s && !s->done.load()) {
                allDone = false;
                break;
            }
        }
        if (allDone) break;
        if (wait.elapsed() > 5000) {
            qCWarning(lcRustDesk) << "RustDesk: timed out waiting for session threads to finish";
            break;
        }
        QThread::msleep(10);
    }
    {
        std::lock_guard<std::mutex> lk(sessionsMutex);
        sessions.clear();
    }

    {
        std::lock_guard<std::mutex> lk(sendQueueMutex);
        senderStop = true;
        sendQueue.clear();
    }
    sendQueueCv.notify_all();
    if (senderThread.joinable()) senderThread.join();

    {
        std::lock_guard<std::mutex> lk(encoderMutex);
        releaseEncoderLocked();
    }

    releaseAllInput();
    input.reset();
    passwordAuth.clear();
    {
        std::lock_guard<std::mutex> lk(abMutex);
        autoBitrate = 0;
        abWindowStartNs = abWindowBytes = abWindowWriteNs = abWindowFrames = abHoldUntilNs = 0;
        abDroppedFrames.store(0);
    }
    activeCodec.store(rd::codec::CODEC_NONE);
    activeBitrate.store(0);
    authorizedCount.store(0);
    liveSessions.store(0);

    if (wasRunning || frameTimer != nullptr) {
        qCDebug(lcRustDesk) << "RustDesk server stopped";
        Q_EMIT q->logMessage(QStringLiteral("RustDesk server stopped"));
        if (wasRunning) Q_EMIT q->runningChanged(false);
    }
}

// ---------------------------------------------------------------------------
// Relay (rendezvous host implementation)
// ---------------------------------------------------------------------------

void RustDeskServer::Impl::startRelay(const RustDeskServerConfig& cfg)
{
    const rd::RelayIdentity ident = rd::identity::ensure(cfg.deviceId);
    {
        std::lock_guard<std::mutex> lk(relayStateMutex);
        relayDeviceId = ident.id;
        signSeed = ident.signSeed;
        relayRegistered = false;
        relayDetail = QStringLiteral("Connecting to %1").arg(cfg.idServer);
        relayIdServer = cfg.idServer;
        relayServerCfg = cfg.relayServer;
    }
    auto client = std::make_unique<rd::RendezvousClient>(
        this, ident.id, ident.uuid, ident.signSeed, ident.signPk,
        cfg.idServer, cfg.relayServer, cfg.key);
    rd::RendezvousClient* raw = client.get();
    {
        std::lock_guard<std::mutex> lk(relayStateMutex);
        rendezvousClient = std::move(client);
    }
    raw->start();
    postLog(QStringLiteral("RustDesk relay mode started: id=%1 server=%2 relay=%3")
                .arg(ident.id, cfg.idServer,
                     cfg.relayServer.trimmed().isEmpty() ? QStringLiteral("(from server)") : cfg.relayServer));
}

void RustDeskServer::Impl::onRelayTransport(std::unique_ptr<rd::Transport> transport, bool secure)
{
    if (!running.load()) {
        transport->close();
        return;
    }
    transport->setSendTimeoutMs(5000);
    spawnSession(std::move(transport), true);
    postLog(QStringLiteral("RustDesk relay session accepted (%1)")
                .arg(secure ? QStringLiteral("secure handshake") : QStringLiteral("plaintext fallback")));
}

void RustDeskServer::Impl::onRelayState(bool registered, const QString& detail)
{
    {
        std::lock_guard<std::mutex> lk(relayStateMutex);
        relayRegistered = registered;
        relayDetail = detail;
        if (rendezvousClient) {
            const QString id = rendezvousClient->deviceId();
            if (!id.isEmpty()) relayDeviceId = id;
        }
    }
    postRelayState(registered, detail);
    if (!registered && !detail.isEmpty()) postLog(QStringLiteral("RustDesk relay: %1").arg(detail));
}

QByteArray RustDeskServer::Impl::regenerateUuid()
{
    return rd::identity::regenerateUuid();
}

QString RustDeskServer::Impl::regenerateId()
{
    const QString id = rd::identity::regenerateId();
    {
        std::lock_guard<std::mutex> lk(relayStateMutex);
        relayDeviceId = id;
    }
    return id;
}

bool RustDeskServer::Impl::relayIdentityForHandshake(QString* id, QByteArray* seed) const
{
    std::lock_guard<std::mutex> lk(relayStateMutex);
    if (relayDeviceId.isEmpty() || signSeed.isEmpty()) return false;
    if (id) *id = relayDeviceId;
    if (seed) *seed = signSeed;
    return true;
}

QString RustDeskServer::Impl::relayDeviceIdNow() const
{
    {
        std::lock_guard<std::mutex> lk(relayStateMutex);
        if (rendezvousClient) {
            const QString id = rendezvousClient->deviceId();
            if (!id.isEmpty()) return id;
        }
        if (!relayDeviceId.isEmpty()) return relayDeviceId;
    }
    return rd::identity::peekId();
}

// ---------------------------------------------------------------------------
// Accept / session management
// ---------------------------------------------------------------------------

void RustDeskServer::Impl::acceptLoop(qintptr lfd)
{
    while (running.load()) {
        QString peer;
        const qintptr fd = rd::net::tcpAccept(lfd, &peer, 500);
        if (fd == rd::Transport::kInvalidFd) continue;
        if (!running.load()) {
            rd::net::closeSocket(fd);
            break;
        }
        auto t = std::make_unique<rd::Transport>(fd, peer);
        t->setSendTimeoutMs(5000);
        spawnSession(std::move(t), false);
    }
}

void RustDeskServer::Impl::spawnSession(std::unique_ptr<rd::Transport> transport, bool doHandshake)
{
    auto s = std::make_shared<Session>(this, std::move(transport), doHandshake);
    {
        std::lock_guard<std::mutex> lk(sessionsMutex);
        sessions.push_back(s);
        liveSessions.fetch_add(1);
    }
    std::thread([s]() {
        s->run();
        s->done.store(true);
    }).detach();
}

void RustDeskServer::Impl::removeSession(const Session* session)
{
    std::lock_guard<std::mutex> lk(sessionsMutex);
    for (auto it = sessions.begin(); it != sessions.end(); ++it) {
        if (it->get() == session) {
            sessions.erase(it);
            liveSessions.fetch_sub(1);
            return;
        }
    }
}

void RustDeskServer::Impl::releaseAllInput()
{
    if (input) input->reset();
    RemoteClientForwardBypass bypass;
    HostManager& hm = HostManager::getInstance();
    hm.releaseAllKeys();
    hm.getMouseManager().releaseAllButtons();
}

// ---------------------------------------------------------------------------
// Session implementation
// ---------------------------------------------------------------------------

void RustDeskServer::Impl::Session::send(const QByteArray& payload)
{
    if (closed.load() || !transport) return;
    std::lock_guard<std::mutex> lk(writeLock);
    if (closed.load()) return;
    if (!transport->writeFrame(payload)) {
        close();
    }
}

bool RustDeskServer::Impl::Session::supportsCodec(int codecId) const
{
    switch (codecId) {
    case rd::codec::CODEC_VP8: return abilityVp8.load();
    case rd::codec::CODEC_H264: return abilityH264.load();
    case rd::codec::CODEC_H265: return abilityH265.load();
    default: return false;
    }
}

void RustDeskServer::Impl::Session::applyImageQuality(const rd::msg::Incoming& msg)
{
    if (msg.hasImageQuality) clientImageQuality.store(msg.imageQuality);
}

void RustDeskServer::Impl::Session::applySupportedDecoding(const rd::msg::Incoming& msg)
{
    if (msg.hasSupportedDecoding) {
        abilityVp8.store(msg.vp8DecodingSupported);
        abilityH264.store(msg.h264DecodingSupported);
        abilityH265.store(msg.h265DecodingSupported);
    } else {
        // Older clients only send VP8; treat absent supported_decoding as VP8-only.
        abilityVp8.store(true);
        abilityH264.store(false);
        abilityH265.store(false);
    }
}

rd::codec::Client RustDeskServer::Impl::Session::negotiationClient() const
{
    rd::codec::Client c(true, abilityVp8.load(), abilityH264.load(),
                        abilityH265.load(), rd::codec::PREF_AUTO);
    return c;
}

void RustDeskServer::Impl::Session::run()
{
    const QString peer = transport ? transport->peerAddress() : QString();
    qCDebug(lcRustDesk).noquote() << "RustDesk client connected:" << peer
                                  << (doHandshake ? "(relay, secure handshake)" : "");

    if (doHandshake) {
        QString id;
        QByteArray seed;
        if (!server->relayIdentityForHandshake(&id, &seed) || !server->running.load()) {
            qCWarning(lcRustDesk) << "RustDesk relay session without relay identity";
            close();
            return;
        }
        transport->setSoTimeoutMs(20000);
        QByteArray sessionKey;
        QString err;
        if (!rd::handshake::serverHandshake(*transport, id, seed, &sessionKey, &err)) {
            server->postLog(QStringLiteral("RustDesk relay handshake failed: %1").arg(err));
            close();
            return;
        }
        transport->setSoTimeoutMs(0);
        server->postLog(QStringLiteral("RustDesk relay handshake done: %1")
                            .arg(sessionKey.isEmpty() ? QStringLiteral("plaintext fallback")
                                                      : QStringLiteral("session encrypted")));
    }

    send(rd::msg::encodeHash(salt, challenge));

    while (!closed.load() && server->running.load()) {
        QByteArray raw;
        QString readErr;
        const int rc = transport->readFrame(&raw, &readErr);
        if (rc <= 0) break;
        if (raw.isEmpty()) continue; // client handshake NOP
        rd::msg::Incoming msg;
        if (!rd::msg::parse(raw, &msg)) continue;
        handle(msg);
    }
    close();
}

void RustDeskServer::Impl::Session::handle(const rd::msg::Incoming& msg)
{
    Impl* srv = server;
    switch (msg.type) {
    case rd::msg::U_LOGIN_REQUEST: {
        clientInfo = QStringLiteral("%1 (%2 %3)").arg(msg.myName, msg.myPlatform, msg.version);
        const int match = srv->passwordAuth.verify(msg.password, salt, challenge);
        if (match == rd::PasswordAuth::MATCH_NONE) {
            const bool emptyAttempt = rd::PasswordAuth::isEmptyPasswordHash(msg.password, salt, challenge);
            if (emptyAttempt && !passwordRequested) {
                passwordRequested = true;
                srv->postLog(QStringLiteral("RustDesk: password required, asking client (%1)").arg(clientInfo));
                send(rd::msg::encodeMessageBox(QStringLiteral("input-password"),
                                               QStringLiteral("Password Required"),
                                               QStringLiteral("Please enter the password for this device.")));
            } else {
                passwordRequested = false;
                srv->postLog(QStringLiteral("RustDesk: login rejected (wrong password) from %1").arg(clientInfo));
                send(rd::msg::encodeLoginError(QStringLiteral("Wrong Password")));
                send(rd::msg::encodeMessageBox(QStringLiteral("re-input-password"),
                                               QStringLiteral("Wrong Password"),
                                               QStringLiteral("The password you entered is incorrect. Please try again.")));
            }
            return;
        }
        const bool firstAuth = !authorized.exchange(true);
        if (firstAuth) srv->authorizedCount.fetch_add(1);
        passwordRequested = false;
        applySupportedDecoding(msg);
        applyImageQuality(msg);
        const bool viaTemporary = match == rd::PasswordAuth::MATCH_TEMPORARY;
        const int codecId = srv->ensureEncoderForSessions();
        const bool advH264 = srv->hasH264.load() || codecId == rd::codec::CODEC_H264;
        const bool advH265 = srv->hasH265.load() || codecId == rd::codec::CODEC_H265;
        send(rd::msg::encodeLoginSuccess(srv->encodedWidth.load(), srv->encodedHeight.load(),
                                         QStringLiteral("Openterface-") + detectLocalIpAddress(),
                                         true, advH264, advH265));
        srv->requestKeyFrame();
        Impl* srvPtr = srv;
        srv->post([srvPtr]() { if (srvPtr->input) srvPtr->input->reset(); });
        srv->postLog(QStringLiteral("RustDesk login OK: %1, auth=%2, codecs[vp8=%3 h264=%4 h265=%5 image_quality=%6] active=%7 %8bps %9")
                         .arg(clientInfo,
                              viaTemporary ? QStringLiteral("one-time (rotated)") : QStringLiteral("permanent"))
                         .arg(msg.vp8DecodingSupported ? 1 : 0)
                         .arg(msg.h264DecodingSupported ? 1 : 0)
                         .arg(msg.h265DecodingSupported ? 1 : 0)
                         .arg(clientImageQuality.load())
                         .arg(rd::codec::codecName(srv->activeCodec.load()))
                         .arg(srv->activeBitrate.load())
                         .arg(rd::codec::qualityName(srv->activeQuality.load())));
        if (firstAuth) srv->postClientConnected(clientInfo);
        break;
    }
    case rd::msg::U_MOUSE_EVENT:
        if (authorized.load()) {
            const rd::msg::Incoming copy = msg;
            Impl* srvPtr = srv;
            srv->post([srvPtr, copy]() {
                if (srvPtr->input) srvPtr->input->onMouseEvent(copy);
            });
        }
        break;
    case rd::msg::U_KEY_EVENT:
        if (authorized.load()) {
            const rd::msg::Incoming copy = msg;
            Impl* srvPtr = srv;
            srv->post([srvPtr, copy]() {
                if (srvPtr->input) srvPtr->input->onKeyEvent(copy);
            });
        }
        break;
    case rd::msg::U_TEST_DELAY:
        if (msg.testDelayFromClient) {
            send(rd::msg::encodeTestDelay(msg.testDelayTime, false,
                                          msg.testDelayLast, msg.testDelayTargetBitrate));
        }
        break;
    case rd::msg::U_MISC:
        if (msg.miscUnionType == 9) {
            srv->postLog(QStringLiteral("RustDesk client close reason: %1").arg(msg.miscCloseReason));
        } else if (msg.miscUnionType == 7 && authorized.load()
                   && (msg.hasSupportedDecoding || msg.hasImageQuality)) {
            if (msg.hasSupportedDecoding) applySupportedDecoding(msg);
            if (msg.hasImageQuality) applyImageQuality(msg);
            srv->postLog(QStringLiteral("RustDesk client option update: vp8=%1 h264=%2 h265=%3 image_quality=%4")
                             .arg(abilityVp8.load() ? 1 : 0)
                             .arg(abilityH264.load() ? 1 : 0)
                             .arg(abilityH265.load() ? 1 : 0)
                             .arg(clientImageQuality.load()));
            srv->ensureEncoderForSessions();
            srv->requestKeyFrame();
        } else if (msg.miscUnionType == 10 && msg.miscRefreshVideo) {
            srv->requestKeyFrame();
        }
        break;
    default:
        break;
    }
}

void RustDeskServer::Impl::Session::close()
{
    if (closed.exchange(true)) return;
    const bool wasAuthorized = authorized.exchange(false);
    if (wasAuthorized) server->authorizedCount.fetch_sub(1);
    if (transport) transport->close();

    if (!clientInfo.isEmpty()) {
        qCDebug(lcRustDesk).noquote() << "RustDesk client disconnected:" << clientInfo;
        server->postClientDisconnected(clientInfo);
    }
    if (wasAuthorized && server->authorizedCount.load() <= 0) {
        Impl* srvPtr = server;
        server->post([srvPtr]() { srvPtr->releaseAllInput(); });
    }
    if (wasAuthorized && server->running.load()) {
        server->ensureEncoderForSessions();
    }
    // Last access to the server: stop() waits for done after snapshotting the
    // session list, so the session must leave the list only when fully done.
    server->removeSession(this);
}

// ---------------------------------------------------------------------------
// Video: frame pump, encoder negotiation, sender thread, ABR
// ---------------------------------------------------------------------------

bool RustDeskServer::Impl::supportsCodec(int codecId) const
{
    switch (codecId) {
    case rd::codec::CODEC_VP8: return true;
    case rd::codec::CODEC_H264: return hasH264.load();
    case rd::codec::CODEC_H265: return hasH265.load();
    default: return false;
    }
}

QVector<int> RustDeskServer::Impl::candidatesForClients(const QList<rd::codec::Client>& clients) const
{
    // Server VP8 is always available unless the configured codec explicitly
    // restricts the selection to H.264/H.265.
    const bool serverVp8 = configuredCodec == rd::codec::CODEC_NONE || configuredCodec == rd::codec::CODEC_VP8;
    QVector<int> cands = rd::codec::candidates(clients, serverVp8, hasH264.load(), hasH265.load());
    if (configuredCodec != rd::codec::CODEC_NONE) {
        QVector<int> filtered;
        for (int c : cands) {
            if (c == configuredCodec) filtered.append(c);
        }
        if (filtered.isEmpty() && supportsCodec(configuredCodec)) filtered.append(configuredCodec);
        cands = filtered;
    }
    if (cands.isEmpty()) {
        // Client explicitly rejected every codec we can encode; try VP8 anyway
        // rather than leaving it without any video.
        cands.append(rd::codec::CODEC_VP8);
    }
    return cands;
}

int RustDeskServer::Impl::ensureEncoderForSessions()
{
    std::lock_guard<std::mutex> lock(encoderMutex);
    if (!running.load()) return rd::codec::CODEC_NONE;

    QList<rd::codec::Client> clients;
    int quality = rd::codec::normalizeQuality(serverImageQuality);
    {
        std::lock_guard<std::mutex> sl(sessionsMutex);
        for (const auto& s : sessions) {
            if (!s || !s->authorized.load()) continue;
            clients.append(s->negotiationClient());
            const int cq = s->clientImageQuality.load();
            if (cq == rd::codec::QUALITY_LOW || cq == rd::codec::QUALITY_BALANCED || cq == rd::codec::QUALITY_BEST) {
                quality = cq;
            }
        }
    }
    if (clients.isEmpty()) {
        if (encoder) releaseEncoderLocked();
        return rd::codec::CODEC_NONE;
    }

    const QVector<int> candidates = candidatesForClients(clients);
    const int sw = sourceWidth.load();
    const int sh = sourceHeight.load();
    int curW = 0, curH = 0;
    rd::codec::encodeSize(sw, sh, kVideoWidthLimit, kVideoHeightLimit, &curW, &curH);
    if (encoder && activeCodec.load() == candidates[0]
        && activeQuality.load() == quality && activeGopSeconds == gopSeconds) {
        const int curBitrate = rd::codec::bitrateFor(candidates[0], curW, curH, quality);
        if (activeBitrate.load() == curBitrate
            && encodedWidth.load() == curW && encodedHeight.load() == curH) {
            return activeCodec.load();
        }
    }

    releaseEncoderLocked();
    for (int c : candidates) {
        int w = 0, h = 0;
        rd::codec::encodeSize(sw, sh, kVideoWidthLimit, kVideoHeightLimit, &w, &h);
        const int bitrate = rd::codec::bitrateFor(c, w, h, quality);
        const int generation = ++encoderGeneration;
        auto enc = std::make_shared<rd::VideoEncoder>(
            c, sw, sh, kVideoWidthLimit, kVideoHeightLimit, fps, bitrate, gopSeconds,
            hardwareH264.load(),
            [this, generation, c](const QByteArray& data, bool key, qint64 ptsMs) {
                onEncodedFrame(generation, c, data, key, ptsMs);
            });
        QString err;
        if (!enc->start(&err)) {
            postLog(QStringLiteral("RustDesk: encoder %1 unavailable: %2")
                        .arg(rd::codec::codecName(c), err));
            if (c == rd::codec::CODEC_H264) hasH264.store(false);
            if (c == rd::codec::CODEC_H265) hasH265.store(false);
            continue;
        }
        encoder = enc;
        activeEncoderName = enc->encoderName();
        activeCodec.store(c);
        activeBitrate.store(bitrate);
        {
            std::lock_guard<std::mutex> ab(abMutex);
            autoBitrate = 0;
            abWindowStartNs = abWindowBytes = abWindowWriteNs = abWindowFrames = abHoldUntilNs = 0;
            abDroppedFrames.store(0);
        }
        activeQuality.store(quality);
        activeGopSeconds = gopSeconds;
        encodedWidth.store(w);
        encodedHeight.store(h);
        if (input) input->setFramebufferSize(w, h);
        postLog(QStringLiteral("RustDesk: video encoder selected: %1 %2x%3@%4 %5bps gop=%6s quality=%7 (%8) clients=%9")
                    .arg(rd::codec::codecName(c)).arg(w).arg(h).arg(fps).arg(bitrate)
                    .arg(gopSeconds).arg(rd::codec::qualityName(quality), enc->encoderName())
                    .arg(clients.size()));
        return c;
    }
    postLog(QStringLiteral("RustDesk: no usable video encoder for current clients"));
    return rd::codec::CODEC_NONE;
}

void RustDeskServer::Impl::releaseEncoderLocked()
{
    ++encoderGeneration;
    {
        std::lock_guard<std::mutex> lk(sendQueueMutex);
        sendQueue.clear();
    }
    std::shared_ptr<rd::VideoEncoder> old = std::move(encoder);
    encoder.reset();
    activeEncoderName.clear();
    activeCodec.store(rd::codec::CODEC_NONE);
    if (old) old->release();
}

void RustDeskServer::Impl::requestKeyFrame()
{
    std::shared_ptr<rd::VideoEncoder> enc;
    {
        std::lock_guard<std::mutex> lk(encoderMutex);
        enc = encoder;
    }
    if (enc) enc->requestKeyFrame();
}

void RustDeskServer::Impl::onFrameTick()
{
    if (!running.load()) return;
    if (authorizedCount.load() <= 0) return;
    if (!cameraManager) return;

    const QImage frame = cameraManager->getLatestOriginalFrame();
    if (frame.isNull()) return;
    const int w = frame.width();
    const int h = frame.height();
    if (w <= 0 || h <= 0) return;

    if (w != sourceWidth.load() || h != sourceHeight.load()) {
        {
            std::lock_guard<std::mutex> lk(encoderMutex);
            sourceWidth.store(w);
            sourceHeight.store(h);
        }
        ensureEncoderForSessions();
    }

    std::shared_ptr<rd::VideoEncoder> enc;
    {
        std::lock_guard<std::mutex> lk(encoderMutex);
        enc = encoder;
    }
    if (!enc || !enc->isStarted()) return;
    enc->encode(frame, uptime.elapsed());
}

void RustDeskServer::Impl::onEncodedFrame(int generation, int codecId, const QByteArray& data,
                                          bool keyFrame, qint64 ptsMs)
{
    if (!running.load() || generation != encoderGeneration.load()) return;
    if (authorizedCount.load() <= 0 || data.isEmpty()) return;

    bool queued = false;
    {
        std::lock_guard<std::mutex> lk(sendQueueMutex);
        if (senderStop) return;
        if (static_cast<int>(sendQueue.size()) >= kSendQueueLimit) {
            if (!keyFrame) {
                abDroppedFrames.fetch_add(1);
                return;
            }
            abDroppedFrames.fetch_add(static_cast<long long>(sendQueue.size()));
            sendQueue.clear();
        }
        EncodedFrame f;
        f.generation = generation;
        f.codec = codecId;
        f.data = data;
        f.keyFrame = keyFrame;
        f.ptsMs = ptsMs;
        sendQueue.push_back(std::move(f));
        queued = true;
    }
    if (queued) sendQueueCv.notify_one();
}

void RustDeskServer::Impl::senderLoop()
{
    for (;;) {
        EncodedFrame f;
        {
            std::unique_lock<std::mutex> lk(sendQueueMutex);
            sendQueueCv.wait(lk, [this]() { return senderStop || !sendQueue.empty(); });
            if (senderStop) break;
            if (sendQueue.empty()) continue;
            f = std::move(sendQueue.front());
            sendQueue.pop_front();
        }
        deliverEncodedFrame(f);
    }
}

void RustDeskServer::Impl::deliverEncodedFrame(const EncodedFrame& f)
{
    if (!running.load() || f.generation != encoderGeneration.load()) return;

    std::vector<std::shared_ptr<Session>> snapshot;
    {
        std::lock_guard<std::mutex> lk(sessionsMutex);
        if (sessions.empty()) return;
        snapshot = sessions;
    }

    QByteArray message;
    try {
        message = rd::msg::encodeVideoFrame(f.codec, f.data, f.keyFrame, static_cast<uint64_t>(f.ptsMs));
    } catch (...) {
        return;
    }
    if (message.isEmpty()) return;

    const long long t0 = nowNs();
    int sent = 0;
    for (const auto& s : snapshot) {
        if (!s || s->closed.load() || !s->authorized.load()) continue;
        if (!s->supportsCodec(f.codec)) continue;
        s->send(message);
        ++sent;
    }
    if (sent <= 0) return;
    framesSent.fetch_add(static_cast<quint64>(sent));
    noteDelivered(static_cast<long long>(message.size()) * sent, (nowNs() - t0) / sent);
}

void RustDeskServer::Impl::noteDelivered(long long bytes, long long writeNs)
{
    int applyBitrate = 0;
    long long cur = 0, next = 0, dropped = 0, deliveredBps = 0, avgWriteNs = 0;
    {
        std::lock_guard<std::mutex> lk(abMutex);
        const long long now = nowNs();
        if (abWindowStartNs == 0) abWindowStartNs = now;
        abWindowBytes += bytes;
        abWindowWriteNs += writeNs;
        abWindowFrames++;
        const long long dt = now - abWindowStartNs;
        if (dt < kAbTickNs) return;
        const int base = activeBitrate.load();
        if (base <= 0) {
            abWindowStartNs = now;
            abWindowBytes = abWindowWriteNs = abWindowFrames = 0;
            return;
        }
        cur = autoBitrate > 0 ? autoBitrate : base;
        deliveredBps = abWindowBytes * 8000000000LL / dt;
        avgWriteNs = abWindowFrames > 0 ? abWindowWriteNs / abWindowFrames : 0;
        dropped = abDroppedFrames.exchange(0);
        const bool congested = dropped > 0 || avgWriteNs > 20000000LL;
        if (congested) {
            const long long byRate = static_cast<long long>(deliveredBps * kAbBackoff);
            const long long ceiling = static_cast<long long>(cur * 0.85);
            const long long floor = std::max<long long>(kAbMinBitrate, static_cast<long long>(cur * 0.7));
            next = std::max<long long>(kAbMinBitrate, std::min(ceiling, std::max(floor, byRate)));
            abHoldUntilNs = now + 2000000000LL;
        } else if (cur < base && now >= abHoldUntilNs) {
            next = std::min<long long>(base, cur + std::max<long long>(25000, cur / 40));
        } else {
            next = cur;
        }
        abWindowStartNs = now;
        abWindowBytes = 0;
        abWindowWriteNs = 0;
        abWindowFrames = 0;
        if (next != cur) {
            autoBitrate = static_cast<int>(next);
            applyBitrate = static_cast<int>(next);
        }
    }
    if (applyBitrate > 0) {
        postLog(QStringLiteral("RustDesk ABR: bitrate %1 -> %2bps (delivered=%3kbps drops=%4 avgWrite=%5ms)")
                    .arg(cur).arg(next).arg(deliveredBps / 1000).arg(dropped).arg(avgWriteNs / 1000000));
        std::shared_ptr<rd::VideoEncoder> enc;
        {
            std::lock_guard<std::mutex> lk(encoderMutex);
            enc = encoder;
        }
        if (enc) enc->setBitrate(applyBitrate);
    }
}

// ---------------------------------------------------------------------------
// Public API: getters
// ---------------------------------------------------------------------------

bool RustDeskServer::isRunning() const { return d->running.load(); }
quint16 RustDeskServer::port() const { return d->port; }
QString RustDeskServer::bindAddress() const { return d->bindAddress; }
int RustDeskServer::width() const { return d->encodedWidth.load(); }
int RustDeskServer::height() const { return d->encodedHeight.load(); }
int RustDeskServer::fps() const { return d->fps; }
int RustDeskServer::gopSeconds() const { return d->gopSeconds; }
int RustDeskServer::imageQuality() const { return d->serverImageQuality; }
QString RustDeskServer::qualityName() const { return rd::codec::qualityName(d->activeQuality.load()); }
int RustDeskServer::activeBitrate() const { return d->activeBitrate.load(); }
int RustDeskServer::clientCount() const { return d->liveSessions.load(); }
int RustDeskServer::activeVideoCodec() const { return d->activeCodec.load(); }
QString RustDeskServer::activeVideoCodecName() const { return rd::codec::codecName(d->activeCodec.load()); }

QString RustDeskServer::activeEncoderName() const
{
    std::lock_guard<std::mutex> lk(d->encoderMutex);
    return d->activeEncoderName;
}

QString RustDeskServer::supportedVideoCodecs() const
{
    QString out;
    if (d->hasH265.load()) out += QStringLiteral("H.265");
    if (d->hasH264.load()) {
        if (!out.isEmpty()) out += QLatin1Char('/');
        out += QStringLiteral("H.264");
    }
    if (!out.isEmpty()) out += QLatin1Char('/');
    out += QStringLiteral("VP8");
    return out;
}

QString RustDeskServer::temporaryPassword() const
{
    return d->running.load() ? d->passwordAuth.temporaryPassword() : QString();
}

bool RustDeskServer::hasPermanentPassword() const
{
    return d->running.load() && d->passwordAuth.hasPermanentPassword();
}

QString RustDeskServer::permanentPassword() const
{
    return d->running.load() ? d->passwordAuth.permanentPassword() : QString();
}

bool RustDeskServer::rotateTemporaryPassword()
{
    if (!d->running.load()) return false;
    d->passwordAuth.rotateTemporary();
    Q_EMIT logMessage(QStringLiteral("RustDesk one-time password refreshed"));
    return true;
}

QString RustDeskServer::relayDeviceId() const
{
    return d->relayDeviceIdNow();
}

QString RustDeskServer::localIpAddress() const
{
    return detectLocalIpAddress();
}

bool RustDeskServer::isRelayActive() const
{
    std::lock_guard<std::mutex> lk(d->relayStateMutex);
    return d->rendezvousClient != nullptr;
}

bool RustDeskServer::isRelayRegistered() const
{
    std::lock_guard<std::mutex> lk(d->relayStateMutex);
    return d->relayRegistered;
}

QString RustDeskServer::relayDetail() const
{
    std::lock_guard<std::mutex> lk(d->relayStateMutex);
    return d->relayDetail;
}

quint64 RustDeskServer::framesSent() const { return d->framesSent.load(); }

qint64 RustDeskServer::uptimeSeconds() const
{
    return d->running.load() && d->uptime.isValid() ? (d->uptime.elapsed() / 1000) : 0;
}

QJsonObject RustDeskServer::statusJson() const
{
    QJsonObject o;
    o["running"] = d->running.load();
    o["port"] = static_cast<int>(d->port);
    o["bindAddress"] = d->bindAddress;
    o["localIp"] = detectLocalIpAddress();
    o["clientCount"] = d->liveSessions.load();
    o["width"] = d->encodedWidth.load();
    o["height"] = d->encodedHeight.load();
    o["fps"] = d->fps;
    o["gopSeconds"] = d->gopSeconds;
    o["quality"] = rd::codec::qualityName(d->serverImageQuality).toLower();
    o["activeQuality"] = rd::codec::qualityName(d->activeQuality.load()).toLower();
    o["bitrate"] = d->activeBitrate.load();
    o["codec"] = d->activeCodec.load() == rd::codec::CODEC_NONE
                     ? QStringLiteral("auto") : rd::codec::codecName(d->activeCodec.load());
    o["activeCodec"] = rd::codec::codecName(d->activeCodec.load());
    o["supportedCodecs"] = supportedVideoCodecs();
    o["hardwareH264"] = d->hardwareH264.load();
    o["encoder"] = activeEncoderName();
    o["temporaryPassword"] = temporaryPassword();
    o["hasPermanentPassword"] = hasPermanentPassword();
    o["relayActive"] = isRelayActive();
    o["relayRegistered"] = isRelayRegistered();
    o["relayDetail"] = relayDetail();
    o["relayDeviceId"] = relayDeviceId();
    {
        std::lock_guard<std::mutex> lk(d->relayStateMutex);
        o["idServer"] = d->relayIdServer;
        o["relayServer"] = d->relayServerCfg;
    }
    o["framesSent"] = static_cast<double>(d->framesSent.load());
    o["uptimeSeconds"] = static_cast<double>(uptimeSeconds());
    return o;
}
