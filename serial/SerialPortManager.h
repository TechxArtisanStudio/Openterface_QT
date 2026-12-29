/*
* ========================================================================== *
*                                                                            *
*    This file is part of the Openterface Mini KVM App QT version            *
*                                                                            *
*    Copyright (C) 2024   <info@openterface.com>                             *
*                                                                            *
*    This program is free software: you can redistribute it and/or modify    *
*    it under the terms of the GNU General Public License as published by    *
*    the Free Software Foundation version 3.                                 *
*                                                                            *
*    This program is distributed in the hope that it will be useful, but     *
*    WITHOUT ANY WARRANTY; without even the implied warranty of              *
*    MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the GNU        *
*    General Public License for more details.                                *
*                                                                            *
*    You should have received a copy of the GNU General Public License       *
*    along with this program. If not, see <http://www.gnu.org/licenses/>.    *
*                                                                            *
* ========================================================================== *
*/

#ifndef SERIALPORTMANAGER_H
#define SERIALPORTMANAGER_H

#include "../ui/statusevents.h"
#include <QObject>
#include <QSerialPort>
#include <QThread>
#include <QTimer>
#include <QLoggingCategory>
#include <QDateTime>
#include <QElapsedTimer>
#include <QMutex>
#include <QQueue>
#include <QWaitCondition>
#include <QEventLoop>
#include <atomic>
#include <memory>

#include "ch9329.h"
#include "chipstrategy/IChipStrategy.h"
#include "chipstrategy/ChipStrategyFactory.h"
#include "protocol/SerialProtocol.h"
#include "watchdog/ConnectionWatchdog.h"
#include "../core/serial_endpoint.h"
#ifdef USE_OPENTERFACE_CORE
#include <openterface/transport.h>
#endif
#include "FactoryResetManager.h"
#include "../ui/advance/diagnostics/LogWriter.h"

Q_DECLARE_LOGGING_CATEGORY(log_core_serial)

// Forward declarations
class DeviceInfo;
class SerialCommandCoordinator;
class SerialStateManager;
class SerialStatistics;
class SerialHotplugHandler;

// Serial port state machine to prevent race conditions during hotplug
enum class SerialPortState : uint8_t {
    CLOSED = 0,           // No port instance or port closed
    OPENING,              // Open in progress
    OPEN,                 // Port open and ready
    CLOSING,              // Close in progress (deleteLater pending)
    ERROR_STATE           // Error occurred, reject new opens until cleared
};

// Chip type enumeration (kept for backward compatibility)
// New code should use ChipTypeId from ChipStrategyFactory.h
enum class ChipType : uint32_t {
    UNKNOWN = 0,
    CH9329 = 0x1A867523,     // 1A86:7523 - Supports both 9600 and 115200, requires commands for baudrate switching and reset
    CH32V208 = 0x1A86FE0C    // 1A86:FE0C - Only supports 115200, uses simple close/reopen for baudrate changes
};

// Struct to hold configuration command results (kept for backward compatibility)
// New code should use ChipConfigResult from IChipStrategy.h
struct ConfigResult {
    bool success = false;
    int workingBaudrate = 9600;  // Use literal value instead of SerialPortManager::DEFAULT_BAUDRATE
    uint8_t mode = 0;
};

class SerialPortManager : public QObject, public IRecoveryHandler, public ISerialEndpoint
{
    Q_OBJECT

public:
    static const int BAUDRATE_HIGHSPEED = 115200;
    static const int BAUDRATE_LOWSPEED = 9600;
    // Set the default baudrate to 9600 for better compatibility
    static const int DEFAULT_BAUDRATE = BAUDRATE_LOWSPEED;
    static const int SERIAL_TIMER_INTERVAL = 5000;
    
    static SerialPortManager& getInstance() {
        static SerialPortManager instance; // Guaranteed to be destroyed, instantiated on first use.
        return instance;
    }
    
    SerialPortManager(SerialPortManager const&) = delete; // Don't Implement
    void operator=(SerialPortManager const&) = delete; // Don't implement

    virtual ~SerialPortManager(); // Declare the destructor

    void setEventCallback(StatusEventCallback* callback);
    bool openPort(const QString &portName, int baudRate);
    void closePort();
    bool restartPort();

    bool getNumLockState();
    bool getCapsLockState();
    bool getScrollLockState();

    Q_INVOKABLE bool writeData(const QByteArray &data);
    bool writeDataInThread(const QByteArray &data);
    bool sendAsyncCommand(const QByteArray &data, bool force);
    bool sendResetCommand();
    QByteArray sendSyncCommand(const QByteArray &data, bool force);

    // ── ISerialEndpoint (Core transport bridge) ────────────────────────────
    // attach()/detach() bind to the existing QSerialPort; they never open or
    // close it, so Core cannot double-open the port.
    bool attach(const QString &path, int baudRate) override;
    void detach() override;
    bool isAttached() const override;
    bool writeBytes(const uint8_t *buf, size_t len) override;
    size_t readBytes(uint8_t *buf, size_t capacity) override;
    
    // Lock key toggle commands (high-level interface)
    bool toggleNumLock();        // Send NumLock toggle command to device
    bool toggleCapsLock();       // Send CapsLock toggle command to device
    bool toggleScrollLock();     // Send ScrollLock toggle command to device

    bool reconfigureHidChip(int targetBaudrate = DEFAULT_BAUDRATE);
    bool factoryResetHipChipV191();
    bool factoryResetHipChip();
    
    // Synchronous factory reset methods for diagnostics
    bool factoryResetHipChipSync(int timeoutMs = 10000);
    bool factoryResetHipChipV191Sync(int timeoutMs = 5000);
    void restartSwitchableUSB();
    void setUSBconfiguration(int targetBaudrate = DEFAULT_BAUDRATE);
    void changeUSBDescriptor();
    bool setBaudRate(int baudrate);
    void setUserSelectedBaudrate(int baudrate); // Set baudrate from user menu selection
    void clearStoredBaudrate(); // Clear stored baudrate setting
    
    // ARM architecture detection and performance prompt
    static bool isArmArchitecture();
    void checkArmBaudratePerformance(int baudrate); // Check and emit signal if needed
    void setCommandDelay(int delayMs);  // set the delay
    void stop(); //stop the serial port manager

    // DeviceManager integration methods
    // void checkDeviceConnections(const QList<DeviceInfo>& devices);
    
    // Serial port switching by port chain (similar to CameraManager and VideoHid)
    bool switchSerialPortByPortChain(const QString& portChain);
    // HOTPLUG FIX: Force-clear the m_openInProgress lock. Used by DeviceCoordinator before
    // menu-triggered device switches to prevent deadlock when a stale lock persists from
    // a prior lifecycle-managed operation that was interrupted by device removal.
    void forceResetSerialOpen();
    QString getCurrentSerialPortPath() const;
    QString getCurrentSerialPortChain() const;
    bool isPortReady() const { return ready.load(); }
    bool isPortOpen() const;
    
    // Hotplug monitoring integration
    void connectToHotplugMonitor();
    void disconnectFromHotplugMonitor();
    
    // Enhanced stability features (delegated to ConnectionWatchdog - Phase 3 refactoring)
    void enableAutoRecovery(bool enable = true);
    void setMaxRetryAttempts(int maxRetries);
    void setMaxConsecutiveErrors(int maxErrors);
    bool isConnectionStable() const;
    int getConsecutiveErrorCount() const;
    int getConnectionRetryCount() const;
    void forceRecovery();
    
    // IRecoveryHandler interface implementation (Phase 3 refactoring)
    bool performRecovery(int attempt) override;
    void onRecoveryFailed() override;
    void onRecoverySuccess() override;
    
    // Factory reset helper - polls for ready state after reconnection
    void startReadyStatePolling(const QString& portName);
    
    // Get current baudrate
    int getCurrentBaudrate() const;
    
    // Statistics - delegated to SerialStatistics module
    void startStats();
    void stopStats();
    void resetStats();
    int getCommandsSent() const;
    int getResponsesReceived() const;
    double getResponseRate() const;
    qint64 getStatsElapsedMs() const;
    
    // Chip type detection and management
    ChipType detectChipType(const QString &portName) const;
    ChipType getCurrentChipType() const { return m_currentChipType; }
    inline bool isChipTypeCH32V208() const { return m_currentChipType == ChipType::CH32V208; }
    inline bool isChipTypeCH9329() const { return m_currentChipType == ChipType::CH9329; }

    // Check if CH340 driver is installed (required for CH9329 chip)
    static bool checkCH340DriverInstalled();

    // Check if CH9329 USB device is present but CH340 driver is missing
    // Uses USB enumeration (not serial port) so it works even without driver
    static bool isCH9329PresentAndDriverMissing();

    // Get firmware version from connected device (uses CMD_GET_PARA_CFG)
    QString getFirmwareVersionSync();
    
    // New USB switch methods for CH32V208 serial port (firmware with new protocol)
    void switchUsbToHostViaSerial();      // Switch USB to host via serial command (57 AB 00 17...)
    void switchUsbToTargetViaSerial();    // Switch USB to target via serial command (57 AB 00 17...)
    
    // Logging
    void log(const QString& message);
    QString getSerialLogFilePath() const;
    void setSerialLogFilePath(const QString& path);
    
    // Enable/disable debug logging for diagnostics
    static void enableDebugLogging(bool enabled);

public slots:
    void setDiagnosticsDialogActive(bool active);

signals:
    void dataReceived(const QByteArray &data);
    void dataSent(const QByteArray &data);
    void serialPortConnected(const QString &portName);
    void serialPortDisconnected(const QString &portName);
    void serialPortConnectionSuccess(const QString &portName);
    // HOTPLUG FIX: Lightweight signal emitted when switchSerialPortByPortChain detects the port
    // is already open and ready (early return path). Unlike serialPortConnectionSuccess, this signal
    // does NOT trigger onSerialPortConnectionSuccess (heavy initialization: reconnectTimerSignals,
    // resetErrorCounters, sendAsyncCommand CMD_GET_INFO). It only notifies the lifecycle handler
    // to advance the session state machine. Prevents destabilizing an already-running serial connection.
    void serialAlreadyConnected(const QString &portName);
    void sendCommandAsync(const QByteArray &command, bool waitForAck);
    void connectedPortChanged(const QString &portName, const int &baudrate);
    void serialPortSwitched(const QString& fromPortChain, const QString& toPortChain);
    void serialPortDeviceChanged(const QString& oldPortPath, const QString& newPortPath);
    void armBaudratePerformanceRecommendation(int currentBaudrate); // Signal for ARM performance recommendation
    void parameterConfigurationSuccess(); // Signal emitted when parameter configuration is successful and reset is needed
    void syncResponseReady();  // Emitted when m_syncCommandResponse is filled for sync commands
    void usbStatusChanged(bool isToTarget);  // New signal: true = target, false = host
    void targetUSBStatus(bool isTargetUSBConnected);
    void getInfoCapabilitiesReceived(uint8_t capabilities); // GET_INFO / 0x81 data[4]
    void keyStatesChanged(bool numLock, bool capsLock, bool scrollLock); // Key state updates (thread-safe)
    void serialPortReset(bool isStarted); // Serial port reset started/ended
    void statusUpdate(const QString &status); // General status update for UI
    void factoryReset(bool isStarted); // Factory reset started/ended
    void driverInstallationRequired(); // Emitted when CH9329 detected but CH340 driver is missing

    // Emitted when serial recovery (RTS reset) has failed and the device is not truly present
    // on the USB bus. DeviceLifecycleManager uses this to trigger USB hub port reset as a
    // last-resort recovery mechanism (Linux only, for CH32V208 enumeration failure after target restart).
    void serialRecoveryFailed();
    
    void requestFactoryReset();
    void requestFactoryResetV191();
    
    // Signals to notify completion of reset operations
    void resetHidChipCompleted(bool success);
    void factoryResetCompleted(bool success);
    
    void logMessage(const QString& msg);
    
    // New signal for applying hardware settings in worker thread
    void requestApplyHardwareSetting(int baudrate, uint8_t mode, bool needFactoryReset);
    
private slots:
    void observeSerialPortNotification();
    void readData();
    void bytesWritten(qint64 bytes);
    
    void initializeSerialPortFromPortChain();
    
    void handleFactoryReset();
    void handleFactoryResetV191();
    
    // Hardware setting application (runs in worker thread)
    void applyHardwareSettingInternal(int baudrate, uint8_t mode, bool needFactoryReset);
    
    // New async restart methods to replace blocking operations
    void restartPortInternalAsync(const QString &portName, qint32 baudRate);
    void stopAllTimers(bool disconnectSignals = true);
    void reconnectTimerSignals();
    
    // Async helper methods for non-blocking port operations
    void continueInitializeWithBaudrates(const QString &portName, qint32 baud, int cycle, int cycles);
    void validatePortAfterSettle(const QString &portName, qint32 baud, int cycle, int cycles);
    void continueOpenPortRetry(const QString &portName, qint32 baudRate, int attempt, int maxRetries);
    bool completeSwitchSerialPort(const DeviceInfo& selectedDevice, const QString& previousPortPath, const QString& previousPortChain, const QString& portChain);
    void startAsyncPortRetries(const QString &portName, const QList<int> &baudOrder, int baudIndex, int cycle, int maxCycles);
    void validateAsyncPortRetry(const QString &portName, int baud, const QList<int> &baudOrder, int baudIndex, int cycle, int maxCycles);

    // /*
    //  * Check if the USB switch status
    //  * CH340 DSR pin is connected to the hard USB toggle switch,
    //  * HIGH value means connecting to host, while LOW value means connecting to target
    //  */
    // void checkSwitchableUSB();

    void onSerialPortConnected(const QString &portName);
    void onSerialPortDisconnected(const QString &portName);
    void onSerialPortConnectionSuccess(const QString &portName);
    void onUsbStatusCheckTimeout();  // New slot for USB status check timer
    void onGetInfoTimeout();  // New slot for periodic GET_INFO requests
    void handleTargetUsbStatusChanged(bool connected);  // Detect target restart and trigger RTS recovery
    
    
private:
    SerialPortManager(QObject *parent = nullptr);
    QSerialPort *serialPort;

    void sendCommand(const QByteArray &command, bool waitForAck);
    
    // Refactored helper methods for onSerialPortConnected
    int determineBaudrate() const;
    bool openPortWithRetries(const QString &portName, int tryBaudrate);
    ConfigResult sendAndProcessConfigCommand();
    void handleChipSpecificLogic(const ConfigResult &config);
    void storeBaudrateIfNeeded(int workingBaudrate);
    
    // SerialPort validation helper with detailed diagnostics
    bool isSerialPortValid() const;

    // Check if a known device (CH9329/CH32V208) is present on the USB bus by VID/PID.
    // Used as a fallback when port name matching fails (e.g., Linux device node renaming).
    bool isKnownDevicePresent() const;
    
    // Thread-safe baudrate setting (must be called from worker thread to access serialPort)
    bool setBaudRateInternal(int baudRate);
    
    // Thread-safe port closing (ensures QSocketNotifier operations happen in worker thread)
    void closePortInternal(bool deleteAfterClose = false);
    void closePortInternalMainThread();
    void completePortCloseCleanup();
    void openSerialPortInThread(bool& openResult, QSerialPort::SerialPortError& lastError);
    bool restartPortInternal(const QString &portName, qint32 baudRate);
    bool handleFactoryResetInternal();
    bool handleFactoryResetV191Internal();
    
    // Synchronous reset internal implementations (run in worker thread)
    bool handleFactoryResetSyncInternal(int timeoutMs);
    bool handleFactoryResetV191SyncInternal(int timeoutMs);
    
    // Helper for blocking wait with timeout
    bool waitForFactoryResetCompletion(int timeoutMs);

    QSet<QString> availablePorts;
    
    QThread *m_serialWorkerThread;
    QTimer *serialTimer;

    QList<QSerialPortInfo> m_lastPortList;
    std::atomic<bool> ready = false;
    StatusEventCallback* eventCallback = nullptr;
    // Legacy state variables moved to SerialStateManager
    void updateSpecialKeyState(uint8_t data);
    QDateTime lastSerialPortCheckTime;
    
    // Variable to store the latest update time
    QDateTime latestUpdateTime;
    QElapsedTimer m_lastCommandTime;  // New member for timing
    int m_commandDelayMs;  // New member for configurable delay
    
    // Current serial port tracking
    QString m_currentSerialPortPath;
    QString m_currentSerialPortChain;
    ChipType m_currentChipType = ChipType::UNKNOWN;

    // Target status liveness: GET_INFO response tracking (status bar accuracy)
    QElapsedTimer m_lastGetInfoResponseTimer;
    bool m_getInfoResponseSeen = false;
    bool m_targetStatusStale = false;

    // ── Core transport bridge state ────────────────────────────────────────
    std::atomic<bool> m_endpointAttached{false};
    QByteArray m_receiveBuffer;          // fed by readData(), drained by readBytes()
    mutable QMutex m_receiveBufferMutex;
#ifdef USE_OPENTERFACE_CORE
    op_transport_t m_coreTransport{};
    bool m_coreTransportReady = false;
    bool m_writeDelegateInstalled = false;
    void ensureCoreTransportReady();
    void releaseCoreTransport();
#endif
    
    // Chip strategy for chip-specific operations (Phase 1 refactoring)
    std::unique_ptr<IChipStrategy> m_chipStrategy;
    
    // Protocol layer for packet building/parsing (Phase 2 refactoring)
    std::unique_ptr<SerialProtocol> m_protocol;
    
    // Command coordinator for command handling (Phase 4 refactoring)
    std::unique_ptr<SerialCommandCoordinator> m_commandCoordinator;
    
    // State manager for centralized state management (Phase 4 refactoring)
    std::unique_ptr<SerialStateManager> m_stateManager;
    
    // Statistics module for performance monitoring (Phase 4 refactoring)
    std::unique_ptr<SerialStatistics> m_statistics;
    
    // Connection watchdog for monitoring and recovery (Phase 3 refactoring)
    std::unique_ptr<ConnectionWatchdog> m_watchdog;
    
    // Enhanced stability members (some delegated to ConnectionWatchdog)
    std::atomic<bool> m_isShuttingDown = false;

    // Indicates an open operation is currently in progress to prevent concurrent opens
    std::atomic<bool> m_openInProgress{false};
    // Timestamp (ms since epoch) of the last time m_openInProgress was set to true.
    // Used to detect stuck/stale locks caused by worker-thread death or unhandled exceptions.
    std::atomic<qint64> m_lastOpenAttemptTime{0};

    // Indicates a baud-rate change is in progress; used to suppress transient errors
    std::atomic<bool> m_baudChangeInProgress{false};

    // Serial port state machine to prevent race conditions
    std::atomic<SerialPortState> m_portState{SerialPortState::CLOSED};

    // Set (in the worker thread only) while a synchronous command is collecting
    // its reply via waitForReadyRead(). readData() must leave the bytes in the
    // port buffer while this is set, otherwise the directly-connected readyRead
    // slot drains the reply before the synchronous collector can read it.
    std::atomic<bool> m_syncCommandInProgress{false};

    // Flag set to true when device is detected as unplugged, preventing port operations until cleared
    // This prevents race conditions where open attempts occur while device is being removed
    std::atomic<bool> m_deviceUnpluggedDetected{false};
    std::atomic<bool> m_deviceUnplugCleanupInProgress{false};

    // Target-side recovery state: set true when target USB disconnects detected (target restart).
    // Blocks new commands and escalates recovery to RTS hardware reset until target reconnects.
    std::atomic<bool> m_targetRecoveryInProgress{false};
    QTimer* m_targetDisconnectRecoveryTimer = nullptr;  // Debounce timer for target disconnect recovery

    // Host-side RTS recovery state: set true when CH32V208 becomes unresponsive on host USB
    // (error code 6 after error code 8). Triggers RTS hardware reset to recover the chip.
    std::atomic<bool> m_rtsRecoveryInProgress{false};

    // ZOMBIE STATE FIX: Consecutive TX failure counter.
    // When serialPort->write() fails repeatedly without firing errorOccurred (zombie state),
    // this counter detects the condition and triggers fast recovery (RTS reset).
    // Without this, the only detection is ConnectionWatchdog's 30s communication timeout.
    std::atomic<int> m_consecutiveTxFailures{0};
    static constexpr int TX_FAILURE_RECOVERY_THRESHOLD = 3;  // Trigger recovery after 3 consecutive failures

    // Fatal error handling guard: set true when error code 6 (ResourceError) is handled.
    // Prevents duplicate handling and ensures the serial port is closed immediately to
    // stop the error flood (millions of error signals from broken USB device).
    std::atomic<bool> m_fatalErrorHandled{false};

    // Legacy error counters removed - handled by SerialStatistics and ConnectionWatchdog
    QTimer* m_connectionWatchdog;
    QTimer* m_errorRecoveryTimer;
    QTimer* m_usbStatusCheckTimer;
    QTimer* m_getInfoTimer;  // Timer for periodic GET_INFO requests
    // Flag to suppress periodic GET_INFO while diagnostics dialog is active
    bool m_suppressGetInfo = false;
    QMutex m_diagMutex;
    QMutex m_serialPortMutex;
    QQueue<QByteArray> m_commandQueue;
    QMutex m_commandQueueMutex;
    bool m_autoRecoveryEnabled = true;
    int m_maxRetryAttempts = 5;
    int m_maxConsecutiveErrors = 10;
    QElapsedTimer m_lastSuccessfulCommand;
    QElapsedTimer m_errorTrackingTimer;
    QElapsedTimer m_lastErrorLogTime;      // Throttle error logging to prevent spam
    static constexpr int ERROR_LOG_THROTTLE_MS = 50;  // Min milliseconds between error processes
    bool m_errorHandlerDisconnected = false;
    static const int MAX_ERRORS_PER_SECOND = 10;
    
    // Data buffering for incomplete packets
    QByteArray m_incompleteDataBuffer;
    QMutex m_bufferMutex;
    static const int MAX_BUFFER_SIZE = 256; // Maximum buffer size to prevent memory issues

    // Hotplug recovery state
    int m_initRetryCount = 0;
    static constexpr int MAX_INIT_RETRIES = 3;
    QString m_pendingInitPortName;
    int m_pendingInitBaudrate = 0;

    // USB-level recovery for a wedged CH9329 (Linux only, no elevation needed).
    // One port reset per initialization sequence / per scheduled hotplug retry.
    int m_usbRecoverCount = 0;
    static constexpr int MAX_USB_RECOVERIES = 1;
    // How often a dead fd may be reopened on a node that still exists. A
    // re-enumeration destroys the fd but recreates the name, so EIO is not a
    // reason to wait for a removal; a genuinely wedged chip still gives up.
    static constexpr int MAX_NODE_REOPENS = 5;
    int m_nodeReopenCount = 0;
    std::atomic<bool> m_nodeRecoveryPending{false};
    // Re-resolve the tty and reopen it after the fd died. The node may come back
    // seconds later (ch341 rebinds asynchronously), so this polls a few times.
    void scheduleNodeRecovery(bool restart = true);
    // resolvedPortName receives the tty that exists AFTER the reset: the kernel
    // may re-probe ch341-uart as ttyUSB1 when ttyUSB0 is still being torn down,
    // so the caller must not keep using the old name.
    bool performUsbPortReset(const QString &portName, QString *resolvedPortName = nullptr);
    // /sys path of the USB device behind a tty (the directory that owns
    // busnum/devnum), and the reverse lookup by that path.
    static QString usbDeviceSysPathForTty(const QString &ttyName);
    static QString ttyForUsbDeviceSysPath(const QString &usbDevSysPath);
    // USB address (sysfs devnum) of the opened node. A re-enumeration can recreate
    // the SAME name (ttyUSB0) as a different device; the old fd is dead while the
    // path still exists, so name/path comparison alone cannot detect it. st_rdev is
    // useless for this: /dev/ttyUSB0 is always 188:0 no matter which physical device
    // it points at, while devnum is reassigned on every enumeration.
    static int usbDevNumForTty(const QString &ttyName);
    int m_currentSerialDevNum = -1;
    // Last known USB device path; survives tty renames so recovery can still
    // address /dev/bus/usb even when the old /dev/ttyUSB* is already gone.
    QString m_lastUsbDevSysPath;

    // Port chain delayed clear to prevent race conditions during rapid hotplug
    QTimer* m_portChainClearTimer = nullptr;
    QString m_pendingPortChainClear;
    
    // Sync command handling to prevent race conditions
    std::atomic<bool> m_pendingSyncCommand = false;
    QByteArray m_syncCommandResponse;
    QMutex m_syncResponseMutex;
    QWaitCondition m_syncResponseCondition;
    unsigned char m_pendingSyncExpectedKey = 0;
    
    // Internal state tracking for sync factory reset operations
    std::atomic<bool> m_factoryResetInProgress = false;
    std::atomic<bool> m_factoryResetResult = false;
    QMutex m_factoryResetMutex;
    QWaitCondition m_factoryResetCondition;

    // Factory reset manager (extracted for compatibility and testability)
    friend class FactoryResetManager;
    std::unique_ptr<FactoryResetManager> m_factoryResetManager;

    // New: Serial hotplug handler (extracted from inline logic)
    std::unique_ptr<SerialHotplugHandler> m_hotplugHandler;
    
    // Async message send/receive statistics (simple tracking)
    qint64 m_asyncMessagesSent = 0;
    qint64 m_asyncMessagesReceived = 0;
    QElapsedTimer m_asyncStatsTimer;
    static const int ASYNC_STATS_INTERVAL_MS = 1000; // Report every 1 second
    void checkAndLogAsyncMessageStatistics();
    
    // Async message imbalance detection (received >> sent)
    static constexpr double ASYNC_IMBALANCE_THRESHOLD = 1.5; // 150% threshold
    static const int ASYNC_IMBALANCE_TIMEOUT_MS = 3000; // 3 seconds tolerance
    QElapsedTimer m_imbalanceDetectionTimer;
    bool m_imbalanceDetected = false;
    
    // Legacy variables removed - functionality moved to specialized modules
    
    // Enhanced error handling
    void handleSerialError(QSerialPort::SerialPortError error);
    // Trigger RTS hardware reset when CH32V208 becomes unresponsive on host USB
    // (e.g., after target restart causes chip to enter bad state).
    // This recovers the chip without requiring physical replug on host side.
    void triggerRtsRecoveryForUnresponsiveDevice();
    // Attempt to resynchronize the buffer to the next valid header sequence (0x57 0xAB).
    // If resynchronization succeeds and completeData contains at least the minimal packet length,
    // return true. Otherwise update m_incompleteDataBuffer accordingly and return false.
    // bool resyncAndAlignHeader(QByteArray &completeData);
    void attemptRecovery();
    void resetErrorCounters();
    bool isRecoveryNeeded() const;
    void setupConnectionWatchdog();
    void stopConnectionWatchdog();
    int anotherBaudrate();
    
    // Helper methods for async initialization to fix race conditions
    void initializeCH9329Async(const QString &portName, int tryBaudrate);
    void initializeCH32V208Sync(const QString &portName);
    void attemptCH9329Connection(const QString &portName, const QList<int> &baudOrder, int baudIndex, int cycle, int maxCycles);

    // Hotplug recovery: delayed retry when initialization fails during rapid plug/unplug
    void scheduleInitRetry(const QString& portName, int baudrate);
    void attemptInitRetry();

    // Port chain protection: cancel pending clear when a new device connects
    void cancelPendingPortChainClear();
    
    QString statusCodeToString(uint8_t status) {
        switch (status) {
            case 0x00:
                return "Success"; 
            case 0xE1:
                return "Serial port recived one byte timeout";
            case 0xE2:
                return "Serial port recived package frist byte error";
            case 0xE3:
                return "Serial port recived command code error";
            case 0xE4:
                return "Serial port recived package checksum error";
            case 0xE5:
                return "Command parameter error";
            case 0xE6:
                return "The data frame failed to execute properly";
            default:
                return "Unknown status code";
        } 
    }
    
    // Command-based baudrate change for CH9329 and unknown chips
    bool applyCommandBasedBaudrateChange(int baudRate, const QString& logPrefix);
    
    // Command tracking methods
    void checkCommandLossRate();
    void resetCommandCounters();

    // Logging
    QThread* m_logThread;
    LogWriter* m_logWriter;
    QString m_logFilePath; // current serial log file path
};

#endif // SERIALPORTMANAGER_H