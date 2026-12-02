#ifndef MOCK_HID_IO_H
#define MOCK_HID_IO_H

#include <cstring>

#include <QByteArray>
#include <QString>

#include "core/qt_hid_context.h"

class MockHidIo : public IHidIo
{
public:
    bool failOpen = false;
    bool failWrite = false;
    bool failRead = false;

    QString openedPath;
    QByteArray lastWrite;
    QByteArray readResponse;

    bool open(const QString &path) override
    {
        if (failOpen) {
            return false;
        }
        openedPath = path;
        m_open = true;
        return true;
    }

    void close() override { m_open = false; }

    bool isOpen() const override { return m_open; }

    bool writeFeature(const uint8_t *buf, size_t len) override
    {
        if (!m_open || failWrite || buf == nullptr) {
            return false;
        }
        lastWrite = QByteArray(reinterpret_cast<const char *>(buf), static_cast<int>(len));
        return true;
    }

    bool readFeature(uint8_t *buf, size_t capacity, size_t *outLen) override
    {
        if (outLen != nullptr) {
            *outLen = 0;
        }
        if (!m_open || failRead || buf == nullptr) {
            return false;
        }
        const size_t n = qMin<size_t>(capacity, static_cast<size_t>(readResponse.size()));
        std::memcpy(buf, readResponse.constData(), n);
        if (outLen != nullptr) {
            *outLen = n;
        }
        return true;
    }

private:
    bool m_open = false;
};

#endif // MOCK_HID_IO_H
