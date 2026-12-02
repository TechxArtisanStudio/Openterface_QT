#ifndef MOCK_SERIAL_IO_H
#define MOCK_SERIAL_IO_H

#include <cstring>

#include <QByteArray>
#include <QString>

#include "core/qt_serial_context.h"

class MockSerialIo : public ISerialIo
{
public:
    bool failOpen = false;
    bool failWrite = false;
    bool failRead = false;

    QString openedPath;
    int openedBaud = 0;
    QByteArray written;
    QByteArray receiveBuffer;

    bool open(const QString &path, int baudRate) override
    {
        if (failOpen) {
            return false;
        }
        openedPath = path;
        openedBaud = baudRate;
        m_open = true;
        return true;
    }

    void close() override { m_open = false; }

    bool isOpen() const override { return m_open; }

    bool write(const uint8_t *buf, size_t len) override
    {
        if (!m_open || failWrite || buf == nullptr) {
            return false;
        }
        written.append(reinterpret_cast<const char *>(buf), static_cast<int>(len));
        return true;
    }

    bool read(uint8_t *buf, size_t capacity, size_t *outLen) override
    {
        if (outLen != nullptr) {
            *outLen = 0;
        }
        if (!m_open || failRead || buf == nullptr) {
            return false;
        }
        const size_t n = qMin<size_t>(capacity, static_cast<size_t>(receiveBuffer.size()));
        std::memcpy(buf, receiveBuffer.constData(), n);
        receiveBuffer.remove(0, static_cast<int>(n));
        if (outLen != nullptr) {
            *outLen = n;
        }
        return true;
    }

private:
    bool m_open = false;
};

#endif // MOCK_SERIAL_IO_H
