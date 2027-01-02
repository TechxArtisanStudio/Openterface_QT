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

#include "ui/mainwindow.h"
#include "ui/loghandler.h"
#include "ui/advance/envdialog.h"
#include "ui/globalsetting.h"
#include "ui/splashscreen.h"
#include "global.h"
#include "target/KeyboardLayouts.h"
#include "ui/languagemanager.h"
#include "ui/customkey/customkeymanager.h"
#include "log/opflogging.h"
#ifdef USE_OPENTERFACE_CORE
#include "core/qt_platform_backend.h"
#include "core/serial_io_bridge.h"
#include "serial/SerialPortManager.h"
#include <memory>
#endif
#include <QMetaType>
#include <QCoreApplication>
#include <QtPlugin>
#include <QtConcurrent>
#include <QPixmap>
#include <QTime>
#include <QEventLoop>
#include <QThread>
#include <QObject>
#include <QPointer>
#include <QFile>
#include <QFileInfo>
#include <QTimer>
#include <QMessageBox>
#include <QClipboard>
#include <QPushButton>
#include <cstdio>
#include <cstdlib>

// For stdout redirection in stdio mode
#ifdef Q_OS_WIN
#include <io.h>
#define dup _dup
#define dup2 _dup2
#ifndef STDOUT_FILENO
#define STDOUT_FILENO _fileno(stdout)
#endif
#ifndef STDERR_FILENO
#define STDERR_FILENO _fileno(stderr)
#endif
#else
#include <unistd.h>
#endif

// Stdio MCP transport support (headless mode for Claude Code)
#include "server/mcp/mcpServer.h"
#include "server/vnc/vncServer.h"
#include "server/webrtc/webRtcServer.h"
#include "server/rustdesk/rustDeskServer.h"
#include "device/DeviceManager.h"
#include "serial/SerialPortManager.h"
#include "host/cameramanager.h"
#include "ai/SharedToolExecutor.h"
#include "video/videohid.h"

#ifdef Q_OS_WIN
#include <windows.h>
#include <crtdbg.h>
#endif

// Import static Qt plugins only when building with static plugins
#if defined(QT_STATIC) || defined(QT_STATICPLUGIN)
// Image format plugins
Q_IMPORT_PLUGIN(QJpegPlugin)
Q_IMPORT_PLUGIN(QGifPlugin)
Q_IMPORT_PLUGIN(QICOPlugin)
Q_IMPORT_PLUGIN(QSvgPlugin)

// Platform plugins (Linux)
#ifdef Q_OS_LINUX
Q_IMPORT_PLUGIN(QXcbIntegrationPlugin)
// Q_IMPORT_PLUGIN(QOffscreenIntegrationPlugin)  // Commented out - not available in shared Qt build
// Note: Wayland plugin may not be properly built in static builds
// Q_IMPORT_PLUGIN(QWaylandEglPlatformIntegrationPlugin)
#endif
#endif

// Define global shutdown flag
QAtomicInteger<int> g_applicationShuttingDown(0);

// Logging category for main application startup
#ifdef USE_OPENTERFACE_CORE
// The Core serial transport borrows SerialPortManager's single QSerialPort
// connection; Core never opens the port itself.
static void installCoreSerialBridge()
{
    qt_core_set_serial_io_factory([](const QString &, int baud) -> std::unique_ptr<ISerialIo> {
        return std::make_unique<SerialIoBridge>(&SerialPortManager::getInstance(), baud);
    });
}
#endif

OPF_LOGGING_CATEGORY(log_app_main, "opf.app.main")

// GStreamer includes
#ifdef HAVE_GSTREAMER
#include <gst/gst.h>
#include <glib.h>  // For GLib log handling
#endif

#include <unistd.h>

void writeLog(const QString &message){
    QFile logFile("startup_log.txt");
    if (logFile.open(QIODevice::Append | QIODevice::Text)) {
        QTextStream out(&logFile);
        QString timestamp = QDateTime::currentDateTime().toString("yyyy-MM-dd hh:mm:ss");
        out << "[" << timestamp << "] " << message << "\n";
        logFile.close();
    } else {
    }
}

#ifdef HAVE_GSTREAMER
// Custom GLib log handler to suppress non-critical GStreamer messages
void suppressGLibMessages(const gchar *log_domain, GLogLevelFlags log_level, const gchar *message, gpointer user_data)
{
    Q_UNUSED(user_data)
    
    // Suppress specific known non-critical messages
    if (log_domain && (strcmp(log_domain, "GStreamer") == 0)) {
        if (strstr(message, "gst_value_set_int_range_step: assertion") ||
            strstr(message, "gst_alsa_device_new: assertion")) {
            return; // Suppress these specific messages
        }
    }
    
    // For other critical messages, still show them but with reduced verbosity
    if (log_level & G_LOG_LEVEL_CRITICAL || log_level & G_LOG_LEVEL_ERROR) {
        // Only show if it's not one of the known harmless messages
        if (!strstr(message, "gst_value_set_int_range_step") && 
            !strstr(message, "gst_alsa_device_new")) {
            fprintf(stderr, "%s\n", message);
        }
    }
}
#endif

void setupEnv(){
#ifdef Q_OS_LINUX
    // Only set QT_QPA_PLATFORM when not provided by the user or launcher script
    const QByteArray currentPlatform = qgetenv("QT_QPA_PLATFORM");
    const QByteArray launcherDetected = qgetenv("OPENTERFACE_LAUNCHER_PLATFORM");
    
    if (currentPlatform.isEmpty()) {
        // Check for available display systems
        const QByteArray waylandDisplay = qgetenv("WAYLAND_DISPLAY");
        const QByteArray x11Display = qgetenv("DISPLAY");
        
        // For static builds, be more conservative about platform selection
        #if defined(QT_STATIC) || defined(QT_STATICPLUGIN)
        if (!x11Display.isEmpty()) {
            qputenv("QT_QPA_PLATFORM", "xcb");
        } else {
            // Try to set DISPLAY and use XCB for static builds
            qputenv("DISPLAY", ":0");
            qputenv("QT_QPA_PLATFORM", "xcb");
        }
        #else
        // For dynamic builds, let Qt auto-detect the best platform (Qt 6.5+).
        // Manual overrides interfere with Qt's native Wayland/XCB detection and
        // cause "No shell integration named" errors on pure Wayland sessions
        // (Sway, Hyprland, etc.). See: https://forum.openterface.com/t/arch-linux-wayland-software-does-not-work/120
        //
        // We only intervene when NO display is available at all — set DISPLAY=:0
        // and use XCB as a last-resort fallback (headless / SSH-without-X cases).
        if (!launcherDetected.isEmpty()) {
        } else if (!x11Display.isEmpty()) {
            // DISPLAY is set - use XCB
            qputenv("QT_QPA_PLATFORM", "xcb");
        } else if (!waylandDisplay.isEmpty()) {
            // Fallback to Wayland only if X11 is not available
            qputenv("QT_QPA_PLATFORM", "wayland");
        } else {
            // No display found at all — last-resort fallback for headless/edge cases.
            qputenv("DISPLAY", ":0");
            qputenv("QT_QPA_PLATFORM", "xcb");
        }
        #endif
    } else {
    }
#endif
}

void applyMediaBackendSetting(){
#ifdef Q_OS_LINUX
    QString originalMediaBackend = qgetenv("QT_MEDIA_BACKEND");
    
    // Get the media backend setting from GlobalSetting
    QString mediaBackend = GlobalSetting::instance().getMediaBackend();
    
    // Handle GStreamer-specific environment settings
    if (mediaBackend == "gstreamer") {
        // Set GStreamer debug level - respect user's GST_DEBUG environment variable
        // If not set, default to 0 (silent). Users can set GST_DEBUG=3 for troubleshooting
        if (qgetenv("GST_DEBUG").isEmpty()) {
            qputenv("GST_DEBUG", "0");
        }
        
        // Disable color output for cleaner logs (unless user wants color)
        if (qgetenv("GST_DEBUG_NO_COLOR").isEmpty()) {
            qputenv("GST_DEBUG_NO_COLOR", "1");
        }
        
        // Ensure proper GStreamer registry handling
        qputenv("GST_REGISTRY_REUSE_PLUGIN_SCANNER", "no");
        
        // Set GStreamer to handle object lifecycle more carefully
        if (qgetenv("GST_DEBUG_DUMP_DOT_DIR").isEmpty()) {
            qputenv("GST_DEBUG_DUMP_DOT_DIR", "");
        }
        
        // Suppress GLib critical messages that occur during device enumeration
        // (unless user has set G_MESSAGES_DEBUG for troubleshooting)
        if (qgetenv("G_MESSAGES_DEBUG").isNull()) {
            qputenv("G_MESSAGES_DEBUG", "");
        }
        
        // Prevent GStreamer from using problematic plugins that might cause object ref issues
        if (qgetenv("GST_PLUGIN_FEATURE_RANK").isEmpty()) {
            qputenv("GST_PLUGIN_FEATURE_RANK", "autovideosink:MAX,autoaudiosink:MAX,alsasink:NONE,pulsesink:PRIMARY");
        }
        
        // Force proper cleanup timing
        qputenv("G_DEBUG", "gc-friendly");
        
        // Disable problematic ALSA device scanning that causes errors
        qputenv("GST_ALSA_DISABLE_PERIOD_ADJUSTMENT", "1");
        
        // Set audio policy to be more conservative
        qputenv("GST_AUDIO_DISABLE_FORMATS", "");
        
        // Force PulseAudio over ALSA to avoid device access issues
        qputenv("GST_AUDIO_SYSTEM_PULSE", "1");
        
        // Reduce audio device scanning verbosity
        if (qgetenv("PULSE_DEBUG").isEmpty()) {
            qputenv("PULSE_DEBUG", "0");
        }
        
        // Additional GStreamer environment variables for better video handling
        qputenv("GST_V4L2_USE_LIBV4L2", "1");
        
        // IMPORTANT: Do NOT override GST_PLUGIN_PATH here!
        // The launcher script has already set it correctly for the package type:
        // - RPM packages: /usr/lib/openterfaceqt/gstreamer/gstreamer-1.0
        // - AppImage packages: appDir/../lib/gstreamer-1.0
        // Overriding it causes version conflicts on Fedora
        
        // Ensure video output works correctly
        qputenv("GST_VIDEO_OVERLAY", "1");
        
        // gstreamer not compatible with QT_MEDIA_BACKEND, so we set it to empty
    } else{
        // For other media backends, we can set a default or leave it empty
        qputenv("QT_MEDIA_BACKEND", mediaBackend.toUtf8());
    }
#endif
}

int main(int argc, char *argv[])
{
    // DEBUG: Print to stderr immediately
    fprintf(stderr, "DEBUG: main() called with %d args\n", argc);
    for (int i = 0; i < argc; i++) {
        fprintf(stderr, "DEBUG: argv[%d] = %s\n", i, argv[i]);
    }
    fflush(stderr);

    #ifdef Q_OS_WIN
    _CrtSetDbgFlag(_CRTDBG_ALLOC_MEM_DF | _CRTDBG_CHECK_ALWAYS_DF | _CRTDBG_LEAK_CHECK_DF);
    #endif
    qInfo() << "Start openterface...";

    // Parse command-line arguments early
    bool skipEnvironmentCheck = false;
    bool autoStartMcp = false;
    bool autoStartVnc = false;
    int vncPort = 0;
    bool autoStartWebRtc = false;
    int webRtcPort = 0;
    bool autoStartRustDesk = false;
    int rustDeskPort = 0;
    bool mcpStdioMode = false;
    int mcpSsePort = 0;  // 0 = disabled
    QString overrideBackend;
    bool listBackends = false;
    QString headlessDevice;   // --device <port chain>: unit to bind to in headless MCP mode

    for (int i = 1; i < argc; i++) {
        QString arg = QString::fromUtf8(argv[i]);
        if (arg == "--skip-env-check") {
            skipEnvironmentCheck = true;
            qWarning() << "Skip environment check flag detected";
        } else if (strcmp(argv[i], "--mcp-start") == 0) {
            autoStartMcp = true;
            qWarning() << "Auto-start MCP Server flag detected";
        } else if (strcmp(argv[i], "--vnc-start") == 0) {
            autoStartVnc = true;
            qWarning() << "Auto-start VNC Server flag detected";
        } else if (strcmp(argv[i], "--vnc-port") == 0) {
            if (i + 1 >= argc) {
                qCritical() << "--vnc-port requires a port number argument";
                return 1;
            }
            vncPort = atoi(argv[++i]);
            if (vncPort <= 0 || vncPort > 65535) {
                qCritical() << "Invalid --vnc-port value:" << argv[i];
                return 1;
            }
            qWarning() << "VNC server on port" << vncPort;
        } else if (strcmp(argv[i], "--webrtc-start") == 0) {
            autoStartWebRtc = true;
            qWarning() << "Auto-start WebRTC Server flag detected";
        } else if (strcmp(argv[i], "--webrtc-port") == 0) {
            if (i + 1 >= argc) {
                qCritical() << "--webrtc-port requires a port number argument";
                return 1;
            }
            webRtcPort = atoi(argv[++i]);
            if (webRtcPort <= 0 || webRtcPort > 65535) {
                qCritical() << "Invalid --webrtc-port value:" << argv[i];
                return 1;
            }
            qWarning() << "WebRTC server on port" << webRtcPort;
        } else if (strcmp(argv[i], "--rustdesk-start") == 0) {
            autoStartRustDesk = true;
            qWarning() << "Auto-start RustDesk Server flag detected";
        } else if (strcmp(argv[i], "--rustdesk-port") == 0) {
            if (i + 1 >= argc) {
                qCritical() << "--rustdesk-port requires a port number argument";
                return 1;
            }
            rustDeskPort = atoi(argv[++i]);
            if (rustDeskPort <= 0 || rustDeskPort > 65535) {
                qCritical() << "Invalid --rustdesk-port value:" << argv[i];
                return 1;
            }
            qWarning() << "RustDesk server on port" << rustDeskPort;
        } else if (strcmp(argv[i], "--mcp-stdio") == 0) {
            mcpStdioMode = true;
            qWarning() << "MCP stdio transport mode detected";
        } else if (strcmp(argv[i], "--mcp-sse-port") == 0) {
            if (i + 1 >= argc) {
                qCritical() << "--mcp-sse-port requires a port number argument";
                return 1;
            }
            mcpSsePort = atoi(argv[++i]);
            if (mcpSsePort <= 0 || mcpSsePort > 65535) {
                qCritical() << "Invalid --mcp-sse-port value:" << argv[i];
                return 1;
            }
            qWarning() << "MCP SSE transport on port" << mcpSsePort;
        } else if (arg == "--backend" && i + 1 < argc) {
            overrideBackend = QString::fromUtf8(argv[++i]);
            qInfo() << "Override media backend from command line:" << overrideBackend;
        } else if (arg == "--device" && i + 1 < argc) {
            headlessDevice = QString::fromUtf8(argv[++i]);
            qInfo() << "Headless MCP mode will bind to device at port chain:" << headlessDevice;
        } else if (arg == "--list-backends") {
            listBackends = true;
        }
    }

    // MCP headless mode: if --mcp-stdio or --mcp-sse-port, run a minimal Qt event
    // loop with the MCP server — no MainWindow, no GUI window.
    // We use QApplication (not QCoreApplication) because KeyboardManager calls
    // QInputMethod::locale() which requires GUI initialization.
    // We use the offscreen platform so no real display is needed.
    bool mcpHeadlessMode = !autoStartMcp && (mcpStdioMode || (mcpSsePort > 0));
    if (mcpHeadlessMode) {
        qCDebug(log_app_main) << "Entering mcpHeadlessMode block";
        // In stdio mode, redirect stdout to stderr to prevent debug output from
        // interfering with JSON-RPC protocol. We'll reopen stdout later for JSON-RPC only.
        if (mcpStdioMode) {
            // Save original stdout file descriptor
            int savedStdout = dup(STDOUT_FILENO);
            qCDebug(log_app_main) << "Saved stdout fd:" << savedStdout;
            // Redirect stdout to stderr
            dup2(STDERR_FILENO, STDOUT_FILENO);
            // Store saved fd for later use by MCP server
            QByteArray fdStr = QString::number(savedStdout).toUtf8();
            qCDebug(log_app_main) << "Setting OPENTERFACE_SAVED_STDOUT=" << fdStr;
            qputenv("OPENTERFACE_SAVED_STDOUT", fdStr);
        }

        // Use offscreen platform — provides QInputMethod without needing a real display
        qputenv("QT_QPA_PLATFORM", "offscreen");

        // Default to verbose logging in headless mode, but let the caller
        // override it (e.g. QT_LOGGING_RULES='*.debug=false' to keep the
        // per-frame decode-path debug output off the hot path).
        if (!qEnvironmentVariableIsSet("QT_LOGGING_RULES")) {
            qputenv("QT_LOGGING_RULES", "*.debug=true");
        }

        qCDebug(log_app_main) << "Creating QApplication...";
        QApplication app(argc, argv);
        qCDebug(log_app_main) << "QApplication created";
#ifdef USE_OPENTERFACE_CORE
        installCoreSerialBridge();
        if (qt_core_register_backends() != OP_STATUS_OK) {
            qWarning() << "Openterface_Core platform backend registration failed";
        }
#endif
        qInfo() << "Starting MCP server in stdio transport mode (offscreen)...";

        // Load keyboard layouts — required by KeyboardManager (used by MCP tools)
        qInfo() << "Loading keyboard layouts for stdio mode...";
        KeyboardLayoutManager::getInstance().loadLayouts(":/config/keyboards");
        qInfo() << "Keyboard layouts loaded";

        qCDebug(log_app_main) << "Creating CameraManager...";
        // Create CameraManager on the heap — must outlive McpServer so capture_screen works.
        // Parented to &app for automatic cleanup on exit.
        CameraManager* cameraManager = new CameraManager(&app);
        qCDebug(log_app_main) << "CameraManager created";
        qInfo() << "CameraManager created for stdio mode";

        // Set CameraManager on SharedToolExecutor so detect_cursor and other tools work via MCP
        SharedToolExecutor::instance().setCameraManager(cameraManager);
        qCDebug(log_app_main) << "SharedToolExecutor initialized with CameraManager";

        qCDebug(log_app_main) << "Starting camera initialization...";
        // Start VideoHid — required to initialize the video chip (MS2109/MS2130S) HID
        // interface so the HDMI input is routed to the USB capture device. Without this,
        // the capture device produces valid but black frames. GUI mode does the same in
        // MainWindowInitializer::deferredInitializeCamera().
        // Enable HID for USB switching functionality (needed for CH9329 boards)
        // Power-saving measures are implemented in VideoHid::start() to skip unnecessary operations
        qCDebug(log_app_main) << "Enabling HID for USB switching functionality";
        VideoHid::getInstance().start();

        // Get initial values after HID initialization
        auto resolution = VideoHid::getInstance().getResolution();
        qCDebug(log_app_main) << "MS2109 detected input resolution:" << resolution.first << "x" << resolution.second;

        qCDebug(log_app_main) << "GPIO0 (hard switch):" << VideoHid::getInstance().getGpio0();
        qCDebug(log_app_main) << "SPDIFOUT (soft switch):" << VideoHid::getInstance().getSpdifout();
        QString fw = QString::fromStdString(VideoHid::getInstance().getFirmwareVersion());
        qCDebug(log_app_main) << "Firmware version:" << fw;

        // Discover and connect to device hardware
        qInfo() << "Discovering Openterface devices...";
        QList<DeviceInfo> devices = DeviceManager::getInstance().discoverDevices();
        qCDebug(log_app_main) << "Discovered" << devices.size() << "devices";
        if (!devices.isEmpty()) {
            qInfo() << "Found" << devices.size() << "device(s)";
            DeviceInfo device = devices.first();
            // One entry per unit (discoverDevices() returns one per interface)
            const QList<DeviceInfo> units = selectableDevices(devices);
            if (!headlessDevice.isEmpty()) {
                bool found = false;
                QStringList chains;
                for (const DeviceInfo& d : units) {
                    chains << d.portChain;
                    if (d.portChain == headlessDevice) { device = d; found = true; }
                }
                if (!found) {
                    qCritical() << "--device" << headlessDevice << "is not attached. Attached port chains:" << chains.join(", ");
                    return 2;
                }
            } else if (units.size() > 1) {
                qWarning() << "Several units attached and no --device given; using the first one:" << device.portChain
                           << "(use device_list / device_select over MCP to change)";
            }
            qCDebug(log_app_main) << "First device: portChain=" << device.portChain
                                  << "hidDevicePath=" << device.hidDevicePath
                                  << "cameraDevicePath=" << device.cameraDevicePath;
            qInfo() << "Switching to device:" << device.getInterfaceSummary();
            auto result = DeviceManager::getInstance().switchToDeviceByPortChainWithCamera(
                device.portChain, cameraManager);
            qCDebug(log_app_main) << "switchToDeviceByPortChainWithCamera result: success=" << result.success
                                  << "message=" << result.statusMessage;
            qCDebug(log_app_main) << "Device connection completed";
            if (result.success) {
                qInfo() << "Device connected successfully:" << result.statusMessage;
            } else {
                qWarning() << "Device connection issue:" << result.statusMessage;
            }

            // Wait a bit for camera to initialize
            QThread::msleep(1000);
            qCDebug(log_app_main) << "Checking if camera has frames...";
            QImage testFrame = cameraManager->getLatestOriginalFrame();
            qCDebug(log_app_main) << "Test frame: isNull=" << testFrame.isNull()
                                  << "size=" << testFrame.width() << "x" << testFrame.height();

            // Wait for serial port to be ready (it's initialized asynchronously)
            qInfo() << "Waiting for serial port to initialize...";
            qCDebug(log_app_main) << "Starting serial port wait loop...";
            QEventLoop waitLoop;
            QTimer timeoutTimer;
            timeoutTimer.setSingleShot(true);
            bool serialReady = false;

            QObject::connect(&SerialPortManager::getInstance(), &SerialPortManager::serialPortConnectionSuccess,
                           &waitLoop, [&waitLoop, &serialReady]() {
                               qInfo() << "Serial port is ready!";
                               serialReady = true;
                               waitLoop.quit();
                           });

            QObject::connect(&timeoutTimer, &QTimer::timeout, &waitLoop, [&waitLoop]() {
                qWarning() << "Timeout waiting for serial port";
                waitLoop.quit();
            });

            timeoutTimer.start(5000); // 5 second timeout
            waitLoop.exec();
            timeoutTimer.stop();
            qCDebug(log_app_main) << "Serial port wait loop completed, serialReady=" << serialReady;

            if (!serialReady) {
                qWarning() << "Serial port did not become ready within timeout";
            } else {
                // Verify device is responsive by sending CMD_GET_INFO
                qInfo() << "Verifying device responsiveness...";
                QByteArray testCmd = QByteArray::fromHex("57 ab 00 01 00");
                bool deviceReady = false;

                for (int attempt = 0; attempt < 3; attempt++) {
                    SerialPortManager::getInstance().sendCommandAsync(testCmd, false);
                    QThread::msleep(200);  // Wait for response

                    // Check if we got a response (device sets ready flag)
                    if (SerialPortManager::getInstance().isPortReady()) {
                        qInfo() << "Device is responsive (attempt" << (attempt + 1) << ")";
                        deviceReady = true;
                        break;
                    }
                    qWarning() << "Device not responsive, retrying... (attempt" << (attempt + 1) << ")";
                }

                if (!deviceReady) {
                    qWarning() << "WARNING: Device did not respond to verification command";
                    qWarning() << "Commands may not work. Check device connection and firmware.";
                }
            }
        } else {
            qWarning() << "No Openterface devices found - trying direct serial port access...";

            // Fallback: try to open /dev/ttyACM0 directly for CH32V208 devices when
            // the companion device (1A86:E329) is not recognized by the device discovery.
            QString directPort = "/dev/ttyACM0";
            if (QFile::exists(directPort)) {
                qInfo() << "Found serial port at" << directPort << "- opening directly";
                bool opened = SerialPortManager::getInstance().openPort(directPort, 115200);
                if (opened) {
                    qInfo() << "Serial port opened successfully";
                    // Force ready state for serial port and command coordinator
                    // since openPort alone doesn't emit serialPortConnectionSuccess
                    Q_EMIT SerialPortManager::getInstance().serialPortConnectionSuccess(directPort);
                    // Give it a moment to process
                    QThread::msleep(500);
                } else {
                    qWarning() << "Failed to open serial port directly";
                }
            } else {
                qWarning() << "No serial port found at /dev/ttyACM0";
            }
        }

        qCDebug(log_app_main) << "About to start camera wait loop...";
        // Wait for camera to produce its first frame (FFmpeg backend starts async)
        qInfo() << "Waiting for camera to produce first frame...";
        qCDebug(log_app_main) << "Starting camera wait loop...";
        {
            int maxWaitMs = 5000;
            int waitedMs = 0;
            while (waitedMs < maxWaitMs && cameraManager->getLatestOriginalFrame().isNull()) {
                QThread::msleep(200);
                waitedMs += 200;
                QCoreApplication::processEvents();
            }
            qCDebug(log_app_main) << "Camera wait loop completed, waited" << waitedMs << "ms";
            if (cameraManager->getLatestOriginalFrame().isNull()) {
                qWarning() << "Camera did not produce a frame within" << maxWaitMs << "ms";
                qWarning() << "capture_screen tool may return errors until a frame is available";
            } else {
                QImage frame = cameraManager->getLatestOriginalFrame();
                qInfo() << "Camera ready! First frame:" << frame.width() << "x" << frame.height();
            }
        }

        qCDebug(log_app_main) << "About to create MCP server...";
        McpServer* mcpServer = new McpServer(&app);
        qCDebug(log_app_main) << "MCP server created";
        mcpServer->setCameraManager(cameraManager);

        // Built-in VNC server (available to the MCP server_* tools; started on demand or --vnc-start)
        VncServer* vncServer = new VncServer(&app);
        vncServer->setCameraManager(cameraManager);
        mcpServer->setVncServer(vncServer);
        if (autoStartVnc) {
            GlobalSetting& vncSettings = GlobalSetting::instance();
            QHostAddress vncBind(vncSettings.getVncBindAddress());
            if (vncBind.isNull()) vncBind = QHostAddress::Any;
            const quint16 vncListenPort = static_cast<quint16>(vncPort > 0 ? vncPort : vncSettings.getVncPort());
            if (!vncServer->start(vncListenPort, vncBind, vncSettings.getVncPassword(),
                                  vncSettings.getVncFps(), vncSettings.getVncEncoding())) {
                qWarning() << "Failed to auto-start VNC server on port" << vncListenPort;
            }
        }

        // Built-in WebRTC server (server_* MCP tools; started on demand or --webrtc-start)
        WebRtcServer* webRtcServer = new WebRtcServer(&app);
        webRtcServer->setCameraManager(cameraManager);
        mcpServer->setWebRtcServer(webRtcServer);
        if (autoStartWebRtc) {
            GlobalSetting& ws = GlobalSetting::instance();
            WebRtcServerConfig wcfg;
            wcfg.bindAddress = ws.getWebRtcBindAddress();
            if (wcfg.bindAddress.isEmpty()) wcfg.bindAddress = QStringLiteral("0.0.0.0");
            wcfg.port = static_cast<quint16>(webRtcPort > 0 ? webRtcPort : ws.getWebRtcPort());
            wcfg.accessToken = ws.getWebRtcAccessToken();
            wcfg.fps = ws.getWebRtcFps();
            wcfg.width = ws.getWebRtcWidth();
            wcfg.height = ws.getWebRtcHeight();
            wcfg.bitrateKbps = ws.getWebRtcBitrateKbps();
            wcfg.encoder = ws.getWebRtcEncoder();
            wcfg.hardwareH264 = ws.getWebRtcHardwareH264();
            wcfg.stunServer = ws.getWebRtcStunServer();
            if (!webRtcServer->start(wcfg)) {
                qWarning() << "Failed to auto-start WebRTC server on port" << wcfg.port;
            }
        }

        // Built-in RustDesk server (server_* MCP tools; started on demand or --rustdesk-start)
        RustDeskServer* rustDeskServer = new RustDeskServer(&app);
        rustDeskServer->setCameraManager(cameraManager);
        mcpServer->setRustDeskServer(rustDeskServer);
        if (autoStartRustDesk) {
            GlobalSetting& rs = GlobalSetting::instance();
            RustDeskServerConfig rcfg;
            rcfg.bindAddress = rs.getRustDeskBindAddress();
            if (rcfg.bindAddress.trimmed().isEmpty()) rcfg.bindAddress = QStringLiteral("0.0.0.0");
            rcfg.port = static_cast<quint16>(rustDeskPort > 0 ? rustDeskPort : rs.getRustDeskPort());
            rcfg.password = rs.getRustDeskPassword();
            rcfg.fps = rs.getRustDeskFps();
            rcfg.gopSeconds = rs.getRustDeskGopSeconds();
            rcfg.quality = rs.getRustDeskQuality();
            rcfg.codec = rs.getRustDeskCodec();
            rcfg.hardwareH264 = rs.getRustDeskHardwareH264();
            rcfg.relayEnabled = rs.getRustDeskRelayEnabled();
            rcfg.idServer = rs.getRustDeskIdServer();
            rcfg.relayServer = rs.getRustDeskRelayServer();
            rcfg.key = rs.getRustDeskKey();
            rcfg.deviceId = rs.getRustDeskDeviceId();
            if (!rustDeskServer->start(rcfg)) {
                qWarning() << "Failed to auto-start RustDesk server on port" << rcfg.port;
            }
        }

        // Start stdio transport if requested
        if (mcpStdioMode) {
            qCDebug(log_app_main) << "Starting MCP stdio transport";
            if (!mcpServer->startStdio()) {
                qCritical() << "Failed to start MCP stdio transport";
                return 1;
            }
            qCDebug(log_app_main) << "MCP stdio transport started successfully";
        }

        // Start SSE transport if requested
        if (mcpSsePort > 0) {
            if (!mcpServer->startSse(static_cast<quint16>(mcpSsePort))) {
                qCritical() << "Failed to start MCP SSE transport on port" << mcpSsePort;
                return 1;
            }
        }

        // Run forever; the only exit path is stdin EOF (handled by stop()) or
        // process termination.
        int result = app.exec();

        // Clean up the MCP server
        delete mcpServer;
        return result;
    }

    // List available backends and exit
    if (listBackends) {
        printf("Available media backends:\n");
        printf("  ffmpeg          - FFmpeg backend (DirectShow on Windows, V4L2 on Linux)\n");
#ifdef Q_OS_WIN
        printf("  mediafoundation - Windows Media Foundation (native)\n");
        printf("  qt              - Qt Multimedia backend (Windows only)\n");
#else
        printf("  gstreamer       - GStreamer backend\n");
#endif
        return 0;
    }
    setupEnv();

    qInfo() << "Creating QApplication...";
    QApplication app(argc, argv);
#ifdef USE_OPENTERFACE_CORE
    installCoreSerialBridge();
    if (qt_core_register_backends() != OP_STATUS_OK) {
        qWarning() << "Openterface_Core platform backend registration failed";
    }
#endif

    // Register custom types for QVariant
    qRegisterMetaType<QList<KeyStep>>("QList<KeyStep>");
    qRegisterMetaType<QList<int>>("QList<int>");

    // set style accroding to system palette
    QPalette systemPalette = QApplication::palette();
    app.setPalette(systemPalette);
    app.setStyle(QStyleFactory::create("Fusion"));

    // Global button style — flat, adapts to system palette.
    // palette(buttonText) always contrasts with palette(button), so text is
    // always readable. palette(dark) border gives a clear outline on any theme.
    // Individual widgets can still override with their own setStyleSheet().
    app.setStyleSheet(
        "QPushButton {"
        "  background-color: palette(button);"
        "  border: 1px solid palette(dark);"
        "  border-radius: 6px;"
        "  padding: 4px 12px;"
        "  color: palette(buttonText);"
        "}"
        "QPushButton:hover { background-color: palette(midlight); }"
        "QPushButton:pressed { background-color: palette(mid); }"
        "QPushButton:disabled {"
        "  background-color: palette(button);"
        "  color: palette(mid);"
        "  border: 1px solid palette(dark);"
        "}"
    );

    QCoreApplication::setApplicationName("Openterface Mini-KVM");
    QCoreApplication::setOrganizationName("TechxArtisan");
    QCoreApplication::setApplicationVersion(APP_VERSION);
    qInfo() << "Show window now";
    app.setWindowIcon(QIcon("://images/icon_32.png"));

    // Create splash screen after environment setup
    // Create splash screen with SVG or fallback image
    QPixmap pixmap(":/images/openterface-splash.svg");
    if (pixmap.isNull()) {
        // SVG failed to load, create a simple splash screen
        qWarning() << "Failed to load splash screen image, using fallback";
        pixmap = QPixmap(800, 600);
        pixmap.fill(QColor(15, 9, 9)); // Dark background from Openterface branding
    }

    // Create and show the splash screen as a pointer so it persists
    SplashScreen* splash = new SplashScreen(pixmap);
    splash->show();
    splash->raise();
    splash->activateWindow();

    qInfo() << "Splash screen shown, starting initialization";

    // Start the loading animation
    splash->showLoadingMessage();
    qInfo() << "Animation started";

    // Process events to show splash screen
    app.processEvents();

    // Load settings immediately (fast operation)
    qInfo() << "Loading settings...";
    GlobalSetting::instance().loadLogSettings();
    GlobalSetting::instance().loadVideoSettings();

    // Override media backend from command line if specified
    if (!overrideBackend.isEmpty()) {
        GlobalSetting::instance().setMediaBackend(overrideBackend);
        qInfo() << "Media backend overridden by command line:" << overrideBackend;
    }

    applyMediaBackendSetting();
    LogHandler::instance().enableLogStore();

    // Load keyboard layouts immediately - required for keyboard functionality
    qInfo() << "Loading keyboard layouts...";
    QString keyboardConfigPath = ":/config/keyboards";
    KeyboardLayoutManager::getInstance().loadLayouts(keyboardConfigPath);

    // Process events to keep UI responsive
    app.processEvents();

    qInfo() << "Creating main window...";

    // Create main window and language manager
    LanguageManager* languageManager = new LanguageManager(&app);
    languageManager->initialize("en");
    MainWindow* window = new MainWindow(languageManager);
    
    // Stop the splash animation and close it
    splash->hideLoadingMessage();
    
    // Show the main window and bring it to top
    window->show();
    window->raise();
    window->activateWindow();
    splash->finish(window);
    
    // Clean up splash screen
    splash->deleteLater();
    
    qInfo() << "Main window shown";
    
    // Defer device menu setup (device enumeration) - improves startup time
    // Hotplug monitor is already connected, so new devices will be detected
    QTimer::singleShot(5, window, [window]() {
        qInfo() << "Setting up device menu...";
        window->deferredSetupCoordinators();
        qInfo() << "Device menu setup complete";
    });

    // Defer camera and audio initialization (improves startup time)
    // This was blocking startup for ~500ms
    QTimer::singleShot(150, window, [window]() {
        qInfo() << "Initializing camera and audio...";
        window->deferredInitializeCamera();
        qInfo() << "Camera and audio initialization started";
    });

    // Auto-start MCP Server if --mcp-start flag is present
    if (autoStartMcp) {
        // Capture port for the lambda (use 0 to indicate SSE disabled)
        int capturedSsePort = mcpSsePort;
        // Wait longer for camera initialization to complete before starting MCP server
        // Camera initialization happens in deferredInitializeCamera (150ms delay)
        // and may take additional time for device auto-selection and capture start
        QTimer::singleShot(1500, window, [window, capturedSsePort]() {
            qInfo() << "Auto-starting MCP Server (--mcp-start)...";
            
            // Wait for camera frame to be available (similar to headless mode)
            const int maxWaitMs = 5000;  // 5 seconds timeout
            const int pollIntervalMs = 200;
            int waitedMs = 0;
            
            qInfo() << "Waiting for camera frame to be available...";
            
            while (waitedMs < maxWaitMs) {
                // Check if camera has frame
                if (window->getCameraManager() && 
                    !window->getCameraManager()->getLatestOriginalFrame().isNull()) {
                    QImage frame = window->getCameraManager()->getLatestOriginalFrame();
                    qInfo() << "Camera ready! First frame:" << frame.width() << "x" << frame.height();
                    break;
                }
                
                QThread::msleep(pollIntervalMs);
                waitedMs += pollIntervalMs;
                QCoreApplication::processEvents();
            }
            
            if (waitedMs >= maxWaitMs) {
                qWarning() << "Timeout waiting for camera frame (" << maxWaitMs << "ms)";
                qWarning() << "MCP server will start, but capture_screen may return errors initially";
            }
            
            // Now initialize MCP server
            window->initMcpServer();

            if (capturedSsePort > 0) {
                // Start SSE transport on specified port
                qInfo() << "Starting MCP SSE on port" << capturedSsePort;
                bool ok = window->getMcpServer()->startSse(
                    static_cast<quint16>(capturedSsePort), QHostAddress::Any);
                if (ok) {
                    qInfo() << "MCP SSE server started successfully";
                } else {
                    qWarning() << "Failed to start MCP SSE server";
                }
            } else {
                // Default to stdio transport
                window->toggleMcpServer(true);
            }
        });
    }
    
    // Auto-start VNC Server if --vnc-start is given or Preferences -> VNC -> auto-start is enabled
    if (autoStartVnc || GlobalSetting::instance().getVncEnabled()) {
        const int capturedVncPort = vncPort;
        QTimer::singleShot(1500, window, [window, capturedVncPort]() {
            qInfo() << "Auto-starting VNC Server...";

            const int maxWaitMs = 5000;
            int waitedMs = 0;
            while (waitedMs < maxWaitMs) {
                if (window->getCameraManager() &&
                    !window->getCameraManager()->getLatestOriginalFrame().isNull()) {
                    break;
                }
                QThread::msleep(200);
                waitedMs += 200;
                QCoreApplication::processEvents();
            }
            if (waitedMs >= maxWaitMs) {
                qWarning() << "Timeout waiting for camera frame before starting VNC server";
            }

            if (!window->startVncServer(static_cast<quint16>(capturedVncPort))) {
                qWarning() << "Failed to auto-start VNC server";
            }
        });
    }

    // Auto-start WebRTC server if --webrtc-start is given or Preferences -> WebRTC -> auto-start is enabled
    if (autoStartWebRtc || GlobalSetting::instance().getWebRtcEnabled()) {
        const int capturedWebRtcPort = webRtcPort;
        QTimer::singleShot(1500, window, [window, capturedWebRtcPort]() {
            qInfo() << "Auto-starting WebRTC Server...";
            if (!window->startWebRtcServer(static_cast<quint16>(capturedWebRtcPort))) {
                qWarning() << "Failed to auto-start WebRTC server";
            }
        });
    }

    // Auto-start RustDesk server if --rustdesk-start is given or Preferences -> RustDesk -> auto-start is enabled
    if (autoStartRustDesk || GlobalSetting::instance().getRustDeskEnabled()) {
        const int capturedRustDeskPort = rustDeskPort;
        QTimer::singleShot(1800, window, [window, capturedRustDeskPort]() {
            qInfo() << "Auto-starting RustDesk Server...";
            if (!window->startRustDeskServer(static_cast<quint16>(capturedRustDeskPort))) {
                qWarning() << "Failed to auto-start RustDesk server";
            }
        });
    }

    // Initialize GStreamer before Qt application
    #ifdef HAVE_GSTREAMER
    GError* gst_error = nullptr;
    if (!gst_init_check(&argc, &argv, &gst_error)) {
        if (gst_error) {
            qCritical() << "Failed to initialize GStreamer:" << gst_error->message;
            g_error_free(gst_error);
        } else {
            qCritical() << "Failed to initialize GStreamer: Unknown error";
        }
        return -1;
    }
    
    // Install custom GLib log handler to suppress non-critical messages
    g_log_set_default_handler(suppressGLibMessages, nullptr);
    #endif
    
    // Defer environment check to after window is shown (improves startup time)
    // Run environment check in background after a short delay
    if (!skipEnvironmentCheck && EnvironmentSetupDialog::autoEnvironmentCheck()) {
        QTimer::singleShot(500, [&app]() {
            qInfo() << "Running deferred environment check...";
            if (!EnvironmentSetupDialog::checkEnvironmentSetup()) {
                // Show environment dialog on main thread
                QMetaObject::invokeMethod(&app, []() {
                    EnvironmentSetupDialog envDialog;
                    qInfo() << "Environment setup dialog opened";
                    if (envDialog.exec() == QDialog::Rejected) {
                        qInfo() << "Driver dialog rejected - continuing anyway";
                    }
                }, Qt::QueuedConnection);
            }
        });
    }

    // Always check if CH9329 is present but CH340 driver is missing (independent of environment check)
    // Silent if driver is installed; prompts user only when driver is missing
    QTimer::singleShot(1000, [&app]() {
        // The probe enumerates serial ports and every device class through
        // SetupAPI, which can take seconds; run it off the GUI thread.
        QPointer<QApplication> appPtr(&app);
        (void)QtConcurrent::run([appPtr]() {
            if (!SerialPortManager::isCH9329PresentAndDriverMissing()) {
                return;
            }
            QMetaObject::invokeMethod(appPtr, []() {
                qInfo() << "CH9329 detected but CH340 driver is missing - showing install prompt";
                QMessageBox msgBox;
                msgBox.setWindowTitle(QObject::tr("Install Driver"));
                msgBox.setText(QObject::tr("The CH9329 chip requires the CH340 driver, but it is not installed.\n\n"
                    "Please install the driver at: https://www.wch.cn/downloads/CH341SER.EXE.html \n\n"
                    "After the driver is installed, a system restart and device re-plugging is required for the changes to take effect.\n\n"
                    "Please restart your computer after the driver installation."));
                msgBox.setStandardButtons(QMessageBox::Yes | QMessageBox::No);
                QPushButton *copyButton = msgBox.addButton(QObject::tr("Copy Link"), QMessageBox::ActionRole);
                msgBox.exec();
                if (msgBox.clickedButton() == copyButton) {
                    QClipboard *clipboard = QApplication::clipboard();
                    clipboard->setText("https://www.wch.cn/downloads/CH341SER.EXE.html");
                }
            }, Qt::QueuedConnection);
        });
    });

    qInfo() << "Entering application event loop (app.exec())";
    int result = app.exec();
    
    qInfo() << "Application event loop exited with code:" << result;
    qInfo() << "Beginning final cleanup...";
    
    // Clean up GStreamer
    #ifdef HAVE_GSTREAMER
    gst_deinit();
    #endif

    qInfo() << "Application cleanup complete, returning" << result;
    return result;
}
