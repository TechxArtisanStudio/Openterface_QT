#include "videohid.h"

#include <QDebug>
#include <QDir>
#include <QTimer>
#include <QElapsedTimer>
#include <atomic>
#include <QThread>
#include <QLoggingCategory>
#include <QMutexLocker>
#include <QRegularExpression>
#include <QFile>
#include <QFileInfo>
#include <QNetworkAccessManager>
#include <QNetworkRequest>
#include <QNetworkReply>
#include <QEventLoop>
#include <QPointer>
#include <QCoreApplication>
#include <QtConcurrent>
#include "firmware/FirmwareNetworkClient.h"

#include "firmwareoperationmanager.h"
#include "ms2109.h"
#include "ms2109s.h"
#include "ms2130s.h"
#include "firmwarewriter.h"
#include "firmwarereader.h"
#include "../global.h"
#include "../device/DeviceManager.h"
#include "../device/HotplugMonitor.h"
#include "../device/DeviceLifecycleManager.h"
#include "../host/HostManager.h"
#include "../ui/globalsetting.h"
#include "../device/platform/AbstractPlatformDeviceManager.h"
#include "videohidchip.h"
#include "detection/ChipDetector.h"
#ifdef USE_OPENTERFACE_CORE
#include "ChipRegisterAdapter.h"
#include <openterface/chip.h>
#endif
#include "transport/WindowsHIDTransport.h"
#include "transport/LinuxHIDTransport.h"

#include "log/opflogging.h"

OPF_LOGGING_CATEGORY(log_hid_detect, "opf.core.hid.detect")
OPF_LOGGING_CATEGORY(log_hid_poll, "opf.core.hid.poll")
OPF_LOGGING_CATEGORY(log_hid_firmware, "opf.core.hid.firmware")
OPF_LOGGING_CATEGORY(log_hid_device, "opf.core.hid.device")

VideoHid::VideoHid(QObject *parent) : QObject(parent), m_inTransaction(false) {
    // Initialize current device tracking
    setCurrentHIDIdentity(QString(), QString());

    // Connect to DeviceLifecycleManager for centralized hotplug management (Phase 3 migration)
    {
        auto& lifecycle = DeviceLifecycleManager::getInstance();

        // shouldConnectHID → switchToHIDDeviceByPortChain, report result
        connect(&lifecycle, &DeviceLifecycleManager::shouldConnectHid,
            this, [this](const QString& sessionKey, const QString& portChain) {
                qCInfo(log_hid_device) << "[Lifecycle] shouldConnectHid:"
                                       << "session=" << sessionKey << "portChain=" << portChain;
                bool success = switchToHIDDeviceByPortChain(portChain);
                if (success) {
                    qCInfo(log_hid_device) << "[Lifecycle] HID connected for session" << sessionKey;
                    DeviceLifecycleManager::getInstance().notifyInterfaceConnected(
                        sessionKey, InterfaceType::Hid);
                } else {
                    qCWarning(log_hid_device) << "[Lifecycle] HID connect failed for session" << sessionKey;
                    DeviceLifecycleManager::getInstance().notifyInterfaceFailed(
                        sessionKey, InterfaceType::Hid, "switchToHIDDeviceByPortChain failed");
                }
            });

        // shouldDisconnectHID → stop HID, report
        connect(&lifecycle, &DeviceLifecycleManager::shouldDisconnectHid,
            this, [this](const QString& sessionKey) {
                qCInfo(log_hid_device) << "[Lifecycle] shouldDisconnectHid for session" << sessionKey;
                if (m_inTransaction) {
                    endTransaction();
                }
                setCurrentHIDIdentity(QString(), QString());
                DeviceLifecycleManager::getInstance().notifyInterfaceDisconnected(
                    sessionKey, InterfaceType::Hid);
            });

        // shouldReleaseHidState → release stuck keys and mouse buttons on the target
        connect(&lifecycle, &DeviceLifecycleManager::shouldReleaseHidState,
            this, [this](const QString& sessionKey) {
                qCInfo(log_hid_device) << "[Lifecycle] shouldReleaseHidState for session" << sessionKey;
                HostManager::getInstance().getKeyboardManager().releaseAllKeys();
                HostManager::getInstance().getMouseManager().releaseAllButtons();
            });

        qCInfo(log_hid_device) << "VideoHid connected to DeviceLifecycleManager";
    }

    // NOTE: Old hotplug monitor connection disabled — DeviceLifecycleManager handles this now.
    // connectToHotplugMonitor();

    // Create the platform-specific transport (owns device handle and all HID I/O).
#ifdef _WIN32
    m_deviceTransport = std::make_unique<WindowsHIDTransport>(this);
#elif __linux__
    m_deviceTransport = std::make_unique<LinuxHIDTransport>(this);
#endif

    // Create firmware operation manager (used by loadFirmwareToEeprom).
    m_firmwareOpManager = new FirmwareOperationManager(this, ADDR_EEPROM, this);
}

VideoHid::~VideoHid() {
    // Fast exit if already cleaned up to prevent redundant work
    if (!m_pollingThread && !m_inTransaction) {
        return;
    }
    
    // Ensure we disconnect from hotplug monitor prior to stopping to avoid callbacks into a destroyed object
    disconnectFromHotplugMonitor();
    // Ensure we stop polling and close any open device before destruction
    stop();
}

FirmwareOperationManager* VideoHid::getFirmwareOperationManager() const {
    return m_firmwareOpManager;
}

// PollingThread::run() implementation
void VideoHid::PollingThread::run() {
    qCDebug(log_hid_poll) << "PollingThread started with interval (ms):" << m_intervalMs;
    while (m_running) {
        if (m_owner) {
            try {
                m_owner->pollDeviceStatus();
            } catch (...) {
                qCWarning(log_hid_poll) << "Exception in PollingThread while calling pollDeviceStatus";
            }
        }
        // Use interruptible sleep for faster shutdown response
        int remainingSleep = m_intervalMs;
        const int sleepChunk = 100; // 100ms chunks
        while (m_running && remainingSleep > 0) {
            int actualSleep = qMin(sleepChunk, remainingSleep);
            QThread::msleep(actualSleep);
            remainingSleep -= actualSleep;
        }
    }
    qCDebug(log_hid_poll) << "PollingThread stopping";
}

std::shared_ptr<VideoChip> VideoHid::chipSnapshot() const {
    QMutexLocker locker(&m_chipMutex);
    return m_chipImpl;
}

Ms2130sChip* VideoHid::getMs2130sChip() const {
    QMutexLocker locker(&m_chipMutex);
    return dynamic_cast<Ms2130sChip*>(m_chipImpl.get());
}

// Detect chipset type based on VID/PID from the HID device path.
void VideoHid::detectChipType() {
    // Read previous chip type under mutex for thread safety
    VideoChipType previousChipType;
    {
        QMutexLocker locker(&m_chipMutex);
        previousChipType = m_chipType;
    }

    // Snapshot the identity once: reading the members directly here raced with
    // the hotplug and switch paths rewriting them.
    const QString devicePath = currentHIDDevicePath();
    const QString portChain = currentHIDPortChain();

    qCDebug(log_hid_detect) << "Detecting chip type from device path:" << devicePath;
    qCDebug(log_hid_detect) << "Current port chain:" << portChain;

    // Detect chip type first (may do USB I/O), then swap under the chip mutex.
    // The mutex serializes this swap with other threads so the polling
    // thread never dereferences a deleted chip object (use-after-free -> SEGV).
    VideoChipType detectedType = ChipDetector::detect(devicePath, portChain);

    // If detection fails, preserve the last known good chip type.
    if (detectedType == VideoChipType::UNKNOWN && previousChipType != VideoChipType::UNKNOWN) {
        qCDebug(log_hid_detect) << "ChipDetector returned UNKNOWN - keeping previous chip type";
        detectedType = previousChipType;
    }

    // Build the new chip outside the lock; construction may do its own work.
    auto newChip = ChipDetector::createChip(detectedType, this);

    // Wire a default no-op progress tracker for Ms2130sChip firmware writes.
    // The actual per-write callback is injected via writeEeprom() at write time.
    if (auto* ms2130s = dynamic_cast<Ms2130sChip*>(newChip.get())) {
        ms2130s->onChunkWritten = [this](quint32 n) {
            written_size = n;
        };
    }

    // Atomic swap under the chip mutex: callers holding a chipSnapshot() keep
    // the old chip alive until their in-flight read/write finishes; new callers
    // pick up the new chip. Never a dangling pointer.
    {
        QMutexLocker locker(&m_chipMutex);
        m_chipImpl = std::move(newChip);
        m_chipType = detectedType;
    }

#ifdef USE_OPENTERFACE_CORE
    // The HID path may have changed (hotplug); rebind Core I/O lazily.
    resetCoreRegisterAdapter();
#endif

    const auto chip = chipSnapshot();
    const VideoChipType currentType = getChipType();
    if (!chip)
        qCDebug(log_hid_detect) << "Unknown chipset - no chip implementation created for:" << devicePath;

    if (previousChipType != detectedType) {
        auto chipName = [](VideoChipType t) -> const char* {
            switch (t) {
            case VideoChipType::MS2109:  return "MS2109";
            case VideoChipType::MS2109S: return "MS2109S";
            case VideoChipType::MS2130S: return "MS2130S";
            default:                     return "Unknown";
            }
        };
        qCDebug(log_hid_detect) << "Chip type changed from" << chipName(previousChipType)
                              << "to" << chipName(currentType);
    }
}

// Thread-safe accessor for chip type
VideoChipType VideoHid::getChipType() const {
    QMutexLocker locker(&m_chipMutex);
    return m_chipType;
}

// Thread-safe accessor for chip implementation
VideoChip* VideoHid::getChipImpl() const {
    QMutexLocker locker(&m_chipMutex);
    return m_chipImpl.get();
}

// Update the start method to keep HID device continuously open
void VideoHid::start() {
    qCDebug(log_hid_device) << "Starting VideoHid monitoring...";

    // Prevent multiple starts
    if (m_pollingThread) {
        qCDebug(log_hid_device) << "VideoHid already started, ignoring duplicate start call";
        return;
    }
    
    // Initialize current device tracking from global settings
    QString currentPortChain = GlobalSetting::instance().getOpenterfacePortChain();
    if (!currentPortChain.isEmpty()) {
        setCurrentHIDPortChain(currentPortChain);
        QString hidPath = findMatchingHIDDevice(currentPortChain);

        // Set the current HID device path and detect chip type
        if (!hidPath.isEmpty()) {
            setCurrentHIDDevicePath(hidPath);
            detectChipType();
            qCDebug(log_hid_detect) << "Initialized HID device with port chain:" << currentPortChain
                                 << "device path:" << hidPath;
        }
    }

    if (!currentHIDDevicePath().isEmpty()) {
        // Do not block UI thread with firmware read in startup
        (void)QtConcurrent::run([this]() {
            std::string captureCardFirmwareVersion = getFirmwareVersion();
            qCDebug(log_hid_firmware) << "Firmware VERSION async:" << QString::fromStdString(captureCardFirmwareVersion);
            GlobalVar::instance().setCaptureCardFirmwareVersion(captureCardFirmwareVersion);
        });
    } else {
        qCDebug(log_hid_firmware) << "No HID device path available at start; skipping immediate firmware/SPDIF load";
    }

    // Open HID device once and keep it open for continuous monitoring
    if (!beginTransaction()) {
        qCWarning(log_hid_device) << "Failed to open HID device for continuous monitoring";
        return;
    }

    // Reduced stabilization delay: 50ms instead of 500ms
    // The PollingThread's startupRetryCount handles any initial failures
    qCDebug(log_hid_poll) << "Brief device stabilization (50ms) before starting polling thread...";
    QThread::msleep(50);

    // Sync software state with physical hardware switch at startup. Only do
    // this when the register read actually succeeded - a failed read looks
    // like "switch on host" and would otherwise force the mux to host.
    bool physicalSwitchOnTarget = false;
    if (readGpio0(physicalSwitchOnTarget)) {
        qCInfo(log_hid_device) << "Startup sync: physical switch (GPIO0) is on"
                               << (physicalSwitchOnTarget ? "target" : "host")
                               << "- syncing SPDIFOUT to match";

        // Initialize tracking variable to actual hardware state
        isHardSwitchOnTarget = physicalSwitchOnTarget;

        // Sync SPDIFOUT register to match physical switch position
        // This ensures USB is routed to the correct side as indicated by the physical switch
        setSpdifout(physicalSwitchOnTarget);

        // Emit signal to update UI toggle switch to match physical switch
        if (eventCallback) {
            emit gpio0StatusChanged(physicalSwitchOnTarget);
        }
    } else {
        qCWarning(log_hid_device) << "Startup sync skipped: GPIO0 read failed, leaving SPDIFOUT untouched";
    }

    // Log the detected chip type
    const auto chip = chipSnapshot();
    qCDebug(log_hid_poll) << "Starting polling thread with chip type:" << (chip ? chip->name() : QString("Unknown"));
    // Start the polling thread to get the HDMI connection status every m_pollIntervalMs
    m_pollingThread = new PollingThread(this, m_pollIntervalMs);
    m_pollingThread->start();
}

void VideoHid::stop() {
    qCDebug(log_hid_poll)  << "Stopping VideoHid polling thread.";
    if (m_pollingThread) {
        m_pollingThread->stop();
        m_pollingThread->quit();
        // PollingThread's run() checks m_running every 100ms, so it should exit quickly.
        // Wait up to 5 seconds for graceful shutdown.
        if (!m_pollingThread->wait(5000)) {
            qCWarning(log_hid_poll) << "Polling thread did not stop within 5 seconds!"
                                    << "This may indicate a USB I/O deadlock. Device may need replug.";
            // Don't terminate - let the thread leak rather than risk corruption
            // The thread will be cleaned up when the process exits
        } else {
            delete m_pollingThread;
        }
        m_pollingThread = nullptr;
    }

    // Close the HID device when stopping
    endTransaction();
    // Reset chip implementation and type to force re-detection on next start
    {
        QMutexLocker locker(&m_chipMutex);
        m_chipImpl.reset();
        m_chipType = VideoChipType::UNKNOWN;
    }
    qCDebug(log_hid_device)  << "VideoHid stopped successfully and chip state cleared.";
}

void VideoHid::stopPollingOnly() {
    qCDebug(log_hid_poll)  << "Stopping VideoHid polling thread but keeping HID connection for firmware update.";
    if (m_pollingThread) {
        qCDebug(log_hid_poll) << "Signaling polling thread to stop...";
        m_pollingThread->stop();

        qCDebug(log_hid_poll) << "Quitting polling thread...";
        m_pollingThread->quit();

        qCDebug(log_hid_poll) << "Waiting for polling thread to finish...";
        // PollingThread's run() checks m_running every 100ms, so it should exit quickly.
        // Wait up to 5 seconds for graceful shutdown.
        if (!m_pollingThread->wait(5000)) {
            qCWarning(log_hid_poll) << "Polling thread did not stop within 5 seconds!"
                                    << "This may indicate a USB I/O deadlock. Device may need replug.";
            // Don't terminate - let the thread leak rather than risk corruption
        } else {
            qCDebug(log_hid_poll) << "Deleting polling thread...";
            delete m_pollingThread;
            qCDebug(log_hid_poll) << "Polling thread deleted successfully";
        }
        m_pollingThread = nullptr;
    } else {
        qCDebug(log_hid_poll) << "No polling thread to stop";
    }
    // Keep HID connection open for firmware update
    // Do NOT call endTransaction() or reset chip state
    qCDebug(log_hid_firmware)  << "VideoHid polling stopped, HID connection maintained for firmware update.";
}

// Poll device status previously implemented inline in the timer lambda
void VideoHid::pollDeviceStatus() {
    // Early exit if flash operation in progress - prevents contention during firmware write
    if (m_flashInProgress.load(std::memory_order_acquire)) {
        qCDebug(log_hid_poll) << "Skipping poll - flash operation in progress";
        return;
    }

    // Device is already open - no need for beginTransaction/endTransaction
    try {
        // Read current physical switch position from GPIO0 register. A failed
        // read must not be taken as "switch is on host": readRegisterSafe()
        // used to return 0 on failure, so one glitchy read right after a
        // software switch was written back as a host switch.
        bool currentSwitchOnTarget = false;
        const bool gpio0Valid = readGpio0(currentSwitchOnTarget);

        // Check if physical switch position has changed
        if (gpio0Valid && currentSwitchOnTarget != isHardSwitchOnTarget) {
            // Confirm the change before acting on it. The GPIO0 read is
            // unreliable on the first hardware revisions; acting on a single
            // sample makes the mux flip back a second after a software switch.
            QThread::msleep(150);
            bool confirmOnTarget = false;
            if (!readGpio0(confirmOnTarget) || confirmOnTarget != currentSwitchOnTarget) {
                qCDebug(log_hid_poll) << "GPIO0 reported" << (currentSwitchOnTarget ? "target" : "host")
                                      << "once, ignoring (unstable reading)";
            } else {
                qCInfo(log_hid_device) << "Physical switch detected: changed from"
                                       << (isHardSwitchOnTarget ? "target" : "host")
                                       << "to" << (currentSwitchOnTarget ? "target" : "host")
                                       << "- syncing SPDIFOUT register";

                // Sync the SPDIFOUT register to match the physical switch position
                handleSpdifToggle(currentSwitchOnTarget);

                // Update our tracking of the last known physical switch state
                isHardSwitchOnTarget = currentSwitchOnTarget;

                // Emit signal to update UI toggle switch
                if (eventCallback) {
                    emit gpio0StatusChanged(currentSwitchOnTarget);
                }
            }
        }

        // Track HDMI input state every cycle so UI code can rely on the
        // poller instead of issuing its own USB reads.
        bool hdmiNow = isHdmiConnected();
        bool previous = m_lastHdmiConnected.exchange(hdmiNow);
        if (previous != hdmiNow) {
            qCDebug(log_hid_poll) << "HDMI input status changed:" << (hdmiNow ? "connected" : "disconnected");
            emit hdmiInputStatusChanged(hdmiNow);
        }

        if (eventCallback) {
            VideoHidResolutionInfo info = getInputStatus();
            normalizeResolution(info);

            float aspectRatio = info.height ? static_cast<float>(info.width) / info.height : 0;
            GlobalVar::instance().setInputAspectRatio(aspectRatio);

            if (info.hdmiConnected) {
                if (GlobalVar::instance().getInputWidth() != static_cast<int>(info.width) || GlobalVar::instance().getInputHeight() != static_cast<int>(info.height)) {
                    qCDebug(log_hid_poll).nospace() << "Resolution changed from "
                                         << GlobalVar::instance().getInputWidth() << "x" << GlobalVar::instance().getInputHeight()
                                         << " to " << info.width << "x" << info.height;
                    emit inputResolutionChanged(GlobalVar::instance().getInputWidth(), GlobalVar::instance().getInputHeight(), info.width, info.height);
                }
                qCDebug(log_hid_poll) << "Emitting resolution update - Width:" << info.width << "Height:" << info.height << "FPS:" << info.fps << "PixelClock:" << info.pixclk << "MHz";
                emit resolutionChangeUpdate(static_cast<int>(info.width), static_cast<int>(info.height), info.fps, info.pixclk);
            } else {
                emit resolutionChangeUpdate(0, 0, 0, 0);
            }
        }
    }
    catch (...) {
        qCDebug(log_hid_poll)  << "Exception occurred during timer processing";
    }
}

void VideoHid::setEventCallback(StatusEventCallback* callback) {
    eventCallback = callback;
}

// Slot: perform a write to EEPROM in the VideoHid thread context and return success
bool VideoHid::performWriteEeprom(quint16 address, const QByteArray &data)
{
    qCDebug(log_hid_device) << "performWriteEeprom called in thread:" << QThread::currentThread();
    return writeEeprom(address, data);
}

// Slot scheduled to run in VideoHid's thread when a device is unplugged
void VideoHid::handleScheduledDisconnect(const QString &oldPath)
{
    qCDebug(log_hid_device) << "handleScheduledDisconnect running in thread:" << QThread::currentThread();
    stop();
    emit hidDeviceDisconnected(oldPath);
}

// Slot scheduled to run in VideoHid's thread when a new device is plugged in
void VideoHid::handleScheduledConnect()
{
    qCDebug(log_hid_device) << "handleScheduledConnect running in thread:" << QThread::currentThread();
    // Add longer delay to allow device to fully stabilize after plugging in
    QThread::msleep(500);
    // Ensure chip detection and start happen on this object's thread
    detectChipType();
    const auto chip = chipSnapshot();
    qCInfo(log_hid_detect) << "Verified chip type on new device: " << (chip ? chip->name() : QString("Unknown"));
    start();
    emit hidDeviceConnected(currentHIDDevicePath());
}

void VideoHid::clearDevicePathCache() {
    qCDebug(log_hid_device) << "Clearing HID device path cache";
    QMutexLocker locker(&m_identityMutex);
    m_cachedDevicePath.clear();
    m_cachedPortChain.clear();
    m_lastPathQuery = std::chrono::steady_clock::now() - std::chrono::seconds(11); // Force refresh on next call
}

void VideoHid::refreshHIDDevice() {
    qCDebug(log_hid_device) << "Refreshing HID device connection";

    // Clear cached device path to force re-discovery
    clearDevicePathCache();

    // If we're currently in a transaction, restart it with the new device
    bool wasInTransaction = m_inTransaction;
    if (wasInTransaction) {
        endTransaction();
        if (!beginTransaction()) {
            qCWarning(log_hid_device) << "Failed to restart HID transaction after refresh";
        }
    }
}

#ifdef USE_OPENTERFACE_CORE
namespace {
constexpr bool kCoreChipIoDefault = true;
op_video_chip_kind_t coreKindFor(VideoChipType type)
{
    switch (type) {
    case VideoChipType::MS2109:  return OP_VIDEO_CHIP_MS2109;
    case VideoChipType::MS2109S: return OP_VIDEO_CHIP_MS2109S;
    case VideoChipType::MS2130S: return OP_VIDEO_CHIP_MS2130S;
    default:                     return OP_VIDEO_CHIP_UNKNOWN;
    }
}
} // namespace

ChipRegisterAdapter *VideoHid::coreRegisterAdapter()
{
    static const bool enabled = []() {
        const QByteArray v = qgetenv("OPF_CORE_CHIP_IO");
        if (v.isEmpty()) {
            return kCoreChipIoDefault;
        }
        return v == "1" || v.compare("true", Qt::CaseInsensitive) == 0;
    }();
    if (!enabled || m_coreRegisterAdapterUnavailable) {
        return nullptr;
    }
    if (m_coreRegisterAdapter && m_coreRegisterAdapter->isOpen()) {
        return m_coreRegisterAdapter.get();
    }

    QString path = m_currentHIDDevicePath;
    if (path.isEmpty() && m_deviceTransport) {
        path = m_deviceTransport->getHIDDevicePath();
    }
    if (path.isEmpty()) {
        return nullptr;
    }

    auto adapter = std::make_unique<ChipRegisterAdapter>();
    if (!adapter->open(path, coreKindFor(getChipType()))
        || adapter->detect() == OP_VIDEO_CHIP_UNKNOWN) {
        qCWarning(log_hid_detect) << "Core chip I/O unavailable for" << path
                                  << "- falling back to the legacy register path";
        m_coreRegisterAdapterUnavailable = true;
        return nullptr;
    }
    m_coreRegisterAdapter = std::move(adapter);
    qCInfo(log_hid_poll) << "Core chip I/O enabled (OPF_CORE_CHIP_IO) for" << path;
    return m_coreRegisterAdapter.get();
}

void VideoHid::resetCoreRegisterAdapter()
{
    m_coreRegisterAdapter.reset();
    m_coreRegisterAdapterUnavailable = false;
    m_coreRegisterAdapterFailures = 0;
}
#endif

QPair<QByteArray, bool> VideoHid::usbXdataRead4Byte(quint16 u16_address) {
    // Bail immediately while firmware is being flashed to avoid USB bus contention.
    if (m_flashInProgress.load(std::memory_order_acquire)) {
        return qMakePair(QByteArray(1, 0), false);
    }
    // Serialize the whole command+response transaction; otherwise a concurrent
    // reader (e.g. the polling thread) can inject its own command between our
    // send and get and we would read its response.
    QMutexLocker locker(&m_registerIoMutex);
    // Snapshot the chip implementation so a concurrent hotplug switch/re-detection
    // cannot destroy it while read4Byte() is in flight.
    const auto chip = chipSnapshot();

    // Different approaches for different chip types
    qCDebug(log_hid_poll).nospace().noquote() << QString("usbXdataRead4Byte called for address: 0x%1 chip type: %2")
        .arg(QString::number(u16_address, 16).rightJustified(4, '0').toUpper())
        .arg(chip ? chip->name() : QString("Unknown"));

#ifdef USE_OPENTERFACE_CORE
    if (ChipRegisterAdapter *core = coreRegisterAdapter()) {
        uint8_t value = 0;
        if (core->readRegister(u16_address, &value)) {
            m_coreRegisterAdapterFailures = 0;
            return qMakePair(QByteArray(1, static_cast<char>(value)), true);
        }
        qCDebug(log_hid_poll) << "Core chip read failed for"
                              << QString("0x%1").arg(u16_address, 4, 16, QChar('0'))
                              << "- falling back to legacy";
        if (++m_coreRegisterAdapterFailures >= 3) {
            qCWarning(log_hid_poll) << "Disabling Core chip I/O after"
                                    << m_coreRegisterAdapterFailures
                                    << "consecutive failures";
            m_coreRegisterAdapterUnavailable = true;
            m_coreRegisterAdapter.reset();
        }
    }
#endif

    QPair<QByteArray, bool> result;
    if (chip) {
        result = chip->read4Byte(u16_address);
    } else {
        return qMakePair(QByteArray(1, 0), false);
    }

    // Normalize the result to have the data byte at position 0
    if (result.second && !result.first.isEmpty()) {
        quint8 dataByte = result.first.at(0);
        return qMakePair(QByteArray(1, dataByte), true);
    } else {
        return qMakePair(QByteArray(1, 0), false);
    }
}

// Legacy per-chip read helpers moved to Ms2xxxChip::read4Byte().


bool VideoHid::usbXdataWrite4Byte(quint16 u16_address, QByteArray data) {
    QMutexLocker locker(&m_registerIoMutex);
#ifdef USE_OPENTERFACE_CORE
    // Never compete with an in-progress firmware/EEPROM flash.
    if (!m_flashInProgress.load(std::memory_order_acquire)) {
        if (ChipRegisterAdapter *core = coreRegisterAdapter()) {
            if (!data.isEmpty()
                && core->writeRegister(u16_address, static_cast<uint8_t>(data.at(0)))) {
                m_coreRegisterAdapterFailures = 0;
                return true;
            }
            qCDebug(log_hid_poll) << "Core chip write failed for"
                                  << QString("0x%1").arg(u16_address, 4, 16, QChar('0'))
                                  << "- falling back to legacy";
            if (++m_coreRegisterAdapterFailures >= 3) {
                qCWarning(log_hid_poll) << "Disabling Core chip I/O after"
                                        << m_coreRegisterAdapterFailures
                                        << "consecutive failures";
                m_coreRegisterAdapterUnavailable = true;
                m_coreRegisterAdapter.reset();
            }
        }
    }
#endif
    const auto chip = chipSnapshot();
    if (!chip) return false;
    qCDebug(log_hid_device) << "Writing to address:" << QString("0x%1").arg(u16_address, 4, 16, QChar('0'))
        << "chip:" << chip->name() << "data:" << data.toHex(' ').toUpper();
    return chip->write4Byte(u16_address, data);
}

bool VideoHid::getFeatureReport(uint8_t* buffer, size_t bufferLength) {
    if (m_deviceTransport) return m_deviceTransport->getFeatureReport(buffer, bufferLength);
    return false;
}

bool VideoHid::sendFeatureReport(uint8_t* buffer, size_t bufferLength) {
    if (m_deviceTransport) return m_deviceTransport->sendFeatureReport(buffer, bufferLength);
    return false;
}

// IHIDTransport::open / close
bool VideoHid::open() {
    qCDebug(log_hid_device) << "VideoHid::open() called, m_inTransaction=" << m_inTransaction.load();
    if (m_inTransaction) {
        qCDebug(log_hid_device) << "VideoHid::open() - already in transaction, returning true";
        return true;
    }
    qCDebug(log_hid_device) << "VideoHid::open() - calling beginTransaction()";
    return beginTransaction();
}

void VideoHid::close() {
    if (m_inTransaction) endTransaction();
}

// IHIDTransport::sendDirect / getDirect �?delegate to transport (single-shot, no retry)
bool VideoHid::sendDirect(uint8_t* buf, size_t len) {
    if (m_deviceTransport) return m_deviceTransport->sendDirect(buf, len);
    return false;
}

bool VideoHid::getDirect(uint8_t* buf, size_t len) {
    if (m_deviceTransport) return m_deviceTransport->getDirect(buf, len);
    return false;
}

// IHIDTransport::reopenSync �?delegate to transport (re-opens synchronous handle for flash)
bool VideoHid::reopenSync() {
    if (m_deviceTransport) return m_deviceTransport->reopenSync();
    return false;
}

bool VideoHid::beginTransaction() {
    qCDebug(log_hid_device) << "VideoHid::beginTransaction() called, m_inTransaction=" << m_inTransaction.load()
                            << " m_deviceTransport=" << (void*)m_deviceTransport.get();
    if (m_inTransaction) {
        qCDebug(log_hid_device)  << "Transaction already in progress";
        return true;  // Already in a transaction
    }

    // We'll retry a few times in case of temporary device issues. Sleeping on
    // the GUI thread would freeze the window (5 x 500ms plus whatever
    // findMatchingHIDDevice adds), so GUI-thread callers get a single attempt.
    const bool allowWaitRetries =
        QCoreApplication::instance()
        && QThread::currentThread() != QCoreApplication::instance()->thread();
    const int MAX_RETRIES = allowWaitRetries ? 5 : 1;
    bool success = false;

    for (int attempt = 0; attempt < MAX_RETRIES && !success; attempt++) {
        if (g_applicationShuttingDown.loadAcquire() == 1) {
            qCDebug(log_hid_device) << "Aborting HID open retries - application is shutting down";
            break;
        }
        if (attempt > 0) {
            qCDebug(log_hid_device) << "Retry attempt" << attempt << "to open HID device";
            // Wait between retries - longer delay to allow HID interface re-enumeration
            // especially after MS2130S firmware burn failures
            QThread::msleep(500);
        }

        qCDebug(log_hid_device) << "beginTransaction: calling m_deviceTransport->open() attempt" << attempt;
        success = m_deviceTransport ? m_deviceTransport->open() : false;
        qCDebug(log_hid_device) << "beginTransaction: m_deviceTransport->open() returned" << success;
    }

    if (success) {
        m_inTransaction = true;

        // If the device path was discovered by the transport (e.g. via VID/PID fallback)
        // but not yet stored in m_currentHIDDevicePath, sync it now so that detectChipType()
        // and other code can use the correct path.
        if (currentHIDDevicePath().isEmpty() && m_deviceTransport) {
            QString transportPath = m_deviceTransport->getHIDDevicePath();
            if (!transportPath.isEmpty()) {
                setCurrentHIDDevicePath(transportPath);
                qCDebug(log_hid_detect) << "Synced device path from transport:" << transportPath;
            }
        }

        // Detect chip type if it's unknown
        if (getChipType() == VideoChipType::UNKNOWN) {
            detectChipType();
            const auto chip = chipSnapshot();
            qCDebug(log_hid_detect) << "Detected chip type:" << (chip ? chip->name() : QString("Unknown"));

            // Add stabilization delay for both chip types to ensure device is ready
            if (chip && chip->type() == VideoChipType::MS2130S) {
                qCDebug(log_hid_device) << "Performing MS2130S-specific initialization";
                QThread::msleep(100);
            } else if (chip && chip->type() == VideoChipType::MS2109) {
                qCDebug(log_hid_device) << "Performing MS2109-specific initialization";
                QThread::msleep(100);
            }
        }

        qCDebug(log_hid_device)  << "HID transaction started";
        return true;
    } else {
        qCWarning(log_hid_device)  << "Failed to start HID transaction after" << MAX_RETRIES << "attempts";
        return false;
    }
}

void VideoHid::endTransaction() {
    if (m_inTransaction) {
        // For MS2130S, perform any cleanup or specific finalization
        const auto chip = chipSnapshot();
        if (chip && chip->type() == VideoChipType::MS2130S) {
            qCDebug(log_hid_device) << "Performing MS2130S-specific cleanup before closing transaction";
            // Add a short delay to ensure any pending operations complete
            QThread::msleep(10);
        }
        
        if (m_deviceTransport) m_deviceTransport->close();
        m_inTransaction = false;
        qCDebug(log_hid_device) << "HID transaction ended";
    }
}

bool VideoHid::isInTransaction() const {
    return m_inTransaction;
}

bool VideoHid::isHidDevicePresent() {
    if (isOpen()) return true;
    if (!m_deviceTransport) return false;
    // Enumeration probe; the path lookup is cached (~10s) so this is cheap.
    return !m_deviceTransport->getHIDDevicePath().isEmpty();
}

void VideoHid::connectToHotplugMonitor()
{
    qCDebug(log_hid_device) << "Connecting VideoHid to hotplug monitor";
    
    // Get the hotplug monitor from DeviceManager
    DeviceManager& deviceManager = DeviceManager::getInstance();
    HotplugMonitor* hotplugMonitor = deviceManager.getHotplugMonitor();
    
    if (!hotplugMonitor) {
        qCWarning(log_hid_device) << "Failed to get hotplug monitor from device manager";
        return;
    }
    
    // Connect to device unplugging signal
    connect(hotplugMonitor, &HotplugMonitor::deviceUnplugged,
            this, [this](const DeviceInfo& device) {
                qCDebug(log_hid_device) << "VideoHid: Attempting HID device deactivation for unplugged device port:" << device.portChain;
                
                // Only deactivate HID device if the device has a HID component
                if (!device.hasHidDevice()) {
                    qCDebug(log_hid_device) << "Device at port" << device.portChain << "has no HID component, skipping HID deactivation";
                    return;
                }
                
                // Check if the unplugged device matches the current HID device
                const QString trackedChain = currentHIDPortChain();
                if (trackedChain == device.portChain) {
                    qCInfo(log_hid_device) << "Stopping HID device for unplugged device at port:" << device.portChain;
                    QString oldPath = currentHIDDevicePath();
                    // Defer stop() to avoid blocking the hotplug thread - use QPointer and invokeMethod to avoid acting on destroyed object
                    QPointer<VideoHid> safeThis(this);
                    QTimer::singleShot(0, [safeThis, oldPath]() {
                        if (!safeThis) return;
                        QMetaObject::invokeMethod(safeThis, "handleScheduledDisconnect", Qt::QueuedConnection, Q_ARG(QString, oldPath));
                    });
                    qCInfo(log_hid_device) << "�?HID device stop scheduled for unplugged device at port:" << device.portChain;
                } else {
                    qCDebug(log_hid_detect) << "HID device deactivation skipped - port chain mismatch. Current:" << trackedChain << "Unplugged:" << device.portChain;
                }
            });
            
    // Connect to new device plugged in signal
    connect(hotplugMonitor, &HotplugMonitor::newDevicePluggedIn,
            this, [this](const DeviceInfo& device) {
                qCDebug(log_hid_device) << "VideoHid: Attempting HID device auto-switch for new device port:" << device.portChain;
                
                // Only attempt auto-switch if the device has a HID component
                if (!device.hasHidDevice()) {
                    qCDebug(log_hid_device) << "Device at port" << device.portChain << "has no HID component, skipping HID auto-switch";
                    return;
                }
                
                if (!DeviceManager::getInstance().mayAdoptUnit(device.portChain)) {
                    qCDebug(log_hid_device) << "Device at port" << device.portChain << "is not the selected unit, skipping HID auto-switch";
                    return;
                }

                // Check if there's currently an active HID device
                if (isInTransaction()) {
                    qCDebug(log_hid_device) << "HID device already active, skipping auto-switch to port:" << device.portChain;
                    return;
                }
                
                qCDebug(log_hid_device) << "No active HID device found, attempting to switch to new device";
                
                // Switch to the new HID device
                bool switchSuccess = switchToHIDDeviceByPortChain(device.portChain);
                if (switchSuccess) {
                    qCInfo(log_hid_device) << "�?HID device auto-switched to new device at port:" << device.portChain;
                    
                    // Defer the start and stabilization to avoid blocking the hotplug thread - schedule safely
                    QPointer<VideoHid> safeThis(this);
                    QTimer::singleShot(0, [safeThis]() {
                        if (!safeThis) return;
                        QMetaObject::invokeMethod(safeThis, "handleScheduledConnect", Qt::QueuedConnection);
                    });
                } else {
                    qCDebug(log_hid_device) << "HID device auto-switch failed for port:" << device.portChain;
                }
            });
            
    qCDebug(log_hid_device) << "VideoHid successfully connected to hotplug monitor";
}

void VideoHid::disconnectFromHotplugMonitor()
{
    qCDebug(log_hid_device) << "Disconnecting VideoHid from hotplug monitor";
    
    // Get the hotplug monitor from DeviceManager
    DeviceManager& deviceManager = DeviceManager::getInstance();
    HotplugMonitor* hotplugMonitor = deviceManager.getHotplugMonitor();
    
    if (hotplugMonitor) {
        disconnect(hotplugMonitor, nullptr, this, nullptr);
        qCDebug(log_hid_device) << "VideoHid disconnected from hotplug monitor";
    }
}


QString VideoHid::findMatchingHIDDevice(const QString& portChain) const
{
    // Check if we have a cached path that's still valid
    const auto now = std::chrono::steady_clock::now();

    // The cache is only valid for the port chain it was resolved for: with
    // several units attached a switch asked for a DIFFERENT chain within the
    // cache window and got the previous unit's hidraw (headless --device bound
    // to the wrong unit; rapid GUI switches likewise).
    //
    // Several threads (MCP switch, hotplug handler, GUI refresh) enter this
    // function at once, so the snapshot and the timestamp update happen under
    // the identity lock - copying an implicitly shared QString while another
    // thread rewrites the member frees its buffer under the reader.
    QString cachedPath;
    bool cacheHit = false;
    {
        QMutexLocker locker(&m_identityMutex);
        const auto elapsed = std::chrono::duration_cast<std::chrono::seconds>(now - m_lastPathQuery).count();
        cacheHit = !m_cachedDevicePath.isEmpty() && m_cachedPortChain == portChain && elapsed < 10;
        if (cacheHit) {
            cachedPath = m_cachedDevicePath;
        } else {
            // Update the last query time (conceptually const, records the window)
            const_cast<VideoHid*>(this)->m_lastPathQuery = now;
        }
    }
    if (cacheHit) {
        qCDebug(log_hid_device) << "Using cached HID device path:" << cachedPath;
        return cachedPath;
    }

    if (portChain.isEmpty()) {
        qCDebug(log_hid_detect) << "Empty port chain provided";
        return QString();
    }

    qCDebug(log_hid_detect) << "Finding HID device matching port chain:" << portChain;

    // Use DeviceManager to look up device information by port chain
    DeviceManager& deviceManager = DeviceManager::getInstance();
    
    // Retry logic for HID device detection - HID devices may take time to enumerate after hotplug
    // After a firmware burn failure on MS2130S the chip may need several seconds to re-enumerate
    // its HID interface, so we use generous timeouts here.
    //
    // Waiting is only acceptable on a worker thread; on the GUI thread these
    // retries freeze the whole window for many seconds when no unit is attached
    // (EDID identity timer -> readEeprom -> open -> here). A single attempt keeps
    // the UI responsive; the callers (EdidIdentityCache, hotplug monitor)
    // retry on their own schedule.
    const bool allowWaitRetries =
        QCoreApplication::instance()
        && QThread::currentThread() != QCoreApplication::instance()->thread();
    const int maxRetries = allowWaitRetries ? 8 : 1;
    const int retryDelayMs = 500; // 500ms delay between retries (total ~4s)
    
    for (int retry = 0; retry < maxRetries; ++retry) {
        if (g_applicationShuttingDown.loadAcquire() == 1) {
            qCDebug(log_hid_device) << "Aborting HID device search - application is shutting down";
            return QString();
        }
        if (retry > 0) {
            qCDebug(log_hid_device) << "HID device not found, retrying in" << retryDelayMs << "ms (attempt" << (retry + 1) << "/" << maxRetries << ")";
            QThread::msleep(retryDelayMs);
            
            // Force fresh device discovery on retry
            deviceManager.discoverDevices();
        }
        
        QList<DeviceInfo> devices = deviceManager.getDevicesByPortChain(portChain);
        
        if (devices.isEmpty()) {
            qCWarning(log_hid_detect) << "No devices found for port chain:" << portChain;
            continue; // Try again
        }

        qCDebug(log_hid_detect) << "Found" << devices.size() << "device(s) for port chain:" << portChain;

        // Look for a device that has HID information
        DeviceInfo selectedDevice;
        for (const DeviceInfo& device : devices) {
            if (!device.hidDevicePath.isEmpty()) {
                selectedDevice = device;
                qCDebug(log_hid_device) << "Found device with HID info:" 
                         << "hidDevicePath:" << device.hidDevicePath;
                break;
            }
        }

        if (selectedDevice.isValid() && !selectedDevice.hidDevicePath.isEmpty()) {
            qCDebug(log_hid_device) << "Selected HID device path:" << selectedDevice.hidDevicePath;
            
            // Cache the found device path
            {
                QMutexLocker locker(&m_identityMutex);
                const_cast<VideoHid*>(this)->m_cachedDevicePath = selectedDevice.hidDevicePath;
                const_cast<VideoHid*>(this)->m_cachedPortChain = portChain;
            }
            
            return selectedDevice.hidDevicePath;
        }
        
        // If we get here, no HID device was found on this attempt
        if (retry < maxRetries - 1) {
            qCWarning(log_hid_detect) << "No device with HID information found for port chain:" << portChain 
                                   << "(attempt" << (retry + 1) << "/" << maxRetries << ")";
        }
    }
    
    // All retries failed
    qCWarning(log_hid_detect) << "No device with HID information found for port chain:" << portChain 
                           << "after" << maxRetries << "attempts";
    return QString();
}

QString VideoHid::getCurrentHIDDevicePath() const
{
    return currentHIDDevicePath();
}

QString VideoHid::getCurrentHIDPortChain() const
{
    return currentHIDPortChain();
}

// ─────────────────────────────────────────────────────────────────────────────
// Tracked HID identity
//
// The polling thread, the hotplug handler and the MCP/GUI switch path all read
// and rewrite these two strings. Handing out a value copy taken under
// m_identityMutex keeps an implicitly shared QString from being detached (and
// its buffer freed) under a reader on another thread.
// ─────────────────────────────────────────────────────────────────────────────
QString VideoHid::currentHIDDevicePath() const
{
    QMutexLocker locker(&m_identityMutex);
    return m_currentHIDDevicePath;
}

QString VideoHid::currentHIDPortChain() const
{
    QMutexLocker locker(&m_identityMutex);
    return m_currentHIDPortChain;
}

void VideoHid::setCurrentHIDDevicePath(const QString& path)
{
    QMutexLocker locker(&m_identityMutex);
    m_currentHIDDevicePath = path;
}

void VideoHid::setCurrentHIDPortChain(const QString& chain)
{
    QMutexLocker locker(&m_identityMutex);
    m_currentHIDPortChain = chain;
}

void VideoHid::setCurrentHIDIdentity(const QString& path, const QString& chain)
{
    QMutexLocker locker(&m_identityMutex);
    m_currentHIDDevicePath = path;
    m_currentHIDPortChain = chain;
}

void VideoHid::refreshHIDDevicePath()
{
    const QString trackedChain = currentHIDPortChain();
    const QString chain = trackedChain.isEmpty()
                              ? GlobalSetting::instance().getOpenterfacePortChain()
                              : trackedChain;
    if (chain.isEmpty()) {
        return;
    }

    const QString previous = currentHIDDevicePath();
    // Drop both the binding and the lookup cache; otherwise findMatchingHIDDevice
    // hands back the same dead name it cached for this chain.
    {
        QMutexLocker locker(&m_identityMutex);
        m_currentHIDDevicePath.clear();
        m_cachedDevicePath.clear();
        m_cachedPortChain.clear();
    }

    const QString hidPath = findMatchingHIDDevice(chain);
    if (hidPath.isEmpty()) {
        qCWarning(log_hid_device) << "HID device path refresh failed - no device for port chain:" << chain
                                  << "(previous path:" << previous << ")";
        return;
    }

    setCurrentHIDDevicePath(hidPath);
    qCInfo(log_hid_device) << "HID device path re-resolved:" << previous << "->" << hidPath
                           << "port chain:" << chain;
}

bool VideoHid::switchToHIDDeviceByPortChain(const QString& portChain)
{
    if (portChain.isEmpty()) {
        qCWarning(log_hid_detect) << "Cannot switch to HID device with empty port chain";
        return false;
    }

    qCDebug(log_hid_detect) << "Attempting to switch to HID device by port chain:" << portChain;

    // Wait for any in-flight register I/O (e.g. MS2130S read4Byte on a pooled
    // thread) to finish before closing/reopening the transport and swapping the
    // chip implementation. Without this, an old chip's command can be sent to
    // the newly opened MS2109 handle during a MS2130S -> MS2109 hotplug switch.
    QMutexLocker ioLocker(&m_registerIoMutex);

    try {
        QString targetHIDPath = findMatchingHIDDevice(portChain);
        
        if (targetHIDPath.isEmpty()) {
            qCWarning(log_hid_detect) << "No matching HID device found for port chain:" << portChain;
            return false;
        }

        qCDebug(log_hid_detect) << "Found matching HID device path:" << targetHIDPath << "for port chain:" << portChain;

        // Check if we're already using this device - avoid unnecessary switching
        const QString trackedPath = currentHIDDevicePath();
        if (!trackedPath.isEmpty() && trackedPath == targetHIDPath) {
            qCDebug(log_hid_device) << "Already using HID device:" << targetHIDPath << "- skipping switch";
            return true;
        }

        const QString previousDevicePath = trackedPath;
        const QString previousPortChain = currentHIDPortChain();
        
        qCDebug(log_hid_device) << "Switching HID device from" << previousDevicePath 
                             << "to" << targetHIDPath;

        // Close current HID device if open
        bool wasInTransaction = m_inTransaction.load();
        if (wasInTransaction) {
            qCDebug(log_hid_device) << "Closing current HID device before switch";
            endTransaction();
        } else if (m_deviceTransport && m_deviceTransport->isOpen()) {
            // The transport auto-opens on read/write and stays open outside of
            // transactions. An fd on the OLD path must not survive the switch:
            // isOpen() would short-circuit every later open() and all traffic
            // (polling, EEPROM reads) would keep going to the previous unit.
            // Take the handle lock (inside the transport) so a concurrent
            // reader cannot be inside an ioctl on that fd while it is released.
            qCDebug(log_hid_device) << "Closing stale HID transport (opened outside a transaction) before switch";
            if (m_deviceTransport) m_deviceTransport->close();
        }

        // Update the tracked identity and re-seed the lookup cache in one locked
        // step: clearing it and re-filling it separately let another thread see
        // the empty cache and start a discovery for the chain we just left.
        {
            QMutexLocker locker(&m_identityMutex);
            m_currentHIDDevicePath = targetHIDPath;
            m_currentHIDPortChain = portChain;
            m_cachedDevicePath = targetHIDPath;
            m_cachedPortChain = portChain;
            // Same staleness as clearDevicePathCache(): the next lookup must
            // re-discover, because the new unit may still be re-enumerating.
            m_lastPathQuery = std::chrono::steady_clock::now() - std::chrono::seconds(11);
        }

        // Re-open HID device with new path if it was previously open
        bool switchSuccess = true;
        if (wasInTransaction) {
            qCDebug(log_hid_device) << "Re-opening HID device with new path";
            switchSuccess = beginTransaction();
            if (!switchSuccess) {
                qCWarning(log_hid_device) << "Failed to re-open HID device after switch";
                // Revert to previous device info on failure
                setCurrentHIDIdentity(previousDevicePath, previousPortChain);
            }
        }

        if (switchSuccess) {
            // Update global settings to remember the new device
            GlobalSetting::instance().setOpenterfacePortChain(portChain);
            
            // Emit signals for HID device switching
            emit hidDeviceChanged(previousDevicePath, targetHIDPath);
            emit hidDeviceSwitched(previousPortChain, portChain);
            emit hidDeviceConnected(targetHIDPath);
            
            if (!previousDevicePath.isEmpty()) {
                emit hidDeviceDisconnected(previousDevicePath);
            }
            
            qCDebug(log_hid_device) << "HID device switch successful to:" << targetHIDPath;
            
            // After successful switch, detect the chip type
            detectChipType();
            const auto chip = chipSnapshot();
            qCDebug(log_hid_detect) << "Detected chip type:" << (chip ? chip->name() : QString("Unknown"));
        }
        
        return switchSuccess;

    } catch (const std::exception& e) {
        qCritical() << "Exception in switchToHIDDeviceByPortChain:" << e.what();
        return false;
    } catch (...) {
        qCritical() << "Unknown exception in switchToHIDDeviceByPortChain";
        return false;
    }
}

void VideoHid::loadFirmwareToEeprom() {
    qCDebug(log_hid_firmware) << "loadFirmwareToEeprom() called";
    
    if (m_netClient.getNetworkFirmware().empty()) {
        qCDebug(log_hid_firmware) << "No firmware data available to write - networkFirmware is empty";
        return;
    }

    const auto& rawFirmware = m_netClient.getNetworkFirmware();
    qCDebug(log_hid_firmware) << "networkFirmware size:" << rawFirmware.size() << "bytes";

    QByteArray firmware(reinterpret_cast<const char*>(rawFirmware.data()), rawFirmware.size());
    qCDebug(log_hid_firmware) << "Delegating to FirmwareOperationManager, firmware size:" << firmware.size() << "bytes";

    m_firmwareOpManager->writeFirmware(firmware, QString());
}

FirmwareResult VideoHid::isLatestFirmware() {
    if (!QSslSocket::supportsSsl()) {
        qCWarning(log_hid_firmware) << "TLS/SSL not available - skipping firmware check";
        fireware_result = FirmwareResult::CheckFailed;
        return FirmwareResult::CheckFailed;
    }

    // If chip type is still unknown (e.g. device was in recovery mode when first detected),
    // try to detect it now before selecting firmware.
    if (getChipType() == VideoChipType::UNKNOWN) {
        qCDebug(log_hid_firmware) << "Chip type unknown before firmware check, attempting re-detection";
        if (currentHIDDevicePath().isEmpty() && m_deviceTransport) {
            QString transportPath = m_deviceTransport->getHIDDevicePath();
            if (!transportPath.isEmpty()) {
                setCurrentHIDDevicePath(transportPath);
                qCDebug(log_hid_firmware) << "Synced device path from transport for chip detection:" << transportPath;
            }
        }
        detectChipType();
        const auto chip = chipSnapshot();
        qCDebug(log_hid_firmware) << "Re-detection result:" << (chip ? chip->name() : QString("Unknown"));
    }

    qCDebug(log_hid_firmware) << "Checking for latest firmware...";
    m_currentfirmwareVersion = getFirmwareVersion();
    fireware_result = m_netClient.check(m_currentfirmwareVersion, getChipType(),
                                        QString::fromLatin1(firmwareURL));
    qCDebug(log_hid_firmware) << "Firmware check result:" << (int)fireware_result
                          << "current:" << QString::fromStdString(m_currentfirmwareVersion)
                          << "latest:" << QString::fromStdString(m_netClient.getLatestVersion());
    return fireware_result;
}

int safe_stoi(std::string str, int defaultValue) {
    try {
        return std::stoi(str);
    } catch (const std::invalid_argument&) {
        qCDebug(log_hid_firmware) << "Invalid argument for stoi, returning default value:" << defaultValue;
        return defaultValue;
    } catch (const std::out_of_range&) {
        qCDebug(log_hid_firmware) << "Out of range for stoi, returning default value:" << defaultValue;
        qCDebug(log_hid_firmware) << "String was:" << QString::fromStdString(str);
        return defaultValue;
    }
}

