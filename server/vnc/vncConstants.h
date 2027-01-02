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

#ifndef VNC_CONSTANTS_H
#define VNC_CONSTANTS_H

#include <QtGlobal>

/**
 * Shared constants for the built-in RFB (VNC) server.
 *
 * The implementation follows RFB 3.8 (with 3.3/3.7 handshake fallback) and
 * mirrors the feature set of the Openterface Android VNC server: the KVM
 * capture stream is re-exported to VNC clients and pointer/keyboard input
 * from those clients is injected into the target through the normal HID path.
 */
namespace Vnc {

constexpr quint16 kDefaultPort       = 5900;
constexpr int     kDefaultFps        = 20;
constexpr int     kMinFps            = 1;
constexpr int     kMaxFps            = 60;
constexpr int     kMaxClients        = 8;
constexpr int     kTileSize          = 32;   // dirty-tracking tile (pixels)
constexpr int     kZrleTileWidth     = 64;
constexpr int     kZrleTileHeight    = 64;
constexpr int     kMaxBacklogBytes   = 4 * 1024 * 1024; // per-client socket backlog cap

// RFB security types
enum SecurityType : quint8 {
    SecurityInvalid = 0,
    SecurityNone    = 1,
    SecurityVncAuth = 2,
};

// RFB client-to-server message types
enum ClientMsg : quint8 {
    MsgSetPixelFormat           = 0,
    MsgSetEncodings             = 2,
    MsgFramebufferUpdateRequest = 3,
    MsgKeyEvent                 = 4,
    MsgPointerEvent             = 5,
    MsgClientCutText            = 6,
};

// RFB server-to-client message types
enum ServerMsg : quint8 {
    SrvFramebufferUpdate = 0,
    SrvSetColourMapEntries = 1,
    SrvBell = 2,
    SrvServerCutText = 3,
};

// RFB encodings (negative values are pseudo-encodings and are ignored)
enum Encoding : qint32 {
    EncRaw     = 0,
    EncCopyRect = 1,
    EncRRE     = 2,
    EncHextile = 5,
    EncZlib    = 6,
    EncTight   = 7,
    EncZRLE    = 16,
};

} // namespace Vnc

#endif // VNC_CONSTANTS_H
