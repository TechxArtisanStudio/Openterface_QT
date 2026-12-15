#include "qt_serial_context.h"

#include <algorithm>

#include <QSerialPort>

namespace {

constexpr int kDefaultBaudRate = 115200;

class QSerialIo : public ISerialIo
{
public:
    ~QSerialIo() override { close(); }

    bool open(const QString &path, int baudRate) override
    {
        close();
        m_port.setPortName(path);
        if (!m_port.open(QIODevice::ReadWrite)) {
            return false;
        }
        if (!m_port.setBaudRate(baudRate)) {
            m_port.close();
            return false;
        }
        m_port.clear();
        return true;
    }

    void close() override
    {
        if (m_port.isOpen()) {
            m_port.close();
        }
    }

    bool isOpen() const override { return m_port.isOpen(); }

    bool write(const uint8_t *buf, size_t len) override
    {
        if (!m_port.isOpen() || buf == nullptr || len == 0) {
            return false;
        }
        qint64 written = m_port.write(reinterpret_cast<const char *>(buf),
                                      static_cast<qint64>(len));
        if (written != static_cast<qint64>(len)) {
            return false;
        }
        return m_port.waitForBytesWritten(1000);
    }

    bool read(uint8_t *buf, size_t capacity, size_t *outLen) override
    {
        if (outLen != nullptr) {
            *outLen = 0;
        }
        if (!m_port.isOpen() || buf == nullptr || capacity == 0) {
            return false;
        }
        qint64 n = m_port.read(reinterpret_cast<char *>(buf), static_cast<qint64>(capacity));
        if (n < 0) {
            return false;
        }
        if (outLen != nullptr) {
            *outLen = static_cast<size_t>(n);
        }
        return true;
    }

private:
    QSerialPort m_port;
};

} // namespace

QtSerialContext::QtSerialContext(const op_device_info_t *device)
    : QtSerialContext(device != nullptr ? QString::fromUtf8(device->serial_path) : QString(),
                      (device != nullptr && device->default_baudrate > 0)
                          ? static_cast<int>(device->default_baudrate)
                          : kDefaultBaudRate,
                      std::make_unique<QSerialIo>())
{
}

QtSerialContext::QtSerialContext(const QString &path, int baudRate, std::unique_ptr<ISerialIo> io)
    : m_path(path)
    , m_baudRate(baudRate > 0 ? baudRate : kDefaultBaudRate)
    , m_io(std::move(io))
{
}

QtSerialContext::~QtSerialContext() = default;

bool QtSerialContext::open()
{
    std::lock_guard<std::mutex> lock(m_mutex);
    if (!m_io) {
        return false;
    }
    if (m_io->isOpen()) {
        return true;
    }
    return m_io->open(m_path, m_baudRate);
}

void QtSerialContext::close()
{
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_io) {
        m_io->close();
    }
}

bool QtSerialContext::isOpen() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_io && m_io->isOpen();
}

bool QtSerialContext::write(const uint8_t *buf, size_t len)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    if (!m_io || !m_io->isOpen()) {
        return false;
    }
    return m_io->write(buf, len);
}

bool QtSerialContext::read(uint8_t *buf, size_t capacity, size_t *outLen)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    if (!m_io || !m_io->isOpen()) {
        return false;
    }
    return m_io->read(buf, capacity, outLen);
}

QString QtSerialContext::path() const
{
    return m_path;
}
