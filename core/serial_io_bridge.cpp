#include "serial_io_bridge.h"

SerialIoBridge::SerialIoBridge(ISerialEndpoint *endpoint, int baudRate)
    : m_endpoint(endpoint)
    , m_baudRate(baudRate > 0 ? baudRate : 115200)
{
}

bool SerialIoBridge::open(const QString &path, int baudRate)
{
    if (m_endpoint == nullptr) {
        return false;
    }
    return m_endpoint->attach(path, baudRate > 0 ? baudRate : m_baudRate);
}

void SerialIoBridge::close()
{
    if (m_endpoint != nullptr) {
        m_endpoint->detach();
    }
}

bool SerialIoBridge::isOpen() const
{
    return m_endpoint != nullptr && m_endpoint->isAttached();
}

bool SerialIoBridge::write(const uint8_t *buf, size_t len)
{
    if (m_endpoint == nullptr || !m_endpoint->isAttached()) {
        return false;
    }
    return m_endpoint->writeBytes(buf, len);
}

bool SerialIoBridge::read(uint8_t *buf, size_t capacity, size_t *outLen)
{
    if (outLen != nullptr) {
        *outLen = 0;
    }
    if (m_endpoint == nullptr || !m_endpoint->isAttached() || buf == nullptr) {
        return false;
    }
    const size_t n = m_endpoint->readBytes(buf, capacity);
    if (outLen != nullptr) {
        *outLen = n;
    }
    return true;
}
