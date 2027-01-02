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

#ifndef VNC_KEY_MAP_H
#define VNC_KEY_MAP_H

#include <QtGlobal>

/**
 * Maps RFB / X11 keysyms (sent by VNC clients in KeyEvent messages) to the
 * (Qt key code, Qt modifiers) pair expected by KeyboardManager.
 *
 * The original keysym is also forwarded as the nativeVirtualKey argument of
 * KeyboardManager::handleKeyboardAction(), whose X11-keysym fallback already
 * knows the modifier keysyms (Shift_L .. Hyper_R) and the common special keys.
 */
namespace VncKeyMap {

struct MappedKey {
    int  keyCode   = 0;
    int  modifiers = 0;      // Qt::KeyboardModifiers bitmask
    bool isModifier = false; // true for Shift/Ctrl/Alt/Meta keysyms
};

/// True for Shift_L/R, Control_L/R, Alt_L/R, Meta_L/R, Super_L/R, Hyper_L/R.
bool isModifierKeysym(quint32 keysym);

/// Translate an X11 keysym into a Qt key code + modifiers.
MappedKey mapKeysym(quint32 keysym);

} // namespace VncKeyMap

#endif // VNC_KEY_MAP_H
