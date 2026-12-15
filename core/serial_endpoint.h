#ifndef SERIAL_ENDPOINT_H
#define SERIAL_ENDPOINT_H

#include <cstddef>

#include <QString>

/**
 * Byte-level serial endpoint owned by the application.
 *
 * SerialPortManager implements this over its single QSerialPort connection;
 * tests provide stubs. attach()/detach() only bind to an existing connection —
 * they must never open or close the underlying port (Core must not double-open).
 */
class ISerialEndpoint
{
public:
    virtual ~ISerialEndpoint() = default;

    virtual bool attach(const QString &path, int baudRate) = 0;
    virtual void detach() = 0;
    virtual bool isAttached() const = 0;

    /** Write raw bytes (no checksum is added here). Must be thread-safe. */
    virtual bool writeBytes(const uint8_t *buf, size_t len) = 0;

    /** Pop up to @p capacity buffered bytes. Returns bytes popped. */
    virtual size_t readBytes(uint8_t *buf, size_t capacity) = 0;
};

#endif // SERIAL_ENDPOINT_H
