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

#include "SendCommandBuilder.h"
#include "SendKeyMaps.h"

#include <QRegularExpression>

namespace SendCommand {
namespace {

void appendStroke(QVector<Action>& actions, uint8_t hidKey, uint8_t modifiers)
{
    if (hidKey == 0) {
        return;
    }
    actions.append(Action::key(hidKey, modifiers));
}

// Emit a character as literal text (never as an AHK modifier prefix).
// Returns true when the character produced at least one stroke.
bool appendLiteralChar(QChar ch,
                       uint8_t baseModifiers,
                       const LayoutMapper& layoutMapper,
                       QVector<Action>& actions)
{
    if (layoutMapper) {
        const QVector<Stroke> strokes = layoutMapper(ch);
        if (!strokes.isEmpty()) {
            const int before = actions.size();
            for (const Stroke& stroke : strokes) {
                if (stroke.hidKey == 0) continue;
                appendStroke(actions,
                             stroke.hidKey,
                             static_cast<uint8_t>(baseModifiers | stroke.modifiers));
            }
            if (actions.size() > before) {
                return true;
            }
        }
    }

    // Literal symbols that double as AHK modifier prefixes (^ ! + #) and the
    // backtick itself are resolved through the escape table as the US fallback.
    const bool isControlEscape = (ch == 'n' || ch == 't' || ch == 'r');
    if (!isControlEscape && backtickEscapeMap.contains(ch)) {
        const QPair<uint8_t, bool> entry = backtickEscapeMap.value(ch);
        const uint8_t modifiers = static_cast<uint8_t>(
            baseModifiers | (entry.second ? kModifierShift : 0x00));
        appendStroke(actions, entry.first, modifiers);
        return true;
    }

    const QString chStr(ch);
    if (!keydata.contains(chStr)) {
        return false;
    }
    uint8_t modifiers = baseModifiers;
    if (ch.isUpper() || shiftRequiredChars.contains(ch)) {
        modifiers |= kModifierShift;
    }
    appendStroke(actions, keydata.value(chStr), modifiers);
    return true;
}

} // namespace

QVector<Action> buildActions(const QString& keys, const LayoutMapper& layoutMapper)
{
    QVector<Action> actions;
    if (keys.isEmpty()) {
        return actions;
    }

    static const QRegularExpression braceKeyRegex(
        QStringLiteral(R"(\{([^}]+)\})"), QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression clickRegex(
        QStringLiteral(R"(Click\s+(\d+)\s*,\s*(\d+))"), QRegularExpression::CaseInsensitiveOption);

    const int maxActions = keys.length() * 2 + 10;
    int pos = 0;
    while (pos < keys.length() && actions.size() < maxActions) {
        // [Phase 4] Backtick escape sequences (highest priority, before modifier check)
        if (keys[pos] == '`' && pos + 1 < keys.length()) {
            const QChar nextCh = keys[pos + 1];
            if (backtickEscapeMap.contains(nextCh)) {
                // Control escapes (newline/tab/CR) stay physical keys; literal
                // symbols follow the active layout.
                if (nextCh != 'n' && nextCh != 't' && nextCh != 'r' &&
                    appendLiteralChar(nextCh, 0x00, layoutMapper, actions)) {
                    pos += 2;
                    continue;
                }
                const QPair<uint8_t, bool> entry = backtickEscapeMap.value(nextCh);
                appendStroke(actions, entry.first, entry.second ? kModifierShift : 0x00);
                pos += 2;
                continue;
            }
            // Unrecognized backtick sequence: skip the backtick itself.
            pos++;
            continue;
        }

        // [Phase 3] Accumulate AHK modifier prefixes: ^=Ctrl, !=Alt, +=Shift, #=Win
        // Multiple modifiers may be combined (e.g. "^+c" = Ctrl+Shift+C).
        const int modifierStartPos = pos;
        uint8_t control = 0x00;
        while (pos < keys.length() && controldata.contains(keys.mid(pos, 1))) {
            control |= controldata.value(keys.mid(pos, 1));
            pos++;
        }

        // Dangling modifier prefix(es) at the end of the string (e.g. the
        // trailing '!' in a password): there is no key to modify, so type the
        // prefix characters literally instead of dropping them.
        if (control != 0x00 && pos >= keys.length()) {
            for (int i = modifierStartPos; i < keys.length(); ++i) {
                appendLiteralChar(keys[i], 0x00, layoutMapper, actions);
            }
            break;
        }
        if (pos >= keys.length()) {
            break;
        }

        // Check brace key (e.g., {Enter}, {Tab})
        const QRegularExpressionMatch braceMatch = braceKeyRegex.match(keys, pos);
        if (braceMatch.hasMatch() && braceMatch.capturedStart() == pos) {
            const QString keyNameRaw = braceMatch.captured(1);

            if (keyNameRaw.startsWith(QStringLiteral("Click"), Qt::CaseInsensitive)) {
                const QRegularExpressionMatch clickMatch = clickRegex.match(keyNameRaw);
                if (clickMatch.hasMatch()) {
                    actions.append(Action::click(clickMatch.captured(1).toInt(),
                                                 clickMatch.captured(2).toInt()));
                }
            } else {
                // Normalize key name: capitalize first letter
                QString keyName = keyNameRaw;
                if (!keyName.isEmpty()) {
                    keyName = keyName.at(0).toUpper() + keyName.mid(1).toLower();
                }
                if (keydata.contains(keyName)) {
                    appendStroke(actions, keydata.value(keyName), control);
                }
                // Unsupported brace keys are skipped.
            }
            pos = braceMatch.capturedEnd();
            continue;
        }

        // Handle simple character
        const QChar ch = keys[pos];
        appendLiteralChar(ch, control, layoutMapper, actions);
        pos++;
    }

    return actions;
}

} // namespace SendCommand
