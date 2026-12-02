#include <QtTest>

#include "video/ChipControllerAdapter.h"

class TestChipController : public QObject
{
    Q_OBJECT

private slots:
    // ── Detection (Core + legacy fallbacks) ────────────────────────────────

    void tst_detect_ms2130s()
    {
        QCOMPARE(ChipControllerAdapter::detect(
                     "\\\\?\\hid#vid_345f&pid_2132&mi_00#8&1&0&0000"),
                 OP_VIDEO_CHIP_MS2130S);
    }

    void tst_detect_ms2109s()
    {
        QCOMPARE(ChipControllerAdapter::detect(
                     "\\\\?\\hid#vid_345f&pid_2109&mi_00#8&2&0&0000"),
                 OP_VIDEO_CHIP_MS2109S);
    }

    void tst_detect_ms2109()
    {
        QCOMPARE(ChipControllerAdapter::detect(
                     "\\\\?\\hid#vid_534d&pid_2109&mi_00#8&3&0&0000"),
                 OP_VIDEO_CHIP_MS2109);
    }

    void tst_detect_recoveryMode()
    {
        // 345F:0001 (DFU/recovery) is not in Core's table; legacy fallback
        // must still map it to MS2130S.
        QCOMPARE(ChipControllerAdapter::detect(
                     "\\\\?\\hid#vid_345f&pid_0001&mi_00#8&4&0&0000"),
                 OP_VIDEO_CHIP_MS2130S);
    }

    void tst_detect_unknown()
    {
        QCOMPARE(ChipControllerAdapter::detect(
                     "\\\\?\\hid#vid_1234&pid_5678&mi_00#8&5&0&0000"),
                 OP_VIDEO_CHIP_UNKNOWN);
        QCOMPARE(ChipControllerAdapter::detect(QString()), OP_VIDEO_CHIP_UNKNOWN);
    }

    void tst_kindLabel()
    {
        QCOMPARE(QString::fromLatin1(ChipControllerAdapter::kindLabel(OP_VIDEO_CHIP_MS2109)),
                 QStringLiteral("MS2109"));
        QCOMPARE(QString::fromLatin1(ChipControllerAdapter::kindLabel(OP_VIDEO_CHIP_MS2109S)),
                 QStringLiteral("MS2109S"));
        QCOMPARE(QString::fromLatin1(ChipControllerAdapter::kindLabel(OP_VIDEO_CHIP_MS2130S)),
                 QStringLiteral("MS2130S"));
        QCOMPARE(QString::fromLatin1(ChipControllerAdapter::kindLabel(OP_VIDEO_CHIP_UNKNOWN)),
                 QStringLiteral("UNKNOWN"));
    }

    // ── Register tables ────────────────────────────────────────────────────

    void tst_registerSet_ms2109()
    {
        op_video_chip_register_set_t regs{};
        QVERIFY(ChipControllerAdapter::registerSet(OP_VIDEO_CHIP_MS2109, &regs));
        QCOMPARE(regs.hdmi_status, quint16(0xFA8C));
        QCOMPARE(regs.gpio0, quint16(0xDF00));
        QCOMPARE(regs.width_h, quint16(0xC6AF));
        QCOMPARE(regs.width_l, quint16(0xC6B0));
        QCOMPARE(regs.height_h, quint16(0xC6B1));
        QCOMPARE(regs.fps_h, quint16(0xC6B5));
        QCOMPARE(regs.pixel_clock_l, quint16(0xC73D));
    }

    void tst_registerSet_ms2109s()
    {
        op_video_chip_register_set_t regs{};
        QVERIFY(ChipControllerAdapter::registerSet(OP_VIDEO_CHIP_MS2109S, &regs));
        QCOMPARE(regs.hdmi_status, quint16(0xFD9C));
        QCOMPARE(regs.width_h, quint16(0xC703));
        QCOMPARE(regs.height_h, quint16(0xC705));
        QCOMPARE(regs.fps_h, quint16(0xC617));
        QCOMPARE(regs.pixel_clock_h, quint16(0xC8C5));
    }

    void tst_registerSet_ms2130s()
    {
        op_video_chip_register_set_t regs{};
        QVERIFY(ChipControllerAdapter::registerSet(OP_VIDEO_CHIP_MS2130S, &regs));
        QCOMPARE(regs.hdmi_status, quint16(0xFA8D));
        QCOMPARE(regs.width_h, quint16(0x1CFC));
        QCOMPARE(regs.height_h, quint16(0x1CFE));
        QCOMPARE(regs.fps_h, quint16(0x1D02));
        QCOMPARE(regs.pixel_clock_h, quint16(0x1D00));
        QCOMPARE(regs.firmware_version[0], quint16(0x1FDC));
        QCOMPARE(regs.firmware_version[3], quint16(0x1FDF));
    }

    void tst_registerSet_unknown()
    {
        op_video_chip_register_set_t regs{};
        QVERIFY(!ChipControllerAdapter::registerSet(OP_VIDEO_CHIP_UNKNOWN, &regs));
        QCOMPARE(regs.width_h, quint16(0));
        QCOMPARE(regs.hdmi_status, quint16(0));
    }
};

QTEST_MAIN(TestChipController)
#include "tst_chip_controller.moc"
