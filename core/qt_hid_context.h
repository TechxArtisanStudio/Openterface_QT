#ifndef QT_HID_CONTEXT_H
#define QT_HID_CONTEXT_H

#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>

#include <QString>

#include "openterface/device.h"

/**
 * Platform-neutral HID feature-report I/O seam.
 * Production code uses PlatformHidIo; tests inject a mock.
 */
class IHidIo
{
public:
    virtual ~IHidIo() = default;

    virtual bool open(const QString &path) = 0;
    virtual void close() = 0;
    virtual bool isOpen() const = 0;

    virtual bool writeFeature(const uint8_t *buf, size_t len) = 0;
    virtual bool readFeature(uint8_t *buf, size_t capacity, size_t *outLen) = 0;
};

/**
 * HID backend context passed to Openterface_Core via op_platform_hid_backend_t.
 * Owns an IHidIo (platform implementation by default).
 */
class QtHidContext
{
public:
    explicit QtHidContext(const op_device_info_t *device);
    QtHidContext(const QString &path, std::unique_ptr<IHidIo> io);
    ~QtHidContext();

    QtHidContext(const QtHidContext &) = delete;
    QtHidContext &operator=(const QtHidContext &) = delete;

    bool open();
    void close();
    bool isOpen() const;

    bool sendFeatureReport(const uint8_t *buf, size_t len);
    bool getFeatureReport(uint8_t *buf, size_t capacity, size_t *outLen);

    QString path() const;

private:
    QString m_path;
    std::unique_ptr<IHidIo> m_io;
    mutable std::mutex m_mutex;
};

#endif // QT_HID_CONTEXT_H
