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

#ifndef KEYBOARDMANAGER_H
#define KEYBOARDMANAGER_H

#include "../serial/SerialPortManager.h"
#include "ui/statusevents.h"
#include "KeyboardLayouts.h"

#include <QObject>
#include <QLoggingCategory>
#include <QSet>
#include <QMap>
#include <QMutex>
#include <QLocale>
#include <QApplication>
#include <QInputMethod>
#include <QKeyEvent>

class KeyboardManager: public QObject
{
    Q_OBJECT

public:
    explicit KeyboardManager(QObject *parent = nullptr);

    static KeyboardManager& getInstance() {
        static KeyboardManager instance;
        return instance;
    }

    void handleKeyboardAction(int keyCode, int modifiers, bool isKeyDown, unsigned int nativeVirtualKey = 0);
    void handlePasteChar(int key, int modifiers);

    /*
     * Check if the key is a modifier key, eg: shift, ctrl, alt
     */
    bool isModiferKeys(int keycode);

    /*
     * Check if the key is a keypad key
     */
    bool isKeypadKeys(int keycode, int modifiers);

    /*
     * Check if the key is a lock key (NumLock, CapsLock, ScrollLock)
     */
    bool isLockKey(int keycode);

    void pasteTextToTarget(const QString &text);

    /*
     * Send F1 to F12 functional keys
     */
    void sendFunctionKey(int functionKeyCode);

    /*
     * Send ctrl + alt + del composite keys
     */
    void sendCtrlAltDel();

    void sendKey(int keyCode, int modifiers, bool isKeyDown);

    // Release all currently held keys and modifiers — sends a zero-byte HID report.
    // Called on device disconnect to prevent stuck keys on the target.
    void releaseAllKeys();

    void setKeyboardLayout(const QString& layoutName);

    // A single HID key stroke resolved from a character through the active
    // keyboard layout. modifiers uses the CH9329 modifier byte bits
    // (0x02 = Shift, 0x40 = AltGr/Right-Alt).
    struct LayoutKeyStroke {
        uint8_t hidKey = 0;
        uint8_t modifiers = 0;
    };

    // Map a printable character to one or more HID key strokes using the
    // active keyboard layout (same mapping typeText/paste uses). Dead-key
    // characters return multiple strokes. Returns an empty list when the
    // character is not mapped by the layout.
    QList<LayoutKeyStroke> mapCharToHid(const QChar& character) const;

private:
    QSet<unsigned int> currentMappedKeyCodes;

    void handlePastingCharacters(const QString& text);
    bool needShiftWhenPaste(const QChar character);
    bool needAltGrWhenPaste(const QChar character);
    
    int handleKeyModifiers(int modifierKeyCode, bool isKeyDown);
    int currentModifiers = 0;

    // Add this new method
    void sendKeyToTarget(uint8_t keyCode, bool isPressed);

    // Add these new constants
    static const uint8_t CTRL_KEY = 0xE0;
    static const uint8_t ALT_KEY = 0xE2;
    static const uint8_t DEL_KEY = 0x4C;
    
    QLocale m_locale;
    void getKeyboardLayout();
    unsigned int mappedKeyCode;

    KeyboardLayoutConfig currentLayout;
    mutable QMutex m_layoutMutex;

    // Define static members
    static const QList<int> SHIFT_KEYS;
    static const QList<int> CTRL_KEYS;
    static const QList<int> ALT_KEYS;
    static const QList<int> KEYPAD_KEYS;
    static const QMap<int, uint8_t> functionKeyMap;

    // Add these constants for key mappings
    static const QMap<int, uint8_t> defaultKeyMap;
    static const QMap<uint8_t, int> defaultCharMapping;
    static const QList<char> defaultNeedShiftKeys;
    QString mapModifierKeysToNames(int modifiers);

private slots:
};

#endif // KEYBOARDMANAGER_H
