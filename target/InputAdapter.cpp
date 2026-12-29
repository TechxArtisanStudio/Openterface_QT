#include "InputAdapter.h"

namespace {

/** Return the packet without its trailing checksum byte. */
QByteArray bodyOf(const uint8_t *packet, int size)
{
    if (size <= 1) {
        return QByteArray();
    }
    return QByteArray(reinterpret_cast<const char *>(packet), size - 1);
}

} // namespace

QByteArray InputAdapter::buildKeyboardBody(uint8_t modifiers, const uint8_t keys[6],
                                           bool ch9329Workaround)
{
    uint8_t out[OP_INPUT_PKT_KEYBOARD_SIZE];
    const uint8_t flags = ch9329Workaround ? OP_INPUT_KB_FLAG_CH9329_WORKAROUND
                                           : OP_INPUT_KB_FLAG_NONE;
    int n = op_input_build_keyboard(out, modifiers, keys, 6, flags);
    return bodyOf(out, n);
}

QByteArray InputAdapter::buildMouseRelBody(uint8_t buttons, int8_t dx, int8_t dy, int8_t wheel)
{
    uint8_t out[OP_INPUT_PKT_MOUSE_REL_SIZE];
    int n = op_input_build_mouse_rel(out, buttons, dx, dy, wheel);
    return bodyOf(out, n);
}

QByteArray InputAdapter::buildMouseAbsBody(uint8_t buttons, uint16_t x, uint16_t y, int8_t wheel)
{
    uint8_t out[OP_INPUT_PKT_MOUSE_ABS_SIZE];
    int n = op_input_build_mouse_abs(out, buttons, x, y, wheel);
    return bodyOf(out, n);
}

QByteArray InputAdapter::buildMouseRelExtBody(uint8_t buttons, int8_t dx, int8_t dy,
                                              int8_t wheel, int8_t hpan)
{
    uint8_t out[OP_INPUT_PKT_MOUSE_REL_SIZE];
    int n = op_input_build_mouse_rel_ext(out, buttons, dx, dy, wheel, hpan);
    return bodyOf(out, n);
}

QByteArray InputAdapter::buildMouseAbsExtBody(uint8_t buttons, uint16_t x, uint16_t y,
                                              int8_t wheel, int8_t hpan)
{
    uint8_t out[OP_INPUT_PKT_MOUSE_ABS_SIZE];
    int n = op_input_build_mouse_abs_ext(out, buttons, x, y, wheel, hpan);
    return bodyOf(out, n);
}

QByteArray InputAdapter::buildMediaBody(uint8_t reportId, const uint8_t bitmap[3])
{
    uint8_t out[OP_INPUT_PKT_MEDIA_SIZE];
    int n = op_input_build_media(out, reportId, bitmap);
    return bodyOf(out, n);
}

QByteArray InputAdapter::buildAppleFnBody(uint8_t bitmap)
{
    uint8_t out[OP_INPUT_PKT_APPLE_FN_SIZE];
    int n = op_input_build_apple_fn(out, bitmap);
    return bodyOf(out, n);
}

int InputAdapter::hidCodeFromName(const QString &keyName)
{
    return op_input_hid_code_from_name(keyName.toUtf8().constData());
}

int InputAdapter::hidCodeFromChar(QChar c, bool *needsShift)
{
    if (needsShift != nullptr) {
        *needsShift = false;
    }
    if (c.unicode() > 0x7F) {
        return -1;
    }
    int shift = 0;
    int code = op_input_hid_code_from_char(static_cast<char>(c.unicode()), &shift);
    if (needsShift != nullptr && code >= 0) {
        *needsShift = shift != 0;
    }
    return code;
}

const char *InputAdapter::hidCodeLabel(int hidCode)
{
    return op_input_hid_code_label(hidCode);
}

QVector<op_input_parsed_token_t> InputAdapter::parseMacro(const QString &input)
{
    QVector<op_input_parsed_token_t> tokens;
    const QByteArray utf8 = input.toUtf8();
    // Generous upper bound: one token per input byte (tags/characters).
    tokens.resize(utf8.size() + 1);
    int n = op_input_macro_parse(utf8.constData(), tokens.data(), tokens.size());
    if (n < 0) {
        tokens.clear();
        return tokens;
    }
    tokens.resize(n);
    return tokens;
}
