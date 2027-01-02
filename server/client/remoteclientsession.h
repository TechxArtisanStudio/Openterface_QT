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

#ifndef REMOTE_CLIENT_SESSION_H
#define REMOTE_CLIENT_SESSION_H

#include <QObject>
#include <QImage>
#include <QSize>
#include <QString>
#include <QJsonObject>

/**
 * Base class for a client (viewer) session that connects to a remote desktop
 * server and takes over the main window: remote frames are shown in the
 * VideoPane and local/MCP input is routed to the remote peer instead of the
 * local USB KVM target.
 *
 * All input coordinates are normalized to 0..4095 (the same scale used by the
 * local HID path). Device button bits: 0x01 left, 0x02 right, 0x04 middle.
 * wheelDelta > 0 scrolls up, 100 units per notch.
 */
class RemoteClientSession : public QObject
{
    Q_OBJECT
public:
    enum class State { Disconnected, Connecting, Connected, Failed };
    Q_ENUM(State)

    explicit RemoteClientSession(QObject *parent = nullptr);
    ~RemoteClientSession() override;

    virtual QString type() const = 0;
    virtual State state() const = 0;
    virtual QString statusText() const = 0;
    virtual QSize frameSize() const = 0;
    virtual QJsonObject statusJson() const = 0;

    virtual void start() = 0;
    virtual void stop() = 0;

    virtual void handleMouse(int x, int y, int deviceButtons, int wheelDelta) = 0;
    virtual void handleMouseRelative(int dx, int dy, int deviceButtons, int wheelDelta) = 0;
    virtual void handleKey(int qtKey, int modifiers, bool down, unsigned int nativeVirtualKey) = 0;
    virtual void handleReleaseAll() = 0;
    virtual void handleCtrlAltDel() = 0;
    virtual void handleText(const QString &text);

signals:
    void stateChanged(RemoteClientSession::State state);
    void frameReady(const QImage &frame);
    void statusTextChanged(const QString &text);
    void errorOccurred(const QString &error);
};

Q_DECLARE_METATYPE(RemoteClientSession::State)

#endif // REMOTE_CLIENT_SESSION_H
