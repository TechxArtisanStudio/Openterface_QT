#include "DeviceManager.h"
#include "platform/DeviceFactory.h"
#include "platform/AbstractPlatformDeviceManager.h"
#include "device/platform/DeviceConstants.h"
#ifdef __linux__
#include "platform/LinuxDeviceManager.h"
#endif
#include "HotplugMonitor.h"
#include "../ui/globalsetting.h"
#include "../video/videohid.h"
#include "../serial/SerialPortManager.h"
#include "../host/audiomanager.h"
#include <QSet>
#include <QMutexLocker>
#include <QElapsedTimer>
#include <QtConcurrent>
#include <QtSerialPort/QSerialPortInfo>
#include <algorithm>
#include "log/opflogging.h"

OPF_LOGGING_CATEGORY(log_device_manager, "opf.device.manager")

DeviceManager::DeviceManager()
    : QObject(nullptr)
    , m_platformManager(nullptr)
    , m_hotplugTimer(new QTimer(this))
    , m_hotplugMonitor(nullptr)
    , m_debounceManager(nullptr)
    , m_monitoring(false)
    , m_normalInterval(3000)  // 3 seconds when devices are present
    , m_noDeviceInterval(2000)  // 2 seconds when no devices are present
    , m_currentInterval(3000)
{
    initializePlatformManager();

    // Create HotplugMonitor instance
    m_hotplugMonitor = new HotplugMonitor(this, this);

    // Keep the scan interval in sync with what the monitor actually finds.
    connect(m_hotplugMonitor, &HotplugMonitor::initialSnapshotTaken, this, [this](int deviceCount) {
        updateMonitoringInterval(deviceCount);
        if (m_hotplugMonitor) {
            m_hotplugMonitor->updateInterval(m_currentInterval);
        }
    });
    connect(m_hotplugMonitor, &HotplugMonitor::deviceChangesDetected, this, [this](const DeviceChangeEvent& event) {
        const int previousInterval = m_currentInterval;
        updateMonitoringInterval(event.currentDevices.size());
        if (m_currentInterval != previousInterval && m_hotplugMonitor) {
            m_hotplugMonitor->updateInterval(m_currentInterval);
        }
    });

    // Create HotplugDebounceManager instance
    m_debounceManager = new device::HotplugDebounceManager(this);
    setupDebounceManagerConnections();

    // Auto-start hotplug monitoring
    startHotplugMonitoring();

    qCDebug(log_device_manager) << "Device Manager singleton initialized for platform:" << m_platformName;
}

DeviceManager::~DeviceManager()
{
    stopHotplugMonitoring();
    if (m_hotplugMonitor) {
        m_hotplugMonitor->stop();
        delete m_hotplugMonitor;
    }
    if (m_debounceManager) {
        delete m_debounceManager;
    }
    if (m_platformManager) {
        delete m_platformManager;
    }
}

void DeviceManager::initializePlatformManager()
{
    m_platformManager = DeviceFactory::createDeviceManager(this);
    if (m_platformManager) {
        m_platformName = m_platformManager->getPlatformName();
        qCDebug(log_device_manager) << "Platform manager created:" << m_platformName;
    } else {
        qCWarning(log_device_manager) << "Failed to create platform manager";
        m_platformName = "Unknown";
    }
}

QList<DeviceInfo> DeviceManager::discoverDevices()
{
    AbstractPlatformDeviceManager* platformManager = nullptr;
    {
        QMutexLocker locker(&m_mutex);
        platformManager = m_platformManager;
    }

    if (!platformManager) {
        qCWarning(log_device_manager) << "No platform manager available";
        return QList<DeviceInfo>();
    }

    // Enumeration can block for seconds inside the OS (SetupAPI / Configuration
    // Manager on Windows). Serialise enumerations here instead of holding m_mutex,
    // which cheap readers such as getCurrentDevices() also need.
    QMutexLocker discoveryLock(&m_discoveryMutex);

    QElapsedTimer timer;
    timer.start();
    try {
        QList<DeviceInfo> devices = platformManager->discoverDevices();
        {
            QMutexLocker locker(&m_mutex);
            m_currentDevices = devices;
        }
        const qint64 elapsedMs = timer.elapsed();
        if (elapsedMs > 250) {
            qCInfo(log_device_manager) << "Discovered" << devices.size() << "devices in" << elapsedMs << "ms";
        } else {
            qCDebug(log_device_manager) << "Discovered" << devices.size() << "devices in" << elapsedMs << "ms";
        }
        return devices;
    } catch (const std::exception& e) {
        qCWarning(log_device_manager) << "Error discovering devices:" << e.what();
        emit errorOccurred(QString("Device discovery failed: %1").arg(e.what()));
        return QList<DeviceInfo>();
    }
}

void DeviceManager::discoverDevicesAsync()
{
    if (!m_platformManager) {
        qCWarning(log_device_manager) << "No platform manager available for async discovery";
        return;
    }
    
#ifdef __linux__
    // Check if the platform manager supports async discovery
    if (auto* linuxManager = qobject_cast<LinuxDeviceManager*>(m_platformManager)) {
        // Connect to Linux-specific async discovery signals
        connect(linuxManager, &LinuxDeviceManager::devicesDiscovered,
                this, &DeviceManager::onLinuxDevicesDiscovered, Qt::UniqueConnection);

        connect(linuxManager, &LinuxDeviceManager::discoveryError,
                this, &DeviceManager::onLinuxDiscoveryError, Qt::UniqueConnection);
        
        linuxManager->discoverDevicesAsync();
    } else
#endif
    {
        // For other platforms, fall back to synchronous discovery
        // but run it in a background thread to avoid blocking
        auto future = QtConcurrent::run([this]() {
            QList<DeviceInfo> devices = discoverDevices();
            emit devicesChanged(devices);
        });
    }
}

QList<DeviceInfo> DeviceManager::getDevicesByPortChain(const QString& portChain)
{
    if (!m_platformManager) {
        return QList<DeviceInfo>();
    }
    
    // First try exact PortChain match, then try companion PortChain match for USB 3.0 devices
    return m_platformManager->getDevicesByAnyPortChain(portChain);
}

QStringList DeviceManager::getAvailablePortChains()
{
    if (!m_platformManager) {
        return QStringList();
    }
    
    return m_platformManager->getAvailablePortChains();
}

QString DeviceManager::getCompositePortChain(const QString& requestedPortChain)
{
    if (!m_platformManager || requestedPortChain.isEmpty()) {
        return requestedPortChain;
    }
    
    QList<DeviceInfo> devices = m_platformManager->getDevicesByAnyPortChain(requestedPortChain);
    if (devices.isEmpty()) {
        return requestedPortChain;
    }
    
    DeviceInfo device = devices.first();
    return device.getCompositePortChain();
}

QString DeviceManager::getSerialPortChain(const QString& requestedPortChain)
{
    if (!m_platformManager || requestedPortChain.isEmpty()) {
        return requestedPortChain;
    }
    
    QList<DeviceInfo> devices = m_platformManager->getDevicesByAnyPortChain(requestedPortChain);
    if (devices.isEmpty()) {
        return requestedPortChain;
    }
    
    DeviceInfo device = devices.first();
    return device.hasCompanionPortChain() ? device.companionPortChain : device.portChain;
}

QString DeviceManager::getCompanionPortChain(const QString& portChain)
{
    if (!m_platformManager || portChain.isEmpty()) {
        return QString();
    }
    
    QList<DeviceInfo> devices = m_platformManager->getDevicesByAnyPortChain(portChain);
    if (devices.isEmpty()) {
        return QString();
    }
    
    DeviceInfo device = devices.first();
    return device.companionPortChain;
}

DeviceInfo DeviceManager::selectDeviceByPortChain(const QString& portChain)
{
    QList<DeviceInfo> devices = getDevicesByPortChain(portChain);
    if (!devices.isEmpty()) {
        m_selectedDevice = devices.first();
        qCDebug(log_device_manager) << "Selected device:" << m_selectedDevice.portChain;
        return m_selectedDevice;
    }
    
    qCWarning(log_device_manager) << "No device found for port chain:" << portChain;
    return DeviceInfo();
}

DeviceInfo DeviceManager::getFirstAvailableDevice()
{
    qCDebug(log_device_manager) << "Getting first available device...";
    QList<DeviceInfo> devices = discoverDevices();
    if (!devices.isEmpty()) {
        m_selectedDevice = devices.first();
        qCDebug(log_device_manager) << "Selected first available device:" << m_selectedDevice.portChain;
        return m_selectedDevice;
    }
    
    qCWarning(log_device_manager) << "No devices available";
    return DeviceInfo();
}

DeviceManager::DeviceSwitchResult DeviceManager::switchToDeviceByPortChain(const QString& portChain)
{
    DeviceSwitchResult result = {false, false, false, false, false, "", DeviceInfo()};
    
    if (portChain.isEmpty()) {
        result.statusMessage = "Cannot switch to device with empty port chain";
        qCWarning(log_device_manager) << result.statusMessage;
        return result;
    }
    
    qCDebug(log_device_manager) << "Switching to device by port chain:" << portChain;
    
    // Get the selected device info from DeviceManager
    QList<DeviceInfo> devices = getDevicesByPortChain(portChain);
    if (devices.isEmpty()) {
        result.statusMessage = QString("No device found for port chain: %1").arg(portChain);
        qCWarning(log_device_manager) << result.statusMessage;
        return result;
    }
    
    DeviceInfo selectedDevice = devices.first();
    result.selectedDevice = selectedDevice;

    // Log chipset for selected device (determined from DeviceInfo)
    VideoChipType selectedChip = getChipTypeForDevice(selectedDevice);
    qCDebug(log_device_manager) << "Selected device chipset:" << (selectedChip == VideoChipType::MS2109 ? "MS2109" : (selectedChip == VideoChipType::MS2130S ? "MS2130S" : "Unknown"));
    
    // Update global settings first
    GlobalSetting::instance().setOpenterfacePortChain(portChain);
    
    QStringList successMessages;
    QStringList failureMessages;
    
    // Switch camera device
    if (selectedDevice.hasCameraDevice()) {
        // Note: Camera switching needs to be handled by the caller since
        // DeviceManager shouldn't have direct dependency on CameraManager
        qCDebug(log_device_manager) << "Camera switching needs to be handled by caller";
    }
    
    // Switch HID device
    if (selectedDevice.hasHidDevice()) {
        QString hidPortChain = selectedDevice.getCompositePortChain();
        result.hidSuccess = VideoHid::getInstance().switchToHIDDeviceByPortChain(hidPortChain);
        if (result.hidSuccess) {
            successMessages << "HID device switched";
            qCInfo(log_device_manager) << "✓ HID device switched to device at port:" << hidPortChain;
        } else {
            failureMessages << "HID device switch failed";
            qCWarning(log_device_manager) << "Failed to switch HID device to port:" << hidPortChain;
        }
    }
    
    // Switch audio device
    if (selectedDevice.hasAudioDevice()) {
        QString audioPortChain = selectedDevice.getCompositePortChain();
        result.audioSuccess = AudioManager::getInstance().switchToAudioDeviceByPortChain(audioPortChain);
        if (result.audioSuccess) {
            successMessages << "Audio device switched";
            qCInfo(log_device_manager) << "✓ Audio device switched to device at port:" << audioPortChain;
        } else {
            failureMessages << "Audio device switch failed";
            qCWarning(log_device_manager) << "Failed to switch audio device to port:" << audioPortChain;
        }
    }
    
    // Switch serial port device
    if (selectedDevice.hasSerialPort()) {
        QString serialPortChain = selectedDevice.getSerialPortChain();
        result.serialSuccess = SerialPortManager::getInstance().switchSerialPortByPortChain(serialPortChain);
        
        if (!result.serialSuccess && !selectedDevice.companionPortChain.isEmpty()) {
            // For USB 3.0 devices like KVMGO, try companion port chain for serial
            qCDebug(log_device_manager) << "Serial switch failed, trying companion port chain:" << selectedDevice.companionPortChain;
            result.serialSuccess = SerialPortManager::getInstance().switchSerialPortByPortChain(selectedDevice.companionPortChain);
            if (result.serialSuccess) {
                qCInfo(log_device_manager) << "✓ Serial port switched using companion port chain:" << selectedDevice.companionPortChain;
            }
        }
        
        if (result.serialSuccess) {
            successMessages << "Serial port switched";
            qCInfo(log_device_manager) << "✓ Serial port switched to device at port:" << (selectedDevice.companionPortChain.isEmpty() ? serialPortChain : selectedDevice.companionPortChain);
        } else {
            failureMessages << "Serial port switch failed";
            qCWarning(log_device_manager) << "Failed to switch serial port to device at port:" << serialPortChain << " or companion:" << selectedDevice.companionPortChain;
        }
    }
    
    // Update device manager selection
    setCurrentSelectedDevice(selectedDevice);
    
    // Determine overall success and create status message
    bool hasSuccess = result.hidSuccess || result.serialSuccess || result.audioSuccess;
    bool hasFailure = (!result.hidSuccess && selectedDevice.hasHidDevice()) || 
                      (!result.serialSuccess && selectedDevice.hasSerialPort()) ||
                      (!result.audioSuccess && selectedDevice.hasAudioDevice());
    
    if (hasSuccess && !hasFailure) {
        result.success = true;
        result.statusMessage = QString("Successfully switched to device at port %1. %2")
                              .arg(portChain)
                              .arg(successMessages.join(", "));
    } else if (hasSuccess && hasFailure) {
        result.success = false;  // Partial success is treated as failure
        result.statusMessage = QString("Partially switched to device at port %1. Success: %2. Failed: %3")
                              .arg(portChain)
                              .arg(successMessages.join(", "))
                              .arg(failureMessages.join(", "));
    } else {
        result.success = false;
        result.statusMessage = QString("Failed to switch to device at port %1. %2")
                              .arg(portChain)
                              .arg(failureMessages.join(", "));
    }
    
    qCDebug(log_device_manager) << result.statusMessage;
    return result;
}

void DeviceManager::startHotplugMonitoring(int intervalMs)
{
    if (m_monitoring) {
        qCDebug(log_device_manager) << "Hotplug monitoring already started";
        return;
    }
    
    // Store the normal interval (when devices are present)
    m_normalInterval = intervalMs;

    // Start with the fast no-device interval. The first background scan
    // (HotplugMonitor::initialSnapshotTaken) switches to the normal interval
    // when a device is present.
    updateMonitoringInterval(0);

    qCDebug(log_device_manager) << "Starting hotplug monitoring with normal interval:" << intervalMs
                                << "ms, initial interval:" << m_currentInterval << "ms";

    // No device discovery here: HotplugMonitor primes its snapshot in the
    // background so constructing the singleton never blocks the GUI thread.
    m_hotplugMonitor->start(m_currentInterval);
    m_monitoring = true;
    
    emit monitoringStarted();
}

void DeviceManager::stopHotplugMonitoring()
{
    if (!m_monitoring) {
        return;
    }
    
    qCDebug(log_device_manager) << "Stopping hotplug monitoring";
    
    m_hotplugTimer->stop();
    m_monitoring = false;
    
    emit monitoringStopped();
}

QList<DeviceInfo> DeviceManager::listSelectableDevices(bool rediscover)
{
    if (!rediscover) {
        QList<DeviceInfo> cached = getCurrentDevices();
        if (!cached.isEmpty()) {
            return selectableDevices(cached);
        }
    }
    return selectableDevices(discoverDevices());
}

QList<DeviceInfo> DeviceManager::getCurrentDevices() const
{
    QMutexLocker locker(&m_mutex);
    return m_currentDevices;
}

QString DeviceManager::getDeviceTree() const
{
    QList<DeviceInfo> devicesCopy;
    AbstractPlatformDeviceManager* pm = nullptr;
    {
        QMutexLocker locker(&m_mutex);
        devicesCopy = m_currentDevices;
        pm = m_platformManager;
    }

    if (pm) {
        QString detailed = pm->getDeviceTreeDetailed();
        if (!detailed.isEmpty()) return detailed;
        return pm->formatDeviceTreeFromDevices(devicesCopy);
    }

    if (devicesCopy.isEmpty()) return QString("No devices found");

    QStringList lines;
    QList<DeviceInfo> sorted = devicesCopy;
    std::sort(sorted.begin(), sorted.end(), [](const DeviceInfo& a, const DeviceInfo& b){
        return a.portChain < b.portChain;
    });

    for (const DeviceInfo& d : sorted) {
        lines << QString("%1").arg(d.portChain);
        if (!d.vid.isEmpty() || !d.pid.isEmpty()) {
            lines << QString("  VID: %1 PID: %2").arg(d.vid, d.pid);
        }
        if (!d.serialPortPath.isEmpty()) lines << QString("  Serial: %1").arg(d.serialPortPath);
        if (!d.hidDevicePath.isEmpty()) lines << QString("  HID: %1").arg(d.hidDevicePath);
        if (!d.cameraDevicePath.isEmpty()) lines << QString("  Camera: %1").arg(d.cameraDevicePath);
        if (!d.audioDevicePath.isEmpty()) lines << QString("  Audio: %1").arg(d.audioDevicePath);
        if (!d.deviceInstanceId.isEmpty()) lines << QString("  DeviceInstanceId: %1").arg(d.deviceInstanceId);
    }

    return lines.join("\n");
} 

void DeviceManager::onHotplugTimerTimeout()
{
    qCDebug(log_device_manager) << "Hotplug timer timeout - checking for device changes";
    if (!m_monitoring) {
        return;
    }

    QList<DeviceInfo> currentDevices = discoverDevices();
    int previousDeviceCount = m_lastSnapshot.size();
    int currentDeviceCount = currentDevices.size();
    
    compareDeviceSnapshots(currentDevices, m_lastSnapshot);
    m_lastSnapshot = currentDevices;
    
    // Update monitoring interval if device count changed
    if ((previousDeviceCount == 0) != (currentDeviceCount == 0)) {
        updateMonitoringInterval(currentDeviceCount);
        if (m_hotplugMonitor && m_monitoring) {
            m_hotplugMonitor->updateInterval(m_currentInterval);
        }
    }
    
    emit devicesChanged(currentDevices);
}

#ifdef Q_OS_LINUX
void DeviceManager::onLinuxDevicesDiscovered(const QList<DeviceInfo>& devices)
{
    QMutexLocker locker(&m_mutex);
    m_currentDevices = devices;
    qCDebug(log_device_manager) << "Async discovery completed with" << devices.size() << "devices";
    emit devicesChanged(devices);
}

void DeviceManager::onLinuxDiscoveryError(const QString& error)
{
    qCWarning(log_device_manager) << "Async discovery error:" << error;
    emit errorOccurred(error);
}
#endif

void DeviceManager::compareDeviceSnapshots(const QList<DeviceInfo>& current,
                                          const QList<DeviceInfo>& previous)
{
    // Find added devices
    for (const DeviceInfo& currentDevice : current) {
        QString key = currentDevice.getUniqueKey();
        DeviceInfo previousDevice = findDeviceByKey(previous, key);

        if (!previousDevice.isValid()) {
            // Device was added - check debounce manager for rapid reconnect
            bool isRapidReconnect = false;
            if (m_debounceManager) {
                isRapidReconnect = m_debounceManager->handleDeviceAdded(key, currentDevice.cameraDevicePath);
            }

            if (isRapidReconnect) {
                qCDebug(log_device_manager) << "Rapid reconnect detected for:" << currentDevice.portChain;
                // Rapid reconnect - emit both removed and added for proper handling
                emit deviceRemoved(currentDevice);
                emit deviceAdded(currentDevice);
            } else {
                qCDebug(log_device_manager) << "Device added:" << currentDevice.portChain;
                emit deviceAdded(currentDevice);
            }

        } else if (!(currentDevice == previousDevice)) {
            // Device was modified
            qCDebug(log_device_manager) << "Device modified:" << currentDevice.portChain;
            emit deviceModified(previousDevice, currentDevice);
        }
    }

    // Find removed devices
    for (const DeviceInfo& previousDevice : previous) {
        QString key = previousDevice.getUniqueKey();
        DeviceInfo currentDevice = findDeviceByKey(current, key);

        if (!currentDevice.isValid()) {
            // Device was removed - notify debounce manager
            if (m_debounceManager) {
                m_debounceManager->handleDeviceRemoved(key, previousDevice.cameraDevicePath);
            }
            qCDebug(log_device_manager) << "Device removed:" << previousDevice.portChain;
            emit deviceRemoved(previousDevice);
        }
    }
}

DeviceInfo DeviceManager::findDeviceByKey(const QList<DeviceInfo>& devices, const QString& key)
{
    for (const DeviceInfo& device : devices) {
        if (device.getUniqueKey() == key) {
            return device;
        }
    }
    return DeviceInfo(); // Invalid device
}

void DeviceManager::checkForChanges()
{
    // Always use DeviceManager's own detection logic. Avoid delegating to HotplugMonitor
    onHotplugTimerTimeout();
}

void DeviceManager::forceRefresh()
{
    qCDebug(log_device_manager) << "Force refreshing device list";

    // Clear platform manager cache if available
    if (m_platformManager) {
        m_platformManager->clearCache();
    }

    // Trigger device discovery and notify of changes
    QList<DeviceInfo> currentDevices = discoverDevices();
    compareDeviceSnapshots(currentDevices, m_lastSnapshot);
    m_lastSnapshot = currentDevices;

    emit devicesChanged(currentDevices);
}

void DeviceManager::invalidateDeviceCache()
{
    // Clear platform manager cache WITHOUT triggering discovery or emitting signals.
    // This is safe to call during hotplug recovery — no re-entrancy risk.
    if (m_platformManager) {
        m_platformManager->clearCache();
        qCDebug(log_device_manager) << "Device cache invalidated (no signal emitted)";
    }
}

bool DeviceManager::switchHIDDeviceByPortChain(const QString& portChain)
{
    qCDebug(log_device_manager) << "Attempting to switch HID device to device at port chain:" << portChain;
    
    try {
        QString hidPortChain = getCompositePortChain(portChain);
        VideoHid& videoHid = VideoHid::getInstance();
        bool success = videoHid.switchToHIDDeviceByPortChain(hidPortChain);
        
        if (success) {
            qCInfo(log_device_manager) << "✓ Successfully switched HID device to port chain:" << hidPortChain;
        } else {
            qCWarning(log_device_manager) << "Failed to switch HID device to port chain:" << hidPortChain;
        }
        
        return success;
    } catch (const std::exception& e) {
        qCCritical(log_device_manager) << "Exception while switching HID device:" << e.what();
        return false;
    }
}

bool DeviceManager::switchAudioDeviceByPortChain(const QString& portChain)
{
    qCDebug(log_device_manager) << "Attempting to switch audio device to device at port chain:" << portChain;
    
    try {
        QString audioPortChain = getCompositePortChain(portChain);
        AudioManager& audioManager = AudioManager::getInstance();
        bool success = audioManager.switchToAudioDeviceByPortChain(audioPortChain);
        
        if (success) {
            qCInfo(log_device_manager) << "✓ Successfully switched audio device to port chain:" << audioPortChain;
        } else {
            qCWarning(log_device_manager) << "Failed to switch audio device to port chain:" << audioPortChain;
        }
        
        return success;
    } catch (const std::exception& e) {
        qCCritical(log_device_manager) << "Exception while switching audio device:" << e.what();
        return false;
    }
}

bool DeviceManager::mayAdoptUnit(const QString& portChain) const
{
    const QString selected = GlobalSetting::instance().getProcessPortChain();
    if (selected.isEmpty() || selected == portChain) {
        return true;
    }

    // A lone unit moved to another USB port: follow it instead of requiring
    // a restart. With several units plugged in, keep the explicit selection.
    QSet<QString> chains;
    for (const DeviceInfo& device : getCurrentDevices()) {
        if (!device.portChain.isEmpty()) {
            chains.insert(device.portChain);
        }
    }
    if (chains.size() == 1 && chains.contains(portChain)) {
        qCInfo(log_device_manager) << "Selected unit" << selected
                                   << "is gone, following the only unit at" << portChain;
        GlobalSetting::instance().setOpenterfacePortChain(portChain);
        return true;
    }
    return false;
}

bool DeviceManager::switchSerialPortByPortChain(const QString& portChain)
{
    qCDebug(log_device_manager) << "Attempting to switch serial port to device at port chain:" << portChain;
    
    try {
        QString serialPortChain = getSerialPortChain(portChain);
        SerialPortManager& serialPortManager = SerialPortManager::getInstance();
        bool success = serialPortManager.switchSerialPortByPortChain(serialPortChain);
        
        if (success) {
            qCInfo(log_device_manager) << "✓ Successfully switched serial port to port chain:" << serialPortChain;
        } else {
            qCWarning(log_device_manager) << "Failed to switch serial port to port chain:" << serialPortChain;
        }
        
        return success;
    } catch (const std::exception& e) {
        qCCritical(log_device_manager) << "Exception while switching serial port:" << e.what();
        return false;
    }
}

// Determine chip type based on DeviceInfo (vid/pid or device paths).
// This function intentionally does not consult VideoHid runtime detection.
VideoChipType DeviceManager::getChipTypeForDevice(const DeviceInfo& device)
{
    // Use stored HID VID/PID if available, otherwise fall back to main device VID/PID
    QString vid = device.hidVid.isEmpty() ? device.vid : device.hidVid;
    QString pid = device.hidPid.isEmpty() ? device.pid : device.hidPid;

    if (!vid.isEmpty() && !pid.isEmpty()) {
        vid = vid.toUpper().remove("0X");
        pid = pid.toUpper().remove("0X");

        if (vid == OPENTERFACE_VID.toUpper() && pid == OPENTERFACE_PID.toUpper()) {
            return VideoChipType::MS2109;
        }
        if (vid == OPENTERFACE_VID_V2.toUpper() && pid == OPENTERFACE_PID_V2.toUpper()) {
            return VideoChipType::MS2130S;
        }
        if (vid == OPENTERFACE_VID_V3.toUpper() && pid == OPENTERFACE_PID_V3.toUpper()) {
            // V3 (345F:2109) uses MS2109S register mapping
            return VideoChipType::MS2109S;
        }
    }

    return VideoChipType::UNKNOWN;
}

VideoChipType DeviceManager::getChipTypeForPortChain(const QString& portChain)
{
    if (portChain.isEmpty()) return VideoChipType::UNKNOWN;
    QList<DeviceInfo> devices = getDevicesByPortChain(portChain);
    qCDebug(log_device_manager) << "Found" << devices.size() << "devices for port chain:" << portChain;
    if (devices.isEmpty()) return VideoChipType::UNKNOWN;

    // Prefer device entries that have HID or composite interfaces
    for (const DeviceInfo& d : devices) {
        qCDebug(log_device_manager) << "Checking HID device, vid:" << d.vid << "pid:" << d.pid;
        if (d.hasHidDevice()) {
            VideoChipType t = getChipTypeForDevice(d);
            qCDebug(log_device_manager) << "Determined chip type from HID device:" << (t == VideoChipType::MS2109 ? "MS2109" : (t == VideoChipType::MS2130S ? "MS2130S" : "Unknown"));
            if (t != VideoChipType::UNKNOWN) return t;
        }
    }
    qCDebug(log_device_manager) << "No HID devices found for port chain, checking composite devices";
    // Otherwise fall back to the first device
    return getChipTypeForDevice(devices.first());
}

bool DeviceManager::isMS2109(const DeviceInfo& device)
{
    return getChipTypeForDevice(device) == VideoChipType::MS2109;
}

bool DeviceManager::isMS2130S(const DeviceInfo& device)
{
    return getChipTypeForDevice(device) == VideoChipType::MS2130S;
}

void DeviceManager::updateMonitoringInterval(int deviceCount)
{
    int newInterval = (deviceCount == 0) ? m_noDeviceInterval : m_normalInterval;
    
    if (newInterval != m_currentInterval) {
        m_currentInterval = newInterval;
        qCDebug(log_device_manager) << "Updated monitoring interval to" << m_currentInterval
                                   << "ms (device count:" << deviceCount << ")";
    }
}

void DeviceManager::setupDebounceManagerConnections()
{
    if (!m_debounceManager) return;

    connect(m_debounceManager, &device::HotplugDebounceManager::deviceRapidlyReconnected,
            this, [this](const QString& deviceId, const QString& devicePath) {
                qCInfo(log_device_manager) << "Rapid reconnect detected - device:" << deviceId
                                          << "path:" << devicePath;
                emit deviceAdded(DeviceInfo());
            });

    connect(m_debounceManager, &device::HotplugDebounceManager::fastScanStarted,
            this, [this]() {
                qCInfo(log_device_manager) << "Fast scan started - adjusting monitoring interval";
                if (m_hotplugTimer) {
                    m_hotplugTimer->setInterval(device::HotplugDebounceManager::FAST_SCAN_INTERVAL_MS);
                }
            });

    connect(m_debounceManager, &device::HotplugDebounceManager::fastScanEnded,
            this, [this]() {
                qCInfo(log_device_manager) << "Fast scan ended - restoring normal monitoring interval";
                if (m_hotplugTimer) {
                    m_hotplugTimer->setInterval(m_currentInterval);
                }
            });
}

void DeviceManager::handleDebouncedDeviceRemoved(const DeviceInfo& device)
{
    if (m_debounceManager) {
        m_debounceManager->handleDeviceRemoved(device.getUniqueKey(), device.cameraDevicePath);
    }
}

void DeviceManager::handleDebouncedDeviceAdded(const DeviceInfo& device)
{
    if (m_debounceManager) {
        m_debounceManager->handleDeviceAdded(device.getUniqueKey(), device.cameraDevicePath);
    }
}

bool DeviceManager::isFastScanning() const
{
    return m_debounceManager ? m_debounceManager->isFastScanning() : false;
}
