#include <QtTest>
#include <openterface/core.h>

class TestCoreLink : public QObject
{
    Q_OBJECT

private slots:
    void tst_version()
    {
        op_version_t ver = op_core_version();
        QVERIFY(ver.major >= 0);
        QVERIFY(ver.minor >= 0);
        QVERIFY(ver.patch >= 0);
    }

    void tst_versionString()
    {
        const char *str = op_core_version_string();
        QVERIFY(str != nullptr);
        QVERIFY(strlen(str) > 0);
        QString versionStr = QString::fromUtf8(str);
        QVERIFY(versionStr.contains('.'));
    }

    void tst_hidCodeFromName()
    {
        int code = op_input_hid_code_from_name("A");
        QCOMPARE(code, 0x04);
        
        code = op_input_hid_code_from_name("Enter");
        QCOMPARE(code, 0x28);
        
        code = op_input_hid_code_from_name("Escape");
        QCOMPARE(code, 0x29);
    }

    void tst_hidCodeFromChar()
    {
        int needsShift = 0;
        int code = op_input_hid_code_from_char('a', &needsShift);
        QCOMPARE(code, 0x04);
        QCOMPARE(needsShift, 0);
        
        needsShift = 0;
        code = op_input_hid_code_from_char('A', &needsShift);
        QCOMPARE(code, 0x04);
        QCOMPARE(needsShift, 1);
        
        needsShift = 0;
        code = op_input_hid_code_from_char('!', &needsShift);
        QCOMPARE(code, 0x1E);
        QCOMPARE(needsShift, 1);
    }

    void tst_buildKeyboard()
    {
        uint8_t out[OP_INPUT_PKT_KEYBOARD_SIZE];
        uint8_t keys[] = {0x04}; // 'A'
        int result = op_input_build_keyboard(out, 0x00, keys, 1, OP_INPUT_KB_FLAG_NONE);
        
        QCOMPARE(result, OP_INPUT_PKT_KEYBOARD_SIZE);
        QCOMPARE(out[0], 0x57);  // header[0]
        QCOMPARE(out[1], 0xAB);  // header[1]
        QCOMPARE(out[3], 0x02);  // cmd = keyboard
    }

    void tst_profileFind()
    {
        const op_device_profile_t *profile = op_profile_find_by_id("mini-kvm");
        QVERIFY(profile != nullptr);
        QCOMPARE(profile->family, OP_DEVICE_FAMILY_MINI_KVM);
    }

    void tst_deviceInfoInit()
    {
        op_device_info_t info;
        memset(&info, 0xFF, sizeof(info));
        op_device_info_init(&info);
        // init must zero the whole struct
        QCOMPARE(info.device_id[0], '\0');
        QCOMPARE(info.capabilities, 0u);
        QCOMPARE(info.interface_flags, 0u);
    }
};

QTEST_MAIN(TestCoreLink)
#include "tst_core_link.moc"