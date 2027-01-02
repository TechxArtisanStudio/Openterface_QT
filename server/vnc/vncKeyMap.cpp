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

#include "vncKeyMap.h"

#include <Qt>
#include <cstring>

namespace VncKeyMap {

// X11 keysyms used below
namespace {
constexpr quint32 XK_BackSpace   = 0xFF08;
constexpr quint32 XK_Tab         = 0xFF09;
constexpr quint32 XK_Linefeed    = 0xFF0A;
constexpr quint32 XK_Return      = 0xFF0D;
constexpr quint32 XK_Pause       = 0xFF13;
constexpr quint32 XK_Scroll_Lock = 0xFF14;
constexpr quint32 XK_Escape      = 0xFF1B;
constexpr quint32 XK_Home        = 0xFF50;
constexpr quint32 XK_Left        = 0xFF51;
constexpr quint32 XK_Up          = 0xFF52;
constexpr quint32 XK_Right       = 0xFF53;
constexpr quint32 XK_Down        = 0xFF54;
constexpr quint32 XK_Page_Up     = 0xFF55;
constexpr quint32 XK_Page_Down   = 0xFF56;
constexpr quint32 XK_End         = 0xFF57;
constexpr quint32 XK_Print       = 0xFF61;
constexpr quint32 XK_Insert      = 0xFF63;
constexpr quint32 XK_Menu        = 0xFF67;
constexpr quint32 XK_Help        = 0xFF6A;
constexpr quint32 XK_Num_Lock    = 0xFF7F;
constexpr quint32 XK_KP_Space    = 0xFF80;
constexpr quint32 XK_KP_Enter    = 0xFF8D;
constexpr quint32 XK_KP_Multiply = 0xFFAA;
constexpr quint32 XK_KP_Add      = 0xFFAB;
constexpr quint32 XK_KP_Subtract = 0xFFAD;
constexpr quint32 XK_KP_Decimal  = 0xFFAE;
constexpr quint32 XK_KP_Divide   = 0xFFAF;
constexpr quint32 XK_KP_0        = 0xFFB0;
constexpr quint32 XK_KP_9        = 0xFFB9;
constexpr quint32 XK_F1          = 0xFFBE;
constexpr quint32 XK_F24         = 0xFFD5;
constexpr quint32 XK_Shift_L     = 0xFFE1;
constexpr quint32 XK_Shift_R     = 0xFFE2;
constexpr quint32 XK_Control_L   = 0xFFE3;
constexpr quint32 XK_Control_R   = 0xFFE4;
constexpr quint32 XK_Caps_Lock   = 0xFFE5;
constexpr quint32 XK_Shift_Lock  = 0xFFE6;
constexpr quint32 XK_Meta_L      = 0xFFE7;
constexpr quint32 XK_Meta_R      = 0xFFE8;
constexpr quint32 XK_Alt_L       = 0xFFE9;
constexpr quint32 XK_Alt_R       = 0xFFEA;
constexpr quint32 XK_Super_L     = 0xFFEB;
constexpr quint32 XK_Super_R     = 0xFFEC;
constexpr quint32 XK_Hyper_L     = 0xFFED;
constexpr quint32 XK_Hyper_R     = 0xFFEE;
constexpr quint32 XK_Delete      = 0xFFFF;
constexpr quint32 XK_ISO_Left_Tab = 0xFE20;

// Printable ASCII characters that require Shift on a US layout.
const char kShiftChars[] = "!@#$%^&*()_+{}|:\"<>?~";
} // namespace

bool isModifierKeysym(quint32 keysym)
{
    switch (keysym) {
    case XK_Shift_L:
    case XK_Shift_R:
    case XK_Control_L:
    case XK_Control_R:
    case XK_Meta_L:
    case XK_Meta_R:
    case XK_Alt_L:
    case XK_Alt_R:
    case XK_Super_L:
    case XK_Super_R:
    case XK_Hyper_L:
    case XK_Hyper_R:
        return true;
    default:
        return false;
    }
}

MappedKey mapKeysym(quint32 keysym)
{
    MappedKey m;

    // ---- Modifier keys ----------------------------------------------------
    switch (keysym) {
    case XK_Shift_L:
    case XK_Shift_R:
    case XK_Shift_Lock:
        m.keyCode = Qt::Key_Shift;
        m.isModifier = true;
        return m;
    case XK_Control_L:
    case XK_Control_R:
        m.keyCode = Qt::Key_Control;
        m.isModifier = true;
        return m;
    case XK_Alt_L:
    case XK_Alt_R:
        m.keyCode = Qt::Key_Alt;
        m.isModifier = true;
        return m;
    case XK_Meta_L:
    case XK_Meta_R:
    case XK_Super_L:
    case XK_Super_R:
    case XK_Hyper_L:
    case XK_Hyper_R:
        m.keyCode = Qt::Key_Meta;
        m.isModifier = true;
        return m;
    default:
        break;
    }

    // ---- Printable ASCII (mirrors SharedToolExecutor::typeText) ------------
    if (keysym >= 0x20 && keysym <= 0x7E) {
        const char c = static_cast<char>(keysym);
        if (c >= 'a' && c <= 'z') {
            m.keyCode = Qt::Key_A + (c - 'a');
        } else if (c >= 'A' && c <= 'Z') {
            m.keyCode = Qt::Key_A + (c - 'A');
            m.modifiers = Qt::ShiftModifier;
        } else if (c != ' ' && std::strchr(kShiftChars, c) != nullptr) {
            m.keyCode = static_cast<int>(keysym);
            m.modifiers = Qt::ShiftModifier;
        } else {
            m.keyCode = static_cast<int>(keysym);
        }
        return m;
    }

    // ---- Latin-1 printable range (0xA0..0xFF) ------------------------------
    if (keysym >= 0xA0 && keysym <= 0xFF) {
        m.keyCode = static_cast<int>(keysym);
        return m;
    }

    // ---- Special keys -----------------------------------------------------
    if (keysym >= XK_F1 && keysym <= XK_F24) {
        m.keyCode = Qt::Key_F1 + static_cast<int>(keysym - XK_F1);
        return m;
    }
    if (keysym >= XK_KP_0 && keysym <= XK_KP_9) {
        m.keyCode = Qt::Key_0 + static_cast<int>(keysym - XK_KP_0);
        m.modifiers = Qt::KeypadModifier;
        return m;
    }

    switch (keysym) {
    case XK_BackSpace:    m.keyCode = Qt::Key_Backspace; break;
    case XK_Tab:          m.keyCode = Qt::Key_Tab; break;
    case XK_ISO_Left_Tab: m.keyCode = Qt::Key_Backtab; m.modifiers = Qt::ShiftModifier; break;
    case XK_Linefeed:
    case XK_Return:       m.keyCode = Qt::Key_Return; break;
    case XK_Pause:        m.keyCode = Qt::Key_Pause; break;
    case XK_Scroll_Lock:  m.keyCode = Qt::Key_ScrollLock; break;
    case XK_Escape:       m.keyCode = Qt::Key_Escape; break;
    case XK_Home:         m.keyCode = Qt::Key_Home; break;
    case XK_Left:         m.keyCode = Qt::Key_Left; break;
    case XK_Up:           m.keyCode = Qt::Key_Up; break;
    case XK_Right:        m.keyCode = Qt::Key_Right; break;
    case XK_Down:         m.keyCode = Qt::Key_Down; break;
    case XK_Page_Up:      m.keyCode = Qt::Key_PageUp; break;
    case XK_Page_Down:    m.keyCode = Qt::Key_PageDown; break;
    case XK_End:          m.keyCode = Qt::Key_End; break;
    case XK_Print:        m.keyCode = Qt::Key_Print; break;
    case XK_Insert:       m.keyCode = Qt::Key_Insert; break;
    case XK_Menu:         m.keyCode = Qt::Key_Menu; break;
    case XK_Help:         m.keyCode = Qt::Key_Help; break;
    case XK_Num_Lock:     m.keyCode = Qt::Key_NumLock; break;
    case XK_Caps_Lock:    m.keyCode = Qt::Key_CapsLock; break;
    case XK_Delete:       m.keyCode = Qt::Key_Delete; break;
    case XK_KP_Space:     m.keyCode = Qt::Key_Space; break;
    case XK_KP_Enter:     m.keyCode = Qt::Key_Enter; break;
    case XK_KP_Multiply:  m.keyCode = Qt::Key_Asterisk; break;
    case XK_KP_Add:       m.keyCode = Qt::Key_Plus; break;
    case XK_KP_Subtract:  m.keyCode = Qt::Key_Minus; break;
    case XK_KP_Decimal:   m.keyCode = Qt::Key_Period; break;
    case XK_KP_Divide:    m.keyCode = Qt::Key_Slash; break;
    default:              break;
    }
    return m;
}

} // namespace VncKeyMap
