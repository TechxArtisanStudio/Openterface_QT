#ifndef SERIAL_IO_BRIDGE_H
#define SERIAL_IO_BRIDGE_H

#include <QString>

#include "qt_serial_context.h"
#include "serial_endpoint.h"

/**
 * ISerialIo implementation that forwards Core transport traffic to an
 * application-owned serial endpoint (SerialPortManager's QSerialPort).
 *
 * This is what makes transport replacement feasible without a second open:
 * Core believes it owns the byte stream, while the port stays single-owner.
 */
class SerialIoBridge : public ISerialIo
{
public:
    explicit SerialIoBridge(ISerialEndpoint *endpoint, int baudRate = 115200);

    bool open(const QString &path, int baudRate) override;
    void close() override;
    bool isOpen() const override;

    bool write(const uint8_t *buf, size_t len) override;
    bool read(uint8_t *buf, size_t capacity, size_t *outLen) override;

private:
    ISerialEndpoint *m_endpoint;
    int m_baudRate;
};

#endif // SERIAL_IO_BRIDGE_H
