#ifndef QT_SERIAL_CONTEXT_H
#define QT_SERIAL_CONTEXT_H

#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>

#include <QString>

#include "openterface/device.h"

/**
 * Platform-neutral serial I/O seam.
 * Production code uses QSerialIo (QSerialPort); tests inject a mock.
 */
class ISerialIo
{
public:
    virtual ~ISerialIo() = default;

    virtual bool open(const QString &path, int baudRate) = 0;
    virtual void close() = 0;
    virtual bool isOpen() const = 0;

    virtual bool write(const uint8_t *buf, size_t len) = 0;
    /** Read currently available bytes (non-blocking). Returns false on I/O error. */
    virtual bool read(uint8_t *buf, size_t capacity, size_t *outLen) = 0;
};

/**
 * Serial backend context passed to Openterface_Core via op_platform_serial_backend_t.
 */
class QtSerialContext
{
public:
    explicit QtSerialContext(const op_device_info_t *device);
    QtSerialContext(const QString &path, int baudRate, std::unique_ptr<ISerialIo> io);
    ~QtSerialContext();

    QtSerialContext(const QtSerialContext &) = delete;
    QtSerialContext &operator=(const QtSerialContext &) = delete;

    bool open();
    void close();
    bool isOpen() const;

    bool write(const uint8_t *buf, size_t len);
    bool read(uint8_t *buf, size_t capacity, size_t *outLen);

    QString path() const;

private:
    QString m_path;
    int m_baudRate;
    std::unique_ptr<ISerialIo> m_io;
    mutable std::mutex m_mutex;
};

#endif // QT_SERIAL_CONTEXT_H
