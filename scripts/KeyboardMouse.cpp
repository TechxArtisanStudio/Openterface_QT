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

#include "KeyboardMouse.h"
#include <queue>
#include <QDebug>
#include "target/InputAdapter.h"
#include "KeyboardMousePackets.h"

namespace {
// Legacy script reports carry 8 report bytes: control, reserved, k1..k6.
QByteArray keyboardBodyFromReportBytes(const QByteArray &eight)
{
    if (eight.size() < 8) {
        return CMD_SEND_KB_GENERAL_DATA;
    }
    uint8_t keys[6];
    memcpy(keys, eight.constData() + 2, sizeof(keys));
    return InputAdapter::buildKeyboardBody(static_cast<uint8_t>(eight.at(0)), keys);
}
} // namespace

KeyboardMouse::KeyboardMouse(QObject *parent) : QObject(parent)
{
    // Constructor implementation
}

void KeyboardMouse::addKeyPacket(const keyPacket& packet) {
    QMutexLocker locker(&queueMutex);
    keyData.push(packet);
}

void KeyboardMouse::dataSend(){
    QMutexLocker locker(&queueMutex);
    
    if (keyData.empty()) {
        return;
    }
    
    while(!keyData.empty()){
        const auto& packet = keyData.front();
        
        // Unlock while sending to prevent deadlock with serial operations
        locker.unlock();
        
        if(packet.keyboardSendOrNot) {
            keyboardSend();
        }
        if(packet.mouseSendOrNot) {
            mouseSend();
        }
        if(packet.keyboardMouseSendOrNot) {
            keyboardMouseSend();
        }
        
        // Re-lock and pop
        locker.relock();
        if (!keyData.empty()) {  // Check again before popping
            keyData.pop();
        } else {
            break;
        }
    }
}

void KeyboardMouse::keyboardSend(){
    QMutexLocker locker(&queueMutex);
    
    if (keyData.empty()) {
        return;
    }
    
    QByteArray data;
    QByteArray release = CMD_SEND_KB_GENERAL_DATA;

    QByteArray tmpKeyData = keyData.front().KeytoQByteArray();
    data = keyboardBodyFromReportBytes(tmpKeyData);
    
    locker.unlock();  // Unlock before serial operations
    
    emit SerialPortManager::getInstance().sendCommandAsync(data, false);
    QThread::msleep(clickInterval);
    emit SerialPortManager::getInstance().sendCommandAsync(release, false);
    QThread::msleep(clickInterval);
}

uint8_t KeyboardMouse::calculateChecksum(const QByteArray &data){
    quint32 sum = 0;
    for (auto byte : data) {
        sum += static_cast<unsigned char>(byte);
    }
    return sum % 256;
}

void KeyboardMouse::mouseSend(){
    QMutexLocker locker(&queueMutex);
    
    if (keyData.empty()) {
        return;
    }
    
    QByteArray data;
    QByteArray release;
    uint8_t clickCount = keyData.front().mouseClickCount;
    
    QString modeStr = (keyData.front().mouseMode == 0x02) ? "Absolute" : "Relative";
    
    // Bodies come from the shared builder; checksum is added once by the
    // coordinator.
    const keyPacket &pkt = keyData.front();
    if (pkt.mouseMode == 0x02) {
        data = km_packets::mouseAbsBody(pkt.mouseButton, pkt.mouseCoord.abs.x,
                                        pkt.mouseCoord.abs.y, pkt.mouseRollWheel);
        release = km_packets::mouseAbsBody(0x00, pkt.mouseCoord.abs.x,
                                           pkt.mouseCoord.abs.y, pkt.mouseRollWheel);
    } else {
        data = km_packets::mouseRelBody(pkt.mouseButton, pkt.mouseCoord.rel.x,
                                        pkt.mouseCoord.rel.y, pkt.mouseRollWheel);
        release = km_packets::mouseRelBody(0x00, pkt.mouseCoord.rel.x,
                                           pkt.mouseCoord.rel.y, pkt.mouseRollWheel);
    }
    
    locker.unlock();  // Unlock before serial operations
    
    for (int i = 0; i<clickCount; i++){
        emit SerialPortManager::getInstance().sendCommandAsync(data, false);
        QThread::msleep(clickInterval);
        emit SerialPortManager::getInstance().sendCommandAsync(release, false);
        QThread::msleep(clickInterval);
    }
}

void KeyboardMouse::keyboardMouseSend(){
    QMutexLocker locker(&queueMutex);
    
    if (keyData.empty()) {
        return;
    }
    
    QByteArray mouseData;
    QByteArray mouseRelease;
    QByteArray keyboardData;
    QByteArray keyboardRelease = CMD_SEND_KB_GENERAL_DATA;

    // Prepare keyboard data
    QByteArray tmpKeyData = keyData.front().KeytoQByteArray();
    keyboardData = keyboardBodyFromReportBytes(tmpKeyData);

    // Prepare mouse data
    {
        const keyPacket &pkt = keyData.front();
        if (pkt.mouseMode == 0x02) {
            mouseData = km_packets::mouseAbsBody(pkt.mouseButton, pkt.mouseCoord.abs.x,
                                                 pkt.mouseCoord.abs.y, pkt.mouseRollWheel);
            mouseRelease = km_packets::mouseAbsBody(0x00, pkt.mouseCoord.abs.x,
                                                    pkt.mouseCoord.abs.y, pkt.mouseRollWheel);
        } else {
            mouseData = km_packets::mouseRelBody(pkt.mouseButton, pkt.mouseCoord.rel.x,
                                                 pkt.mouseCoord.rel.y, pkt.mouseRollWheel);
            mouseRelease = km_packets::mouseRelBody(0x00, pkt.mouseCoord.rel.x,
                                                    pkt.mouseCoord.rel.y, pkt.mouseRollWheel);
        }
    }
    
    locker.unlock();  // Unlock before serial operations

    // Send press data for both devices
    emit SerialPortManager::getInstance().sendCommandAsync(keyboardData, false);
    emit SerialPortManager::getInstance().sendCommandAsync(mouseData, false);

    // Send release data for both devices
    emit SerialPortManager::getInstance().sendCommandAsync(mouseRelease, false);
    QThread::msleep(keyInterval);
    emit SerialPortManager::getInstance().sendCommandAsync(keyboardRelease, false);
}

void KeyboardMouse::setMouseSpeed(int speed){
    mouseSpeed = speed;
}

int KeyboardMouse::getMouseSpeed(){
    return mouseSpeed;
}

void KeyboardMouse::updateNumCapsScrollLockState(){
    emit SerialPortManager::getInstance().sendCommandAsync(CMD_GET_INFO, false);
}

bool KeyboardMouse::getNumLockState_(){
    return SerialPortManager::getInstance().getNumLockState();
}

bool KeyboardMouse::getCapsLockState_(){
    return SerialPortManager::getInstance().getCapsLockState();
}

bool KeyboardMouse::getScrollLockState_(){
    return SerialPortManager::getInstance().getScrollLockState();
}
