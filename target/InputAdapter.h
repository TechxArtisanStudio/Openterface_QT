#ifndef INPUT_ADAPTER_H
#define INPUT_ADAPTER_H

#include <cstdint>

#include <QByteArray>
#include <QString>
#include <QVector>

#include <openterface/input.h>

/**
 * Qt-friendly wrapper over Openterface_Core input builders.
 *
 * All build*Body() methods return a CH9329 packet WITHOUT the trailing
 * checksum byte, because SerialCommandCoordinator appends it on send.
 */
class InputAdapter
{
public:
    static QByteArray buildKeyboardBody(uint8_t modifiers, const uint8_t keys[6],
                                        bool ch9329Workaround = false);
    static QByteArray buildMouseRelBody(uint8_t buttons, int8_t dx, int8_t dy, int8_t wheel);
    static QByteArray buildMouseAbsBody(uint8_t buttons, uint16_t x, uint16_t y, int8_t wheel);
    /** Extended CH9329 frames (Button 4/5 + AC Pan); gate on OP_CH9329_CAP_MOUSE_EXT. */
    static QByteArray buildMouseRelExtBody(uint8_t buttons, int8_t dx, int8_t dy,
                                           int8_t wheel, int8_t hpan);
    static QByteArray buildMouseAbsExtBody(uint8_t buttons, uint16_t x, uint16_t y,
                                           int8_t wheel, int8_t hpan);
    static QByteArray buildMediaBody(uint8_t reportId, const uint8_t bitmap[3]);
    static QByteArray buildAppleFnBody(uint8_t bitmap);

    static int hidCodeFromName(const QString &keyName);
    static int hidCodeFromChar(QChar c, bool *needsShift);
    static const char *hidCodeLabel(int hidCode);

    static QVector<op_input_parsed_token_t> parseMacro(const QString &input);
};

#endif // INPUT_ADAPTER_H
