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
*    WITHOUT ANY WARRANTY; without even the implied warranty of             *
*    MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the GNU       *
*    General Public License for more details.                               *
*                                                                           *
*    You should have received a copy of the GNU General Public License       *
*    along with this program. If not, see <http://www.gnu.org/licenses/>.    *
*                                                                           *
* ========================================================================== *
*/

#ifndef MOUSEMANAGER_H
#define MOUSEMANAGER_H

#include "InputAdapter.h"
#include "ui/statusevents.h"

#include <QObject>
#include <QLoggingCategory>
#include <QThread>
#include <QCursor>
#include <QVector>
#include <atomic>
#include <functional>
#include <random>
#include <utility>

Q_DECLARE_LOGGING_CATEGORY(log_mouse_abs)
Q_DECLARE_LOGGING_CATEGORY(log_mouse_rel)
Q_DECLARE_LOGGING_CATEGORY(log_mouse_scroll)

/**
 * CH9329 packet body sender callback (body without trailing checksum).
 * HostManager connects the default `commandReady` signal to SerialPortManager;
 * unit tests can install a custom sender via setCommandSender().
 */
using MouseCommandSender = std::function<void(const QByteArray &, bool)>;

class MouseMoverThread : public QThread {
    Q_OBJECT

public:
    explicit MouseMoverThread(MouseCommandSender sender = MouseCommandSender())
        : running(true), sender(std::move(sender)) {}
    // mouse dance movement loop
    void run() override {
        int x = 4096; // Starting at the top-right corner
        int y = 1;
        int initialYForce = 0; // Initial downward force is 0
        int initialXForce = getRandomForce(); // Random initial horizontal force
        const int screenHeight = 4096;
        const int screenWidth = 4096;

        int yForce = initialYForce;
        int xForce = initialXForce;
        const int yAcceleration = 2; // Constant acceleration to simulate gravity

        while (running) {
            // Move the mouse within the screen boundaries
            while (running) {
                y += yForce;
                x += xForce;

                // Apply acceleration in the y direction
                yForce += yAcceleration;

                // Check for vertical boundaries
                if (y >= screenHeight) {
                    y = y - yAcceleration;
                    yForce = -yForce;
                } else if (y <= 0) {
                    y = + yAcceleration;
                    yForce = -yForce;
                }

                // Check for horizontal boundaries
                if (x >= screenWidth) {
                    x = screenWidth;
                    xForce = -xForce;
                } else if (x <= 0) {
                    x = 0;
                    xForce = -xForce;
                }

                moveMouse(x, y);
                QThread::msleep(50); // Small delay to simulate movement
            }
        }
    }

    void stop() {
        running = false;
    }

private:
    void moveMouse(int x, int y) {
        const QByteArray data = InputAdapter::buildMouseAbsBody(
            0, static_cast<uint16_t>(x), static_cast<uint16_t>(y), 0);
        if (sender) {
            sender(data, false);
        } else {
            emit commandReady(data, false);
        }
    }

    int getRandomForce() {
        std::random_device rd;
        std::mt19937 gen(rd());
        std::uniform_int_distribution<> dis(5, 20);
        return dis(gen);
    }

    std::atomic<bool> running;
    MouseCommandSender sender;

signals:
    void commandReady(const QByteArray &body, bool waitForAck);
};


class MouseManager : public QObject
{
    Q_OBJECT

public:
    explicit MouseManager(QObject *parent = nullptr);
    ~MouseManager();

    // CH9329 button bitmap bits shared by 0x04 / 0x05 frames.
    static constexpr uint8_t BTN_LEFT    = 0x01;
    static constexpr uint8_t BTN_RIGHT   = 0x02;
    static constexpr uint8_t BTN_MIDDLE  = 0x04;
    static constexpr uint8_t BTN_BACK    = 0x08; // Button 4 / Back (extension)
    static constexpr uint8_t BTN_FORWARD = 0x10; // Button 5 / Forward (extension)
    static constexpr uint8_t BTN_LEGACY_MASK = 0x07;
    static constexpr uint8_t BTN_EXT_MASK    = 0x1F;
    static constexpr int MAX_PACKETS_PER_FLUSH = 8;
    static constexpr int WHEEL_DELTA_PER_LINE  = 50;

    /** Explicitly map Qt mouse buttons to CH9329 button bits (no enum-value assumption). */
    static uint8_t mapQtButtonMask(Qt::MouseButtons buttons);

    /** Convert a Qt wheel delta (eighth-degrees / trackpad units) into signed HID lines. */
    static int8_t mapScrollDelta(int delta);

    void handleAbsoluteMouseAction(int x, int y, int mouse_event, int wheelMovement,
                                   int horizontalWheelMovement = 0);
    void handleRelativeMouseAction(int dx, int dy, int mouse_event, int wheelMovement,
                                   int horizontalWheelMovement = 0);
    void scrollWheel(int direction, int lines = 1);
    void setEventCallback(StatusEventCallback* callback);
    void startAutoMoveMouse();
    void stopAutoMoveMouse();

    // Release all held mouse buttons — sends a zero-button report.
    // Called on device disconnect to prevent stuck buttons on the target.
    void releaseAllButtons();

    /**
     * Enable/disable the CH9329 mouse extension (Button 4/5 + AC Pan).
     * Gated on GET_INFO / 0x81 data[4] & OP_CH9329_CAP_MOUSE_EXT.
     * Disabling flushes any held Back/Forward bits using the extended layout
     * first so they cannot stick on the target.
     */
    void setMouseExtension(bool enabled);
    bool mouseExtensionEnabled() const { return mouseExt; }

    /** Override the packet sink (used by unit tests; nullptr restores commandReady signal). */
    void setCommandSender(MouseCommandSender sender) { m_commandSender = std::move(sender); }

    void reset() {
        currentMouseButton = 0;
        pendingWheelDelta = 0;
        pendingHpanDelta = 0;
        qCDebug(log_mouse_abs) << "Mouse manager reset";
    }

private:
    void sendCommand(const QByteArray &body, bool waitForAck = false);
    void flushAbsolute(int x, int y, uint8_t buttons, int wheelLines, int hpanLines);
    void flushRelative(int dx, int dy, uint8_t buttons, int wheelLines, int hpanLines);
    int takeWheelLines(int delta);
    int takeHpanLines(int delta);
    static QVector<int8_t> splitSignedAxis(int value);
    static QString buttonStateString(uint8_t buttons);

    bool isDragging = false;
    StatusEventCallback* statusEventCallback = nullptr;
    int currentMouseButton = 0;  // Bitmask of currently held CH9329 buttons
    int lastX = 0;              // Last known absolute X coordinate
    int lastY = 0;              // Last known absolute Y coordinate
    int pendingWheelDelta = 0;  // Fractional wheel delta carried between events
    int pendingHpanDelta = 0;   // Fractional horizontal pan delta carried between events
    bool mouseExt = false;      // Firmware advertises CAP_MOUSE_EXT
    bool m_lastModeAbsolute = true;
    MouseCommandSender m_commandSender;
    MouseMoverThread* mouseMoverThread = nullptr;

signals:
    void commandReady(const QByteArray &body, bool waitForAck);

public:
    // Get current mouse button state
    int getCurrentMouseButton() const { return currentMouseButton; }
};

#endif // MOUSEMANAGER_H
