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

#include "vncServer.h"
#include "vncClient.h"
#include "vncKeyMap.h"

#include "host/cameramanager.h"
#include "host/HostManager.h"
#include "server/client/remoteclientmanager.h"
#include "target/MouseManager.h"

#include <QTcpServer>
#include <QTcpSocket>
#include <QTimer>
#include <QDebug>
#include <QLoggingCategory>

#include "log/opflogging.h"

OPF_LOGGING_CATEGORY(log_server_vnc, "opf.server.vnc")

VncServer::VncServer(QObject* parent)
    : QObject(parent)
{
}

VncServer::~VncServer()
{
    stop();
}

void VncServer::setCameraManager(CameraManager* cameraManager)
{
    m_cameraManager = cameraManager;
}

QString VncServer::normalizedEncoding(const QString& enc) const
{
    const QString e = enc.trimmed().toLower();
    if (e == QLatin1String("raw") || e == QLatin1String("hextile")
        || e == QLatin1String("zlib") || e == QLatin1String("zrle")
        || e == QLatin1String("tight")) {
        return e;
    }
    return QStringLiteral("auto");
}

void VncServer::setHardwareJpeg(bool enabled, int quality, const QString& device)
{
    m_hwJpegEnabled = enabled;
    m_jpegQuality = qBound(1, quality, 95);
    if (!device.isEmpty()) {
        m_jpegDevice = device;
    }
}

QString VncServer::encoderName() const
{
    if (!m_jpegEncoder.isOpen()) {
        return QString();
    }
    return QStringLiteral("rpi-v4l2m2m:%1").arg(m_jpegEncoder.devicePath());
}

qint64 VncServer::jpegAvgMs() const
{
    const quint64 n = m_jpegEncoder.frames();
    return n ? (m_jpegEncoder.totalMs() / static_cast<qint64>(n)) : 0;
}

bool VncServer::encodeJpegFrame(const QImage& rgb32, int quality, QByteArray& out)
{
    if (!m_jpegEncoder.isOpen()) {
        return false;
    }
    return m_jpegEncoder.encode(rgb32, qBound(1, quality, 95), out);
}

bool VncServer::start(quint16 port, const QHostAddress& bindAddress, const QString& password,
                      int fps, const QString& encoding)
{
    stop();

    if (!m_tcpServer) {
        m_tcpServer = new QTcpServer(this);
        connect(m_tcpServer, &QTcpServer::newConnection, this, &VncServer::onNewConnection);
    }

    m_password = password;
    m_fps = qBound(Vnc::kMinFps, fps, Vnc::kMaxFps);
    m_encoding = normalizedEncoding(encoding);
    m_bindAddress = bindAddress.toString();

    if (!m_tcpServer->listen(bindAddress, port)) {
        qCWarning(log_server_vnc) << "failed to listen on" << m_bindAddress << ":" << port
                                  << "-" << m_tcpServer->errorString();
        emit logMessage(QString("VNC: failed to listen on %1:%2 - %3")
                            .arg(m_bindAddress).arg(port).arg(m_tcpServer->errorString()));
        return false;
    }

    m_port = m_tcpServer->serverPort();
    m_fb.reset();
    m_framesCaptured = 0;
    m_startedAt.start();

    // Raspberry Pi hardware JPEG encoder for Tight/JPEG updates (optional).
    if (m_hwJpegEnabled) {
        QString device = m_jpegDevice;
        const QByteArray envDev = qgetenv("OPF_VNC_JPEG_DEV");
        if (!envDev.isEmpty()) {
            device = QString::fromLocal8Bit(envDev);
        }
        if (!m_jpegEncoder.open(device)) {
            qCInfo(log_server_vnc) << "hardware JPEG encoder not available on" << device
                                   << "- Tight/JPEG updates will use the software encoders";
        }
    }
    qCInfo(log_server_vnc) << "VNC encoder:" << (hardwareJpegActive() ? encoderName() : QStringLiteral("software"))
                           << "jpegQuality" << m_jpegQuality;

    if (!m_timer) {
        m_timer = new QTimer(this);
        m_timer->setTimerType(Qt::PreciseTimer);
        connect(m_timer, &QTimer::timeout, this, &VncServer::onTick);
    }
    m_timer->start(qMax(10, 1000 / m_fps));

    m_running = true;
    emit runningChanged(true);

    qCInfo(log_server_vnc) << "VNC server listening on" << m_bindAddress << ":" << m_port
                           << "fps" << m_fps << "encoding" << m_encoding
                           << "auth" << (m_password.isEmpty() ? "none" : "vnc");
    emit logMessage(QString("VNC server listening on %1:%2").arg(m_bindAddress).arg(m_port));
    return true;
}

void VncServer::stop()
{
    if (m_timer) {
        m_timer->stop();
    }

    const QVector<VncClient*> clients = m_clients;
    m_clients.clear();
    if (!clients.isEmpty()) {
        // Do not leave a key or mouse button stuck on the target.
        releaseClientInput(nullptr);
    }
    for (VncClient* c : clients) {
        if (!c) continue;
        c->closeClient();
        c->deleteLater();
    }
    m_lastButtonMask.clear();
    m_lastHidPos.clear();

    if (m_tcpServer && m_tcpServer->isListening()) {
        m_tcpServer->close();
    }
    m_jpegEncoder.close();

    const bool wasRunning = m_running;
    m_running = false;
    if (wasRunning) {
        emit runningChanged(false);
        qCInfo(log_server_vnc) << "VNC server stopped";
        emit logMessage(QStringLiteral("VNC server stopped"));
    }
}

QStringList VncServer::clientAddresses() const
{
    QStringList out;
    out.reserve(m_clients.size());
    for (VncClient* c : m_clients) {
        if (c) out.append(c->peerAddress());
    }
    return out;
}

QString VncServer::connectedClientIp() const
{
    for (VncClient* c : m_clients) {
        if (c) return c->peerAddress();
    }
    return QString();
}

quint64 VncServer::framesSent() const
{
    quint64 n = 0;
    for (VncClient* c : m_clients) {
        if (c) n += c->framesSent();
    }
    return n;
}

quint64 VncServer::bytesSent() const
{
    quint64 n = 0;
    for (VncClient* c : m_clients) {
        if (c) n += c->bytesSent();
    }
    return n;
}

qint64 VncServer::uptimeSeconds() const
{
    return (m_running && m_startedAt.isValid()) ? (m_startedAt.elapsed() / 1000) : 0;
}

// ===========================================================================
// Connections
// ===========================================================================

void VncServer::onNewConnection()
{
    while (m_tcpServer && m_tcpServer->hasPendingConnections()) {
        QTcpSocket* sock = m_tcpServer->nextPendingConnection();
        if (!sock) {
            break;
        }
        if (m_clients.size() >= Vnc::kMaxClients) {
            qCWarning(log_server_vnc) << "too many VNC clients; rejecting"
                                      << sock->peerAddress().toString();
            sock->disconnectFromHost();
            sock->deleteLater();
            continue;
        }
        VncClient* client = new VncClient(sock, this, m_nextClientId++);
        connect(client, &VncClient::finished, this, &VncServer::onClientClosed);
        m_clients.append(client);
        m_lastButtonMask.insert(client, 0);
        // Make sure ServerInit reports the real target resolution even if no
        // frame has been pumped yet (idle server / fresh start / mode change).
        refreshFramebuffer();
        const QString ip = client->peerAddress();
        qCInfo(log_server_vnc) << "client connected:" << ip << "clients:" << m_clients.size();
        emit clientConnected(ip);
        emit logMessage(QString("VNC client connected: %1").arg(ip));
        client->start();
    }
}

void VncServer::onClientClosed(VncClient* client)
{
    if (!client) {
        return;
    }
    const bool wasTracked = m_clients.removeOne(client);
    m_lastButtonMask.remove(client);
    m_lastHidPos.remove(client);

    if (wasTracked) {
        const QString ip = client->peerAddress();
        qCInfo(log_server_vnc) << "client disconnected:" << ip << "clients:" << m_clients.size();
        emit clientDisconnected(ip);
        emit logMessage(QString("VNC client disconnected: %1").arg(ip));
        // Do not leave a key or mouse button stuck on the target.
        releaseClientInput(client);
    }
    client->deleteLater();
}

void VncServer::releaseClientInput(VncClient* client)
{
    Q_UNUSED(client);
    RemoteClientForwardBypass bypass;
    HostManager& hm = HostManager::getInstance();
    hm.getMouseManager().releaseAllButtons();
    hm.releaseAllKeys();
}

// ===========================================================================
// Frame pump
// ===========================================================================

bool VncServer::refreshFramebuffer()
{
    if (!m_cameraManager) {
        return false;
    }
    const QImage frame = m_cameraManager->getLatestOriginalFrame();
    if (frame.isNull()) {
        return m_fb.hasFrame();
    }
    if (m_fb.updateFromImage(frame)) {
        ++m_framesCaptured;
    }
    return m_fb.hasFrame();
}

QSize VncServer::resolution()
{
    if (m_running && !m_fb.hasFrame()) {
        refreshFramebuffer();
    }
    return m_fb.size();
}

void VncServer::onTick()
{
    if (!m_running) {
        return;
    }
    if (m_clients.isEmpty()) {
        return; // no clients: skip frame conversion (mirrors the Android server)
    }

    bool anyReady = false;
    for (VncClient* c : m_clients) {
        if (c && c->isReady()) {
            anyReady = true;
            break;
        }
    }
    if (!anyReady) {
        return;
    }

    refreshFramebuffer();
    if (!m_fb.hasFrame()) {
        return;
    }

    for (VncClient* c : m_clients) {
        if (c && c->isReady()) {
            c->accumulateDirty(m_fb);
        }
    }
    m_fb.clearDirty();
    servePendingClients();
}

void VncServer::servePendingClients()
{
    if (!m_running || !m_fb.hasFrame()) {
        return;
    }
    for (VncClient* c : m_clients) {
        if (c && c->isReady() && c->hasPendingRequest()) {
            c->sendFramebufferUpdate(m_fb, false);
        }
    }
}

void VncServer::onClientUpdateRequest(VncClient* client)
{
    Q_UNUSED(client);
    servePendingClients();
}

// ===========================================================================
// Input from VNC clients -> target HID
// ===========================================================================

void VncServer::handlePointerEvent(VncClient* client, quint8 buttonMask, quint16 x, quint16 y)
{
    if (!m_fb.hasFrame()) {
        return;
    }
    const int w = m_fb.size().width();
    const int h = m_fb.size().height();
    if (w <= 0 || h <= 0) {
        return;
    }

    const quint8 prevMask = m_lastButtonMask.value(client, 0);
    int wheel = 0;
    // VNC: bit3 = wheel up, bit4 = wheel down (edge triggered).
    if ((buttonMask & 0x08) && !(prevMask & 0x08)) {
        wheel += 100; // MouseManager::mapScrollWheel(100) -> +2
    }
    if ((buttonMask & 0x10) && !(prevMask & 0x10)) {
        wheel -= 100;
    }
    m_lastButtonMask.insert(client, buttonMask);

    // VNC: 1=left, 2=middle, 4=right.  Device mouse_event: 0x01=left, 0x02=right, 0x04=middle.
    int deviceMask = 0;
    if (buttonMask & 0x01) deviceMask |= 0x01;
    if (buttonMask & 0x04) deviceMask |= 0x02;
    if (buttonMask & 0x02) deviceMask |= 0x04;

    const int hidX = qBound(0, int((qint64(x) * 4095 + (w > 1 ? (w - 1) / 2 : 0)) / (w > 1 ? w - 1 : 1)), 4095);
    const int hidY = qBound(0, int((qint64(y) * 4095 + (h > 1 ? (h - 1) / 2 : 0)) / (h > 1 ? h - 1 : 1)), 4095);

    const QPoint pos(hidX, hidY);
    const bool samePos = (m_lastHidPos.value(client, QPoint(-1, -1)) == pos);
    int prevDeviceMask = 0;
    if (prevMask & 0x01) prevDeviceMask |= 0x01;
    if (prevMask & 0x04) prevDeviceMask |= 0x02;
    if (prevMask & 0x02) prevDeviceMask |= 0x04;

    if (wheel == 0 && deviceMask == prevDeviceMask && samePos) {
        return; // duplicate move event
    }
    m_lastHidPos.insert(client, pos);

    RemoteClientForwardBypass bypass;
    HostManager::getInstance().getMouseManager().handleAbsoluteMouseAction(hidX, hidY, deviceMask, wheel);
}

void VncServer::handleKeyEvent(VncClient* client, bool down, quint32 keysym)
{
    Q_UNUSED(client);
    const VncKeyMap::MappedKey mk = VncKeyMap::mapKeysym(keysym);
    if (mk.keyCode == 0) {
        qCDebug(log_server_vnc) << "unmapped keysym 0x" + QString::number(keysym, 16);
        return;
    }
    // The original keysym is forwarded as nativeVirtualKey so that
    // KeyboardManager can resolve left/right modifiers and special keys.
    RemoteClientForwardBypass bypass;
    HostManager::getInstance().handleKeyboardAction(mk.keyCode, mk.modifiers, down, keysym);
}
