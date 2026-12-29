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

#ifndef MOUSEEVENTDTO_H
#define MOUSEEVENTDTO_H

class MouseEventDTO {
public:
    MouseEventDTO(int x, int y, bool isAbsoluteMode, int mouseButton, int wheelDelta);
    MouseEventDTO(int x, int y, bool isAbsoluteMode, int mouseButton)
        : MouseEventDTO(x, y, isAbsoluteMode, mouseButton, 0) {}
    MouseEventDTO(int x, int y, bool isAbsoluteMode)
        : MouseEventDTO(x, y, isAbsoluteMode, 0, 0) {}

    int getX() const;
    int getY() const;
    bool isAbsoluteMode();
    int getMouseButton() const { return mouseButton; }
    void setMouseButton(int button) { mouseButton = button; }
    int getWheelDelta() const { return wheelDelta; }
    void setWheelDelta(int delta) { wheelDelta = delta; }
    /** Full CH9329 button state bitmap (falls back to legacy single button). */
    int getButtonMask() const { return buttonMask != 0 ? buttonMask : mouseButton; }
    void setButtonMask(int mask) { buttonMask = mask; mouseButton = mask; }
    int getHorizontalWheelDelta() const { return horizontalWheelDelta; }
    void setHorizontalWheelDelta(int delta) { horizontalWheelDelta = delta; }

private:
    int absX;
    int absY;
    int deltaX;
    int deltaY;
    bool _isAbsoluteMode;

    int mouseButton;
    int wheelDelta;
    int buttonMask = 0;
    int horizontalWheelDelta = 0;
};

#endif // MOUSEEVENTDTO_H
