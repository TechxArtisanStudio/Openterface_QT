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

#ifndef SENDCOMMANDBUILDER_H
#define SENDCOMMANDBUILDER_H

#include <QChar>
#include <QString>
#include <QVector>
#include <cstdint>
#include <functional>

namespace SendCommand {

// HID keyboard modifier bits (CH9329 report byte 0).
constexpr uint8_t kModifierCtrl  = 0x01;
constexpr uint8_t kModifierShift = 0x02;
constexpr uint8_t kModifierAlt   = 0x04;
constexpr uint8_t kModifierWin   = 0x08;

// One HID key stroke. The key is pressed and released.
struct Stroke {
    uint8_t hidKey = 0;
    uint8_t modifiers = 0;
};

// One action produced by a Send command: either a key stroke or a mouse click.
struct Action {
    enum class Type { KeyStroke, Click };

    Type type = Type::KeyStroke;
    uint8_t hidKey = 0;
    uint8_t modifiers = 0;
    int clickX = 0;
    int clickY = 0;

    static Action key(uint8_t hidKey, uint8_t modifiers)
    {
        Action action;
        action.type = Type::KeyStroke;
        action.hidKey = hidKey;
        action.modifiers = modifiers;
        return action;
    }

    static Action click(int x, int y)
    {
        Action action;
        action.type = Type::Click;
        action.clickX = x;
        action.clickY = y;
        return action;
    }
};

// Maps a literal character to HID strokes using the active keyboard layout.
// Returns an empty vector when the layout cannot type the character, in which
// case buildActions() falls back to the built-in US HID table.
using LayoutMapper = std::function<QVector<Stroke>(QChar)>;

// Parse the AHK-style key string of a `Send` command into ordered actions.
//
// Modifier prefixes (^ ! + #) apply to the following key. When one or more
// prefix characters are left dangling at the end of the string (for example
// the trailing '!' in "secret!"), they are typed literally instead of being
// silently dropped.
QVector<Action> buildActions(const QString& keys, const LayoutMapper& layoutMapper = {});

} // namespace SendCommand

#endif // SENDCOMMANDBUILDER_H
