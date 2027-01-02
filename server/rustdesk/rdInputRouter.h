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

#ifndef RD_INPUT_ROUTER_H
#define RD_INPUT_ROUTER_H

#include <QtGlobal>

namespace rd {

namespace msg { struct Incoming; }

// Translates RustDesk MouseEvent / KeyEvent protobuf messages into target HID
// actions through HostManager (absolute mouse) and KeyboardManager (keyboard).
//
// Keyboard events are converted to X11 keysyms and fed through the same
// VncKeyMap::mapKeysym -> HostManager::handleKeyboardAction(keyCode, modifiers,
// down, keysym) path used by the VNC and WebRTC servers, so left/right modifier
// handling and layout mapping stay identical across all remote-control servers.
//
// The class is not thread-safe: the server calls it on the Qt main thread.
class InputRouter {
public:
    InputRouter();
    ~InputRouter();

    void setFramebufferSize(int width, int height);
    void reset();

    void onMouseEvent(const msg::Incoming& m);
    void onKeyEvent(const msg::Incoming& m);

private:
    void sendMouse(int hidX, int hidY, int deviceMask, int wheel);
    void sendKey(quint32 keysym, bool down, int rdModifierBits);

    int m_frameWidth = 1920;
    int m_frameHeight = 1080;
    float m_cursorX = 2048.0f;
    float m_cursorY = 2048.0f;
    int m_modifierBits = 0;
};

} // namespace rd

#endif // RD_INPUT_ROUTER_H
