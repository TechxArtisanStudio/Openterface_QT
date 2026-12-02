#ifndef KEYBOARD_MOUSE_PACKETS_H
#define KEYBOARD_MOUSE_PACKETS_H

#include <cstdint>

#include <QByteArray>

#include "target/InputAdapter.h"

/**
 * CH9329 packet bodies for the script engine.
 *
 * Bodies do NOT contain the trailing checksum: SerialCommandCoordinator adds it
 * once on send. Never append a checksum here (that produced a double-checksum
 * bug in the legacy script path).
 */
namespace km_packets {

/** 8 report bytes: control, reserved, key1..key6. */
inline QByteArray keyboardBody(const QByteArray &report8)
{
    if (report8.size() < 8) {
        return QByteArray();
    }
    uint8_t keys[6];
    for (int i = 0; i < 6; ++i) {
        keys[i] = static_cast<uint8_t>(report8.at(2 + i));
    }
    return InputAdapter::buildKeyboardBody(static_cast<uint8_t>(report8.at(0)), keys);
}

/** Absolute mouse body. x/y are the raw little-endian coordinate bytes. */
inline QByteArray mouseAbsBody(uint8_t buttons,
                               const uint8_t xle[2],
                               const uint8_t yle[2],
                               uint8_t wheel)
{
    const uint16_t x = static_cast<uint16_t>(xle[0] | (xle[1] << 8));
    const uint16_t y = static_cast<uint16_t>(yle[0] | (yle[1] << 8));
    return InputAdapter::buildMouseAbsBody(buttons, x, y, static_cast<int8_t>(wheel));
}

/** Relative mouse body. */
inline QByteArray mouseRelBody(uint8_t buttons, uint8_t dx, uint8_t dy, uint8_t wheel)
{
    return InputAdapter::buildMouseRelBody(buttons,
                                           static_cast<int8_t>(dx),
                                           static_cast<int8_t>(dy),
                                           static_cast<int8_t>(wheel));
}

} // namespace km_packets

#endif // KEYBOARD_MOUSE_PACKETS_H
