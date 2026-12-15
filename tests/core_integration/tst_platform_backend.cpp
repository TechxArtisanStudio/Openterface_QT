#include <QtTest>

#include <cstdio>

#include <openterface/native_entry.h>

#include "core/qt_platform_backend.h"
#include "mock/MockHidIo.h"
#include "mock/MockSerialIo.h"

class TestPlatformBackend : public QObject
{
    Q_OBJECT

private:
    QList<MockHidIo *> m_hidMocks;
    QList<MockSerialIo *> m_serialMocks;

    static op_device_info_t makeDevice()
    {
        op_device_info_t dev;
        op_device_info_init(&dev);
        std::snprintf(dev.hid_path, sizeof(dev.hid_path), "%s", "mock-hid-0");
        std::snprintf(dev.serial_path, sizeof(dev.serial_path), "%s", "mock-serial-0");
        dev.default_baudrate = 115200;
        return dev;
    }

    void installMocks()
    {
        m_hidMocks.clear();
        m_serialMocks.clear();
        qt_core_set_hid_io_factory([this](const QString &) -> std::unique_ptr<IHidIo> {
            auto mock = std::make_unique<MockHidIo>();
            m_hidMocks.append(mock.get());
            return mock;
        });
        qt_core_set_serial_io_factory([this](const QString &, int) -> std::unique_ptr<ISerialIo> {
            auto mock = std::make_unique<MockSerialIo>();
            m_serialMocks.append(mock.get());
            return mock;
        });
    }

private slots:
    void initTestCase()
    {
        QCOMPARE(qt_core_register_backends(), OP_STATUS_OK);
        QVERIFY(op_core_get_hid_backend() != nullptr);
        QVERIFY(op_core_get_serial_backend() != nullptr);
    }

    void init() { installMocks(); }

    void cleanup()
    {
        qt_core_set_hid_io_factory(nullptr);
        qt_core_set_serial_io_factory(nullptr);
        m_hidMocks.clear();
        m_serialMocks.clear();
    }

    // ── HID backend ────────────────────────────────────────────────────────

    void tst_hidCreateDestroy()
    {
        const op_platform_hid_backend_t *backend = op_core_get_hid_backend();
        QVERIFY(backend != nullptr);
        op_device_info_t dev = makeDevice();
        void *ctx = backend->create_context(&dev);
        QVERIFY(ctx != nullptr);
        QCOMPARE(m_hidMocks.size(), 1);
        backend->destroy_context(ctx);
    }

    void tst_hidCreateNullDevice()
    {
        const op_platform_hid_backend_t *backend = op_core_get_hid_backend();
        QVERIFY(backend->create_context(nullptr) == nullptr);
    }

    void tst_hidOpenClose()
    {
        const op_platform_hid_backend_t *backend = op_core_get_hid_backend();
        op_device_info_t dev = makeDevice();
        void *ctx = backend->create_context(&dev);
        QCOMPARE(backend->open(ctx), OP_STATUS_OK);
        QCOMPARE(backend->close(ctx), OP_STATUS_OK);
        QCOMPARE(backend->open(ctx), OP_STATUS_OK);
        backend->destroy_context(ctx);
    }

    void tst_hidOpenWhenBusy()
    {
        const op_platform_hid_backend_t *backend = op_core_get_hid_backend();
        op_device_info_t dev = makeDevice();
        void *ctx = backend->create_context(&dev);
        QCOMPARE(backend->open(ctx), OP_STATUS_OK);
        QCOMPARE(backend->open(ctx), OP_STATUS_BUSY);
        backend->destroy_context(ctx);
    }

    void tst_hidCloseWithoutOpen()
    {
        const op_platform_hid_backend_t *backend = op_core_get_hid_backend();
        op_device_info_t dev = makeDevice();
        void *ctx = backend->create_context(&dev);
        QCOMPARE(backend->close(ctx), OP_STATUS_UNINITIALIZED);
        backend->destroy_context(ctx);
    }

    void tst_hidSendFeatureReport()
    {
        const op_platform_hid_backend_t *backend = op_core_get_hid_backend();
        op_device_info_t dev = makeDevice();
        void *ctx = backend->create_context(&dev);
        QCOMPARE(backend->open(ctx), OP_STATUS_OK);

        const uint8_t report[8] = {0x57, 0xAB, 0x00, 0x01, 0x02, 0x03, 0x04, 0x05};
        QCOMPARE(backend->send_feature_report(ctx, report, sizeof(report)), OP_STATUS_OK);
        QCOMPARE(m_hidMocks.first()->lastWrite.size(), 8);
        QCOMPARE(memcmp(m_hidMocks.first()->lastWrite.constData(), report, 8), 0);

        backend->destroy_context(ctx);
    }

    void tst_hidGetFeatureReport()
    {
        const op_platform_hid_backend_t *backend = op_core_get_hid_backend();
        op_device_info_t dev = makeDevice();
        void *ctx = backend->create_context(&dev);
        QCOMPARE(backend->open(ctx), OP_STATUS_OK);

        QByteArray payload(64, '\0');
        for (int i = 0; i < payload.size(); ++i) {
            payload[i] = static_cast<char>(i);
        }
        m_hidMocks.first()->readResponse = payload;

        uint8_t buf[64] = {0};
        size_t outLen = 0;
        QCOMPARE(backend->get_feature_report(ctx, buf, sizeof(buf), &outLen), OP_STATUS_OK);
        QCOMPARE(outLen, static_cast<size_t>(64));
        QCOMPARE(memcmp(buf, payload.constData(), 64), 0);

        backend->destroy_context(ctx);
    }

    void tst_hidSendFail()
    {
        const op_platform_hid_backend_t *backend = op_core_get_hid_backend();
        op_device_info_t dev = makeDevice();
        void *ctx = backend->create_context(&dev);
        QCOMPARE(backend->open(ctx), OP_STATUS_OK);
        m_hidMocks.first()->failWrite = true;

        const uint8_t report[2] = {0x01, 0x02};
        QCOMPARE(backend->send_feature_report(ctx, report, sizeof(report)), OP_STATUS_IO_ERROR);

        backend->destroy_context(ctx);
    }

    void tst_hidNullArgument()
    {
        const op_platform_hid_backend_t *backend = op_core_get_hid_backend();
        QCOMPARE(backend->open(nullptr), OP_STATUS_INVALID_ARGUMENT);
        QCOMPARE(backend->close(nullptr), OP_STATUS_INVALID_ARGUMENT);
    }

    // ── Serial backend ─────────────────────────────────────────────────────

    void tst_serialCreateDestroy()
    {
        const op_platform_serial_backend_t *backend = op_core_get_serial_backend();
        QVERIFY(backend != nullptr);
        op_device_info_t dev = makeDevice();
        void *ctx = backend->create_context(&dev);
        QVERIFY(ctx != nullptr);
        QCOMPARE(m_serialMocks.size(), 1);
        backend->destroy_context(ctx);
    }

    void tst_serialOpenClose()
    {
        const op_platform_serial_backend_t *backend = op_core_get_serial_backend();
        op_device_info_t dev = makeDevice();
        void *ctx = backend->create_context(&dev);
        QCOMPARE(backend->open(ctx), OP_STATUS_OK);
        QCOMPARE(m_serialMocks.first()->openedPath, QString("mock-serial-0"));
        QCOMPARE(m_serialMocks.first()->openedBaud, 115200);
        QCOMPARE(backend->close(ctx), OP_STATUS_OK);
        backend->destroy_context(ctx);
    }

    void tst_serialOpenWhenBusy()
    {
        const op_platform_serial_backend_t *backend = op_core_get_serial_backend();
        op_device_info_t dev = makeDevice();
        void *ctx = backend->create_context(&dev);
        QCOMPARE(backend->open(ctx), OP_STATUS_OK);
        QCOMPARE(backend->open(ctx), OP_STATUS_BUSY);
        backend->destroy_context(ctx);
    }

    void tst_serialOpenFail()
    {
        const op_platform_serial_backend_t *backend = op_core_get_serial_backend();
        op_device_info_t dev = makeDevice();
        void *ctx = backend->create_context(&dev);
        m_serialMocks.first()->failOpen = true;
        QCOMPARE(backend->open(ctx), OP_STATUS_IO_ERROR);
        backend->destroy_context(ctx);
    }

    void tst_serialWrite()
    {
        const op_platform_serial_backend_t *backend = op_core_get_serial_backend();
        op_device_info_t dev = makeDevice();
        void *ctx = backend->create_context(&dev);
        QCOMPARE(backend->open(ctx), OP_STATUS_OK);

        uint8_t packet[14] = {0};
        packet[0] = 0x57;
        packet[1] = 0xAB;
        packet[13] = 0xCC;
        QCOMPARE(backend->write(ctx, packet, sizeof(packet)), OP_STATUS_OK);
        QCOMPARE(m_serialMocks.first()->written.size(), 14);
        QCOMPARE(static_cast<uint8_t>(m_serialMocks.first()->written.at(0)), 0x57);

        backend->destroy_context(ctx);
    }

    void tst_serialRead()
    {
        const op_platform_serial_backend_t *backend = op_core_get_serial_backend();
        op_device_info_t dev = makeDevice();
        void *ctx = backend->create_context(&dev);
        QCOMPARE(backend->open(ctx), OP_STATUS_OK);

        const QByteArray payload = QByteArray::fromHex("57AB0001000000");
        m_serialMocks.first()->receiveBuffer = payload;

        uint8_t buf[32] = {0};
        size_t outLen = 0;
        QCOMPARE(backend->read(ctx, buf, sizeof(buf), &outLen), OP_STATUS_OK);
        QCOMPARE(outLen, static_cast<size_t>(payload.size()));
        QCOMPARE(memcmp(buf, payload.constData(), payload.size()), 0);

        backend->destroy_context(ctx);
    }

    void tst_serialReadEmpty()
    {
        const op_platform_serial_backend_t *backend = op_core_get_serial_backend();
        op_device_info_t dev = makeDevice();
        void *ctx = backend->create_context(&dev);
        QCOMPARE(backend->open(ctx), OP_STATUS_OK);

        uint8_t buf[8] = {0};
        size_t outLen = 99;
        QCOMPARE(backend->read(ctx, buf, sizeof(buf), &outLen), OP_STATUS_OK);
        QCOMPARE(outLen, static_cast<size_t>(0));

        backend->destroy_context(ctx);
    }

    void tst_serialReadFail()
    {
        const op_platform_serial_backend_t *backend = op_core_get_serial_backend();
        op_device_info_t dev = makeDevice();
        void *ctx = backend->create_context(&dev);
        QCOMPARE(backend->open(ctx), OP_STATUS_OK);
        m_serialMocks.first()->failRead = true;

        uint8_t buf[8] = {0};
        size_t outLen = 0;
        QCOMPARE(backend->read(ctx, buf, sizeof(buf), &outLen), OP_STATUS_IO_ERROR);

        backend->destroy_context(ctx);
    }

    void tst_serialCloseWithoutOpen()
    {
        const op_platform_serial_backend_t *backend = op_core_get_serial_backend();
        op_device_info_t dev = makeDevice();
        void *ctx = backend->create_context(&dev);
        QCOMPARE(backend->close(ctx), OP_STATUS_UNINITIALIZED);
        backend->destroy_context(ctx);
    }

    // ── Integration ────────────────────────────────────────────────────────

    void tst_backendRegister()
    {
        QCOMPARE(qt_core_register_backends(), OP_STATUS_OK);
        QCOMPARE(op_core_get_hid_backend(), qt_hid_backend());
        QCOMPARE(op_core_get_serial_backend(), qt_serial_backend());
    }

    void tst_backendLifecycle()
    {
        const op_platform_hid_backend_t *hid = op_core_get_hid_backend();
        const op_platform_serial_backend_t *serial = op_core_get_serial_backend();
        op_device_info_t dev = makeDevice();

        // register -> create -> open -> write -> read -> close -> destroy
        QCOMPARE(qt_core_register_backends(), OP_STATUS_OK);

        void *sctx = serial->create_context(&dev);
        QVERIFY(sctx != nullptr);
        QCOMPARE(serial->open(sctx), OP_STATUS_OK);

        uint8_t out[6] = {0x57, 0xAB, 0x00, 0x0F, 0x00, 0x11};
        QCOMPARE(serial->write(sctx, out, sizeof(out)), OP_STATUS_OK);

        m_serialMocks.first()->receiveBuffer = QByteArray::fromHex("57AB000100");
        uint8_t in[16] = {0};
        size_t inLen = 0;
        QCOMPARE(serial->read(sctx, in, sizeof(in), &inLen), OP_STATUS_OK);
        QCOMPARE(inLen, static_cast<size_t>(5));

        QCOMPARE(serial->close(sctx), OP_STATUS_OK);
        serial->destroy_context(sctx);

        void *hctx = hid->create_context(&dev);
        QVERIFY(hctx != nullptr);
        QCOMPARE(hid->open(hctx), OP_STATUS_OK);
        QCOMPARE(hid->close(hctx), OP_STATUS_OK);
        hid->destroy_context(hctx);
    }
};

QTEST_MAIN(TestPlatformBackend)
#include "tst_platform_backend.moc"
