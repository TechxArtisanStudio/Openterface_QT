#include "qt_platform_backend.h"

#include "qt_hid_context.h"
#include "qt_serial_context.h"

#include "openterface/native_entry.h"

namespace {

QtHidIoFactory g_hidFactory;      // empty => default PlatformHidIo
QtSerialIoFactory g_serialFactory; // empty => default QSerialIo

QtHidContext *asHid(void *ctx)
{
    return static_cast<QtHidContext *>(ctx);
}

QtSerialContext *asSerial(void *ctx)
{
    return static_cast<QtSerialContext *>(ctx);
}

QString hidPathOf(const op_device_info_t *device)
{
    return device != nullptr ? QString::fromUtf8(device->hid_path) : QString();
}

QString serialPathOf(const op_device_info_t *device)
{
    return device != nullptr ? QString::fromUtf8(device->serial_path) : QString();
}

int baudOf(const op_device_info_t *device)
{
    return (device != nullptr && device->default_baudrate > 0)
               ? static_cast<int>(device->default_baudrate)
               : 115200;
}

// ── HID backend ────────────────────────────────────────────────────────────

void *hid_create_context(const op_device_info_t *device)
{
    if (device == nullptr) {
        return nullptr;
    }
    const QString path = hidPathOf(device);
    std::unique_ptr<IHidIo> io = g_hidFactory ? g_hidFactory(path) : nullptr;
    if (io) {
        return new QtHidContext(path, std::move(io));
    }
    return new QtHidContext(device);
}

void hid_destroy_context(void *ctx)
{
    delete asHid(ctx);
}

op_status_t hid_open(void *ctx)
{
    if (ctx == nullptr) {
        return OP_STATUS_INVALID_ARGUMENT;
    }
    QtHidContext *c = asHid(ctx);
    if (c->isOpen()) {
        return OP_STATUS_BUSY;
    }
    return c->open() ? OP_STATUS_OK : OP_STATUS_IO_ERROR;
}

op_status_t hid_close(void *ctx)
{
    if (ctx == nullptr) {
        return OP_STATUS_INVALID_ARGUMENT;
    }
    QtHidContext *c = asHid(ctx);
    if (!c->isOpen()) {
        return OP_STATUS_UNINITIALIZED;
    }
    c->close();
    return OP_STATUS_OK;
}

op_status_t hid_send_feature(void *ctx, const uint8_t *report, size_t length)
{
    if (ctx == nullptr || report == nullptr) {
        return OP_STATUS_INVALID_ARGUMENT;
    }
    return asHid(ctx)->sendFeatureReport(report, length) ? OP_STATUS_OK : OP_STATUS_IO_ERROR;
}

op_status_t hid_get_feature(void *ctx, uint8_t *report, size_t capacity, size_t *outLength)
{
    if (ctx == nullptr || report == nullptr || outLength == nullptr) {
        return OP_STATUS_INVALID_ARGUMENT;
    }
    return asHid(ctx)->getFeatureReport(report, capacity, outLength) ? OP_STATUS_OK
                                                                    : OP_STATUS_IO_ERROR;
}

// ── Serial backend ─────────────────────────────────────────────────────────

void *serial_create_context(const op_device_info_t *device)
{
    if (device == nullptr) {
        return nullptr;
    }
    const QString path = serialPathOf(device);
    const int baud = baudOf(device);
    std::unique_ptr<ISerialIo> io = g_serialFactory ? g_serialFactory(path, baud) : nullptr;
    if (io) {
        return new QtSerialContext(path, baud, std::move(io));
    }
    return new QtSerialContext(device);
}

void serial_destroy_context(void *ctx)
{
    delete asSerial(ctx);
}

op_status_t serial_open(void *ctx)
{
    if (ctx == nullptr) {
        return OP_STATUS_INVALID_ARGUMENT;
    }
    QtSerialContext *c = asSerial(ctx);
    if (c->isOpen()) {
        return OP_STATUS_BUSY;
    }
    return c->open() ? OP_STATUS_OK : OP_STATUS_IO_ERROR;
}

op_status_t serial_close(void *ctx)
{
    if (ctx == nullptr) {
        return OP_STATUS_INVALID_ARGUMENT;
    }
    QtSerialContext *c = asSerial(ctx);
    if (!c->isOpen()) {
        return OP_STATUS_UNINITIALIZED;
    }
    c->close();
    return OP_STATUS_OK;
}

op_status_t serial_read(void *ctx, uint8_t *buffer, size_t capacity, size_t *outLength)
{
    if (ctx == nullptr || buffer == nullptr || outLength == nullptr) {
        return OP_STATUS_INVALID_ARGUMENT;
    }
    return asSerial(ctx)->read(buffer, capacity, outLength) ? OP_STATUS_OK : OP_STATUS_IO_ERROR;
}

op_status_t serial_write(void *ctx, const uint8_t *buffer, size_t length)
{
    if (ctx == nullptr || buffer == nullptr) {
        return OP_STATUS_INVALID_ARGUMENT;
    }
    return asSerial(ctx)->write(buffer, length) ? OP_STATUS_OK : OP_STATUS_IO_ERROR;
}

const op_platform_hid_backend_t kHidBackend = {
    &hid_create_context,
    &hid_destroy_context,
    &hid_open,
    &hid_close,
    &hid_send_feature,
    &hid_get_feature,
};

const op_platform_serial_backend_t kSerialBackend = {
    &serial_create_context,
    &serial_destroy_context,
    &serial_open,
    &serial_close,
    &serial_read,
    &serial_write,
};

op_platform_backends_t g_backends = { &kHidBackend, &kSerialBackend };

} // namespace

void qt_core_set_hid_io_factory(QtHidIoFactory factory)
{
    g_hidFactory = std::move(factory);
}

void qt_core_set_serial_io_factory(QtSerialIoFactory factory)
{
    g_serialFactory = std::move(factory);
}

const op_platform_hid_backend_t *qt_hid_backend()
{
    return &kHidBackend;
}

const op_platform_serial_backend_t *qt_serial_backend()
{
    return &kSerialBackend;
}

op_status_t qt_core_register_backends()
{
    return op_core_register_platform_backends(&g_backends);
}
