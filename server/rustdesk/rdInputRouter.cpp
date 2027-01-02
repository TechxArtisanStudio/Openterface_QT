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

#include "rdInputRouter.h"
#include "rdMessages.h"

#include "server/vnc/vncKeyMap.h"
#include "host/HostManager.h"
#include "server/client/remoteclientmanager.h"
#include "target/MouseManager.h"

#include <QDebug>
#include <QLoggingCategory>
#include <QString>
#include <QtMath>
#include <cstring>

Q_LOGGING_CATEGORY(lcRdInput, "opf.server.rustdesk.input")

namespace rd {

namespace {

// ---- X11 keysyms used for the RustDesk key names --------------------------
constexpr quint32 XK_BackSpace  = 0xFF08;
constexpr quint32 XK_Tab        = 0xFF09;
constexpr quint32 XK_Return     = 0xFF0D;
constexpr quint32 XK_Escape     = 0xFF1B;
constexpr quint32 XK_Home       = 0xFF50;
constexpr quint32 XK_Left       = 0xFF51;
constexpr quint32 XK_Up         = 0xFF52;
constexpr quint32 XK_Right      = 0xFF53;
constexpr quint32 XK_Down       = 0xFF54;
constexpr quint32 XK_Page_Up    = 0xFF55;
constexpr quint32 XK_Page_Down  = 0xFF56;
constexpr quint32 XK_End        = 0xFF57;
constexpr quint32 XK_Print      = 0xFF61;
constexpr quint32 XK_Insert     = 0xFF63;
constexpr quint32 XK_Num_Lock   = 0xFF7F;
constexpr quint32 XK_KP_Enter   = 0xFF8D;
constexpr quint32 XK_KP_Multiply = 0xFFAA;
constexpr quint32 XK_KP_Add     = 0xFFAB;
constexpr quint32 XK_KP_Subtract = 0xFFAD;
constexpr quint32 XK_KP_Decimal = 0xFFAE;
constexpr quint32 XK_KP_Divide  = 0xFFAF;
constexpr quint32 XK_KP_0      = 0xFFB0;
constexpr quint32 XK_F1         = 0xFFBE;
constexpr quint32 XK_Scroll_Lock = 0xFF14;
constexpr quint32 XK_Shift_L    = 0xFFE1;
constexpr quint32 XK_Shift_R    = 0xFFE2;
constexpr quint32 XK_Control_L  = 0xFFE3;
constexpr quint32 XK_Control_R  = 0xFFE4;
constexpr quint32 XK_Caps_Lock  = 0xFFE5;
constexpr quint32 XK_Alt_L      = 0xFFE9;
constexpr quint32 XK_Alt_R      = 0xFFEA;
constexpr quint32 XK_Super_L    = 0xFFEB;
constexpr quint32 XK_Delete     = 0xFFFF;

struct NameKeysym {
    const char* name;
    quint32 keysym;
};

const NameKeysym kNames[] = {
    {"Esc", XK_Escape},
    {"BACK", XK_BackSpace},
    {"TAB", XK_Tab},
    {"ENTER", XK_Return},
    {"MINUS", 0x2D},
    {"EQUALS", 0x3D},
    {"LEFT_BRACKET", 0x5B},
    {"RIGHT_BRACKET", 0x5D},
    {"SEMICOLON", 0x3B},
    {"APOSTROPHE", 0x27},
    {"GRAVE", 0x60},
    {"BACKSLASH", 0x5C},
    {"COMMA", 0x2C},
    {"PERIOD", 0x2E},
    {"SLASH", 0x2F},
    {"SPACE", 0x20},
    {"CAPS_LOCK", XK_Caps_Lock},
    {"NUM_LOCK", XK_Num_Lock},
    {"SCROLL_LOCK", XK_Scroll_Lock},
    {"SHIFT_LEFT", XK_Shift_L},
    {"SHIFT_RIGHT", XK_Shift_R},
    {"CTRL_LEFT", XK_Control_L},
    {"CTRL_RIGHT", XK_Control_R},
    {"ALT_LEFT", XK_Alt_L},
    {"ALT_RIGHT", XK_Alt_R},
    {"Win", XK_Super_L},
    {"DPAD_UP", XK_Up},
    {"DPAD_DOWN", XK_Down},
    {"DPAD_LEFT", XK_Left},
    {"DPAD_RIGHT", XK_Right},
    {"Home", XK_Home},
    {"MOVE_END", XK_End},
    {"PAGE_UP", XK_Page_Up},
    {"PAGE_DOWN", XK_Page_Down},
    {"Ins", XK_Insert},
    {"Delete", XK_Delete},
    {"PrtSc", XK_Print},
    {"NUMPAD_ENTER", XK_KP_Enter},
    {"NUMPAD_DIVIDE", XK_KP_Divide},
    {"NUMPAD_MULTIPLY", XK_KP_Multiply},
    {"NUMPAD_SUBTRACT", XK_KP_Subtract},
    {"NUMPAD_ADD", XK_KP_Add},
    {"NUMPAD_DECIMAL", XK_KP_Decimal},
    {"NUMPAD_0", XK_KP_0 + 0},
    {"NUMPAD_1", XK_KP_0 + 1},
    {"NUMPAD_2", XK_KP_0 + 2},
    {"NUMPAD_3", XK_KP_0 + 3},
    {"NUMPAD_4", XK_KP_0 + 4},
    {"NUMPAD_5", XK_KP_0 + 5},
    {"NUMPAD_6", XK_KP_0 + 6},
    {"NUMPAD_7", XK_KP_0 + 7},
    {"NUMPAD_8", XK_KP_0 + 8},
    {"NUMPAD_9", XK_KP_0 + 9},
};

// Windows set-1 scancodes -> RustDesk key names (same table as the Android
// RdInputRouter; the server reports platform "Windows" so clients send these).
const char* const kScancodes[256] = {
    nullptr, "Esc", "1", "2", "3", "4", "5", "6", "7", "8", "9", "0", "MINUS", "EQUALS", "BACK", "TAB",
    "q", "w", "e", "r", "t", "y", "u", "i", "o", "p", "LEFT_BRACKET", "RIGHT_BRACKET", "ENTER", "CTRL_LEFT",
    "a", "s", "d", "f", "g", "h", "j", "k", "l", "SEMICOLON", "APOSTROPHE", "GRAVE", "SHIFT_LEFT", "BACKSLASH",
    "z", "x", "c", "v", "b", "n", "m", "COMMA", "PERIOD", "SLASH", "SHIFT_RIGHT",
    "NUMPAD_MULTIPLY", "ALT_LEFT", "SPACE", "CAPS_LOCK",
    "F1", "F2", "F3", "F4", "F5", "F6", "F7", "F8", "F9", "F10", "NUM_LOCK", "SCROLL_LOCK",
    "NUMPAD_7", "NUMPAD_8", "NUMPAD_9", "NUMPAD_SUBTRACT",
    "NUMPAD_4", "NUMPAD_5", "NUMPAD_6", "NUMPAD_ADD",
    "NUMPAD_1", "NUMPAD_2", "NUMPAD_3", "NUMPAD_0", "NUMPAD_DECIMAL",
    nullptr, nullptr, nullptr, "F11", "F12"
};

quint32 nameToKeysym(const char* name)
{
    if (!name || !*name) return 0;
    if (name[1] == '\0') {
        const unsigned char c = static_cast<unsigned char>(name[0]);
        if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')) return c;
        return 0;
    }
    if (name[0] == 'F' && name[1] >= '0' && name[1] <= '9') {
        bool ok = false;
        const int num = QString::fromLatin1(name + 1).toInt(&ok);
        if (ok && num >= 1 && num <= 24) return XK_F1 + static_cast<quint32>(num - 1);
    }
    for (const NameKeysym& e : kNames) {
        if (std::strcmp(name, e.name) == 0) return e.keysym;
    }
    return 0;
}

quint32 scancodeToKeysym(int code)
{
    if (code > 0xFF) {
        const int ext = code >> 8;
        const int low = code & 0xFF;
        if (ext == 0xE0) {
            const char* n = nullptr;
            switch (low) {
            case 0x1C: n = "NUMPAD_ENTER"; break;
            case 0x1D: n = "CTRL_RIGHT"; break;
            case 0x20: n = "ALT_RIGHT"; break;
            case 0x35: n = "NUMPAD_DIVIDE"; break;
            case 0x37: n = "PrtSc"; break;
            case 0x38: n = "Win"; break;
            case 0x47: n = "Home"; break;
            case 0x48: n = "DPAD_UP"; break;
            case 0x49: n = "PAGE_UP"; break;
            case 0x4B: n = "DPAD_LEFT"; break;
            case 0x4D: n = "DPAD_RIGHT"; break;
            case 0x4F: n = "MOVE_END"; break;
            case 0x50: n = "DPAD_DOWN"; break;
            case 0x51: n = "PAGE_DOWN"; break;
            case 0x52: n = "Ins"; break;
            case 0x53: n = "Delete"; break;
            default: return 0;
            }
            return nameToKeysym(n);
        }
        return 0;
    }
    if (code < 0 || code >= 256) return 0;
    return nameToKeysym(kScancodes[code]);
}

// RustDesk ControlKey -> key name (RdInputRouter.controlKeyToKeyName).
const char* controlKeyToName(int ck)
{
    switch (ck) {
    case msg::CK_SHIFT: return "SHIFT_LEFT";
    case msg::CK_RSHIFT: return "SHIFT_RIGHT";
    case msg::CK_CONTROL: return "CTRL_LEFT";
    case msg::CK_RCONTROL: return "CTRL_RIGHT";
    case msg::CK_ALT: return "ALT_LEFT";
    case msg::CK_RALT: return "ALT_RIGHT";
    case msg::CK_META: return "Win";
    case 2: return "BACK";
    case 3: return "CAPS_LOCK";
    case 5: return "Delete";
    case 6: return "DPAD_DOWN";
    case 7: return "MOVE_END";
    case 8: return "Esc";
    case 9: return "F1";
    case 10: return "F10";
    case 11: return "F11";
    case 12: return "F12";
    case 13: return "F2";
    case 14: return "F3";
    case 15: return "F4";
    case 16: return "F5";
    case 17: return "F6";
    case 18: return "F7";
    case 19: return "F8";
    case 20: return "F9";
    case 21: return "Home";
    case 22: return "DPAD_LEFT";
    case 25: return "PAGE_DOWN";
    case 26: return "PAGE_UP";
    case 27: return "ENTER";
    case 28: return "DPAD_RIGHT";
    case 30: return "SPACE";
    case 31: return "TAB";
    case 32: return "DPAD_UP";
    default: return nullptr;
    }
}

// CH9329-style modifier bitfield used by RustDesk (controlKeyToModBit).
int controlKeyToModBit(int ck)
{
    switch (ck) {
    case msg::CK_CONTROL: return 0x01;
    case msg::CK_SHIFT: return 0x02;
    case msg::CK_ALT: return 0x04;
    case msg::CK_META: return 0x08;
    case msg::CK_RCONTROL: return 0x10;
    case msg::CK_RSHIFT: return 0x20;
    case msg::CK_RALT: return 0x40;
    default: return 0;
    }
}

int qtModsFromRdBits(int bits)
{
    int mods = 0;
    if (bits & 0x11) mods |= Qt::ControlModifier;
    if (bits & 0x22) mods |= Qt::ShiftModifier;
    if (bits & 0x44) mods |= Qt::AltModifier;
    if (bits & 0x08) mods |= Qt::MetaModifier;
    return mods;
}

int rdBitForKeysym(quint32 keysym)
{
    switch (keysym) {
    case XK_Control_L: return 0x01;
    case XK_Shift_L:   return 0x02;
    case XK_Alt_L:     return 0x04;
    case XK_Super_L:   return 0x08;
    case XK_Control_R: return 0x10;
    case XK_Shift_R:   return 0x20;
    case XK_Alt_R:     return 0x40;
    default:           return 0;
    }
}

} // namespace

InputRouter::InputRouter() = default;
InputRouter::~InputRouter() = default;

void InputRouter::setFramebufferSize(int width, int height)
{
    if (width > 0 && height > 0) {
        m_frameWidth = width;
        m_frameHeight = height;
    }
}

void InputRouter::reset()
{
    m_modifierBits = 0;
    m_cursorX = 2048.0f;
    m_cursorY = 2048.0f;
}

void InputRouter::sendMouse(int hidX, int hidY, int deviceMask, int wheel)
{
    RemoteClientForwardBypass bypass;
    HostManager::getInstance().getMouseManager().handleAbsoluteMouseAction(
        qBound(0, hidX, 4095), qBound(0, hidY, 4095), deviceMask, wheel);
}

void InputRouter::sendKey(quint32 keysym, bool down, int rdModifierBits)
{
    if (keysym == 0) return;
    const VncKeyMap::MappedKey mk = VncKeyMap::mapKeysym(keysym);
    if (mk.keyCode == 0) {
        qCDebug(lcRdInput) << "unmapped keysym" << Qt::hex << keysym;
        return;
    }

    const bool isModifier = VncKeyMap::isModifierKeysym(keysym);
    int bits = rdModifierBits;
    if (isModifier) {
        // A modifier key event carries the state *after* this key; do not fold
        // the key's own bit into the modifiers argument (KeyboardManager tracks
        // left/right modifier state from the keysym itself).
        bits &= ~rdBitForKeysym(keysym);
    }
    const int mods = mk.modifiers | qtModsFromRdBits(bits);
    RemoteClientForwardBypass bypass;
    HostManager::getInstance().handleKeyboardAction(mk.keyCode, mods, down, keysym);
}

void InputRouter::onMouseEvent(const msg::Incoming& m)
{
    const int type = m.mouseMask & msg::MOUSE_TYPE_MASK;
    const int buttons = (m.mouseMask >> 3) & 0xFF;
    // CH9329 absolute mouse device mask: 0x01 left, 0x02 right, 0x04 middle,
    // which coincides with the low bits of the RustDesk button mask.
    const int deviceMask = buttons & 0x07;

    float hx = m.mouseX / static_cast<float>(m_frameWidth) * 4095.0f;
    float hy = m.mouseY / static_cast<float>(m_frameHeight) * 4095.0f;
    hx = qBound(0.0f, hx, 4095.0f);
    hy = qBound(0.0f, hy, 4095.0f);

    switch (type) {
    case msg::MOUSE_TYPE_MOVE:
        m_cursorX = hx;
        m_cursorY = hy;
        sendMouse(qRound(hx), qRound(hy), deviceMask, 0);
        break;
    case msg::MOUSE_TYPE_DOWN:
        m_cursorX = hx;
        m_cursorY = hy;
        sendMouse(qRound(hx), qRound(hy), deviceMask, 0);
        break;
    case msg::MOUSE_TYPE_UP:
        m_cursorX = hx;
        m_cursorY = hy;
        sendMouse(qRound(hx), qRound(hy), deviceMask, 0);
        break;
    case msg::MOUSE_TYPE_WHEEL:
    case msg::MOUSE_TYPE_TRACKPAD: {
        // RustDesk sends positive mouse_y for wheel-down; HID wheel delta is
        // inverted (same convention as the Android RdInputRouter).
        int steps = -(m.mouseY / 40);
        if (steps == 0 && m.mouseY != 0) steps = m.mouseY > 0 ? -1 : 1;
        steps = qBound(-3, steps, 3);
        // MouseManager::mapScrollWheel(50) == 1 wheel notch.
        sendMouse(qRound(m_cursorX), qRound(m_cursorY), deviceMask, steps * 50);
        break;
    }
    case msg::MOUSE_TYPE_MOVE_RELATIVE:
        m_cursorX = qBound(0.0f, m_cursorX + static_cast<float>(m.mouseX), 4095.0f);
        m_cursorY = qBound(0.0f, m_cursorY + static_cast<float>(m.mouseY), 4095.0f);
        sendMouse(qRound(m_cursorX), qRound(m_cursorY), deviceMask, 0);
        break;
    default:
        break;
    }
}

void InputRouter::onKeyEvent(const msg::Incoming& m)
{
    int mods = 0;
    for (int ck : m.modifiers) mods |= controlKeyToModBit(ck);

    if (m.keyUnionType == msg::KEY_CONTROL) {
        const int ck = static_cast<int>(m.keyValue);
        const quint32 keysym = nameToKeysym(controlKeyToName(ck));
        if (keysym == 0) return;
        const int modBit = controlKeyToModBit(ck);
        if (modBit != 0) {
            if (m.keyDown) m_modifierBits |= modBit;
            else m_modifierBits &= ~modBit;
        }
        const int bits = (modBit != 0) ? 0 : m_modifierBits;
        sendKey(keysym, m.keyDown, bits);
        return;
    }

    quint32 keysym = 0;
    if (m.keyUnionType == msg::KEY_CHR) {
        keysym = scancodeToKeysym(static_cast<int>(m.keyValue));
    } else if (m.keyUnionType == msg::KEY_UNICODE && m.keyValue >= 0x20 && m.keyValue <= 0x7E) {
        keysym = static_cast<quint32>(m.keyValue);
    }
    if (keysym == 0) return;

    sendKey(keysym, m.keyDown, m_modifierBits | mods);
}

} // namespace rd
