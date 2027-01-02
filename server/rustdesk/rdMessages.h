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

#ifndef RD_MESSAGES_H
#define RD_MESSAGES_H

#include <QByteArray>
#include <QList>
#include <QString>

// Typed encoders/decoders for the RustDesk direct-IP protobuf subset.
// Field numbers match rustdesk/libs/base/protos/message.proto.

namespace rd {
namespace msg {

// Message.oneof union field numbers
constexpr int U_SIGNED_ID = 3;
constexpr int U_PUBLIC_KEY = 4;
constexpr int U_TEST_DELAY = 5;
constexpr int U_VIDEO_FRAME = 6;
constexpr int U_LOGIN_REQUEST = 7;
constexpr int U_LOGIN_RESPONSE = 8;
constexpr int U_HASH = 9;
constexpr int U_MOUSE_EVENT = 10;
constexpr int U_KEY_EVENT = 15;
constexpr int U_MISC = 19;
constexpr int U_MESSAGE_BOX = 21;
constexpr int U_PEER_INFO = 25;

// MouseEvent mask layout (src/server/input_service.rs)
constexpr int MOUSE_TYPE_MASK = 0x7;
constexpr int MOUSE_TYPE_MOVE = 0;
constexpr int MOUSE_TYPE_DOWN = 1;
constexpr int MOUSE_TYPE_UP = 2;
constexpr int MOUSE_TYPE_WHEEL = 3;
constexpr int MOUSE_TYPE_TRACKPAD = 4;
constexpr int MOUSE_TYPE_MOVE_RELATIVE = 5;

constexpr int BUTTON_LEFT = 0x01;    // mask >> 3
constexpr int BUTTON_RIGHT = 0x02;
constexpr int BUTTON_WHEEL = 0x04;
constexpr int BUTTON_BACK = 0x08;
constexpr int BUTTON_FORWARD = 0x10;

// KeyEvent union field numbers
constexpr int KEY_CONTROL = 3;
constexpr int KEY_CHR = 4;
constexpr int KEY_UNICODE = 5;
constexpr int KEY_SEQ = 6;
constexpr int KEY_WIN2WIN_HOTKEY = 7;

// ControlKey enum (subset)
constexpr int CK_SHIFT = 29;
constexpr int CK_CONTROL = 4;
constexpr int CK_ALT = 1;
constexpr int CK_META = 23;
constexpr int CK_RSHIFT = 73;
constexpr int CK_RCONTROL = 74;
constexpr int CK_RALT = 75;

struct Incoming {
    int type = 0; // Message union field number, 0 if unknown
    QByteArray raw;

    // Hash
    QString salt;
    QString challenge;

    // LoginRequest
    QString username;
    QByteArray password;
    QString myName;
    QString myPlatform;
    QString version;
    bool vp8DecodingSupported = true;
    bool hasSupportedDecoding = false;
    bool h264DecodingSupported = false;
    bool h265DecodingSupported = false;
    int codecPreference = 0;
    bool hasImageQuality = false;
    int imageQuality = 0;

    // MouseEvent
    int mouseMask = 0;
    int mouseX = 0;
    int mouseY = 0;
    QList<int> modifiers;

    // KeyEvent
    bool keyDown = false;
    bool keyPress = false;
    int keyUnionType = 0;
    uint64_t keyValue = 0;
    QString keyText;
    int keyMode = 0;

    // TestDelay
    uint64_t testDelayTime = 0;
    bool testDelayFromClient = false;
    uint64_t testDelayLast = 0;
    uint64_t testDelayTargetBitrate = 0;

    // Misc
    int miscUnionType = 0;
    bool miscRefreshVideo = false;
    QString miscCloseReason;
};

bool parse(const QByteArray& data, Incoming* out);

QByteArray encodeHash(const QString& salt, const QString& challenge);
QByteArray encodeLoginError(const QString& error);
QByteArray encodeMessageBox(const QString& msgtype, const QString& title, const QString& text);
QByteArray encodeLoginSuccess(int width, int height, const QString& hostname,
                              bool supportVp8, bool supportH264, bool supportH265);
QByteArray encodeVideoFrame(int codec, const QByteArray& data, bool key, uint64_t ptsMs);
QByteArray encodeTestDelay(uint64_t time, bool fromClient, uint64_t lastDelay, uint64_t targetBitrate);
QByteArray encodeSignedIdMessage(const QString& id, const QByteArray& boxPk, const QByteArray& signSeed);
QByteArray encodePublicKeyMessage(const QByteArray& asymmetricValue, const QByteArray& symmetricValue);

} // namespace msg
} // namespace rd

#endif // RD_MESSAGES_H
