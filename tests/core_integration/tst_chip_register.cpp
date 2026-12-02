#include <QtTest>

#include <openterface/native_entry.h>

#include "core/qt_platform_backend.h"
#include "mock/MockHidIo.h"
#include "video/ChipRegisterAdapter.h"

// Protocol-level test for ChipRegisterAdapter (Core HID session + chip
// controller) using a mock HID backend:
//   read  : feature report  [rid, 0xB5, addr_hi, addr_lo, ...] -> value at [4]
//   write : feature report  [rid, 0xB6, addr_hi, addr_lo, value]
class TestChipRegister : public QObject
{
    Q_OBJECT

private:
    QList<MockHidIo *> m_mocks;

    static QString ms2109sPath()
    {
        return QStringLiteral("\\\\?\\hid#vid_345f&pid_2109&mi_00#8&1&0&0000");
    }

    void installMocks()
    {
        m_mocks.clear();
        qt_core_set_hid_io_factory([this](const QString &) -> std::unique_ptr<IHidIo> {
            auto mock = std::make_unique<MockHidIo>();
            m_mocks.append(mock.get());
            return mock;
        });
    }

    MockHidIo *latest() const { return m_mocks.isEmpty() ? nullptr : m_mocks.last(); }

private slots:
    void initTestCase()
    {
        QCOMPARE(qt_core_register_backends(), OP_STATUS_OK);
    }

    void init() { installMocks(); }

    void cleanup()
    {
        qt_core_set_hid_io_factory(nullptr);
        m_mocks.clear();
    }

    void tst_openDetect()
    {
        ChipRegisterAdapter adapter;
        QVERIFY(adapter.open(ms2109sPath(), OP_VIDEO_CHIP_MS2109S));
        QVERIFY(adapter.isOpen());
        QCOMPARE(adapter.detect(), OP_VIDEO_CHIP_MS2109S);
        QCOMPARE(m_mocks.size(), 1);
        adapter.close();
        QVERIFY(!adapter.isOpen());
    }

    void tst_unknownWithoutHint()
    {
        ChipRegisterAdapter adapter;
        QVERIFY(adapter.open(QStringLiteral("\\\\?\\hid#vid_1234&pid_5678"), OP_VIDEO_CHIP_UNKNOWN));
        QCOMPARE(adapter.detect(), OP_VIDEO_CHIP_UNKNOWN);

        uint8_t value = 0;
        QVERIFY(!adapter.readRegister(0xFA8C, &value));
        adapter.close();
    }

    void tst_readRegisterProtocol()
    {
        ChipRegisterAdapter adapter;
        QVERIFY(adapter.open(ms2109sPath(), OP_VIDEO_CHIP_MS2109S));
        QCOMPARE(adapter.detect(), OP_VIDEO_CHIP_MS2109S);

        // MS2109S first read attempt: report id 0x00, 11 bytes, value at index 4.
        QByteArray response(11, '\0');
        response[4] = char(0xAB);
        latest()->readResponse = response;

        uint8_t value = 0;
        QVERIFY(adapter.readRegister(0xFA8C, &value));
        QCOMPARE(value, quint8(0xAB));

        const QByteArray tx = latest()->lastWrite;
        QCOMPARE(tx.size(), 11);
        QCOMPARE(static_cast<uint8_t>(tx.at(0)), quint8(0x00)); // report id
        QCOMPARE(static_cast<uint8_t>(tx.at(1)), quint8(0xB5)); // xdata read
        QCOMPARE(static_cast<uint8_t>(tx.at(2)), quint8(0xFA)); // addr hi
        QCOMPARE(static_cast<uint8_t>(tx.at(3)), quint8(0x8C)); // addr lo

        adapter.close();
    }

    void tst_writeRegisterProtocol()
    {
        ChipRegisterAdapter adapter;
        QVERIFY(adapter.open(ms2109sPath(), OP_VIDEO_CHIP_MS2109S));
        QCOMPARE(adapter.detect(), OP_VIDEO_CHIP_MS2109S);

        QVERIFY(adapter.writeRegister(0xDF00, 0x01));

        const QByteArray tx = latest()->lastWrite;
        QCOMPARE(tx.size(), 9); // first MS2109S write attempt: short report
        QCOMPARE(static_cast<uint8_t>(tx.at(0)), quint8(0x00));
        QCOMPARE(static_cast<uint8_t>(tx.at(1)), quint8(0xB6)); // xdata write
        QCOMPARE(static_cast<uint8_t>(tx.at(2)), quint8(0xDF));
        QCOMPARE(static_cast<uint8_t>(tx.at(3)), quint8(0x00));
        QCOMPARE(static_cast<uint8_t>(tx.at(4)), quint8(0x01));

        adapter.close();
    }

    void tst_registerSet()
    {
        ChipRegisterAdapter adapter;
        QVERIFY(adapter.open(ms2109sPath(), OP_VIDEO_CHIP_MS2109S));

        op_video_chip_register_set_t regs{};
        QVERIFY(adapter.registerSet(&regs));
        QCOMPARE(regs.hdmi_status, quint16(0xFD9C));
        QCOMPARE(regs.width_h, quint16(0xC703));

        adapter.close();
    }

    void tst_readWithoutOpenFails()
    {
        ChipRegisterAdapter adapter;
        uint8_t value = 0;
        QVERIFY(!adapter.readRegister(0xFA8C, &value));
        QVERIFY(!adapter.writeRegister(0xFA8C, 0));
        QVERIFY(!adapter.isOpen());
    }

    void tst_doubleCloseSafe()
    {
        ChipRegisterAdapter adapter;
        QVERIFY(adapter.open(ms2109sPath(), OP_VIDEO_CHIP_MS2109S));
        adapter.close();
        adapter.close();
        QVERIFY(!adapter.isOpen());
    }
};

QTEST_MAIN(TestChipRegister)
#include "tst_chip_register.moc"
