#include <QtTest>

#include "target/InputAdapter.h"

// Golden data: byte-exact packet bodies produced by the legacy construction
// code before the Core switch (see MouseManager/MouseManager + ch9329.h
// templates, minus the checksum that SerialCommandCoordinator appends).
class TestInputAdapter : public QObject
{
    Q_OBJECT

private:
    static QByteArray hex(const char *s) { return QByteArray::fromHex(QByteArray(s)); }

private slots:
    // ── HID lookup ─────────────────────────────────────────────────────────

    void tst_hidCodeFromName_letter()
    {
        QCOMPARE(InputAdapter::hidCodeFromName("A"), 0x04);
        QCOMPARE(InputAdapter::hidCodeFromName("Z"), 0x1D);
    }

    void tst_hidCodeFromName_special()
    {
        QCOMPARE(InputAdapter::hidCodeFromName("Enter"), 0x28);
        QCOMPARE(InputAdapter::hidCodeFromName("Escape"), 0x29);
        QCOMPARE(InputAdapter::hidCodeFromName("Tab"), 0x2B);
        QCOMPARE(InputAdapter::hidCodeFromName("Space"), 0x2C);
    }

    void tst_hidCodeFromName_function()
    {
        QCOMPARE(InputAdapter::hidCodeFromName("F1"), 0x3A);
        QCOMPARE(InputAdapter::hidCodeFromName("F12"), 0x45);
    }

    void tst_hidCodeFromName_invalid()
    {
        QCOMPARE(InputAdapter::hidCodeFromName("NonExistentKey"), -1);
        QCOMPARE(InputAdapter::hidCodeFromName(""), -1);
    }

    void tst_hidCodeFromChar_lowercase()
    {
        bool shift = true;
        QCOMPARE(InputAdapter::hidCodeFromChar('a', &shift), 0x04);
        QCOMPARE(shift, false);
        QCOMPARE(InputAdapter::hidCodeFromChar('z', &shift), 0x1D);
        QCOMPARE(shift, false);
    }

    void tst_hidCodeFromChar_uppercase()
    {
        bool shift = false;
        QCOMPARE(InputAdapter::hidCodeFromChar('A', &shift), 0x04);
        QCOMPARE(shift, true);
    }

    void tst_hidCodeFromChar_symbol()
    {
        bool shift = false;
        QCOMPARE(InputAdapter::hidCodeFromChar('!', &shift), 0x1E);
        QCOMPARE(shift, true);
        QCOMPARE(InputAdapter::hidCodeFromChar('@', &shift), 0x1F);
        QCOMPARE(shift, true);
    }

    void tst_hidCodeFromChar_outOfRange()
    {
        bool shift = false;
        QCOMPARE(InputAdapter::hidCodeFromChar(QChar(0x00), &shift), -1);
        QCOMPARE(InputAdapter::hidCodeFromChar(QChar(0x7F), &shift), -1);
        QCOMPARE(InputAdapter::hidCodeFromChar(QChar(0x4E2D), &shift), -1);
    }

    void tst_hidCodeLabel()
    {
        const char *label = InputAdapter::hidCodeLabel(0x04);
        QVERIFY(label != nullptr);
        QVERIFY(qstrlen(label) > 0);
    }

    // ── Keyboard body (golden) ─────────────────────────────────────────────

    void tst_kbBody_noModifier()
    {
        const uint8_t keys[6] = {0x04, 0, 0, 0, 0, 0};
        const QByteArray body = InputAdapter::buildKeyboardBody(0x00, keys);
        // header + len=08 + mod + reserved + 6 keys, no checksum
        QCOMPARE(body, hex("57AB0002080000040000000000"));
        QCOMPARE(body.size(), 13);
    }

    void tst_kbBody_withCtrl()
    {
        const uint8_t keys[6] = {0x06, 0, 0, 0, 0, 0};
        const QByteArray body = InputAdapter::buildKeyboardBody(0x01, keys);
        QCOMPARE(body, hex("57AB0002080100060000000000"));
    }

    void tst_kbBody_multipleKeys()
    {
        const uint8_t keys[6] = {0x06, 0x07, 0x08, 0, 0, 0};
        const QByteArray body = InputAdapter::buildKeyboardBody(0x02, keys);
        QCOMPARE(body, hex("57AB0002080200060708000000"));
    }

    void tst_kbBody_allSlotsFilled()
    {
        const uint8_t keys[6] = {0x04, 0x05, 0x06, 0x07, 0x08, 0x09};
        const QByteArray body = InputAdapter::buildKeyboardBody(0x00, keys);
        QCOMPARE(body.size(), 13);
        QCOMPARE(body.mid(7, 6), hex("040506070809"));
    }

    void tst_kbBody_releaseAll()
    {
        const uint8_t keys[6] = {0, 0, 0, 0, 0, 0};
        const QByteArray body = InputAdapter::buildKeyboardBody(0x00, keys);
        // Same bytes as the legacy CMD_SEND_KB_GENERAL_DATA template.
        QCOMPARE(body, hex("57AB0002080000000000000000"));
    }

    void tst_kbBody_ch9329Workaround()
    {
        // Ctrl+Alt+Del with workaround: Ctrl stays in the modifier byte,
        // Alt expands to a HID code ahead of the regular key in the array.
        const uint8_t keys[6] = {0x4C, 0, 0, 0, 0, 0};
        const QByteArray body = InputAdapter::buildKeyboardBody(0x05, keys, true);
        QCOMPARE(body.at(5), char(0x01));       // LCtrl kept in modifier byte
        QCOMPARE(body.mid(7, 3), hex("E0E24C")); // LCtrl, LAlt, Delete
    }

    // ── Mouse bodies (golden) ──────────────────────────────────────────────

    void tst_mouseRelBody_basic()
    {
        const QByteArray body = InputAdapter::buildMouseRelBody(0x00, 10, -5, 1);
        // 57 AB 00 05 05 | mode 01 | buttons 00 | dx 0A | dy FB | wheel 01
        QCOMPARE(body, hex("57AB00050501000AFB01"));
        QCOMPARE(body.size(), 10);
    }

    void tst_mouseRelBody_boundary()
    {
        const QByteArray body = InputAdapter::buildMouseRelBody(0x03, 127, -128, 0);
        QCOMPARE(body.mid(6, 4), hex("037F8000"));
    }

    void tst_mouseAbsBody_basic()
    {
        const QByteArray body = InputAdapter::buildMouseAbsBody(0x01, 2048, 1024, -2);
        // mode 02 | buttons 01 | x 00 08 (0x0800) | y 00 04 (0x0400) | wheel FE
        QCOMPARE(body, hex("57AB000407020100080004FE"));
        QCOMPARE(body.size(), 12);
    }

    void tst_mouseAbsBody_maxCoord()
    {
        const QByteArray body = InputAdapter::buildMouseAbsBody(0x00, 4096, 4096, 0);
        QCOMPARE(body.mid(7, 4), hex("00100010"));
    }

    void tst_mouseAbsBody_matchesLegacyRelease()
    {
        // releaseAllButtons() legacy: prefix + buttons(0) + lastX/Y + wheel(0)
        const QByteArray body = InputAdapter::buildMouseAbsBody(0x00, 100, 200, 0);
        QCOMPARE(body, hex("57AB00040702006400C80000"));
    }

    // ── Media / Apple Fn ───────────────────────────────────────────────────

    void tst_mediaBody_acpi()
    {
        const uint8_t bitmap[3] = {0x01, 0x00, 0x00};
        const QByteArray body = InputAdapter::buildMediaBody(0x01, bitmap);
        QCOMPARE(body.size(), 9);
        QCOMPARE(body.left(5), hex("57AB000304"));
        QCOMPARE(body.at(5), char(0x01));
    }

    void tst_mediaBody_consumer()
    {
        const uint8_t bitmap[3] = {0x00, 0x02, 0x00};
        const QByteArray body = InputAdapter::buildMediaBody(0x02, bitmap);
        QCOMPARE(body.left(5), hex("57AB000304"));
        QCOMPARE(body.mid(6, 3), hex("000200"));
    }

    void tst_appleFnBody()
    {
        const QByteArray body = InputAdapter::buildAppleFnBody(0x05);
        QCOMPARE(body, hex("57AB0003020305"));
        QCOMPARE(body.size(), 7);
    }

    // ── Macro parsing ──────────────────────────────────────────────────────

    void tst_macroParse_empty()
    {
        QCOMPARE(InputAdapter::parseMacro("").size(), 0);
    }

    void tst_macroParse_simpleText()
    {
        const auto tokens = InputAdapter::parseMacro("Hello");
        QCOMPARE(tokens.size(), 5);
        QCOMPARE(tokens[0].hid_code, 0x0B); // 'h'
    }

    void tst_macroParse_tagged()
    {
        const auto tokens = InputAdapter::parseMacro("<CMD>V</CMD>");
        QVERIFY(tokens.size() >= 1);
        QCOMPARE(tokens[0].hid_code, 0x19); // 'v'
        QCOMPARE(tokens[0].modifiers, OP_INPUT_MOD_GUI); // <CMD> maps to GUI
    }
};

QTEST_MAIN(TestInputAdapter)
#include "tst_input_adapter.moc"
