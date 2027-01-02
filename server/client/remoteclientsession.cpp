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

#include "remoteclientsession.h"

#include <Qt>

RemoteClientSession::RemoteClientSession(QObject *parent) : QObject(parent) {}

RemoteClientSession::~RemoteClientSession() = default;

void RemoteClientSession::handleText(const QString &text)
{
    static const QString shiftChars = QStringLiteral("!@#$%^&*()_+{}|:\"<>?~");
    for (QChar ch : text) {
        int keyCode = ch.unicode();
        int modifiers = 0;
        if (ch == '\n' || ch == '\r') {
            keyCode = Qt::Key_Return;
        } else if (ch == '\t') {
            keyCode = Qt::Key_Tab;
        } else if (ch >= 'a' && ch <= 'z') {
            keyCode = Qt::Key_A + (ch.unicode() - 'a');
        } else if (ch >= 'A' && ch <= 'Z') {
            keyCode = Qt::Key_A + (ch.unicode() - 'A');
            modifiers = Qt::ShiftModifier;
        } else if (shiftChars.contains(ch)) {
            modifiers = Qt::ShiftModifier;
        }
        handleKey(keyCode, modifiers, true, 0);
        handleKey(keyCode, modifiers, false, 0);
    }
}
