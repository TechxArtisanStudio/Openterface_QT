#ifndef STUB_SERIAL_ENDPOINT_H
#define STUB_SERIAL_ENDPOINT_H

#include <cstring>

#include <QByteArray>
#include <QString>

#include "core/serial_endpoint.h"

/**
 * Test double for ISerialEndpoint (stand-in for SerialPortManager's connection).
 * Tracks attach/detach and never performs a real port open.
 */
class StubSerialEndpoint : public ISerialEndpoint
{
public:
    int attachCalls = 0;
    int detachCalls = 0;
    int portOpenCalls = 0; // must stay 0: Core must not open a second port

    QString attachedPath;
    int attachedBaud = 0;
    bool failWrite = false;

    QByteArray written;
    QByteArray receiveBuffer;

    bool attach(const QString &path, int baudRate) override
    {
        ++attachCalls;
        attachedPath = path;
        attachedBaud = baudRate;
        m_attached = true;
        return true;
    }

    void detach() override
    {
        ++detachCalls;
        m_attached = false;
    }

    bool isAttached() const override { return m_attached; }

    bool writeBytes(const uint8_t *buf, size_t len) override
    {
        if (!m_attached || failWrite || buf == nullptr) {
            return false;
        }
        written.append(reinterpret_cast<const char *>(buf), static_cast<int>(len));
        return true;
    }

    size_t readBytes(uint8_t *buf, size_t capacity) override
    {
        if (!m_attached || buf == nullptr || capacity == 0) {
            return 0;
        }
        const size_t n =
            qMin<size_t>(capacity, static_cast<size_t>(receiveBuffer.size()));
        std::memcpy(buf, receiveBuffer.constData(), n);
        receiveBuffer.remove(0, static_cast<int>(n));
        return n;
    }

private:
    bool m_attached = false;
};

#endif // STUB_SERIAL_ENDPOINT_H
