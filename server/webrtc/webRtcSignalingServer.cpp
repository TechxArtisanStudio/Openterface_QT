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

#include "webRtcSignalingServer.h"
#include "webRtcServer.h"

#include <QFile>
#include <QHostAddress>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTimer>

namespace {

QByteArray reasonPhrase(int status)
{
    switch (status) {
    case 200: return "OK";
    case 204: return "No Content";
    case 400: return "Bad Request";
    case 401: return "Unauthorized";
    case 404: return "Not Found";
    case 405: return "Method Not Allowed";
    case 500: return "Internal Server Error";
    default:  return "OK";
    }
}

QByteArray mimeForPath(const QString& path)
{
    if (path.endsWith(".html", Qt::CaseInsensitive) || path.endsWith(".htm", Qt::CaseInsensitive))
        return "text/html; charset=utf-8";
    if (path.endsWith(".js", Qt::CaseInsensitive))   return "application/javascript; charset=utf-8";
    if (path.endsWith(".css", Qt::CaseInsensitive))  return "text/css; charset=utf-8";
    if (path.endsWith(".wasm", Qt::CaseInsensitive)) return "application/wasm";
    if (path.endsWith(".json", Qt::CaseInsensitive)) return "application/json";
    if (path.endsWith(".png", Qt::CaseInsensitive))  return "image/png";
    if (path.endsWith(".jpg", Qt::CaseInsensitive) || path.endsWith(".jpeg", Qt::CaseInsensitive))
        return "image/jpeg";
    if (path.endsWith(".svg", Qt::CaseInsensitive))  return "image/svg+xml";
    if (path.endsWith(".ico", Qt::CaseInsensitive))  return "image/x-icon";
    return "application/octet-stream";
}

} // namespace

WebRtcSignalingServer::WebRtcSignalingServer(WebRtcServer* server, QObject* parent)
    : QObject(parent), m_server(server)
{
}

WebRtcSignalingServer::~WebRtcSignalingServer()
{
    stop();
}

bool WebRtcSignalingServer::start(const QHostAddress& address, quint16 port, const QString& token)
{
    stop();
    m_token = token;
    m_tcp = new QTcpServer(this);
    connect(m_tcp, &QTcpServer::newConnection, this, &WebRtcSignalingServer::onNewConnection);
    if (!m_tcp->listen(address, port)) {
        emit logMessage(QString("WebRTC signaling: failed to listen on %1:%2: %3")
                            .arg(address.toString()).arg(port).arg(m_tcp->errorString()));
        delete m_tcp;
        m_tcp = nullptr;
        return false;
    }
    emit logMessage(QString("WebRTC signaling listening on %1:%2")
                        .arg(address.toString()).arg(m_tcp->serverPort()));
    return true;
}

void WebRtcSignalingServer::stop()
{
    if (m_tcp) {
        m_tcp->close();
        m_tcp->deleteLater();
        m_tcp = nullptr;
    }
    for (auto it = m_conns.begin(); it != m_conns.end(); ++it) {
        if (it.key()) {
            it.key()->disconnect(this);
            it.key()->abort();
            it.key()->deleteLater();
        }
    }
    m_conns.clear();
}

bool WebRtcSignalingServer::isListening() const
{
    return m_tcp && m_tcp->isListening();
}

quint16 WebRtcSignalingServer::port() const
{
    return m_tcp ? m_tcp->serverPort() : 0;
}

void WebRtcSignalingServer::onNewConnection()
{
    while (m_tcp && m_tcp->hasPendingConnections()) {
        QTcpSocket* sock = m_tcp->nextPendingConnection();
        m_conns.insert(sock, Conn{});
        connect(sock, &QTcpSocket::readyRead, this, &WebRtcSignalingServer::onReadyRead);
        connect(sock, &QTcpSocket::disconnected, this, &WebRtcSignalingServer::onDisconnected);
    }
}

void WebRtcSignalingServer::onDisconnected()
{
    QTcpSocket* sock = qobject_cast<QTcpSocket*>(sender());
    if (!sock) return;
    m_conns.remove(sock);
    sock->deleteLater();
}

void WebRtcSignalingServer::onReadyRead()
{
    QTcpSocket* sock = qobject_cast<QTcpSocket*>(sender());
    if (!sock) return;
    auto it = m_conns.find(sock);
    if (it == m_conns.end()) return;
    Conn& conn = it.value();
    conn.buffer.append(sock->readAll());
    if (conn.handled) return;

    const int hdrEnd = conn.buffer.indexOf("\r\n\r\n");
    if (hdrEnd < 0) {
        if (conn.buffer.size() > 64 * 1024) {
            sock->disconnectFromHost();
        }
        return;
    }

    int contentLength = 0;
    const QByteArray head = conn.buffer.left(hdrEnd);
    const QList<QByteArray> lines = head.split('\n');
    for (int i = 1; i < lines.size(); ++i) {
        const QByteArray line = lines.at(i).trimmed();
        const int colon = line.indexOf(':');
        if (colon <= 0) continue;
        if (line.left(colon).trimmed().toLower() == "content-length") {
            contentLength = line.mid(colon + 1).trimmed().toInt();
        }
    }
    if (contentLength < 0 || contentLength > 4 * 1024 * 1024) {
        sock->disconnectFromHost();
        return;
    }
    if (conn.buffer.size() < hdrEnd + 4 + contentLength) {
        return; // wait for the full body
    }
    conn.handled = true;
    handleRequest(sock, conn);
}

bool WebRtcSignalingServer::checkAuth(const QString& path, const QHash<QByteArray, QByteArray>& headers) const
{
    Q_UNUSED(path);
    if (m_token.isEmpty()) return true;

    // ?token=...
    const int q = path.indexOf('?');
    if (q >= 0) {
        const QString query = path.mid(q + 1);
        const QStringList parts = query.split('&', Qt::SkipEmptyParts);
        for (const QString& part : parts) {
            const int eq = part.indexOf('=');
            const QString key = eq >= 0 ? part.left(eq) : part;
            if (key == QLatin1String("token")) {
                const QString val = eq >= 0 ? part.mid(eq + 1) : QString();
                if (val == m_token) return true;
            }
        }
    }
    // X-Openterface-Token header
    const auto tok = headers.find("x-openterface-token");
    if (tok != headers.end() && QString::fromUtf8(tok.value()).trimmed() == m_token) return true;
    // Authorization: Bearer <token>
    const auto auth = headers.find("authorization");
    if (auth != headers.end()) {
        const QString v = QString::fromUtf8(auth.value()).trimmed();
        if (v.startsWith(QLatin1String("Bearer "), Qt::CaseInsensitive)) {
            if (v.mid(7).trimmed() == m_token) return true;
        }
    }
    return false;
}

QByteArray WebRtcSignalingServer::serveStatic(const QString& path, QByteArray& contentType) const
{
    QString rel = path;
    if (rel.isEmpty() || rel == QLatin1String("/")) rel = QStringLiteral("/index.html");
    if (rel.contains(QLatin1String(".."))) return QByteArray();

    const QString resource = QStringLiteral(":/webrtc") + rel;
    QFile f(resource);
    if (!f.exists() || !f.open(QIODevice::ReadOnly)) return QByteArray();
    contentType = mimeForPath(rel);
    return f.readAll();
}

void WebRtcSignalingServer::sendResponse(QTcpSocket* socket, int status, const QByteArray& contentType,
                                         const QByteArray& body, const QByteArray& extraHeaders)
{
    QByteArray out;
    out += "HTTP/1.1 " + QByteArray::number(status) + " " + reasonPhrase(status) + "\r\n";
    if (!contentType.isEmpty()) {
        out += "Content-Type: " + contentType + "\r\n";
    }
    out += "Content-Length: " + QByteArray::number(body.size()) + "\r\n";
    out += "Access-Control-Allow-Origin: *\r\n";
    out += "Access-Control-Allow-Headers: Content-Type, Authorization, X-Openterface-Token\r\n";
    out += "Access-Control-Allow-Methods: GET, POST, OPTIONS\r\n";
    out += "Cache-Control: no-store\r\n";
    out += "Connection: close\r\n";
    if (!extraHeaders.isEmpty()) out += extraHeaders;
    out += "\r\n";
    out += body;
    socket->write(out);
    socket->flush();
    socket->disconnectFromHost();
}

void WebRtcSignalingServer::sendJson(QTcpSocket* socket, int status, const QJsonObject& obj,
                                     const QByteArray& extraHeaders)
{
    sendResponse(socket, status, "application/json", QJsonDocument(obj).toJson(QJsonDocument::Compact), extraHeaders);
}

void WebRtcSignalingServer::handleRequest(QTcpSocket* socket, Conn& conn)
{
    const QByteArray payload = conn.buffer;
    const int hdrEnd = payload.indexOf("\r\n\r\n");
    const QByteArray head = payload.left(hdrEnd);
    const QList<QByteArray> lines = head.split('\n');
    if (lines.isEmpty()) {
        sendJson(socket, 400, QJsonObject{{"error", "bad request"}});
        return;
    }

    const QList<QByteArray> reqLine = lines.first().trimmed().split(' ');
    if (reqLine.size() < 2) {
        sendJson(socket, 400, QJsonObject{{"error", "bad request"}});
        return;
    }
    const QString method = QString::fromLatin1(reqLine.at(0)).toUpper();
    const QString target = QString::fromLatin1(reqLine.at(1));
    const QString rawPath = target.section('?', 0, 0);
    const QString path = target;

    QHash<QByteArray, QByteArray> headers;
    for (int i = 1; i < lines.size(); ++i) {
        const QByteArray line = lines.at(i).trimmed();
        const int colon = line.indexOf(':');
        if (colon <= 0) continue;
        headers.insert(line.left(colon).trimmed().toLower(), line.mid(colon + 1).trimmed());
    }

    int contentLength = 0;
    if (headers.contains("content-length")) contentLength = headers.value("content-length").toInt();
    const QByteArray body = payload.mid(hdrEnd + 4, contentLength);

    if (method == QLatin1String("OPTIONS")) {
        sendResponse(socket, 204, QByteArray(), QByteArray());
        return;
    }

    // ---- Static web client (public) ----
    const bool isStatic = rawPath == QLatin1String("/")
        || rawPath == QLatin1String("/index.html")
        || rawPath == QLatin1String("/keymod.js")
        || rawPath == QLatin1String("/keymod.wasm")
        || rawPath.startsWith(QLatin1String("/assets/"))
        || rawPath == QLatin1String("/favicon.ico");

    if (method == QLatin1String("GET") && isStatic) {
        QByteArray ct;
        const QByteArray data = serveStatic(rawPath, ct);
        if (data.isEmpty()) {
            sendJson(socket, 404, QJsonObject{{"error", "not found"}});
        } else {
            sendResponse(socket, 200, ct, data);
        }
        return;
    }

    // ---- API endpoints (token protected) ----
    const bool isApi = rawPath == QLatin1String("/offer")
        || rawPath == QLatin1String("/sdp")
        || rawPath == QLatin1String("/ice")
        || rawPath == QLatin1String("/status")
        || rawPath == QLatin1String("/input");

    if (isApi && !checkAuth(path, headers)) {
        sendJson(socket, 401,
                 QJsonObject{{"error", "unauthorized"},
                             {"hint", "append ?token=<access token>"}},
                 "WWW-Authenticate: Bearer realm=\"openterface-webrtc\"\r\n");
        return;
    }

    if (method == QLatin1String("POST") && rawPath == QLatin1String("/offer")) {
        QJsonParseError pe{};
        const QJsonDocument doc = QJsonDocument::fromJson(body, &pe);
        if (pe.error != QJsonParseError::NoError || !doc.isObject()) {
            sendJson(socket, 400, QJsonObject{{"error", "invalid JSON"}});
            return;
        }
        const QString sdp = doc.object().value("sdp").toString();
        if (sdp.isEmpty()) {
            sendJson(socket, 400, QJsonObject{{"error", "missing sdp"}});
            return;
        }
        if (!m_server) {
            sendJson(socket, 500, QJsonObject{{"error", "server not available"}});
            return;
        }
        const QString err = m_server->handleOffer(sdp);
        if (!err.isEmpty()) {
            sendJson(socket, 500, QJsonObject{{"error", err}});
            return;
        }
        sendJson(socket, 200, QJsonObject{
            {"status", "processing"},
            {"message", "SDP offer received, answer will be provided at /sdp endpoint"}});
        return;
    }

    if (method == QLatin1String("GET") && rawPath == QLatin1String("/sdp")) {
        sendJson(socket, 200, m_server ? m_server->sdpAnswerJson() : QJsonObject{{"status", "waiting"}});
        return;
    }

    if (method == QLatin1String("POST") && rawPath == QLatin1String("/ice")) {
        QJsonParseError pe{};
        const QJsonDocument doc = QJsonDocument::fromJson(body, &pe);
        if (pe.error != QJsonParseError::NoError || !doc.isObject()) {
            sendJson(socket, 400, QJsonObject{{"error", "invalid JSON"}});
            return;
        }
        const QJsonObject o = doc.object();
        const QString candidate = o.value("candidate").toString();
        const QString sdpMid = o.value("sdpMid").toString();
        const int mline = o.value("sdpMLineIndex").toInt(0);
        if (candidate.isEmpty()) {
            sendJson(socket, 400, QJsonObject{{"error", "missing candidate"}});
            return;
        }
        if (m_server) m_server->addRemoteIceCandidate(candidate, sdpMid, mline);
        sendJson(socket, 200, QJsonObject{{"status", "ok"}});
        return;
    }

    if (method == QLatin1String("GET") && rawPath == QLatin1String("/status")) {
        if (m_server) {
            QJsonObject o = m_server->statusJson();
            o["port"] = static_cast<int>(port());
            sendJson(socket, 200, o);
        } else {
            sendJson(socket, 200, QJsonObject{{"state", "idle"}, {"port", static_cast<int>(port())}});
        }
        return;
    }

    if (method == QLatin1String("POST") && rawPath == QLatin1String("/input")) {
        sendJson(socket, 200, QJsonObject{{"status", "ok"}});
        return;
    }

    // Unknown GET without a file extension: serve the SPA entry point (same as Android).
    if (method == QLatin1String("GET") && !rawPath.section('/', -1).contains('.')) {
        QByteArray ct;
        const QByteArray data = serveStatic(QStringLiteral("/index.html"), ct);
        if (!data.isEmpty()) {
            sendResponse(socket, 200, ct, data);
            return;
        }
    }

    if (method == QLatin1String("GET")) {
        QByteArray ct;
        const QByteArray data = serveStatic(rawPath, ct);
        if (!data.isEmpty()) {
            sendResponse(socket, 200, ct, data);
            return;
        }
    }

    sendJson(socket, 404, QJsonObject{{"error", "not found"}});
}
