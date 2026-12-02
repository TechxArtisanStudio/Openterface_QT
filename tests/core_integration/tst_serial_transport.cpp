#include <QtTest>

#include <cstdio>
#include <cstring>

#include <openterface/native_entry.h>
#include <openterface/protocol_ch9329.h>

#include "core/qt_platform_backend.h"
#include "core/serial_io_bridge.h"
#include "mock/StubSerialEndpoint.h"

// Feasibility spike for Phase 5: Core serial transport -> SerialIoBridge ->
// application-owned endpoint. The live send path is NOT rewired here; these
// tests prove the mechanism, including that Core never opens a second port.
class TestSerialTransport : public QObject
{
    Q_OBJECT

private:
    StubSerialEndpoint m_stub;

    static op_device_info_t makeDevice()
    {
        op_device_info_t dev;
        op_device_info_init(&dev);
        std::snprintf(dev.serial_path, sizeof(dev.serial_path), "%s", "stub-serial-0");
        dev.default_baudrate = 115200;
        return dev;
    }

    void installBridge()
    {
        qt_core_set_serial_io_factory(
            [this](const QString &, int baud) -> std::unique_ptr<ISerialIo> {
                return std::make_unique<SerialIoBridge>(&m_stub, baud);
            });
    }

private slots:
    void initTestCase()
    {
        QCOMPARE(qt_core_register_backends(), OP_STATUS_OK);
    }

    void init()
    {
        m_stub = StubSerialEndpoint();
        installBridge();
    }

    void cleanup() { qt_core_set_serial_io_factory(nullptr); }

    // ── Bridge semantics (direct) ──────────────────────────────────────────

    void tst_bridge_attachDetach()
    {
        SerialIoBridge bridge(&m_stub, 115200);
        QVERIFY(!bridge.isOpen());
        QVERIFY(bridge.open("stub-serial-0", 115200));
        QVERIFY(bridge.isOpen());
        QCOMPARE(m_stub.attachCalls, 1);
        QCOMPARE(m_stub.attachedBaud, 115200);
        bridge.close();
        QVERIFY(!bridge.isOpen());
        QCOMPARE(m_stub.detachCalls, 1);
        QCOMPARE(m_stub.portOpenCalls, 0);
    }

    void tst_bridge_writeBeforeAttachFails()
    {
        SerialIoBridge bridge(&m_stub, 115200);
        const uint8_t data[2] = {0x01, 0x02};
        QVERIFY(!bridge.write(data, sizeof(data)));
    }

    void tst_bridge_writeExact()
    {
        SerialIoBridge bridge(&m_stub, 115200);
        QVERIFY(bridge.open("stub-serial-0", 115200));
        const uint8_t data[4] = {0x57, 0xAB, 0x00, 0x02};
        QVERIFY(bridge.write(data, sizeof(data)));
        QCOMPARE(m_stub.written, QByteArray("\x57\xAB\x00\x02", 4));
    }

    void tst_bridge_readDrain()
    {
        SerialIoBridge bridge(&m_stub, 115200);
        QVERIFY(bridge.open("stub-serial-0", 115200));
        const QByteArray payload = QByteArray::fromHex("57AB0001000000");
        m_stub.receiveBuffer = payload;

        uint8_t buf[16] = {0};
        size_t n = 0;
        QVERIFY(bridge.read(buf, sizeof(buf), &n));
        QCOMPARE(n, static_cast<size_t>(7));
        QCOMPARE(memcmp(buf, payload.constData(), payload.size()), 0);
        QVERIFY(m_stub.receiveBuffer.isEmpty());
        QVERIFY(bridge.read(buf, sizeof(buf), &n));
        QCOMPARE(n, static_cast<size_t>(0));
    }

    void tst_bridge_readEmpty()
    {
        SerialIoBridge bridge(&m_stub, 115200);
        QVERIFY(bridge.open("stub-serial-0", 115200));
        uint8_t buf[4] = {0};
        size_t n = 99;
        QVERIFY(bridge.read(buf, sizeof(buf), &n));
        QCOMPARE(n, static_cast<size_t>(0));
    }

    void tst_bridge_duplicateDetachSafe()
    {
        SerialIoBridge bridge(&m_stub, 115200);
        QVERIFY(bridge.open("stub-serial-0", 115200));
        bridge.close();
        bridge.close();
        QCOMPARE(m_stub.detachCalls, 2);
    }

    // ── Core transport through the registered backend ─────────────────────

    void tst_coreTransport_writeKeyboardPacket()
    {
        op_device_info_t dev = makeDevice();
        op_transport_t transport;
        QCOMPARE(op_native_transport_init_serial(&transport, &dev), OP_STATUS_OK);
        QCOMPARE(op_transport_open(&transport), OP_STATUS_OK);
        QVERIFY(m_stub.isAttached());

        uint8_t packet[OP_CH9329_PKT_KEYBOARD_SIZE] = {0};
        const uint8_t keys[6] = {0x04, 0, 0, 0, 0, 0};
        QCOMPARE(op_ch9329_build_keyboard_packet(packet, 0x00, keys, 6,
                                                 OP_INPUT_KB_FLAG_NONE),
                 OP_CH9329_PKT_KEYBOARD_SIZE);
        QCOMPARE(op_transport_write(&transport, packet, sizeof(packet)), OP_STATUS_OK);

        QCOMPARE(m_stub.written.size(), 14);
        QCOMPARE(memcmp(m_stub.written.constData(), packet, 14), 0);
        QCOMPARE(m_stub.portOpenCalls, 0); // single-connection guarantee

        op_native_transport_release(&transport);
    }

    void tst_coreTransport_readResponse()
    {
        op_device_info_t dev = makeDevice();
        op_transport_t transport;
        QCOMPARE(op_native_transport_init_serial(&transport, &dev), OP_STATUS_OK);
        QCOMPARE(op_transport_open(&transport), OP_STATUS_OK);

        m_stub.receiveBuffer = QByteArray::fromHex("57AB0081010000");
        uint8_t buf[32] = {0};
        size_t n = 0;
        QCOMPARE(op_transport_read(&transport, buf, sizeof(buf), &n), OP_STATUS_OK);
        QCOMPARE(n, static_cast<size_t>(7));
        QCOMPARE(buf[0], uint8_t(0x57));
        QCOMPARE(buf[3], uint8_t(0x81));

        op_native_transport_release(&transport);
    }

    void tst_coreTransport_writeFailure()
    {
        op_device_info_t dev = makeDevice();
        op_transport_t transport;
        QCOMPARE(op_native_transport_init_serial(&transport, &dev), OP_STATUS_OK);
        QCOMPARE(op_transport_open(&transport), OP_STATUS_OK);
        m_stub.failWrite = true;

        const uint8_t data[2] = {0x57, 0xAB};
        QCOMPARE(op_transport_write(&transport, data, sizeof(data)), OP_STATUS_IO_ERROR);

        op_native_transport_release(&transport);
    }

    void tst_coreTransport_openTwiceBusy()
    {
        op_device_info_t dev = makeDevice();
        op_transport_t transport;
        QCOMPARE(op_native_transport_init_serial(&transport, &dev), OP_STATUS_OK);
        QCOMPARE(op_transport_open(&transport), OP_STATUS_OK);
        QCOMPARE(op_transport_open(&transport), OP_STATUS_BUSY);

        op_native_transport_release(&transport);
    }

    void tst_coreTransport_releaseDetaches()
    {
        op_device_info_t dev = makeDevice();
        op_transport_t transport;
        QCOMPARE(op_native_transport_init_serial(&transport, &dev), OP_STATUS_OK);
        QCOMPARE(op_transport_open(&transport), OP_STATUS_OK);

        op_native_transport_release(&transport);
        QVERIFY(!m_stub.isAttached());
        QCOMPARE(m_stub.detachCalls, 1);
    }

    void tst_coreTransport_nullDevice()
    {
        op_transport_t transport;
        QCOMPARE(op_native_transport_init_serial(&transport, nullptr),
                 OP_STATUS_INVALID_ARGUMENT);
    }
};

QTEST_MAIN(TestSerialTransport)
#include "tst_serial_transport.moc"
