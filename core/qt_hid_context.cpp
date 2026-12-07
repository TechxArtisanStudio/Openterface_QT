#include "qt_hid_context.h"

#include <algorithm>
#include <vector>

#include <QLoggingCategory>
#include <QString>

Q_LOGGING_CATEGORY(log_qt_hid_io, "opf.core.hid.io")

#ifdef _WIN32
#include <windows.h>
extern "C" {
#include <hidsdi.h>
}
#else
#include <fcntl.h>
#include <sys/ioctl.h>
#include <unistd.h>
#include <linux/hidraw.h>
#endif

namespace {

class PlatformHidIo : public IHidIo
{
public:
    ~PlatformHidIo() override { close(); }

    bool open(const QString &path) override
    {
        close();
#ifdef _WIN32
        std::wstring wpath = path.toStdWString();
        if (wpath.rfind(L"\\\\?\\", 0) != 0) {
            wpath = L"\\\\?\\" + wpath;
        }
        // Match the proven legacy transport: GENERIC_READ only (GENERIC_WRITE
        // makes the HID class driver hold the write channel exclusively and
        // feature-report IOCTLs stop being ACKed) and an overlapped handle.
        HANDLE h = CreateFileW(wpath.c_str(),
                               GENERIC_READ,
                               FILE_SHARE_READ | FILE_SHARE_WRITE,
                               nullptr, OPEN_EXISTING,
                               FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OVERLAPPED,
                               nullptr);
        if (h == INVALID_HANDLE_VALUE) {
            qCWarning(log_qt_hid_io) << "CreateFileW failed for" << path
                                     << "error:" << GetLastError();
            return false;
        }
        m_handle = h;
        return true;
#else
        int fd = ::open(path.toLocal8Bit().constData(), O_RDWR | O_CLOEXEC);
        if (fd < 0) {
            return false;
        }
        m_fd = fd;
        return true;
#endif
    }

    void close() override
    {
#ifdef _WIN32
        if (m_handle != INVALID_HANDLE_VALUE) {
            CloseHandle(m_handle);
            m_handle = INVALID_HANDLE_VALUE;
        }
#else
        if (m_fd >= 0) {
            ::close(m_fd);
            m_fd = -1;
        }
#endif
    }

    bool isOpen() const override
    {
#ifdef _WIN32
        return m_handle != INVALID_HANDLE_VALUE;
#else
        return m_fd >= 0;
#endif
    }

    bool writeFeature(const uint8_t *buf, size_t len) override
    {
        if (!isOpen() || buf == nullptr || len == 0) {
            return false;
        }
#ifdef _WIN32
        for (int attempt = 0; attempt < 2; ++attempt) {
            if (HidD_SetFeature(m_handle, const_cast<uint8_t *>(buf), static_cast<ULONG>(len))) {
                return true;
            }
            const DWORD err = GetLastError();
            if (err == ERROR_DEVICE_NOT_CONNECTED) {
                break;
            }
        }
        qCWarning(log_qt_hid_io) << "HidD_SetFeature failed, error:" << GetLastError()
                                 << "len:" << len;
        return false;
#else
        std::vector<uint8_t> report(buf, buf + len);
        return ioctl(m_fd, HIDIOCSFEATURE(len), report.data()) >= 0;
#endif
    }

    bool readFeature(uint8_t *buf, size_t capacity, size_t *outLen) override
    {
        if (outLen != nullptr) {
            *outLen = 0;
        }
        if (!isOpen() || buf == nullptr || capacity == 0) {
            return false;
        }
#ifdef _WIN32
        // HidD_GetFeature fills the caller-provided report buffer; it does not
        // report a length, so the whole capacity is returned.
        std::vector<uint8_t> report(capacity);
        bool ok = HidD_GetFeature(m_handle, report.data(), static_cast<ULONG>(capacity)) != FALSE;
        if (!ok) {
            const DWORD err = GetLastError();
            // Same fallback as the legacy transport: retry with explicit report ids.
            for (uint8_t rid : {uint8_t(0x00), uint8_t(0x01)}) {
                report.assign(capacity, 0);
                report[0] = rid;
                if (HidD_GetFeature(m_handle, report.data(), static_cast<ULONG>(capacity))) {
                    ok = true;
                    qCDebug(log_qt_hid_io) << "GetFeature succeeded with fallback report id" << rid;
                    break;
                }
            }
            if (!ok) {
                qCWarning(log_qt_hid_io) << "HidD_GetFeature failed, error:" << err
                                         << "len:" << capacity;
                return false;
            }
        }
        std::copy(report.begin(), report.end(), buf);
        if (outLen != nullptr) {
            *outLen = capacity;
        }
        return true;
#else
        std::vector<uint8_t> report(capacity);
        int rc = ioctl(m_fd, HIDIOCGFEATURE(capacity), report.data());
        if (rc < 0) {
            return false;
        }
        size_t n = static_cast<size_t>(rc);
        if (n > capacity) {
            n = capacity;
        }
        std::copy(report.begin(), report.begin() + static_cast<std::ptrdiff_t>(n), buf);
        if (outLen != nullptr) {
            *outLen = n;
        }
        return true;
#endif
    }

private:
#ifdef _WIN32
    HANDLE m_handle{INVALID_HANDLE_VALUE};
#else
    int m_fd{-1};
#endif
};

} // namespace

QtHidContext::QtHidContext(const op_device_info_t *device)
    : QtHidContext(device != nullptr ? QString::fromUtf8(device->hid_path) : QString(),
                   std::make_unique<PlatformHidIo>())
{
}

QtHidContext::QtHidContext(const QString &path, std::unique_ptr<IHidIo> io)
    : m_path(path)
    , m_io(std::move(io))
{
}

QtHidContext::~QtHidContext() = default;

bool QtHidContext::open()
{
    std::lock_guard<std::mutex> lock(m_mutex);
    if (!m_io) {
        return false;
    }
    if (m_io->isOpen()) {
        return true;
    }
    return m_io->open(m_path);
}

void QtHidContext::close()
{
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_io) {
        m_io->close();
    }
}

bool QtHidContext::isOpen() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_io && m_io->isOpen();
}

bool QtHidContext::sendFeatureReport(const uint8_t *buf, size_t len)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    if (!m_io || !m_io->isOpen()) {
        return false;
    }
    return m_io->writeFeature(buf, len);
}

bool QtHidContext::getFeatureReport(uint8_t *buf, size_t capacity, size_t *outLen)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    if (!m_io || !m_io->isOpen()) {
        return false;
    }
    return m_io->readFeature(buf, capacity, outLen);
}

QString QtHidContext::path() const
{
    return m_path;
}
