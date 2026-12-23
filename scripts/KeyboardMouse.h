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
*    This program incorporates portions of the AutoHotkey source code,       *
*    which is licensed under the GNU General Public License version 2 or     *
*    later. The original AutoHotkey source code can be found at:             *
*    https://github.com/Lexikos/AutoHotkey_L                                 *
*                                                                            *
*                                                                            *
*    The AutoHotkey source code is copyrighted by the AutoHotkey             *
*    development team and contributors.                                      *
*                                                                            *
* ========================================================================== *
*/

#ifndef KEYBOARDMOUSE_H
#define KEYBOARDMOUSE_H
#include <cstdint>
#include <array>
#include <queue>
#include <QByteArray>
#include <QMap>
#include <QString>
#include <QDebug>
#include <QObject>
#include <QMutex>
#include <QMutexLocker>
#include "serial/SerialPortManager.h"
#include "AST.h"

// keyboard data packet
union Coordinate {
    struct {
        uint8_t x[2];
        uint8_t y[2];
    } abs;
    struct {
        uint8_t x;
        uint8_t y;
    } rel;
};

struct keyPacket {
    // data of keys
    uint8_t control = 0x00;
    uint8_t constant = 0x00;
    std::array<uint8_t, 6> keyGeneral;

    // Reorder the member variables
    uint8_t mouseMode = 0x00;
    uint8_t mouseButton = 0x00;
    uint8_t mouseRollWheel = 0x00;
    uint8_t mouseClickCount = 1;
    union Coordinate mouseCoord;

    bool mouseSendOrNot = false;
    bool keyboardSendOrNot = false;
    bool keyboardMouseSendOrNot = false;
    // packet key data
    keyPacket(const std::array<uint8_t, 6>& gen, uint8_t ctrl = 0x00)
        : control(ctrl), keyGeneral(gen) 
        {keyboardSendOrNot = true; mouseSendOrNot = false; keyboardMouseSendOrNot = false; }

    // packet Mouse data (unified for ABS and REL)
    keyPacket(const std::array<uint8_t, 6>& gen, uint8_t ctrl, uint8_t mouseMode, uint8_t mouseButton, uint8_t mouseRollWheel, const Coordinate& coord)
        : control(ctrl), keyGeneral(gen), mouseMode(mouseMode), mouseButton(mouseButton), mouseRollWheel(mouseRollWheel), mouseCoord(coord) 
        {keyboardSendOrNot = false; mouseSendOrNot = false; keyboardMouseSendOrNot = true;}

    keyPacket(uint8_t mouseMode, uint8_t mouseButton, uint8_t mouseRollWheel, const Coordinate& coord)
        : mouseMode(mouseMode), mouseButton(mouseButton), mouseRollWheel(mouseRollWheel), mouseCoord(coord) 
        {keyboardSendOrNot = false; mouseSendOrNot = true; keyboardMouseSendOrNot = false; }
    
    QByteArray KeytoQByteArray() const {
        QByteArray byteArray;
        byteArray.append(control);
        byteArray.append(constant);
        for (const auto& byte : keyGeneral) {
            byteArray.append(byte);
        }
        return byteArray;
    }

    QByteArray MousetoQByteArray() const {
        QByteArray byteArray;
        // byteArray.append(mouseMode);
        byteArray.append(mouseButton);

        if (mouseMode == 0x02) { // ABS
            for (const auto& byte : mouseCoord.abs.x) {
                byteArray.append(byte & 0xFF);
            }
            for (const auto& byte : mouseCoord.abs.y) {
                byteArray.append(byte & 0xFF);
            }
        } else if (mouseMode == 0x01) { // REL
            byteArray.append(mouseCoord.rel.x & 0xFF);
            byteArray.append(mouseCoord.rel.y & 0xFF);
        }

        byteArray.append(mouseRollWheel);
        
        return byteArray;
    }
};

class KeyboardMouse : public QObject
{
    Q_OBJECT

public:
    explicit KeyboardMouse(QObject *parent = nullptr);

    void addKeyPacket(const keyPacket& packet);
    void dataSend();
    void keyboardSend();
    void mouseSend();
    void keyboardMouseSend();
    void updateNumCapsScrollLockState();
    bool getNumLockState_();
    bool getCapsLockState_();
    bool getScrollLockState_();
    void setMouseSpeed(int speed);
    int getMouseSpeed();
    
    // Testing/debugging helpers
    int getKeyDataSize() const { QMutexLocker locker(&queueMutex); return keyData.size(); }


private:
    std::queue<keyPacket> keyData;
    mutable QMutex queueMutex;  // Protects keyData queue from concurrent access
    int mouseSpeed;
    int clickInterval = 50;
    int keyInterval = 40;
    uint8_t calculateChecksum(const QByteArray &data);
};


#endif // KEYBOARDMOUSE_H
