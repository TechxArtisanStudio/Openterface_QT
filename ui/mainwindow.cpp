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

#include "mainwindow.h"
#include "global.h"
#include "ui_mainwindow.h"
#include "globalsetting.h"
#include <QHostAddress>
#include "floatingwindow/floatingwindow.h"
#include <QTimer>
#include "ui/statusbar/statusbarmanager.h"
#include "host/HostManager.h"
#include "host/cameramanager.h"
#include "host/backend/ffmpegbackendhandler.h"
#include "chat/ChatWindow.h"
#include "ai/ChatManager.h"
#include "ai/ChatTaskScheduler.h"
#include "ai/ChatScreenCapture.h"
#include "ai/SharedToolExecutor.h"
#include "serial/SerialPortManager.h"
#include <QStandardPaths>
#include "device/DeviceManager.h"
#include "device/HotplugMonitor.h"
#include "ui/preferences/settingdialog.h"
#include "ui/preferences/mcppage.h"
#include "ui/help/helppane.h"
#include "ui/videopane.h"
#include "video/videohid.h"
#include "ui/help/versioninfomanager.h"
#include "ui/TaskManager.h"
#include "regex/RegularExpression.h"
#include "ui/advance/serialportdebugdialog.h"
#include "ui/preferences/firmwarepage.h"
#include "ui/advance/envdialog.h"
#include "ui/advance/devicediagnosticsdialog.h"
#include "ui/hotplug/HotplugTestDialog.h"
#include "ui/customkey/customkeydialog.h"
#include "ShortcutManager.h"

#include <QCameraDevice>
#include <QMediaDevices>
#include <QMediaFormat>
#include <QMediaMetaData>
#include <QMediaRecorder>
#include <QStackedLayout>
#include <QMessageBox>
#include <QCheckBox>
#include <QImageCapture>
#include <QToolBar>
#include <QClipboard>
#include <QInputMethod>
#include <QAction>
#include <QActionGroup>
#include <QImage>
#include <QKeyEvent>
#include <QPalette>
#include <QDir>
#include <QTimer>
#include <QLabel>
#include <QPixmap>
#include <QSvgRenderer>
#include <QPainter>
#include <QDesktopServices>
#include <QSysInfo>
#include <QMenuBar>
#include <QPushButton>
#include <QComboBox>
#include <QScrollBar>
#include <QGuiApplication>
#include <QToolTip>
#include <QScreen>

#ifdef Q_OS_WIN
#include "host/backend/qtbackendhandler.h"
#endif
#include "SysKeyBlocker/SystemKeyBlocker.h"
#include "log/opflogging.h"

OPF_LOGGING_CATEGORY(log_ui_mainwindow, "opf.ui.mainwindow")

/*
  * QT Permissions API is not compatible with Qt < 6.5 and will cause compilation failure on
  * expanding the QT_CONFIG macro if it isn't set as a feature in qtcore-config.h. QT < 6.5
  * is still true for a large number of linux distros in 2024. This ifdef or another
  * workaround needs to be used anywhere the QPermissions class is called, for distros to
  * be able to use their package manager's native Qt libs, if they are < 6.5.
  *
  * See qtconfigmacros.h, qtcore-config.h, etc. in the relevant Qt includes directory, and:
  * https://doc-snapshots.qt.io/qt6-6.5/whatsnew65.html
  * https://doc-snapshots.qt.io/qt6-6.5/permissions.html
*/

#ifdef QT_FEATURE_permissions
#if QT_CONFIG(permissions)
#include <QPermission>
#endif
#endif

QPixmap recolorSvg(const QString &svgPath, const QColor &color, const QSize &size) {
    QSvgRenderer svgRenderer(svgPath);
    QPixmap pixmap(size);
    pixmap.fill(Qt::transparent);
    QPainter painter(&pixmap);
    svgRenderer.render(&painter);

    // Create a color overlay
    QPixmap colorOverlay(size);
    colorOverlay.fill(color);

    // Set the composition mode to SourceIn to apply the color overlay
    painter.setCompositionMode(QPainter::CompositionMode_SourceIn);
    painter.drawPixmap(0, 0, colorOverlay);

    return pixmap;
}

MainWindow::MainWindow(LanguageManager *languageManager, QWidget *parent)
    : QMainWindow(parent)
    , ui(new Ui::MainWindow)
    , m_audioManager(&AudioManager::getInstance())
    , videoPane(new VideoPane(this))
    , stackedLayout(new QStackedLayout)
    , toolbarManager(new ToolbarManager(this))
    , m_deviceAutoSelected(false)
    , toggleSwitch(new ToggleSwitch(this))
    , m_cameraManager(new CameraManager(this))
    , m_deviceCoordinator(nullptr)
    , m_menuCoordinator(nullptr)
    , mouseEdgeTimer(nullptr)
    , m_versionInfoManager(new VersionInfoManager(this))
    , m_languageManager(languageManager)
    , taskmanager(TaskManager::instance())
    , m_screenSaverManager(new ScreenSaverManager(this))
    , m_cornerWidgetManager(new CornerWidgetManager(this))
    , m_windowControlManager(nullptr)
{
    qCDebug(log_ui_mainwindow) << "Initializing MainWindow...";

    ui->setupUi(this);

    // Register all UI actions with ShortcutManager
    registerUIActions();

    // Initialize WindowLayoutCoordinator early - needed before checkInitSize()
    m_windowLayoutCoordinator = new WindowLayoutCoordinator(this, videoPane, menuBar(), statusBar(), this);

    // Initialize SystemKeyBlocker focus target — only swallow keys when VideoPane has focus
    SystemKeyBlocker::instance().setFocusTarget(videoPane);

    // Delegate all initialization to initializer
    m_initializer = new MainWindowInitializer(this);
    m_initializer->initialize();

    // Remote client (VNC / WebRTC / RustDesk viewer) menu + signal wiring
    initRemoteClient();

    // Restore window position from settings
    QSettings settings;
    QPoint savedPos = settings.value("MainWindow/pos").toPoint();
    if (!savedPos.isNull()) {
        move(savedPos);
        // Adjust to ensure window is on-screen
        adjustPositionToScreen();
    }

    // Defer VideoHid start to avoid 500ms blocking sleep during startup
    // This will be started after the window is shown
    qCDebug(log_ui_mainwindow) << "VideoHid will be started after window is shown";

    qCDebug(log_ui_mainwindow) << "MainWindow initialization complete, window ID:" << this->winId();
}

void MainWindow::deferredSetupCoordinators()
{
    if (m_initializer) {
        m_initializer->deferredSetupCoordinators();
    }
}

void MainWindow::deferredInitializeCamera()
{
    if (m_initializer) {
        m_initializer->deferredInitializeCamera();
    }
}

void MainWindow::startServer(){
    // Check if server is already running
    if (m_tcpServerRunning && tcpServer) {
        // Server is running, stop it instead
        stopServer();
        return;
    }

    // 1. create and start TCP server
    tcpServer = new TcpServer(this);
    if (!tcpServer->startServer(SERVER_PORT)) {
        qCWarning(log_ui_mainwindow) << "Failed to start TCP server on port" << SERVER_PORT;
        if (m_statusBarManager) {
            m_statusBarManager->setStatusUpdate(QString("TCP Server failed to start on port %1").arg(SERVER_PORT));
        }
        if (ui->actionTCPServer) {
            ui->actionTCPServer->setChecked(false);
        }
        tcpServer->deleteLater();
        tcpServer = nullptr;
        return;
    }
    tcpServer->setCameraManager(m_cameraManager);

    connect(m_cameraManager, &CameraManager::lastImagePath, tcpServer, &TcpServer::handleImgPath);
    connect(tcpServer, &TcpServer::syntaxTreeReady, this, &MainWindow::handleSyntaxTree);
    connect(this, &MainWindow::emitTCPCommandStatus, tcpServer, &TcpServer::recvTCPCommandStatus);

    // 6. Mark server as running and update status indicator
    m_tcpServerRunning = true;
    if (m_statusBarManager) {
        m_statusBarManager->setTcpServerVisible(true);
        m_statusBarManager->setStatusUpdate(QString("TCP Server running on %1:%2")
                                                .arg(tcpServer->serverAddress().toString())
                                                .arg(tcpServer->serverPort()));
    }

    // 7. Update menu action to show server is running
    if (ui->actionTCPServer) {
        ui->actionTCPServer->setChecked(true);
    }

    qCDebug(log_ui_mainwindow) << "TCP Server started on" << tcpServer->serverAddress().toString()
                               << "port" << tcpServer->serverPort() << "with auto image capture";
}

void MainWindow::initMcpServer()
{
    if (m_mcpServer) return;

    m_mcpServer = new McpServer(this);
    m_mcpServer->setCameraManager(m_cameraManager);
    m_mcpServer->setScriptRunner(scriptRunner.get());
    m_mcpServer->setScriptExecutor(scriptExecutor.get());
    m_mcpServer->setDeviceCoordinator(m_deviceCoordinator);

    // Make the built-in VNC server reachable from MCP (server_status/start/stop)
    initVncServer();
    m_mcpServer->setVncServer(m_vncServer);
    initWebRtcServer();
    m_mcpServer->setWebRtcServer(m_webRtcServer);
    initRustDeskServer();
    m_mcpServer->setRustDeskServer(m_rustDeskServer);

    // Also set CameraManager on SharedToolExecutor so detect_cursor works via MCP
    SharedToolExecutor::instance().setCameraManager(m_cameraManager);

    connect(m_mcpServer, &McpServer::logMessage, this, [this](const QString& msg) {
        qCInfo(log_ui_mainwindow) << "[MCP]" << msg;
    });

    qCDebug(log_ui_mainwindow) << "MCP Server initialized";
}

void MainWindow::initVncServer()
{
    if (m_vncServer) return;

    m_vncServer = new VncServer(this);
    m_vncServer->setCameraManager(m_cameraManager);

    connect(m_vncServer, &VncServer::logMessage, this, [this](const QString& msg) {
        qCInfo(log_ui_mainwindow) << "[VNC]" << msg;
    });
    connect(m_vncServer, &VncServer::clientConnected, this, [this](const QString& ip) {
        if (m_statusBarManager) {
            m_statusBarManager->setStatusUpdate(QString("VNC client connected: %1").arg(ip));
        }
    });
    connect(m_vncServer, &VncServer::clientDisconnected, this, [this](const QString& ip) {
        if (m_statusBarManager) {
            m_statusBarManager->setStatusUpdate(QString("VNC client disconnected: %1").arg(ip));
        }
    });

    if (m_mcpServer) {
        m_mcpServer->setVncServer(m_vncServer);
    }

    qCDebug(log_ui_mainwindow) << "VNC Server initialized";
}

bool MainWindow::startVncServer(quint16 portOverride)
{
    initVncServer();
    if (!m_vncServer) return false;

    GlobalSetting& s = GlobalSetting::instance();
    const int port = portOverride > 0 ? static_cast<int>(portOverride) : s.getVncPort();
    QHostAddress bind(s.getVncBindAddress());
    if (bind.isNull()) {
        bind = QHostAddress::Any;
    }

    m_vncServer->setHardwareJpeg(s.getVncHardwareJpeg(), s.getVncJpegQuality());
    const bool ok = m_vncServer->start(static_cast<quint16>(port), bind,
                                       s.getVncPassword(), s.getVncFps(), s.getVncEncoding());
    if (m_statusBarManager) {
        m_statusBarManager->setStatusUpdate(
            ok ? QString("VNC server listening on port %1").arg(m_vncServer->port())
               : QStringLiteral("VNC server failed to start"));
    }
    return ok;
}

void MainWindow::stopVncServer()
{
    if (!m_vncServer) return;
    m_vncServer->stop();
    if (m_statusBarManager) {
        m_statusBarManager->setStatusUpdate(QStringLiteral("VNC server stopped"));
    }
}

void MainWindow::initRemoteClient()
{
    RemoteClientManager &rc = RemoteClientManager::instance();
    m_remoteClient = &rc;

    if (!m_remoteMenu) {
        m_remoteMenu = menuBar()->addMenu(tr("Remote"));
        QAction *actConnect = m_remoteMenu->addAction(tr("Connect to Remote Client..."));
        connect(actConnect, &QAction::triggered, this, &MainWindow::showRemoteClientDialog);
        m_actionRemoteDisconnect = m_remoteMenu->addAction(tr("Disconnect Remote Client"));
        m_actionRemoteDisconnect->setEnabled(false);
        connect(m_actionRemoteDisconnect, &QAction::triggered, this, &MainWindow::disconnectRemoteClient);
    }

    connect(&rc, &RemoteClientManager::frameReady, this, [this](const QImage &frame) {
        if (videoPane && videoPane->isRemoteClientMode()) {
            videoPane->updateRemoteFrame(frame);
        }
    });
    connect(&rc, &RemoteClientManager::stateChanged, this, [this](int) {
        onRemoteClientStateChanged();
    });
    connect(&rc, &RemoteClientManager::statusTextChanged, this, [this](const QString &text) {
        if (!text.isEmpty() && m_statusBarManager) {
            m_statusBarManager->setStatusUpdate(text);
        }
    });
    connect(&rc, &RemoteClientManager::errorOccurred, this, [this](const QString &err) {
        qCWarning(log_ui_mainwindow) << "[RemoteClient]" << err;
        if (m_statusBarManager) {
            m_statusBarManager->setStatusUpdate(err);
        }
    });
}

void MainWindow::onRemoteClientStateChanged()
{
    RemoteClientManager &rc = RemoteClientManager::instance();
    const bool active = rc.isConnected() || rc.isConnecting();
    if (m_actionRemoteDisconnect) {
        m_actionRemoteDisconnect->setEnabled(active);
    }

    if (rc.isConnected()) {
        if (videoPane && !videoPane->isRemoteClientMode()) {
            videoPane->setRemoteClientMode(true);
        }
    } else if (videoPane && videoPane->isRemoteClientMode()) {
        // Back to the local USB KVM preview (camera keeps running throughout).
        videoPane->clearVideoFrame();
        videoPane->setRemoteClientMode(false);
    }

    if (m_statusBarManager && rc.session() && !rc.session()->statusText().isEmpty()) {
        m_statusBarManager->setStatusUpdate(rc.session()->statusText());
    }
}

void MainWindow::showRemoteClientDialog()
{
    RemoteClientManager &rc = RemoteClientManager::instance();
    if (rc.isActive() || rc.isConnecting()) {
        QMessageBox::information(this, tr("Remote Client"),
                                 tr("A remote client session is already active. Disconnect it first."));
        return;
    }

    QDialog dialog(this);
    dialog.setWindowTitle(tr("Connect to Remote Client"));
    QFormLayout *form = new QFormLayout(&dialog);

    QComboBox *typeBox = new QComboBox(&dialog);
    typeBox->addItem(tr("VNC (RFB, standard servers)"), QStringLiteral("vnc"));
    typeBox->addItem(tr("WebRTC (Openterface signaling)"), QStringLiteral("webrtc"));
    typeBox->addItem(tr("RustDesk (direct IP:port)"), QStringLiteral("rustdesk"));
    form->addRow(tr("Protocol:"), typeBox);

    QLineEdit *hostEdit = new QLineEdit(QStringLiteral("127.0.0.1"), &dialog);
    form->addRow(tr("Host:"), hostEdit);

    QSpinBox *portBox = new QSpinBox(&dialog);
    portBox->setRange(1, 65535);
    portBox->setValue(RemoteClientManager::defaultPort(QStringLiteral("vnc")));
    form->addRow(tr("Port:"), portBox);

    QLineEdit *passwordEdit = new QLineEdit(&dialog);
    passwordEdit->setEchoMode(QLineEdit::Password);
    form->addRow(tr("Password:"), passwordEdit);

    QLineEdit *tokenEdit = new QLineEdit(&dialog);
    tokenEdit->setPlaceholderText(tr("WebRTC access token (optional)"));
    form->addRow(tr("Token:"), tokenEdit);

    connect(typeBox, QOverload<int>::of(&QComboBox::currentIndexChanged), &dialog,
            [typeBox, portBox](int) {
                portBox->setValue(RemoteClientManager::defaultPort(typeBox->currentData().toString()));
            });

    QDialogButtonBox *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    form->addRow(buttons);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);

    if (dialog.exec() != QDialog::Accepted) {
        return;
    }

    const QString type = typeBox->currentData().toString();
    const QString host = hostEdit->text().trimmed();
    if (host.isEmpty()) {
        QMessageBox::warning(this, tr("Remote Client"), tr("Host must not be empty."));
        return;
    }
    const quint16 port = static_cast<quint16>(portBox->value());
    const QString password = passwordEdit->text();
    const QString token = tokenEdit->text();
    if (m_statusBarManager) {
        m_statusBarManager->setStatusUpdate(tr("Connecting to %1:%2 (%3)...").arg(host).arg(port).arg(type));
    }
    if (!rc.connectTo(type, host, port, password, token)) {
        QMessageBox::warning(this, tr("Remote Client"),
                             tr("Failed to start the %1 client to %2:%3. See the status bar for details.")
                                 .arg(type, host).arg(port));
    }
}

void MainWindow::disconnectRemoteClient()
{
    RemoteClientManager::instance().disconnectSession();
}

void MainWindow::onVncSettingsApplied()
{
    GlobalSetting& s = GlobalSetting::instance();
    // The MJPEG hardware decoder setting lives on the VNC page together with
    // the hardware JPEG encoder; push it to the running FFmpeg backend.
    if (m_cameraManager) {
        if (FFmpegBackendHandler* ff = m_cameraManager->getFFmpegBackend()) {
            ff->updatePreferredHardwareAcceleration();
        }
    }
    initVncServer();
    if (!m_vncServer) return;

    if (m_vncServer->isRunning()) {
        m_vncServer->stop();
    }
    if (s.getVncEnabled()) {
        startVncServer();
    } else if (m_statusBarManager) {
        m_statusBarManager->setStatusUpdate(QStringLiteral("VNC server disabled"));
    }
}

void MainWindow::initWebRtcServer()
{
    if (m_webRtcServer) return;

    m_webRtcServer = new WebRtcServer(this);
    m_webRtcServer->setCameraManager(m_cameraManager);

    connect(m_webRtcServer, &WebRtcServer::logMessage, this, [this](const QString& msg) {
        qCInfo(log_ui_mainwindow) << "[WebRTC]" << msg;
    });
    connect(m_webRtcServer, &WebRtcServer::clientConnected, this, [this]() {
        if (m_statusBarManager) {
            m_statusBarManager->setStatusUpdate(QStringLiteral("WebRTC client connected"));
        }
    });
    connect(m_webRtcServer, &WebRtcServer::clientDisconnected, this, [this]() {
        if (m_statusBarManager) {
            m_statusBarManager->setStatusUpdate(QStringLiteral("WebRTC client disconnected"));
        }
    });

    if (m_mcpServer) {
        m_mcpServer->setWebRtcServer(m_webRtcServer);
    }

    qCDebug(log_ui_mainwindow) << "WebRTC Server initialized";
}

bool MainWindow::startWebRtcServer(quint16 portOverride)
{
    initWebRtcServer();
    if (!m_webRtcServer) return false;

    GlobalSetting& s = GlobalSetting::instance();
    WebRtcServerConfig cfg;
    cfg.bindAddress = s.getWebRtcBindAddress();
    if (cfg.bindAddress.isEmpty()) cfg.bindAddress = QStringLiteral("0.0.0.0");
    cfg.port = static_cast<quint16>(portOverride > 0 ? portOverride : s.getWebRtcPort());
    cfg.accessToken = s.getWebRtcAccessToken();
    cfg.fps = s.getWebRtcFps();
    cfg.width = s.getWebRtcWidth();
    cfg.height = s.getWebRtcHeight();
    cfg.bitrateKbps = s.getWebRtcBitrateKbps();
    cfg.encoder = s.getWebRtcEncoder();
    cfg.hardwareH264 = s.getWebRtcHardwareH264();
    cfg.stunServer = s.getWebRtcStunServer();

    const bool ok = m_webRtcServer->start(cfg);
    if (m_statusBarManager) {
        m_statusBarManager->setStatusUpdate(
            ok ? QString("WebRTC server listening on port %1").arg(m_webRtcServer->port())
               : QStringLiteral("WebRTC server failed to start"));
    }
    return ok;
}

void MainWindow::stopWebRtcServer()
{
    if (!m_webRtcServer) return;
    m_webRtcServer->stop();
    if (m_statusBarManager) {
        m_statusBarManager->setStatusUpdate(QStringLiteral("WebRTC server stopped"));
    }
}

void MainWindow::onWebRtcSettingsApplied()
{
    initWebRtcServer();
    if (!m_webRtcServer) return;

    if (m_webRtcServer->isRunning()) {
        m_webRtcServer->stop();
    }
    if (GlobalSetting::instance().getWebRtcEnabled()) {
        startWebRtcServer();
    } else if (m_statusBarManager) {
        m_statusBarManager->setStatusUpdate(QStringLiteral("WebRTC server disabled"));
    }
}

void MainWindow::initRustDeskServer()
{
    if (m_rustDeskServer) return;

    m_rustDeskServer = new RustDeskServer(this);
    m_rustDeskServer->setCameraManager(m_cameraManager);

    connect(m_rustDeskServer, &RustDeskServer::logMessage, this, [this](const QString& msg) {
        qCInfo(log_ui_mainwindow) << "[RustDesk]" << msg;
    });
    connect(m_rustDeskServer, &RustDeskServer::clientConnected, this, [this](const QString& info) {
        if (m_statusBarManager) {
            m_statusBarManager->setStatusUpdate(QStringLiteral("RustDesk client connected: %1").arg(info));
        }
    });
    connect(m_rustDeskServer, &RustDeskServer::clientDisconnected, this, [this](const QString& info) {
        if (m_statusBarManager) {
            m_statusBarManager->setStatusUpdate(QStringLiteral("RustDesk client disconnected: %1").arg(info));
        }
    });
    connect(m_rustDeskServer, &RustDeskServer::relayStateChanged, this, [this](bool registered, const QString& detail) {
        if (m_statusBarManager) {
            m_statusBarManager->setStatusUpdate(
                registered ? QStringLiteral("RustDesk relay online (ID %1)").arg(m_rustDeskServer->relayDeviceId())
                           : QStringLiteral("RustDesk relay: %1").arg(detail));
        }
    });
    connect(m_rustDeskServer, &RustDeskServer::errorOccurred, this, [this](const QString& msg) {
        qCWarning(log_ui_mainwindow) << "[RustDesk]" << msg;
        if (m_statusBarManager) {
            m_statusBarManager->setStatusUpdate(msg);
        }
    });

    if (m_mcpServer) {
        m_mcpServer->setRustDeskServer(m_rustDeskServer);
    }

    qCDebug(log_ui_mainwindow) << "RustDesk Server initialized";
}

bool MainWindow::startRustDeskServer(quint16 portOverride)
{
    initRustDeskServer();
    if (!m_rustDeskServer) return false;

    GlobalSetting& s = GlobalSetting::instance();
    RustDeskServerConfig cfg;
    cfg.bindAddress = s.getRustDeskBindAddress();
    if (cfg.bindAddress.trimmed().isEmpty()) cfg.bindAddress = QStringLiteral("0.0.0.0");
    cfg.port = static_cast<quint16>(portOverride > 0 ? portOverride : s.getRustDeskPort());
    cfg.password = s.getRustDeskPassword();
    cfg.fps = s.getRustDeskFps();
    cfg.gopSeconds = s.getRustDeskGopSeconds();
    cfg.quality = s.getRustDeskQuality();
    cfg.codec = s.getRustDeskCodec();
    cfg.hardwareH264 = s.getRustDeskHardwareH264();
    cfg.relayEnabled = s.getRustDeskRelayEnabled();
    cfg.idServer = s.getRustDeskIdServer();
    cfg.relayServer = s.getRustDeskRelayServer();
    cfg.key = s.getRustDeskKey();
    cfg.deviceId = s.getRustDeskDeviceId();

    const bool ok = m_rustDeskServer->start(cfg);
    if (ok) {
        qCInfo(log_ui_mainwindow) << "[RustDesk] listening on" << cfg.bindAddress << cfg.port
                                  << "one-time password:" << m_rustDeskServer->temporaryPassword()
                                  << "permanent:" << (m_rustDeskServer->hasPermanentPassword() ? "yes" : "no");
    }
    if (m_statusBarManager) {
        m_statusBarManager->setStatusUpdate(
            ok ? QString("RustDesk server listening on port %1").arg(m_rustDeskServer->port())
               : QStringLiteral("RustDesk server failed to start"));
    }
    return ok;
}

void MainWindow::stopRustDeskServer()
{
    if (!m_rustDeskServer) return;
    m_rustDeskServer->stop();
    if (m_statusBarManager) {
        m_statusBarManager->setStatusUpdate(QStringLiteral("RustDesk server stopped"));
    }
}

void MainWindow::onRustDeskSettingsApplied()
{
    initRustDeskServer();
    if (!m_rustDeskServer) return;

    if (m_rustDeskServer->isRunning()) {
        m_rustDeskServer->stop();
    }
    if (GlobalSetting::instance().getRustDeskEnabled()) {
        startRustDeskServer();
    } else if (m_statusBarManager) {
        m_statusBarManager->setStatusUpdate(QStringLiteral("RustDesk server disabled"));
    }
}

void MainWindow::toggleMcpServer(bool enabled)
{
    if (!m_mcpServer) {
        initMcpServer();
    }

    if (!m_mcpServer) return;

    if (enabled) {
        if (!m_mcpServer->isRunning()) {
            m_mcpServer->startStdio();
        }
    } else {
        if (m_mcpServer->isRunning()) {
            m_mcpServer->stop();
        }
    }

    if (m_statusBarManager) {
        m_statusBarManager->setStatusUpdate(
            QString("MCP Server %1").arg(m_mcpServer->isRunning() ? "running" : "stopped"));
    }
}

void MainWindow::onMcpSettingsApplied()
{
    GlobalSetting &s = GlobalSetting::instance();

    // Ensure the MCP server instance exists
    if (!m_mcpServer) {
        initMcpServer();
    }
    if (!m_mcpServer) return;

    // Stop all running transports
    if (m_mcpServer->isRunning()) {
        m_mcpServer->stop();
    }
    if (m_mcpServer->isSseRunning()) {
        m_mcpServer->stopSse();
    }

    // Restart if enabled
    if (s.getMcpEnabled()) {
        QString transport = s.getMcpTransport();
        bool ok = false;

        if (transport == QLatin1String("stdio")) {
            ok = m_mcpServer->startStdio();
        } else if (transport == QLatin1String("sse")) {
            QHostAddress addr(s.getMcpSseBindAddress());
            ok = m_mcpServer->startSse(static_cast<quint16>(s.getMcpSsePort()), addr);
        }

        if (m_statusBarManager) {
            if (ok) {
                m_statusBarManager->setStatusUpdate(
                    QString("MCP %1 started").arg(transport.toUpper()));
            } else {
                m_statusBarManager->setStatusUpdate(
                    QString("MCP %1 failed to start").arg(transport.toUpper()));
            }
        }
    } else {
        if (m_statusBarManager) {
            m_statusBarManager->setStatusUpdate("MCP Server disabled");
        }
    }
}

void MainWindow::toggleChatWindow(bool visible)
{
    bool firstOpen = !m_chatWindow;
    if (!m_chatWindow) {
        m_chatWindow = new ChatWindow(this);
        m_chatWindow->setWindowTitle("AI Chat");
        // Intercept chat-window move events so we can detect user drags and
        // apply the snap-to-dock logic.
        m_chatWindow->installEventFilter(this);

        // Set up CameraManager for AI screenshots
        ChatScreenCapture::instance().setCameraManager(m_cameraManager);
        SharedToolExecutor::instance().setCameraManager(m_cameraManager);
    }

    if (visible) {
        if (firstOpen) {
            // Start a new session on first open. Without this, the ChatManager
            // singleton loads previously persisted history, so the first
            // sendMessage() would display all old messages alongside the new one.
            ChatManager::instance().clearHistory();
        }

        // Position (or reposition) every time so the chat window sticks to the
        // current right edge of the main window, even after moves/resizes.
        updateChatWindowGeometry();
        m_chatWindow->show();
        m_chatWindow->raise();
        m_chatWindow->activateWindow();
    } else {
        m_chatWindow->hide();
    }

    GlobalSetting::instance().setChatWindowVisible(visible);
}

bool MainWindow::isChatWindowVisible() const
{
    return m_chatWindow && m_chatWindow->isVisible();
}

void MainWindow::updateChatWindowGeometry()
{
    if (!m_chatWindow) return;

    // frameGeometry() includes WM decorations (title bar, borders) — gives us
    // the true visual edges for positioning. Use geometry() for the height so
    // the chat matches the main window's content area height (both windows
    // share the same WM title bar, so the bottoms will align).
    QRect mainFrame = frameGeometry();
    QRect mainGeo = geometry();
    const int gap = 2;
    QPoint chatPos(mainFrame.right() + gap, mainFrame.top());
    int chatHeight = mainGeo.height();

    qCDebug(log_ui_mainwindow) << "updateChatWindowGeometry: mainFrame=" << mainFrame
                               << "mainGeo=" << mainGeo
                               << "chatPos=" << chatPos
                               << "chatHeight=" << chatHeight;

    m_programmaticChatMove = true;
    m_chatWindow->resize(400, chatHeight);
    m_chatWindow->move(chatPos);
    m_programmaticChatMove = false;
    m_chatWindowSnapped = true;
}

void MainWindow::stopServer(){
    if (!m_tcpServerRunning || !tcpServer) {
        qCDebug(log_ui_mainwindow) << "TCP Server is not running";
        return;
    }
    
    // Stop the TCP server
    if (tcpServer) {
        tcpServer->close();
        tcpServer->deleteLater();
        tcpServer = nullptr;
    }

    // Mark server as stopped and update status indicator
    m_tcpServerRunning = false;
    if (m_statusBarManager) {
        m_statusBarManager->setTcpServerVisible(false);
        m_statusBarManager->setStatusUpdate(QString());
    }
    
    // Update menu action to show server is stopped
    if (ui->actionTCPServer) {
        ui->actionTCPServer->setChecked(false);
    }
    
    qCDebug(log_ui_mainwindow) << "TCP Server stopped";
}

void MainWindow::updateUI() {
    ui->retranslateUi(this); // Update the UI elements
    // this->menuBar()->clear();
    if (m_menuCoordinator) {
        m_menuCoordinator->setupLanguageMenu();
    }
    if (m_deviceCoordinator) {
        m_deviceCoordinator->updateDeviceMenu(); // Update device menu when UI language changes
    }
    if (m_cornerWidgetManager) {
        m_cornerWidgetManager->retranslateUi(); // Update corner widget tooltips
    }
}

void MainWindow::initCamera()
{
    qCDebug(log_ui_mainwindow) << "Camera init...";
#ifdef QT_FEATURE_permissions //Permissions API not compatible with Qt < 6.5 and will cause compilation failure on expanding macro in qtconfigmacros.h
#if QT_CONFIG(permissions)
    // camera 
    QCameraPermission cameraPermission;
    switch (qApp->checkPermission(cameraPermission)) {
    case Qt::PermissionStatus::Undetermined:
        qApp->requestPermission(cameraPermission, this, &MainWindow::initCamera);
        return;
    case Qt::PermissionStatus::Denied:
        qWarning("MainWindow permission is not granted!");
        return;
    case Qt::PermissionStatus::Granted:
        break;
    }
    // microphone
    QMicrophonePermission microphonePermission;
    switch (qApp->checkPermission(microphonePermission)) {
    case Qt::PermissionStatus::Undetermined:
        qApp->requestPermission(microphonePermission, this, &MainWindow::initCamera);
        return;
    case Qt::PermissionStatus::Denied:
        qWarning("Microphone permission is not granted!");
        return;
    case Qt::PermissionStatus::Granted:
        break;
    }
#endif
#endif
    // Camera devices:
    updateCameras();
    // calculate_video_position();
    GlobalVar::instance().setWinWidth(this->width());
    GlobalVar::instance().setWinHeight(this->height());
}

void MainWindow::resizeEvent(QResizeEvent *event) {
    qCDebug(log_ui_mainwindow) << "Resize event triggered. New size:" << event->size();

    // Detect maximize/unmaximize transitions BEFORE throttle — we must always
    // hide the chat window when the main window is maximized (it would be
    // pushed offscreen) and restore it on un-maximize.
    static Qt::WindowStates lastWindowStateForChat = this->windowState();
    if (lastWindowStateForChat != this->windowState() && m_chatWindow) {
        bool wasMaximized = (lastWindowStateForChat & Qt::WindowMaximized);
        bool isMaximized  = (this->windowState() & Qt::WindowMaximized);
        if (wasMaximized != isMaximized) {
            if (isMaximized) {
                // Entering maximized state: hide chat if visible, remember it.
                m_chatWindowWasVisibleBeforeMaximize = m_chatWindow->isVisible();
                if (m_chatWindowWasVisibleBeforeMaximize) {
                    m_chatWindow->hide();
                }
            } else {
                // Leaving maximized state: restore chat if it was hidden by us.
                if (m_chatWindowWasVisibleBeforeMaximize) {
                    updateChatWindowGeometry();
                    m_chatWindow->show();
                    m_chatWindow->raise();
                }
            }
        }
    }
    lastWindowStateForChat = this->windowState();

    static qint64 lastResizeTime = 0;
    qint64 currentTime = QDateTime::currentMSecsSinceEpoch();
    const qint64 RESIZE_THROTTLE_MS = 50;

    // Skip resize if in fullscreen mode or throttled
    bool inFullscreen = m_windowLayoutCoordinator ? m_windowLayoutCoordinator->isFullScreenMode() : false;
    if (inFullscreen || (currentTime - lastResizeTime) < RESIZE_THROTTLE_MS) {
        return;
    }

    qCDebug(log_ui_mainwindow) << "ResizeEvent - current window state:" << this->windowState();

    // Check if window is maximized - if so, allow resize to proceed
    bool isMaximized = (this->windowState() & Qt::WindowMaximized);
    bool isMinimized = (this->windowState() & Qt::WindowMinimized);
    qCDebug(log_ui_mainwindow) << "ResizeEvent - isMaximized:" << isMaximized;
    qCDebug(log_ui_mainwindow) << "ResizeEvent - isMinimized:" << isMinimized;
    qCDebug(log_ui_mainwindow) << "ResizeEvent - isFullScreenMode:"
                            << (m_windowLayoutCoordinator ? m_windowLayoutCoordinator->isFullScreenMode() : false);

    // Track window state changes for WindowControlManager
    static Qt::WindowStates lastWindowState = this->windowState();
    if (lastWindowState != this->windowState() && m_windowControlManager) {
        m_windowControlManager->onWindowStateChanged(lastWindowState, this->windowState());
        lastWindowState = this->windowState();
    }

    if (!isMaximized) {
        // Check if new size exceeds screen bounds only for non-maximized windows
        QScreen *currentScreen = this->screen();
        QRect availableGeometry = currentScreen->availableGeometry();
        int availableWidth = availableGeometry.width();
        int availableHeight = availableGeometry.height();

        if (event->size().width() >= availableWidth || event->size().height() >= availableHeight) {
            qCDebug(log_ui_mainwindow) << "Resize event ignored due to exceeding screen bounds.";
            return;
        }
    }

    lastResizeTime = currentTime;
    QMainWindow::resizeEvent(event);
    if (m_windowLayoutCoordinator) {
        m_windowLayoutCoordinator->doResize();
    }
    qCDebug(log_ui_mainwindow) << "mainwindow size: " << this->size() << "VideoPane size:" << videoPane->size();

    // Keep the chat window stuck to the right edge of the (now-resized) main
    // window, matching its height — but only if it's currently snapped.
    if (m_chatWindowSnapped && m_chatWindow && m_chatWindow->isVisible() && !isMaximized) {
        updateChatWindowGeometry();
    }
}

void MainWindow::moveEvent(QMoveEvent *event) {
    // Get the old and new positions
    QPoint oldPos = event->oldPos();
    QPoint newPos = event->pos();

    QPoint delta = newPos - oldPos;

    qCDebug(log_ui_mainwindow) << "Window move delta: " << delta;

    // Keep the chat window stuck to the right side of the main window — but
    // only if it's currently snapped. Otherwise the user may have dragged it
    // elsewhere and we should leave it alone.
    if (m_chatWindowSnapped && m_chatWindow && m_chatWindow->isVisible()) {
        m_programmaticChatMove = true;
        m_chatWindow->move(m_chatWindow->pos() + delta);
        m_programmaticChatMove = false;
    }

    // Save the new position to settings only when window is in normal state
    // (not maximized, not minimized) to avoid saving weird positions
    if ((windowState() & Qt::WindowMaximized) == 0 && (windowState() & Qt::WindowMinimized) == 0) {
        QSettings settings;
        settings.setValue("MainWindow/pos", pos());
    }

    // Call the base class implementation
    QWidget::moveEvent(event);
}

void MainWindow::updateScrollbars() {
    // Get the screen geometry using QScreen

    // Check if the mouse is near the edges of the screen
    const int edgeThreshold = 300; // Adjust this value as needed

    if (lastMousePos.x() < edgeThreshold) {
        // Move scrollbar to the left
    } else if (lastMousePos.x() > 4096*factorScale - edgeThreshold) {
        // Move scrollbar to the right
    }

    if (lastMousePos.y() < edgeThreshold) {
        // Move scrollbar up
    } else if (lastMousePos.y() > 4096*factorScale - edgeThreshold) {
        // Move scrollbar down
    }

    // Note: scrollbars removed - VideoPane handles zooming internally via QGraphicsView
    // No need to update scrollbars since VideoPane manages its own scroll behavior
}

void MainWindow::onActionRelativeTriggered()
{
    QPoint globalPosition = videoPane->mapToGlobal(QPoint(0, 0));

    QRect globalGeometry = QRect(globalPosition, videoPane->geometry().size());

    // move the mouse to window center
    QPoint center = globalGeometry.center();
    QCursor::setPos(center);

    GlobalVar::instance().setAbsoluteMouseMode(false);
    videoPane->hideHostMouse();

    this->popupMessage("Long press ESC to exit.");

    // Update menu item state to reflect the change
    ui->actionRelative->setChecked(true);
    ui->actionAbsolute->setChecked(false);
}

void MainWindow::onActionAbsoluteTriggered()
{
    GlobalVar::instance().setAbsoluteMouseMode(true);

    // Update menu item state to reflect the change
    ui->actionAbsolute->setChecked(true);
    ui->actionRelative->setChecked(false);
}

void MainWindow::onActionMouseAutoHideTriggered()
{
    GlobalVar::instance().setMouseAutoHide(true);
    GlobalSetting::instance().setMouseAutoHideEnable(true);
    
    // Update menu item state to reflect the change
    ui->actionMouseAutoHide->setChecked(true);
    ui->actionMouseAlwaysShow->setChecked(false);
}

void MainWindow::onActionMouseAlwaysShowTriggered()
{
    GlobalVar::instance().setMouseAutoHide(false);
    GlobalSetting::instance().setMouseAutoHideEnable(false);
    
    // Update menu item state to reflect the change
    ui->actionMouseAlwaysShow->setChecked(true);
    ui->actionMouseAutoHide->setChecked(false);
}

void MainWindow::onActionFactoryResetHIDTriggered()
{
    QMessageBox::StandardButton reply;
    reply = QMessageBox::warning(this, tr("Confirm Factory Reset HID Chip?"),
                                        tr("Factory reset the HID chip. Proceed?"),
                                  QMessageBox::Yes | QMessageBox::No);

    if (reply == QMessageBox::Yes) {
        qCDebug(log_ui_mainwindow) << "onActionFactoryResetHIDTriggered";
        SerialPortManager::getInstance().factoryResetHipChip();
    } else {
        qCDebug(log_ui_mainwindow) << "Factory reset HID chip canceled by user.";
    }
}

void MainWindow::onActionResetSerialPortTriggered()
{
    QMessageBox::StandardButton reply;
    reply = QMessageBox::question(this, tr("Confirm Reset Serial Port?"),
                                        tr("Resetting the serial port will close and re-open it without changing settings. Proceed?"),
                                  QMessageBox::Yes | QMessageBox::No);

    if (reply == QMessageBox::Yes) {
        qCDebug(log_ui_mainwindow) << "onActionResetSerialPortTriggered";
        HostManager::getInstance().resetSerialPort();
    } else {
        qCDebug(log_ui_mainwindow) << "Serial port reset canceled by user.";
    }
}

void MainWindow::onActionSwitchToHostTriggered()
{
    qCDebug(log_ui_mainwindow) << "Switchable USB to host...";

    // CH9329: USB switch is controlled via MS2109 SPDIFOUT register (HID)
    // CH32V208: USB switch is controlled via serial commands
    if (SerialPortManager::getInstance().isChipTypeCH9329()) {
        qCDebug(log_ui_mainwindow) << "CH9329: Using HID (SPDIFOUT) for USB switch";
        VideoHid::getInstance().switchToHost();
    } else {
        qCDebug(log_ui_mainwindow) << "CH32V208: Using serial command for USB switch";
        SerialPortManager::getInstance().switchUsbToHostViaSerial();
    }

    ui->actionTo_Host->setChecked(true);
    ui->actionTo_Target->setChecked(false);
}

void MainWindow::onActionSwitchToTargetTriggered()
{
    qCDebug(log_ui_mainwindow) << "Switchable USB to target...";

    // CH9329: USB switch is controlled via MS2109 SPDIFOUT register (HID)
    // CH32V208: USB switch is controlled via serial commands
    if (SerialPortManager::getInstance().isChipTypeCH9329()) {
        qCDebug(log_ui_mainwindow) << "CH9329: Using HID (SPDIFOUT) for USB switch";
        VideoHid::getInstance().switchToTarget();
    } else {
        qCDebug(log_ui_mainwindow) << "CH32V208: Using serial command for USB switch";
        SerialPortManager::getInstance().switchUsbToTargetViaSerial();
    }

    ui->actionTo_Host->setChecked(false);
    ui->actionTo_Target->setChecked(true);
}

void MainWindow::onToggleSwitchStateChanged(Qt::CheckState state)
{
    // Ignore if this change is from a programmatic status update
    if (m_cornerWidgetManager && m_cornerWidgetManager->isUpdatingFromStatus()) {
        return;
    }

    qCDebug(log_ui_mainwindow) << "Toggle switch state changed to:" << state;
    if (state == Qt::Checked) {
        onActionSwitchToTargetTriggered();
    } else {
        onActionSwitchToHostTriggered();
    }
}

void MainWindow::onResolutionChange(const int& width, const int& height, const float& fps, const float& pixelClk)
{
    // Log the resolution information received from the HID device
    // qCDebug(log_ui_mainwindow) << "Resolution received from HID device - Width:" << width 
    //                           << "Height:" << height << "FPS:" << fps 
    //                           << "PixelClock:" << pixelClk << "MHz";
    
    GlobalVar::instance().setInputWidth(width);
    GlobalVar::instance().setInputHeight(height);
    GlobalVar::instance().setInputFps(fps);
    GlobalVar::instance().setCaptureWidth(width);
    GlobalVar::instance().setCaptureHeight(height);
    GlobalVar::instance().setCaptureFps(fps);
    m_statusBarManager->setInputResolution(width, height, fps, pixelClk);
    m_statusBarManager->setCaptureResolution(width, height, fps);

    // In "signal" capture mode the capture must follow the mode the target sends.
    // The mode is only known once this report arrives, which is after the camera
    // has been opened, so a launch always starts with the device maximum and has
    // to be re-opened once. GStreamer already receives the signal mode through the
    // preserved switch mode, so only the FFmpeg path needs the restart.
    if (m_cameraManager && GlobalSetting::instance().isSignalCaptureMode()
        && m_cameraManager->currentBackendName() == QLatin1String("ffmpeg")
        && m_cameraManager->hasActiveCameraDevice()) {
        const QSize capture = m_cameraManager->currentCaptureResolution();
        if (capture.isValid() && (capture.width() != width || capture.height() != height)) {
            qCInfo(log_ui_mainwindow) << "Capture mode 'signal': target is" << QSize(width, height)
                                      << "but capture runs at" << capture << "- re-opening capture";
            QTimer::singleShot(0, this, [this]() {
                if (!m_cameraManager) {
                    return;
                }
                const QString backend = m_cameraManager->currentBackendName();
                if (backend.isEmpty()) {
                    return;
                }
                QString error;
                if (!m_cameraManager->switchBackend(backend, &error, /*forceRestart=*/true)) {
                    // The device cannot produce this mode after all. Keep the screen
                    // alive by going back to the backend's own choice.
                    qCWarning(log_ui_mainwindow) << "Signal capture mode failed:" << error
                                                 << "- falling back to capture_mode=auto";
                    GlobalSetting::instance().setCaptureMode(QStringLiteral("auto"));
                    m_cameraManager->switchBackend(backend, nullptr, /*forceRestart=*/true);
                }
            });
        }
    }
    
    // No popup message for resolution changes
}

void MainWindow::onGpio0StatusChanged(bool isToTarget)
{
    if (toggleSwitch->isChecked() != isToTarget) {
        qCDebug(log_ui_mainwindow) << "GPIO0 status changed to:" << (isToTarget ? "target" : "host");
        toggleSwitch->setChecked(isToTarget);
    }
}

void MainWindow::onKeyStatesChanged(bool numLock, bool capsLock, bool scrollLock)
{
    qCDebug(log_ui_mainwindow) << "Key states changed - NumLock:" << numLock << "CapsLock:" << capsLock << "ScrollLock:" << scrollLock;
    m_statusBarManager->setKeyStates(numLock, capsLock, scrollLock);
}

void MainWindow::onActionPasteToTarget()
{
    HostManager::getInstance().pasteTextToTarget(QGuiApplication::clipboard()->text());
}

void MainWindow::onActionScreensaver()
{
    static bool isScreensaverActive = false;
    isScreensaverActive = !isScreensaverActive;

    qCDebug(log_ui_mainwindow) << "[Screensaver] triggered, active:" << isScreensaverActive;

    // Block signals to prevent screensaverButton::toggled from re-invoking this slot
    m_cornerWidgetManager->screensaverButton->blockSignals(true);
    if (isScreensaverActive) {
        HostManager::getInstance().startAutoMoveMouse();
        m_cornerWidgetManager->screensaverButton->setChecked(true);
        this->popupMessage("Screensaver activated");
    } else {
        HostManager::getInstance().stopAutoMoveMouse();
        m_cornerWidgetManager->screensaverButton->setChecked(false);
        this->popupMessage("Screensaver deactivated");
    }
    m_cornerWidgetManager->screensaverButton->blockSignals(false);

    qCDebug(log_ui_mainwindow) << "[Screensaver] done, isActiveWindow:" << this->isActiveWindow()
                               << "videoPane hasFocus:" << videoPane->hasFocus();
}

void MainWindow::onToggleVirtualKeyboard()
{
    toolbarManager->toggleToolbar();
}

void MainWindow::openCustomKeyDialog()
{
    CustomKeyDialog dialog(this);
    dialog.exec();
}

void MainWindow::popupMessage(QString message)
{
    QDialog dialog;
    dialog.setWindowFlags(Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint);

    QVBoxLayout layout;
    dialog.setLayout(&layout);

    // Set the font of the message box
    QFont font;
    font.setPointSize(18); // Set the size of the font
    font.setBold(true); // Make the font bold

    QLabel label(message);
    label.setFont(font); // Use the same font as before
    layout.addWidget(&label);

    dialog.adjustSize(); // Resize the dialog to fit its content

    // Show the dialog off-screen
    dialog.move(-1000, -1000);
    dialog.show();

    // Now that the dialog is shown, we can get its correct dimensions
    QRect screenGeometry = QGuiApplication::primaryScreen()->geometry();
    int x = screenGeometry.width() - dialog.frameGeometry().width();
    int y = 0;
    qCDebug(log_ui_mainwindow) << "x: " << x << "y:" << y;

    // Move the dialog to the desired position
    dialog.move(x, y);

    // Auto hide in 3 seconds
    QTimer::singleShot(3000, &dialog, &QDialog::accept);
    qCDebug(log_ui_mainwindow) << "[popupMessage] before exec, MainWindow isActiveWindow:" << this->isActiveWindow()
                               << "hasFocus:" << this->hasFocus();
    dialog.exec();
    qCDebug(log_ui_mainwindow) << "[popupMessage] after exec, MainWindow isActiveWindow:" << this->isActiveWindow()
                               << "hasFocus:" << this->hasFocus();

    // Restore focus to videoPane (mouse capture widget) so target mouse control is not lost
    this->activateWindow();
    this->raise();
    videoPane->setFocus();
    qCDebug(log_ui_mainwindow) << "[popupMessage] after focus restore, isActiveWindow:" << this->isActiveWindow()
                               << "videoPane hasFocus:" << videoPane->hasFocus();
}

void MainWindow::updateCameraActive(bool active) {
    qCDebug(log_ui_mainwindow) << "Camera active: " << active;
    if(active){
        qCDebug(log_ui_mainwindow) << "Set index to : " << 1;
        stackedLayout->setCurrentIndex(1);
    } else {
        qCDebug(log_ui_mainwindow) << "Set index to : " << 0;
        stackedLayout->setCurrentIndex(0);
    }
    // REMOVED: m_cameraManager->queryResolutions() - no longer needed with FFmpeg backend
}

void MainWindow::onDeviceSwitchCompleted() {
    updateCameraActive(m_cameraManager->hasActiveCameraDevice());
}

void MainWindow::onDeviceSelected(const QString &portChain, bool /*success*/, const QString &/*message*/) {
    if (!m_cameraManager->hasActiveCameraDevice()) {
        // Try to auto-select the "Openterface" camera if available
        const QList<QCameraDevice> availableCameras = QMediaDevices::videoInputs();
        for (const QCameraDevice &camera : availableCameras) {
            if (camera.description() == "Openterface") {
                qCInfo(log_ui_mainwindow) << "Auto-selecting Openterface camera for device:" << portChain;
                m_cameraManager->switchToCameraDevice(camera, portChain);
                break;
            }
        }
    }
}

void MainWindow::updateRecordTime()
{
    QString str = tr("Recorded %1 sec").arg(m_mediaRecorder->duration() / 1000);
    ui->statusbar->showMessage(str);
}

void MainWindow::processCapturedImage(int requestId, const QImage &img)
{
    Q_UNUSED(requestId);
    QImage scaledImage =
            img.scaled(ui->centralwidget->size(), Qt::KeepAspectRatio, Qt::SmoothTransformation);

    // Display captured image for 4 seconds.
    displayCapturedImage();
    QTimer::singleShot(4000, this, &MainWindow::displayViewfinder);
}

void MainWindow::configScreenScale(){
    if (!m_screenScaleDialog){
        m_screenScaleDialog = new ScreenScale(this);
        connect(m_screenScaleDialog, &QDialog::finished, this, [this](){
            m_screenScaleDialog->deleteLater();
            m_screenScaleDialog = nullptr;
        });
        connect(m_screenScaleDialog, &ScreenScale::screenRatio, this, &MainWindow::onScreenRatioChanged);
        m_screenScaleDialog->show();
    }else{
        m_screenScaleDialog->raise();
        m_screenScaleDialog->activateWindow();
    }
}

void MainWindow::onScreenRatioChanged(double ratio) {
    double currentRatio =  GlobalSetting::instance().getScreenRatio();
    if (ratio != currentRatio) {
        qCDebug(log_ui_mainwindow) << "Screen ratio changed to" << ratio;
        GlobalSetting::instance().setScreenRatio(ratio);
        if (m_windowLayoutCoordinator) {
            m_windowLayoutCoordinator->calculateVideoPosition();
        }
    }
}

void MainWindow::configureSettings() {
    qCDebug(log_ui_mainwindow) << "configureSettings";
    if (!settingDialog){
        qCDebug(log_ui_mainwindow)<< "Creating settings dialog";
        settingDialog = new SettingDialog(m_cameraManager, this);

        VideoPage* videoPage = settingDialog->getVideoPage();
        LogPage* logPage = settingDialog->getLogPage();
        connect(logPage, &LogPage::ScreenSaverInhibitedChanged, m_screenSaverManager, &ScreenSaverManager::setScreenSaverInhibited);
        connect(logPage, &LogPage::hideKeyboardInputChanged, m_statusBarManager, &StatusBarManager::setHideKeyboardInput);
        connect(logPage, &LogPage::floatingWindowEnabledChanged, this, [this](bool enabled) {
            if (enabled) showFloatingWindow();
            else hideFloatingWindow();
        });
        connect(logPage, &LogPage::floatingWindowOpacityChanged, this, [this](double opacity) {
            if (m_floatingWindow) m_floatingWindow->setWindowOpacityValue(opacity);
        });
        connect(logPage, &LogPage::systemKeyBlockerToggled, this, [this](bool enabled) {
            GlobalSetting::instance().setSystemKeyBlockerEnabled(enabled);
            if (enabled) {
                // Start SystemKeyBlocker: intercept all keyboard events at OS level
                quintptr hwnd = 0; // Use default top-level window
                if (SystemKeyBlocker::instance().start(hwnd)) {
                    SystemKeyBlocker::instance().setSwallowEnabled(true);
                    qCInfo(log_ui_mainwindow) << "SystemKeyBlocker enabled — keyboard events captured at OS level";
                } else {
                    qCWarning(log_ui_mainwindow) << "SystemKeyBlocker failed to start";
                }
            } else {
                // Stop SystemKeyBlocker: keyboard events flow through VideoPane::keyPressEvent
                SystemKeyBlocker::instance().stop();
                qCInfo(log_ui_mainwindow) << "SystemKeyBlocker disabled — keyboard events flow through VideoPane";
            }
            // Re-sync shortcuts
            syncShortcutsState();
        });
        // Connect shortcuts enabled toggle from LogPage
        connect(logPage, &LogPage::shortcutsEnabledChanged, this, [this](bool enabled) {
            if (enabled) {
                ShortcutManager::instance().enableAll();
                qCInfo(log_ui_mainwindow) << "Keyboard shortcuts enabled";
            } else {
                ShortcutManager::instance().disableAll();
                qCInfo(log_ui_mainwindow) << "Keyboard shortcuts disabled";
            }
        });
        m_statusBarManager->setHideKeyboardInput(GlobalSetting::instance().getHideKeyboardInput());
        connect(videoPage, &VideoPage::videoSettingsChanged, this, &MainWindow::onVideoSettingsChanged);

        // Migrated from AdvancedSettingsDialog
        McpPage* mcpPage = settingDialog->getMcpPage();
        connect(mcpPage, &McpPage::mcpSettingsChanged, this, &MainWindow::onMcpSettingsApplied);

        VncPage* vncPage = settingDialog->getVncPage();
        connect(vncPage, &VncPage::vncSettingsChanged, this, &MainWindow::onVncSettingsApplied);

        WebRtcPage* webRtcPage = settingDialog->getWebRtcPage();
        connect(webRtcPage, &WebRtcPage::webRtcSettingsChanged, this, &MainWindow::onWebRtcSettingsApplied);

        RustDeskPage* rustDeskPage = settingDialog->getRustDeskPage();
        connect(rustDeskPage, &RustDeskPage::rustDeskSettingsChanged, this, &MainWindow::onRustDeskSettingsApplied);

        FirmwarePage* firmwarePage = settingDialog->getFirmwarePage();
        connect(firmwarePage, &FirmwarePage::firmwareUpdateCompleted,
                this, []() { QApplication::quit(); });

        // connect the finished signal to the set the dialog pointer to nullptr
        connect(settingDialog, &QDialog::finished, this, [this](){
            settingDialog->deleteLater();
            settingDialog = nullptr;
        });
        settingDialog->show();
    }else{
        settingDialog->raise();
        settingDialog->activateWindow();
    }
}

void MainWindow::toggleRecording() {
    
    // Make sure the camera system is ready and recording controller is initialized
    if (!m_recordingController) {
        qWarning() << "Recording controller is not initialized";
        QMessageBox::critical(this, tr("Recording Error"), 
            tr("Recording system is not initialized. Please restart the application."));
        return;
    }
    
    if (!m_cameraManager) {
        qWarning() << "Camera manager is not initialized";
        QMessageBox::critical(this, tr("Recording Error"), 
            tr("Camera system is not initialized. Please restart the application."));
        return;
    }
    
    if (!m_cameraManager->hasActiveCameraDevice()) {
        qWarning() << "No active camera device available for recording";
        
        // Check if any cameras are available but not active
        if (m_cameraManager->getAvailableCameraDevices().isEmpty()) {
            QMessageBox::information(this, tr("No Camera Available"), 
                tr("No camera devices detected. Please connect a camera and try again."));
        } else {
            QMessageBox::information(this, tr("Camera Not Active"), 
                tr("Camera is not active. Please start the camera preview before recording."));
        }
        return;
    }
    
    try {
        if (m_recordingController->isRecording()) {
            m_recordingController->stopRecording();
        } else {
            m_recordingController->startRecording();
        }
    } catch (const std::exception& e) {
        qCritical() << "Exception during recording operation:" << e.what();
        QMessageBox::critical(this, tr("Recording Error"), 
            tr("An unexpected error occurred: %1").arg(e.what()));
    } catch (...) {
        qCritical() << "Unknown exception during recording operation";
        QMessageBox::critical(this, tr("Recording Error"), 
            tr("An unexpected error occurred. Please try again or restart the application."));
    }
}

void MainWindow::toggleMute() {
    
    // Get the AudioManager singleton
    AudioManager& audioManager = AudioManager::getInstance();
    
    // Use the persisted mute state rather than getVolume() == 0.0,
    // because getVolume() returns 0.0 when no audio thread exists,
    // which would cause the icon to never switch to the muted state.
    bool currentlyMuted = GlobalSetting::instance().getAudioMuted();
    
    if (currentlyMuted) {
        // Unmute - restore to saved volume
        int savedVolume = GlobalSetting::instance().getAudioVolume();
        qreal audioVolume = static_cast<qreal>(savedVolume) / 100.0;
        audioManager.setVolume(audioVolume);
        GlobalSetting::instance().setAudioMuted(false);
        if (m_cornerWidgetManager) {
            m_cornerWidgetManager->updateMuteState(false);
            m_cornerWidgetManager->setVolume(savedVolume);
        }
        qCDebug(log_ui_mainwindow) << "Unmuted - restored volume to" << savedVolume << "%";
    } else {
        // Before muting, save the current volume from corner widget
        int currentVolume = m_cornerWidgetManager ? m_cornerWidgetManager->getVolume() : 80;
        GlobalSetting::instance().setAudioVolume(currentVolume);
        
        // Mute - set volume to 0
        audioManager.setVolume(0.0);
        GlobalSetting::instance().setAudioMuted(true);
        if (m_cornerWidgetManager) {
            m_cornerWidgetManager->updateMuteState(true);
            m_cornerWidgetManager->setVolume(0);
        }
        qCDebug(log_ui_mainwindow) << "Muted - saved current volume:" << currentVolume << "%";
    }
}

void MainWindow::showRecordingSettings() {
    
    // Stop any active recording before showing settings
    if (m_recordingController && m_recordingController->isRecording()) {
        QMessageBox::StandardButton response = QMessageBox::question(
            this, 
            tr("Active Recording"),
            tr("There is an active recording session. Do you want to stop it before changing settings?"),
            QMessageBox::Yes | QMessageBox::No,
            QMessageBox::Yes
        );
        
        if (response == QMessageBox::Yes) {
            m_recordingController->stopRecording();
        }
    }
    
    if (!recordingSettingsDialog) {
        recordingSettingsDialog = new RecordingSettingsDialog(this);
        
        // Get the current backend from camera manager and set it
        MultimediaBackendHandler* backendHandler = m_cameraManager->getBackendHandler();
        if (backendHandler) {
            // Set the backend handler for recording settings
            recordingSettingsDialog->setBackendHandler(backendHandler);
        } else {
            qWarning() << "No video backend available for recording";
        }
        
        // Connect the finished signal to clean up the dialog pointer
        connect(recordingSettingsDialog, &QDialog::finished, this, [this]() {
            if (recordingSettingsDialog) {
                recordingSettingsDialog->deleteLater();
                recordingSettingsDialog = nullptr;
            }
        });
        
        recordingSettingsDialog->showDialog();
    } else {
        recordingSettingsDialog->showDialog();
    }
}

void MainWindow::debugSerialPort() {
    if (!serialPortDebugDialog){
        serialPortDebugDialog = new SerialPortDebugDialog();
        // connect the finished signal to the set the dialog pointer to nullptr
        connect(serialPortDebugDialog, &QDialog::finished, this, [this]() {
            serialPortDebugDialog->deleteLater();
            serialPortDebugDialog = nullptr;
        });
        serialPortDebugDialog->show();
    }else{
        serialPortDebugDialog->raise();
        serialPortDebugDialog->activateWindow();
    }
}

void MainWindow::openKeyboardMapEditor() {
    
    KeyboardMapEditor* editor = new KeyboardMapEditor(this);
    
connect(editor, &QDialog::finished, this, [this, editor](int /*result*/) {
    // Refresh keyboard layouts in main window. Layouts can be imported or
    // saved without the dialog being accepted, so refresh in every case.
    initializeKeyboardLayouts();
    editor->deleteLater();
});

    editor->show();
}

void MainWindow::purchaseLink(){
    QDesktopServices::openUrl(QUrl("https://www.crowdsupply.com/techxartisan/openterface-mini-kvm"));
}

void MainWindow::feedbackLink(){
    QDesktopServices::openUrl(QUrl("https://forms.gle/KNQPTNfXCPUPybgG9"));
}

void MainWindow::officialLink(){
    QDesktopServices::openUrl(QUrl("https://openterface.com/"));
}

void MainWindow::updateLink()
{
    // Manual request should bypass throttle and 'never remind' setting
    m_versionInfoManager->checkForUpdates(true);
}

void MainWindow::aboutLink(){
    m_versionInfoManager->showAbout();
}

void MainWindow::versionInfo()
{
    m_versionInfoManager->showVersionInfo();
}

void MainWindow::onCtrlAltDelPressed()
{
    HostManager::getInstance().sendCtrlAltDel();
}

// void MainWindow::onCtrlVPressed()
// {
//     HostManager::getInstance().sendCtrlV();
// }

// void MainWindow::onCtrlQPressed()
// {
//     HostManager::getInstance().sendCtrlQ();
// }

// void MainWindow::onCtrlAltAPressed()
// {
//     // Switch to absolute mouse mode
//     GlobalVar::instance().setAbsoluteMouseMode(true);
//     videoPane->hideHostMouse();
//     this->popupMessage("Switched to Absolute Mouse Mode");
//     HostManager::getInstance().sendCtrlAltA();
// }

// void MainWindow::onCtrlAltRPressed()
// {
//     // Switch to relative mouse mode
//     GlobalVar::instance().setAbsoluteMouseMode(false);
//     videoPane->hideHostMouse();
//     this->popupMessage("Switched to Relative Mouse Mode");
//     QPoint globalPosition = videoPane->mapToGlobal(QPoint(0, 0));
//     QRect globalGeometry = QRect(globalPosition, videoPane->geometry().size());
//     // move the mouse to window center
//     QPoint center = globalGeometry.center();
//     QCursor::setPos(center);
//     HostManager::getInstance().sendCtrlAltR();
// }

// void MainWindow::onCtrlShiftSPressed()
// {
//     HostManager::getInstance().sendCtrlShiftS();
// }

void MainWindow::onRepeatingKeystrokeChanged(int interval)
{
    HostManager::getInstance().setRepeatingKeystroke(interval);
}

bool MainWindow::eventFilter(QObject *watched, QEvent *event)
{
    if (watched == qApp && event->type() == QEvent::ApplicationPaletteChange) {
        toolbarManager->updateStyles();
        m_statusBarManager->updateIconColor();
    }

    // --- AI Chat snap-to-dock ---
    // Watch the chat window's move events. When the user drags it close to the
    // main window's right edge, snap it into place. When the user drags it
    // away, unsnap it so it becomes free-floating again.
    if (watched == m_chatWindow
        && event->type() == QEvent::Move
        && !m_programmaticChatMove
        && m_chatWindow->isVisible())
    {
        static const int SNAP_THRESHOLD   = 25;  // px from ideal position to engage snap
        static const int UNSNAP_THRESHOLD = 30;  // px from snap position to release

        // Use frameGeometry() for the visual edges (including WM decorations)
        QRect mainFrame = frameGeometry();
        const int gap = 2;
        const QPoint idealPos(mainFrame.right() + gap, mainFrame.top());

        QPoint chatPos = m_chatWindow->pos();
        int dx = chatPos.x() - idealPos.x();
        int dy = chatPos.y() - idealPos.y();

        if (m_chatWindowSnapped) {
            // Currently snapped: if the user dragged far enough away, release.
            // Small movements are absorbed (we reposition back to the ideal
            // snap point) so the window stays "magnetically" attached.
            if (qAbs(dx) > UNSNAP_THRESHOLD || qAbs(dy) > UNSNAP_THRESHOLD) {
                qCDebug(log_ui_mainwindow) << "Chat window UNSNAPPED from main window"
                                           << "dx=" << dx << "dy=" << dy
                                           << "chatPos=" << chatPos << "idealPos=" << idealPos;
                m_chatWindowSnapped = false;
            } else {
                // Absorb the small drag — keep the chat pinned to the ideal
                // position so it appears frozen to the main window's edge.
                if (chatPos != idealPos) {
                    m_programmaticChatMove = true;
                    m_chatWindow->move(idealPos);
                    m_programmaticChatMove = false;
                }
            }
        } else {
            // Not snapped: check if the chat was dragged close enough to dock.
            bool verticalOverlap = chatPos.y() < mainFrame.bottom()
                                   && (chatPos.y() + m_chatWindow->height()) > mainFrame.top();
            if (qAbs(dx) < SNAP_THRESHOLD
                && qAbs(dy) < SNAP_THRESHOLD
                && verticalOverlap)
            {
                m_programmaticChatMove = true;
                m_chatWindow->move(idealPos);
                m_programmaticChatMove = false;
                m_chatWindowSnapped = true;
                qCDebug(log_ui_mainwindow) << "Chat window SNAPPED to main window"
                                           << "chatPos=" << chatPos << "-> idealPos=" << idealPos;
            }
        }
    }

    // Sync the menu action's checked state when the chat window is closed
    // directly (e.g. via the window's X button).
    if (watched == m_chatWindow && event->type() == QEvent::Close) {
        ui->actionAIChat->blockSignals(true);
        ui->actionAIChat->setChecked(false);
        ui->actionAIChat->blockSignals(false);
        // Also uncheck the magic wand button in the corner widget
        if (m_cornerWidgetManager && m_cornerWidgetManager->aiChatButton) {
            m_cornerWidgetManager->aiChatButton->blockSignals(true);
            m_cornerWidgetManager->aiChatButton->setChecked(false);
            m_cornerWidgetManager->aiChatButton->blockSignals(false);
        }
        GlobalSetting::instance().setChatWindowVisible(false);
    }

    return QMainWindow::eventFilter(watched, event);
}

void MainWindow::changeEvent(QEvent *event)
{
    QMainWindow::changeEvent(event);

    // Handle application and window focus loss events to release all keys
    if (event->type() == QEvent::ApplicationDeactivate ||
        event->type() == QEvent::WindowDeactivate ||
        event->type() == QEvent::FocusOut) {
        // When application or window loses focus, release all keys to prevent stuck keys
        qCInfo(log_ui_mainwindow) << "Application/window deactivated or focus out - releasing all keys";
        HostManager::getInstance().releaseAllKeys();
    }
    // Also handle window state changes (like minimization)
    else if (event->type() == QEvent::WindowStateChange) {
        QWindowStateChangeEvent *windowStateEvent = static_cast<QWindowStateChangeEvent*>(event);
        // Check if window is minimized
        if (windowStateEvent->oldState() & Qt::WindowMinimized) {
            // Window was minimized, now restored - no action needed
        } else if (this->windowState() & Qt::WindowMinimized) {
            // Window is now minimized - release keys
            qCInfo(log_ui_mainwindow) << "Window minimized - releasing all keys";
            HostManager::getInstance().releaseAllKeys();
        }
    }
}

void MainWindow::record()
{
    // Use the recording controller if available, otherwise fall back to CameraManager
    if (m_recordingController) {
        m_recordingController->startRecording();
    } else {
        m_cameraManager->startRecording();
    }
}

void MainWindow::pause()
{
    // Use the recording controller if available, otherwise fall back to CameraManager
    if (m_recordingController) {
        if (m_recordingController->isRecording()) {
            if (m_recordingController->isPaused()) {
                m_recordingController->resumeRecording();
            } else {
                m_recordingController->pauseRecording();
            }
        } else {
            m_recordingController->stopRecording();
        }
    } else {
        m_cameraManager->stopRecording();
    }
}

void MainWindow::setMuted(bool /*muted*/)
{
    // Your implementation here
}

void MainWindow::takeImageDefault(){
    takeImage("");
}

void MainWindow::takeImage(const QString& path)
{
    m_cameraManager->takeImage(path);
}

void MainWindow::takeAreaImage(const QString& path, const QRect& captureArea){
    qCDebug(log_ui_mainwindow) << "mainwindow capture area image";
    m_cameraManager->takeAreaImage(path, captureArea);
}

void MainWindow::displayCaptureError(int id, const QImageCapture::Error error,
                                 const QString &errorString)
{
    Q_UNUSED(id);
    Q_UNUSED(error);
    QMessageBox::warning(this, tr("Image Capture Error"), errorString);
    m_isCapturingImage = false;
}

void MainWindow::setExposureCompensation(int index)
{
    m_camera->setExposureCompensation(index * 0.5);
}

void MainWindow::displayCameraError()
{
    if (!m_camera) {
        qCWarning(log_ui_mainwindow) << "Camera pointer is null in displayCameraError";
        return;
    }

    qCWarning(log_ui_mainwindow) << "Camera error: " << m_camera->errorString();
    if (m_camera->error() != QCamera::NoError) {
        qCDebug(log_ui_mainwindow) << "Camera error detected, switching to help pane";

        // Safely switch to help pane
        QMetaObject::invokeMethod(this, [this]() {
            stackedLayout->setCurrentIndex(0);
        }, Qt::QueuedConnection);

        stop();
    }
}

void MainWindow::onFrameTimeout()
{
    qCWarning(log_ui_mainwindow) << "Frame timeout detected - no video frames received";

#ifdef Q_OS_WIN
    // Windows-specific: Check if camera devices are visible - if not, it's likely a permission issue
    int cameraCount = m_cameraManager->getAvailableCameraDevices().size();
    bool permissionIssue = (cameraCount == 0);

    QMessageBox::StandardButton reply;
    QString message;

    if (permissionIssue) {
        message = tr("No camera devices detected.\n\n"
                     "This is usually caused by Windows camera privacy settings blocking the app.\n\n"
                     "To fix: Go to Windows Settings → Privacy → Camera → "
                     "enable 'Allow desktop apps to access your camera'.\n\n"
                     "Would you like to open Camera privacy settings now?");
        reply = QMessageBox::question(this, tr("Camera Permission Required"), message,
                                      QMessageBox::Yes | QMessageBox::No);

        if (reply == QMessageBox::Yes) {
            // Open Windows camera privacy settings
            QDesktopServices::openUrl(QUrl("ms-settings:privacy-webcam"));
            qCInfo(log_ui_mainwindow) << "Opened Windows camera privacy settings";
        }
    } else {
        message = tr("No video frames have been received from the camera.\n\n"
                     "This may indicate the video backend cannot decode the signal.\n"
                     "Would you like to switch to FFmpeg backend (recommended for Windows)?");
        reply = QMessageBox::question(this, tr("No Video Signal"), message,
                                      QMessageBox::Yes | QMessageBox::No);

        if (reply == QMessageBox::Yes) {
            GlobalSetting::instance().setMediaBackend("ffmpeg");
            qCInfo(log_ui_mainwindow) << "User chose to switch to FFmpeg backend";

            QMessageBox::information(this, tr("Backend Changed"),
                tr("Video backend changed to FFmpeg.\nPlease restart the application for changes to take effect."));
        }
    }
#else
    // Linux/other: Simple frame timeout message
    QMessageBox::warning(this, tr("No Video Signal"),
        tr("No video frames have been received from the camera.\n\n"
           "Please check your camera connection and permissions."));
#endif
}

void MainWindow::stop(){
    // Note: Do NOT use wildcard disconnect() calls as they cause crashes during shutdown
    // when trying to disconnect from destroyed signals on partially-destroyed objects.
    // Qt will handle signal disconnections automatically when objects are destroyed.

    // Tear down any active remote client session before stopping the camera.
    RemoteClientManager::instance().disconnectSession();

    m_cameraManager->stopCamera();

    // Don't call closePort() here because SerialPortManager::stop() will handle it
    // Calling it here causes queued close operations that execute during processEvents
    // qDebug() << "Closing serial port...";
    // SerialPortManager::getInstance().closePort();

    // Stop ChatTaskScheduler timer to prevent "QObject::killTimer: Timers cannot be stopped from another thread"
    ChatTaskScheduler::instance().stop();

}

void MainWindow::displayViewfinder()
{
    //ui->stackedWidget->setCurrentIndex(0);
}

void MainWindow::displayCapturedImage()
{
    //ui->stackedWidget->setCurrentIndex(1);
}

void MainWindow::onArmBaudratePerformanceRecommendation(int currentBaudrate)
{
    // Delegate to MenuCoordinator
    if (m_menuCoordinator) {
        m_menuCoordinator->showArmBaudratePerformanceRecommendation(currentBaudrate);
    }
}

void MainWindow::onDriverInstallationRequired()
{
    QMessageBox msgBox(this);
    msgBox.setWindowTitle(tr("Install Driver"));
    msgBox.setText(tr("The CH9329 chip requires the CH340 driver, but it is not installed.\n\n"
        "Please install the driver at: https://www.wch.cn/downloads/CH341SER.EXE.html \n\n"
        "After the driver is installed, a system restart and device re-plugging is required for the changes to take effect.\n\n"
        "Please restart your computer after the driver installation."));
    msgBox.setStandardButtons(QMessageBox::Yes | QMessageBox::No);

    QPushButton *copyButton = msgBox.addButton(tr("Copy Link"), QMessageBox::ActionRole);

    msgBox.exec();

    if (msgBox.clickedButton() == copyButton) {
        QClipboard *clipboard = QApplication::clipboard();
        clipboard->setText("https://www.wch.cn/downloads/CH341SER.EXE.html");
    }
}

void MainWindow::imageSaved(int id, const QString &fileName)
{
    Q_UNUSED(id);
    ui->statusbar->showMessage(tr("Captured \"%1\"").arg(QDir::toNativeSeparators(fileName)));

    m_isCapturingImage = false;
    if (m_applicationExiting) {
        QApplication::quit();
    }
}

void MainWindow::closeEvent(QCloseEvent *event)
{
    // Prevent re-entrance
    if (m_closeEventHandled) {
        qCDebug(log_ui_mainwindow) << "MainWindow closeEvent - already handled, ignoring";
        event->accept();
        return;
    }
    
    if (m_isCapturingImage) {
        setEnabled(false);
        m_applicationExiting = true;
        event->ignore();
    } else {
        qCDebug(log_ui_mainwindow) << "MainWindow closeEvent - initiating shutdown";
        m_closeEventHandled = true;  // Mark as handled immediately
        event->accept();
        
        // Set shutdown flag first to signal all threads to stop
        g_applicationShuttingDown.storeRelease(1);
        
        // Call stop() to properly clean up camera, audio, and serial port
        qCDebug(log_ui_mainwindow) << "Calling stop() to clean up resources";
        stop();
        
        // Stop TCP Server if running
        qCDebug(log_ui_mainwindow) << "Stopping TCP Server";
        stopServer();
        
        // Stop threads in safe order
        qCDebug(log_ui_mainwindow) << "Stopping background threads";
        
        // Stop HID thread first before other cleanup
        if (m_initializer && m_initializer->getHidThread()) {
            qCDebug(log_ui_mainwindow) << "Stopping HID thread";
            if (m_initializer->getHidThread()->isRunning()) {
                m_initializer->getHidThread()->quit();
                if (!m_initializer->getHidThread()->wait(1000)) {
                    qCWarning(log_ui_mainwindow) << "HID thread did not finish cleanly, terminating";
                    m_initializer->getHidThread()->terminate();
                    m_initializer->getHidThread()->wait(500);
                }
            }
        }
        
        // Stop video HID
        try {
            VideoHid::getInstance().stop();
        } catch (...) {
            qCWarning(log_ui_mainwindow) << "Exception while stopping VideoHid";
        }

        // Stop serial port manager
        try {
            SerialPortManager::getInstance().stop();
        } catch (...) {
            qCWarning(log_ui_mainwindow) << "Exception while stopping SerialPortManager";
        }
        
        // Stop audio manager last
        try {
            AudioManager::getInstance().stop();
        } catch (...) {
            qCWarning(log_ui_mainwindow) << "Exception while stopping AudioManager";
        }
        
        qCDebug(log_ui_mainwindow) << "All threads stopped";
        
        // Close any remaining top-level windows (dialogs, etc.) without processing events
        const QWidgetList allWidgets = QApplication::topLevelWidgets();
        qCDebug(log_ui_mainwindow) << "Total top-level widgets remaining:" << allWidgets.size();
        for (QWidget* widget : allWidgets) {
            if (widget && widget != this && widget->isVisible()) {
                qCDebug(log_ui_mainwindow) << "Closing top-level widget:" << widget->metaObject()->className();
                widget->close();
            }
        }
        
        qCDebug(log_ui_mainwindow) << "Calling QApplication::quit() to exit application";
        
        // CRITICAL: Disconnect all event filters before quitting to prevent late GStreamer operations
        // Remove all event filters to prevent any late overlay setup operations
        const QWidgetList eventFilterWidgets = QApplication::allWidgets();
        for (QWidget* widget : eventFilterWidgets) {
            if (widget && widget != this) {
                widget->removeEventFilter(this);
            }
        }
        
        // Use QTimer with a minimal delay to ensure quit happens after closeEvent completes
        // This avoids issues with processEvents triggering queued operations
        QTimer::singleShot(0, qApp, []() {
            qCDebug(log_ui_mainwindow) << "QApplication::quit() executing now";
            QApplication::quit();
        });
        
        qCDebug(log_ui_mainwindow) << "CloseEvent handling complete, quit() scheduled";
    }
}

void MainWindow::updateCameras()
{
    qCDebug(log_ui_mainwindow) << "Update cameras...";
    const QList<QCameraDevice> availableCameras = QMediaDevices::videoInputs();
    qCDebug(log_ui_mainwindow) << "Available cameras size: " << availableCameras.size();

    // Note: Automatic camera switching has been disabled
    // This method now only refreshes the available camera list for manual selection
    
    // Check for disconnected cameras and update the list
    if (!m_lastCameraList.isEmpty()) {
        qCDebug(log_ui_mainwindow) << "Checking previously connected cameras...";
        for (const QCameraDevice &camera : m_lastCameraList) {
            qCDebug(log_ui_mainwindow) << "Checking camera: " << camera.description();
            if (!availableCameras.contains(camera)) {
                qCDebug(log_ui_mainwindow) << "Camera disconnected: " << camera.description();
                // Note: We no longer automatically stop camera operations
                // The user will need to manually select a different camera if needed
            }
        }
    }
    
    // Update the camera list for reference but don't automatically switch
    qCDebug(log_ui_mainwindow) << "Updating camera device list...";
    for (const QCameraDevice &camera : availableCameras) {
        if (!m_lastCameraList.contains(camera)) {
            qCDebug(log_ui_mainwindow) << "New camera detected:" << camera.description();
            // Note: Camera will not automatically switch - manual selection required
        }
    }
    
    // Update the stored camera list
    m_lastCameraList = availableCameras;
    
    // Refresh CameraManager's available devices list
    m_cameraManager->refreshAvailableCameraDevices();
    
    qCDebug(log_ui_mainwindow) << "Camera list updated. Manual camera selection required for switching.";
}

void MainWindow::onPortConnected(const QString& port, const int& baudrate) {
    if(baudrate > 0){
        m_statusBarManager->setConnectedPort(port, baudrate);
        if (m_menuCoordinator) {
            m_menuCoordinator->updateBaudrateMenu(baudrate);
        }
        
        // Auto-select device if there's only one connected and not already auto-selected
        DeviceManager& deviceManager = DeviceManager::getInstance();
        QList<DeviceInfo> devices = deviceManager.getCurrentDevices();
        if (GlobalSetting::instance().getOpenterfacePortChain().isEmpty() && devices.size() == 1 && !m_deviceAutoSelected) {
            const DeviceInfo& device = devices.first();
            qCDebug(log_ui_mainwindow) << "Only one device connected, auto-selecting and starting all components:" << device.getUniqueKey();
            m_deviceAutoSelected = true; // Prevent multiple auto-selections
            
            // Defer the device switching to allow device info to be populated
            // Camera device info may take a moment to be detected and populated
            QTimer::singleShot(500, this, [this, device]() {
                DeviceManager& deviceManager = DeviceManager::getInstance();
                
                // Retry camera switch if it fails (device info may not be ready yet)
                auto attemptCameraSwitch = [this, &device]() -> bool {
                    bool cameraSuccess = m_cameraManager->switchToCameraDeviceByPortChain(device.portChain);
                    if (!cameraSuccess) {
                        qCDebug(log_ui_mainwindow) << "Camera switch failed, will retry...";
                    }
                    return cameraSuccess;
                };
                
                // Switch to the device's HID and audio components first (serial already connected)
                bool hidSuccess = deviceManager.switchHIDDeviceByPortChain(device.portChain);
                bool audioSuccess = deviceManager.switchAudioDeviceByPortChain(device.portChain);
                
                // Try camera switch with retry mechanism
                bool cameraSuccess = attemptCameraSwitch();
                if (!cameraSuccess) {
                    // Retry after another 500ms if camera info wasn't ready
                    // Force device re-discovery to populate camera/audio info
                    QTimer::singleShot(500, this, [this, device, hidSuccess, audioSuccess]() {
                        qCDebug(log_ui_mainwindow) << "Triggering device re-discovery to populate camera info...";
                        DeviceManager::getInstance().forceRefresh();
                        
                        // Give device info time to populate after discovery
                        QTimer::singleShot(300, this, [this, device, hidSuccess, audioSuccess]() {
                            bool cameraSuccess = m_cameraManager->switchToCameraDeviceByPortChain(device.portChain);
                            
                            // If port chain matching still fails, reinitialize and start camera with any Openterface device
                            if (!cameraSuccess) {
                                qCWarning(log_ui_mainwindow) << "Port chain camera switch failed, attempting to reinitialize and start camera...";
                                // Reinitialize with startCapture=true to find device and start capture
                                cameraSuccess = m_cameraManager->initializeCameraWithVideoOutput(videoPane, true);
                                if (cameraSuccess) {
                                    qCDebug(log_ui_mainwindow) << "Camera reinitialized and started successfully (bypassing port chain)";
                                } else {
                                    qCWarning(log_ui_mainwindow) << "Failed to reinitialize camera";
                                }
                            }
                            
                            if (hidSuccess && audioSuccess && cameraSuccess) {
                                qCDebug(log_ui_mainwindow) << "Successfully auto-selected all device components (after retry)";
                            } else {
                                qCWarning(log_ui_mainwindow) << "Failed to auto-select some device components (after retry) - HID:" 
                                                            << hidSuccess << " Audio:" << audioSuccess << " Camera:" << cameraSuccess;
                            }
                        });
                    });
                } else {
                    if (hidSuccess && audioSuccess && cameraSuccess) {
                        qCDebug(log_ui_mainwindow) << "Successfully auto-selected and started device components (HID, audio, camera)";
                    } else {
                        qCWarning(log_ui_mainwindow) << "Failed to auto-select some device components - HID:" 
                                                    << hidSuccess << " Audio:" << audioSuccess << " Camera:" << cameraSuccess;
                    }
                }
            });
        }
        
        qCDebug(log_ui_mainwindow) << "Serial port connected:" << port << "at baudrate:" << baudrate;
    }else{
        m_statusBarManager->setConnectedPort(port, baudrate);
    }
}

void MainWindow::factoryReset(bool isStarted)
{
    m_statusBarManager->factoryReset(isStarted);
}

void MainWindow::serialPortReset(bool isStarted)
{
    m_statusBarManager->serialPortReset(isStarted);
}

void MainWindow::onSerialAutoRestart(int attemptNumber, int maxAttempts, double lossRate)
{
    m_statusBarManager->showSerialAutoRestart(attemptNumber, maxAttempts, lossRate);
}

void MainWindow::onStatusUpdate(const QString& status) {
    m_statusBarManager->setStatusUpdate(status);
}

void MainWindow::onLastKeyPressed(const QString& key) {
    m_statusBarManager->onLastKeyPressed(key);
}

void MainWindow::onLastMouseLocation(const QPoint& location, const QString& mouseEvent) {
    m_statusBarManager->onLastMouseLocation(location, mouseEvent);
}

void MainWindow::onSwitchableUsbToggle(const bool isToTarget) {
    if (isToTarget) {
        ui->actionTo_Host->setChecked(false);
        ui->actionTo_Target->setChecked(true);
        toggleSwitch->setChecked(true);
    } else {
        ui->actionTo_Host->setChecked(true);
        ui->actionTo_Target->setChecked(false);
        toggleSwitch->setChecked(false);
    }
    SerialPortManager::getInstance().restartSwitchableUSB();
}

void MainWindow::checkMousePosition()
{
    if (!videoPane) return;

    // Since VideoPane now handles its own scrolling via QGraphicsView,
    // we don't need to manually handle scroll area edge scrolling.
    // The VideoPane's built-in zoom and pan functionality will handle this.
    
    // This method can be simplified or removed entirely if no longer needed
    // for other mouse position tracking purposes.
}

void MainWindow::onVideoSettingsChanged() {
    if (m_cameraManager) {
        // Reinitialize camera with graphics video output to ensure proper connection
        // Do not start capture again since it's already running with new settings
        bool success = m_cameraManager->initializeCameraWithVideoOutput(videoPane, false);
        if (!success) {
            // Fallback to just setting video output
            m_cameraManager->setVideoOutput(videoPane->getVideoItem());
        }
    }
    
    // Also reinitialize audio when video settings change
    if (m_audioManager) {
        qCDebug(log_ui_mainwindow) << "Reinitializing audio due to video settings change...";
        m_audioManager->initializeAudio();
    }
    int inputWidth = GlobalVar::instance().getInputWidth();
    int inputHeight = GlobalVar::instance().getInputHeight();
    int captureWidth = GlobalVar::instance().getCaptureWidth();
    int captureHeight = GlobalVar::instance().getCaptureHeight();
    QScreen *screen = this->screen();
    QRect availableGeometry = screen->availableGeometry();
    systemScaleFactor = screen->devicePixelRatio();

    // Calculate aspect ratios
    double inputAspectRatio = static_cast<double>(inputWidth) / inputHeight;
    double captureAspectRatio = static_cast<double>(captureWidth) / captureHeight;

    // Resize the window based on aspect ratios
    int newWidth, newHeight;
    if (inputAspectRatio != captureAspectRatio) {
        // Adjust the window size to hide black bars
        newWidth = static_cast<int>(captureHeight * inputAspectRatio);
        newHeight = captureHeight;
    }else{
        newWidth = captureWidth;
        newHeight = captureHeight;
    }
    
    if (captureHeight > availableGeometry.height()){
        newHeight = availableGeometry.height();
        newWidth = static_cast<int>(newHeight * inputAspectRatio);
    }
    
    if(systemScaleFactor!= 1){
        newWidth = static_cast<int>(newWidth / systemScaleFactor);
        newHeight = static_cast<int>(newHeight / systemScaleFactor); 
    }else{
        newWidth = static_cast<int>(newWidth / 1.2);
        newHeight = static_cast<int>(newHeight / 1.2);
    }

    // Never request a window larger than the usable screen area. Without this
    // clamp Qt keeps the (possibly larger) minimum size hint and the window can
    // extend past the screen edge, pushing the centered video and its left
    // letterbox bar into the visible area.
    const int maxWidth = qMax(1, availableGeometry.width());
    const int maxHeight = qMax(1, availableGeometry.height());
    newWidth = qBound(1, newWidth, maxWidth);
    newHeight = qBound(1, newHeight, maxHeight);
    resize(newWidth, newHeight);

    // Center within the usable screen area, but keep the visible part on screen
    // if the minimum size still exceeds the requested size.
    const int actualWidth = qMin(this->width(), maxWidth);
    const int actualHeight = qMin(this->height(), maxHeight);
    int x = availableGeometry.x() + qMax(0, (availableGeometry.width() - actualWidth) / 2);
    int y = availableGeometry.y() + qMax(0, (availableGeometry.height() - actualHeight) / 2);
    move(x, y);
    double screenRatio =  GlobalSetting::instance().getScreenRatio();
    if (captureAspectRatio != screenRatio) configScreenScale();
}

void MainWindow::onResolutionsUpdated(int input_width, int input_height, float input_fps, int capture_width, int capture_height, int capture_fps, float pixelClk)
{
    m_statusBarManager->setInputResolution(input_width, input_height, input_fps, pixelClk);
    m_statusBarManager->setCaptureResolution(capture_width, capture_height, capture_fps);

    video_height = GlobalVar::instance().getCaptureHeight();
    video_width = GlobalVar::instance().getCaptureWidth();
}

void MainWindow::onInputResolutionChanged()
{
    qCDebug(log_ui_mainwindow) << "Input resolution changed.";
    if (m_windowLayoutCoordinator) {
        m_windowLayoutCoordinator->doResize();
    }

    // Calculate the maximum available content height with safety checks
    int contentHeight = this->height() - ui->statusbar->height() - ui->menubar->height();

    // Set the videoPane to use the full available width and height
    // videoPane->setMinimumSize(videoPane->width(), contentHeight);
    videoPane->resize(videoPane->width(), contentHeight);
    
}

void MainWindow::zoomIn()
{
    if (videoPane) {
        videoPane->zoomIn();
    }
}

void MainWindow::zoomOut()
{
    if (videoPane) {
        videoPane->zoomOut();
    }
}

void MainWindow::resetZoom()
{
    if (videoPane) {
        videoPane->resetZoom();
    }
}

void MainWindow::fitToWindow()
{
    if (videoPane) {
        videoPane->fitToWindow();
    }
}

void MainWindow::actualSize()
{
    if (videoPane) {
        videoPane->actualSize();
    }
}

void MainWindow::ensureFloatingWindowCreated()
{
    if (m_floatingWindow) return;

    m_floatingWindow = new FloatingWindow(this);

    connect(m_floatingWindow, &FloatingWindow::zoomInRequested, this, [this]() {
        if (m_windowLayoutCoordinator) m_windowLayoutCoordinator->zoomIn();
    });
    connect(m_floatingWindow, &FloatingWindow::zoomOutRequested, this, [this]() {
        if (m_windowLayoutCoordinator) m_windowLayoutCoordinator->zoomOut();
    });
    connect(m_floatingWindow, &FloatingWindow::fullscreenRequested, this, [this]() {
        if (m_windowLayoutCoordinator) m_windowLayoutCoordinator->fullScreen();
    });
    connect(m_floatingWindow, &FloatingWindow::fitToWindowRequested, this, [this]() {
        if (videoPane) videoPane->fitToWindow();
    });

    const int moveStep = 10;
    connect(m_floatingWindow, &FloatingWindow::moveUpRequested, this, [this, moveStep]() {
        if (videoPane && videoPane->verticalScrollBar())
            videoPane->verticalScrollBar()->setValue(videoPane->verticalScrollBar()->value() - moveStep);
    });
    connect(m_floatingWindow, &FloatingWindow::moveDownRequested, this, [this, moveStep]() {
        if (videoPane && videoPane->verticalScrollBar())
            videoPane->verticalScrollBar()->setValue(videoPane->verticalScrollBar()->value() + moveStep);
    });
    connect(m_floatingWindow, &FloatingWindow::moveLeftRequested, this, [this, moveStep]() {
        if (videoPane && videoPane->horizontalScrollBar())
            videoPane->horizontalScrollBar()->setValue(videoPane->horizontalScrollBar()->value() - moveStep);
    });
    connect(m_floatingWindow, &FloatingWindow::moveRightRequested, this, [this, moveStep]() {
        if (videoPane && videoPane->horizontalScrollBar())
            videoPane->horizontalScrollBar()->setValue(videoPane->horizontalScrollBar()->value() + moveStep);
    });

    // Apply opacity setting
    double opacity = GlobalSetting::instance().getFloatingWindowOpacity();
    m_floatingWindow->setWindowOpacityValue(opacity);

    // Position at top-right of screen
    connect(m_floatingWindow, &FloatingWindow::dragEnded,
            this, [this]() { if (m_floatingWindow) m_floatingWindow->clampToScreen(); });

    // Reposition floating window when exiting fullscreen
    connect(m_windowLayoutCoordinator, &WindowLayoutCoordinator::fullscreenChanged,
            this, [this](bool entered) {
        if (!entered && m_floatingWindow && m_floatingWindow->isVisible() && videoPane) {
            m_floatingWindow->positionAtVideoPaneTopRight(videoPane);
            m_floatingWindow->clampToScreen();
        }
    });

    // Clamp to screen on move
    connect(m_floatingWindow, &FloatingWindow::moveUpRequested, this, [this]() {
        if (m_floatingWindow) m_floatingWindow->clampToScreen();
    });
    connect(m_floatingWindow, &FloatingWindow::moveDownRequested, this, [this]() {
        if (m_floatingWindow) m_floatingWindow->clampToScreen();
    });
    connect(m_floatingWindow, &FloatingWindow::moveLeftRequested, this, [this]() {
        if (m_floatingWindow) m_floatingWindow->clampToScreen();
    });
    connect(m_floatingWindow, &FloatingWindow::moveRightRequested, this, [this]() {
        if (m_floatingWindow) m_floatingWindow->clampToScreen();
    });
}

void MainWindow::showFloatingWindow()
{
    ensureFloatingWindowCreated();
    if (videoPane) {
        m_floatingWindow->positionAtVideoPaneTopRight(videoPane);
        m_floatingWindow->clampToScreen();
    } else {
        m_floatingWindow->moveToTopRight();
    }
    m_floatingWindow->show();
}

void MainWindow::hideFloatingWindow()
{
    if (m_floatingWindow) m_floatingWindow->hide();
}

void MainWindow::showScriptTool()
{
    
    // Connect the syntaxTreeReady signal to the handleSyntaxTree slot
    connect(scriptTool, &ScriptTool::syntaxTreeReady, this, &MainWindow::handleSyntaxTree);
    
    scriptTool->show();  // Change exec() to show() for non-modal dialog
}

// run the sematic analyzer
void MainWindow::handleSyntaxTree(std::shared_ptr<ASTNode> syntaxTree) {
    if (!syntaxTree) {
        qCDebug(log_ui_mainwindow) << "handleSyntaxTree: empty tree";
        emit emitScriptStatus(false);
        return;
    }

    if (!scriptRunner) {
        qCDebug(log_ui_mainwindow) << "No ScriptRunner available";
        emit emitScriptStatus(false);
        return;
    }

    QObject* origin = sender();
    scriptRunner->runTree(std::move(syntaxTree), origin);
}

MainWindow::~MainWindow()
{
    
    // Set global shutdown flag to prevent Qt Multimedia operations
    g_applicationShuttingDown.storeRelease(1);
    
    // 0. CRITICAL: Stop any running animations before cleanup
    QList<QPropertyAnimation*> animations = this->findChildren<QPropertyAnimation*>();
    for (QPropertyAnimation* animation : animations) {
        animation->stop();
        animation->deleteLater();
    }
    
    QList<QParallelAnimationGroup*> animationGroups = this->findChildren<QParallelAnimationGroup*>();
    for (QParallelAnimationGroup* group : animationGroups) {
        group->stop();
        group->deleteLater();
    }
    
    // No need to process events - deleteLater will handle cleanup asynchronously
    
    // 1. Stop all operations first
    stop();
    
    // 1.5. CRITICAL: Stop audio first before anything else to prevent segfault
    if (m_audioManager) {
        m_audioManager->disconnect();
        m_audioManager = nullptr;
        qCDebug(log_ui_mainwindow) << "m_audioManager disconnected and cleared successfully";
    }
    
    // Also ensure singleton audio manager is stopped (but only if not already stopped)
    static bool audioManagerStopped = false;
    if (!audioManagerStopped) {
        AudioManager::getInstance().stop();
        audioManagerStopped = true;
        qCDebug(log_ui_mainwindow) << "AudioManager singleton stopped";
    }
    
    // No need to process events or sleep - let cleanup happen naturally
    // Audio manager uses proper threading internally
    
    // 2. Stop camera operations - do NOT call disconnect() as it causes crashes
    if (m_cameraManager) {
        // Note: threads should already be stopped in closeEvent, so just clean up here
        m_cameraManager->stopCamera();
        delete m_cameraManager;
        m_cameraManager = nullptr;
    }
    
    // 3. Clean up managers in dependency order - use direct delete in destructor
    if (m_versionInfoManager) {
        delete m_versionInfoManager;
        m_versionInfoManager = nullptr;
        qCDebug(log_ui_mainwindow) << "m_versionInfoManager destroyed successfully";
    }
    
    if (m_screenSaverManager) {
        delete m_screenSaverManager;
        m_screenSaverManager = nullptr;
        qCDebug(log_ui_mainwindow) << "m_screenSaverManager destroyed successfully";
    }
    
    if (m_cornerWidgetManager) {
        delete m_cornerWidgetManager;
        m_cornerWidgetManager = nullptr;
        qCDebug(log_ui_mainwindow) << "m_cornerWidgetManager destroyed successfully";
    }

    if (m_windowControlManager) {
        m_windowControlManager->setAutoHideEnabled(false); // Disable before cleanup
        delete m_windowControlManager;
        m_windowControlManager = nullptr;
        qCDebug(log_ui_mainwindow) << "m_windowControlManager destroyed successfully";
    }

    if (m_screenScaleDialog) {
        delete m_screenScaleDialog;
        m_screenScaleDialog = nullptr;
        qCDebug(log_ui_mainwindow) << "m_screenScaleDialog destroyed successfully";
    }

    // 4. Clean up video pane and related objects - Use direct delete to ensure immediate cleanup
    if (videoPane) {
        // Remove videoPane from any layouts first
        if (stackedLayout) {
            stackedLayout->removeWidget(videoPane);
        }
        delete videoPane; // Direct delete instead of deleteLater
        videoPane = nullptr;
        qCDebug(log_ui_mainwindow) << "videoPane destroyed successfully";
    }
    
    if (stackedLayout) {
        delete stackedLayout;
        stackedLayout = nullptr;
    }
    
    // 5. Clean up other components - use direct delete in destructor
    if (mouseEdgeTimer) {
        mouseEdgeTimer->stop();
        delete mouseEdgeTimer;
        mouseEdgeTimer = nullptr;
        qCDebug(log_ui_mainwindow) << "mouseEdgeTimer destroyed successfully";
    }
    
    if (toolbarManager) {
        delete toolbarManager;
        toolbarManager = nullptr;
        qCDebug(log_ui_mainwindow) << "toolbarManager destroyed successfully";
    }
    
    if (toggleSwitch) {
        delete toggleSwitch;
        toggleSwitch = nullptr;
        qCDebug(log_ui_mainwindow) << "toggleSwitch destroyed successfully";
    }

    // Clean up TCP Server and Image Capturer
    if (tcpServer) {
        tcpServer->close();
        tcpServer->deleteLater();
        tcpServer = nullptr;
        qCDebug(log_ui_mainwindow) << "tcpServer destroyed successfully";
    }
    
    if (m_audioManager) {
        // AudioManager is now a singleton, and we already disconnected it above
        // Just clear the reference here
        m_audioManager = nullptr;
        qCDebug(log_ui_mainwindow) << "m_audioManager reference cleared successfully (already disconnected)";
    }else{
        qCDebug(log_ui_mainwindow) << "m_audioManager was already null in destructor";
    }
    
    // 6. Clean up static instances
    // Note: Threads should already be stopped in closeEvent, so don't call wait() here
    // to avoid hangs. Just clean up the initializer reference.
    if (m_initializer) {
        delete m_initializer;
        m_initializer = nullptr;
        qCDebug(log_ui_mainwindow) << "m_initializer cleaned up successfully";
    }
    
    // These singletons should already be stopped in closeEvent
    // Don't call them again here to avoid hangs
    
    // 7. Delete UI last
    if (ui) {
        delete ui;
        ui = nullptr;
    }

    qCDebug(log_ui_mainwindow) << "MainWindow destroyed successfully";
}

void MainWindow::onToolbarVisibilityChanged(bool visible) {
    qCDebug(log_ui_mainwindow) << "Toolbar visibility changed:" << visible;
    Q_UNUSED(visible);
    // Prevent repaints during animation
    setUpdatesEnabled(false);
    
    // Block signals during update to prevent recursive calls
    blockSignals(true);
    
    // Update icon
    bool isVisible = toolbarManager->getToolbar()->isVisible();
    QString iconPath = isVisible ? ":/images/keyboard-down.svg" : ":/images/keyboard-up.svg";
    // ui->virtualKeyboardButton->setIcon(QIcon(iconPath));  // Create QIcon from the path

    // Safety mechanism: Ensure updates are re-enabled after a timeout to prevent permanent blocking
    QTimer::singleShot(500, this, [this]() {
        if (!this->updatesEnabled()) {
            qCWarning(log_ui_mainwindow) << "Force re-enabling updates after timeout - animation may have failed";
            this->setUpdatesEnabled(true);
            this->blockSignals(false);
            this->update();
            if (videoPane) {
                videoPane->update();
                videoPane->updateGeometry();
            }
        }
    });

    // Use QTimer to delay the video pane repositioning
    // Safety check: Don't schedule animation if window is being destroyed
    if (m_windowLayoutCoordinator && videoPane && this->isVisible() && !this->testAttribute(Qt::WA_DeleteOnClose)) {
        QTimer::singleShot(0, [this]() {
            if (m_windowLayoutCoordinator) {
                m_windowLayoutCoordinator->animateVideoPane();
            }
        });
    } else {
        // If coordinators not ready, immediately re-enable updates
        setUpdatesEnabled(true);
        blockSignals(false);
    }
    
}

void MainWindow::changeKeyboardLayout(const QString& layout) {
    // Pass the layout name directly to HostManager
    GlobalSetting::instance().setKeyboardLayout(layout);
    qCDebug(log_ui_mainwindow) << "Set layout" << layout;
    HostManager::getInstance().setKeyboardLayout(layout);
}

void MainWindow::onKeyboardLayoutCombobox_Changed(const QString &layout) {
    changeKeyboardLayout(layout);
}

void MainWindow::initializeKeyboardLayouts() {
    QStringList layouts = KeyboardLayoutManager::getInstance().getAvailableLayouts();
    qCDebug(log_ui_mainwindow) << "Available layouts:" << layouts;
    
    QString defaultLayout;
    GlobalSetting::instance().getKeyboardLayout(defaultLayout);
    qCDebug(log_ui_mainwindow) << "Read layout" << defaultLayout;

    m_cornerWidgetManager->initializeKeyboardLayouts(layouts, defaultLayout);
    double aspectRatio = GlobalSetting::instance().getScreenRatio();
    bool isPortraitMode = (aspectRatio < 1.0);
    m_cornerWidgetManager->updatePosition(width(), height(), menuBar()->height(), m_windowLayoutCoordinator->isFullScreenMode(), isPortraitMode);
    // Apply the initial layout without persisting it: an auto-detected host layout
    // must be re-evaluated on the next start, and a user's explicit pick is already
    // stored by changeKeyboardLayout()/GlobalSetting::setKeyboardLayout().
    const QString initialLayout = layouts.contains(defaultLayout)
        ? defaultLayout
        : (layouts.isEmpty() ? QString() : layouts.first());
    if (!initialLayout.isEmpty()) {
        qCDebug(log_ui_mainwindow) << "Set initial layout" << initialLayout;
        HostManager::getInstance().setKeyboardLayout(initialLayout);
    }
}

void MainWindow::showEnvironmentSetupDialog() {
    qCDebug(log_ui_mainwindow) << "Show EnvironmentSetupDialog";
    EnvironmentSetupDialog dialog(this);
    dialog.exec();
}

void MainWindow::showFirmwareManagerDialog() {
    if (!firmwareManagerDialog){
        firmwareManagerDialog = new FirmwareManagerDialog(this);
        // connect the finished signal to the set the dialog pointer to nullptr
        connect(firmwareManagerDialog, &QDialog::finished, this, [this](){
            firmwareManagerDialog->deleteLater();
            firmwareManagerDialog = nullptr;
        });
        firmwareManagerDialog->show();
    }else{
        firmwareManagerDialog->raise();
        firmwareManagerDialog->activateWindow();
    }

}

void MainWindow::showWCHFlashDialog() {
    if (!wchFlashDialog) {
        wchFlashDialog = new WCHFlashDialog(this);
        connect(wchFlashDialog, &QDialog::finished, this, [this]() {
            wchFlashDialog->deleteLater();
            wchFlashDialog = nullptr;
        });
        wchFlashDialog->show();
    } else {
        wchFlashDialog->raise();
        wchFlashDialog->activateWindow();
    }
}

void MainWindow::updateFirmware() {
    // Check if it's latest firmware
    FirmwareResult firmwareStatus = VideoHid::getInstance().isLatestFirmware();
    std::string currentFirmwareVersion = VideoHid::getInstance().getCurrentFirmwareVersion();
    std::string latestFirmwareVersion = VideoHid::getInstance().getLatestFirmwareVersion();
    FirmwareUpdateConfirmDialog confirmDialog(this);
    switch (firmwareStatus){
        case FirmwareResult::Latest:
            QMessageBox::information(this, tr("Firmware Update"),
            tr("The firmware is up to date.\nCurrent version: ") +
            QString::fromStdString(currentFirmwareVersion));
            break;
        case FirmwareResult::Upgradable:            qDebug() << "Firmware is upgradable.";
            {
            bool proceed = confirmDialog.showConfirmDialog(currentFirmwareVersion, latestFirmwareVersion);
            if (proceed) {

                // Declare success variable before try-catch block
                bool success = false;

                try {
                    // Stop services in proper order with robust error handling
                    try {
                        stop();
                    } catch (...) {
                        qWarning() << "Exception while stopping main window operations - continuing anyway";
                    }

                    try {
                        VideoHid::getInstance().stopPollingOnly();
                    } catch (...) {
                        qWarning() << "Exception while stopping video HID polling - continuing anyway";
                    }

                    // Wait a bit for video HID to fully stop
                    QThread::msleep(300);
                    QCoreApplication::processEvents();

                    try {
                        // Close the serial port directly rather than using full stop() to avoid timer issues
                        SerialPortManager::getInstance().closePort();
                        QThread::msleep(200); // Small delay for port closure
                        QCoreApplication::processEvents();

                    } catch (...) {
                        qWarning() << "Exception while stopping SerialPortManager - continuing anyway";
                    }

                    // Final cleanup - process any remaining events
                    QCoreApplication::processEvents();
                    QThread::msleep(200);

                    // Hide main window while update dialog runs to keep app alive and allow dialog to control shutdown
                    this->hide();

                    // Create and show firmware update dialog (capture result to restore main window on failure)
                    FirmwareUpdateDialog *updateDialog = new FirmwareUpdateDialog(this);
                    success = updateDialog->startUpdate();
                    updateDialog->deleteLater();
                } catch (const std::exception& e) {
                    qCritical() << "Exception during firmware update process:" << e.what();
                    this->show(); // Restore window if there was an error
                    success = false; // Ensure success is false on exception
                } catch (...) {
                    qCritical() << "Unknown exception during firmware update process";
                    this->show(); // Restore window if there was an error
                    success = false; // Ensure success is false on exception
                }

                // If update failed, restore main window so user can retry
                if (!success) {
                    this->show();
                }else{
                    this->close(); // Close main window on successful update
                }
            }
            } // end proceed scope
            break;
        case FirmwareResult::Timeout:
            QMessageBox::information(this, tr("Firmware fetch timeout"),
            tr("Firmware retrieval timed out. Please check your network connection and try again.\nCurrent version: ") +
            QString::fromStdString(currentFirmwareVersion));
            break;
        case FirmwareResult::CheckSuccess:
        case FirmwareResult::CheckFailed:
        case FirmwareResult::Checking:
            // These states are handled by the caller before reaching this switch
            break;
    }
}

void MainWindow::openDeviceSelector() {
    if (!deviceSelectorDialog) {
        deviceSelectorDialog = new DeviceSelectorDialog(m_cameraManager, &VideoHid::getInstance(), this);
        
        // Connect the finished signal to clean up
        connect(deviceSelectorDialog, &QDialog::finished, this, [this]() {
            deviceSelectorDialog->deleteLater();
            deviceSelectorDialog = nullptr;
        });
        
        deviceSelectorDialog->show();
    } else {
        deviceSelectorDialog->raise();
        deviceSelectorDialog->activateWindow();
    }
}

void MainWindow::showHardwareDiagnostics() {
    qCDebug(log_ui_mainwindow) << "Opening hardware diagnostics dialog";
    
    DeviceDiagnosticsDialog* diagnosticsDialog = new DeviceDiagnosticsDialog(this);
    
    // Connect signals for backend test implementation
    connect(diagnosticsDialog, &DeviceDiagnosticsDialog::testStarted, 
            [this](int testIndex) {
        qCDebug(log_ui_mainwindow) << "Hardware test started, index:" << testIndex;
        
        // TODO: Implement actual test logic based on testIndex
        // For now, we'll simulate tests with existing functionality
        switch (testIndex) {
            case 0: // Overall Connection
                // Test overall device connection
                break;
            case 1: // Target Plug & Play
                // Test target device plug & play
                break;
            case 2: // Host Plug & Play  
                // Test host device plug & play
                break;
            case 3: // Factory Reset
                // Trigger factory reset test (similar to existing factory reset)
                break;
            case 4: // Serial Connection
                // Test serial communication
                if (m_deviceCoordinator) {
                    // Use existing device coordination for serial testing
                }
                break;
            case 5: // High Baudrate
                // Test high baudrate communication
                break;
            case 6: // Stress Test
                // Perform hardware stress test
                break;
        }
    });
    
    connect(diagnosticsDialog, &DeviceDiagnosticsDialog::testCompleted,
            [this](int testIndex, bool success) {
        qCDebug(log_ui_mainwindow) << "Hardware test completed - Index:" << testIndex 
                                  << "Success:" << success;
    });
    
    connect(diagnosticsDialog, &DeviceDiagnosticsDialog::diagnosticsCompleted,
            [this]() {
        qCDebug(log_ui_mainwindow) << "All hardware diagnostics completed";
        // Optional: Show completion notification
        this->popupMessage("Hardware diagnostics completed!");
    });
    
    diagnosticsDialog->show();
}

void MainWindow::showHotplugTest() {
    qCDebug(log_ui_mainwindow) << "Opening hotplug test wizard dialog";
    auto* dialog = new HotplugTestDialog(this);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->show();
}

// void MainWindow::activateFileMenu()
// {
//     if (ui->menuFile) {
//         QList<QAction*> actions = ui->menubar->actions();
//         for (QAction* action : actions) {
//             if (action->menu() == ui->menuFile) {
//                 QRect actionRect = ui->menubar->actionGeometry(action);
//                 QPoint globalPos = ui->menubar->mapToGlobal(actionRect.bottomLeft());
//                 ui->menuFile->popup(globalPos);
//                 break;
//             }
//         }
//     }
// }

void MainWindow::syncShortcutsState()
{
    // User preference: allow app shortcuts (Ctrl+P for Preferences, etc.) to work
    // even when VideoPane has focus. The user controls key forwarding via SystemBlocker:
    // - SystemBlocker ON (swallow): all keys go to target, app shortcuts don't fire
    // - SystemBlocker OFF (pass-through): app shortcuts work normally
    //
    // This function is now a no-op — shortcuts are never disabled based on focus.
    // Kept for API compatibility and potential future use.
    qCDebug(log_ui_mainwindow) << "syncShortcutsState called (no-op: shortcuts always enabled)";
}

void MainWindow::registerUIActions()
{
    ShortcutManager &mgr = ShortcutManager::instance();

    // Register all actions defined in mainwindow.ui
    // For each action, we create a QShortcut with 'this' (MainWindow) as parent
    if (ui->actionExit) mgr.registerAction(ui->actionExit, this);
    if (ui->actionPreferences) mgr.registerAction(ui->actionPreferences, this);
#ifdef OPENTERFACE_NO_UPDATE_CHECK
    // Built without the update check: take its entry out of the Help menu
    if (ui->actionUpdate) {
        ui->menuHelp->removeAction(ui->actionUpdate);
        ui->actionUpdate->setEnabled(false);
    }
#else
    if (ui->actionUpdate) mgr.registerAction(ui->actionUpdate, this);
#endif
    if (ui->actionEnvironment) mgr.registerAction(ui->actionEnvironment, this);
    if (ui->actionAbout) mgr.registerAction(ui->actionAbout, this);
    if (ui->actionPaste) mgr.registerAction(ui->actionPaste, this);
    if (ui->actionScriptTool) mgr.registerAction(ui->actionScriptTool, this);
    if (ui->actionRecordingSettings) mgr.registerAction(ui->actionRecordingSettings, this);
    if (ui->actionHardwareDiagnostics) mgr.registerAction(ui->actionHardwareDiagnostics, this);
    if (ui->actionHotplugTest) mgr.registerAction(ui->actionHotplugTest, this);
    if (ui->actionTCPServer) mgr.registerAction(ui->actionTCPServer, this);
    if (ui->actionEnvironmentSetup) mgr.registerAction(ui->actionEnvironmentSetup, this);
    if (ui->actionDeviceSelector) mgr.registerAction(ui->actionDeviceSelector, this);

    // Mouse mode actions
    if (ui->actionTo_Host) mgr.registerAction(ui->actionTo_Host, this);           // Ctrl+Shift+H
    if (ui->actionTo_Target) mgr.registerAction(ui->actionTo_Target, this);       // Ctrl+Shift+T
    if (ui->actionAbsolute) mgr.registerAction(ui->actionAbsolute, this);         // Ctrl+Alt+A
    if (ui->actionRelative) mgr.registerAction(ui->actionRelative, this);         // Ctrl+T
    if (ui->actionMouseAutoHide) mgr.registerAction(ui->actionMouseAutoHide, this);     // Ctrl+Alt+H
    if (ui->actionMouseAlwaysShow) mgr.registerAction(ui->actionMouseAlwaysShow, this); // Ctrl+Alt+S

    qCDebug(log_ui_mainwindow) << "Registered" << mgr.shortcutCount() << "shortcuts with ShortcutManager";
}

void MainWindow::adjustPositionToScreen()
{
    // Determine the screen that the window is currently on (or the primary screen if not visible)
    QPoint windowCenter = geometry().center();
    QScreen *screen = QGuiApplication::screenAt(windowCenter);
    if (!screen)
        screen = QGuiApplication::primaryScreen();

    QRect screenRect = screen->availableGeometry();
    QRect windowRect = geometry();

    // Clamp the window position to be entirely within the screen
    // Fix: Handle case where window is larger than screen or screen has non-zero offset
    int newX, newY;

    // For X coordinate
    int maxX = screenRect.right() - windowRect.width();
    if (screenRect.left() > maxX) {
        // Window is wider than screen, just position at screen left edge
        newX = screenRect.left();
    } else {
        newX = qBound(screenRect.left(), windowRect.x(), maxX);
    }

    // For Y coordinate
    int maxY = screenRect.bottom() - windowRect.height();
    if (screenRect.top() > maxY) {
        // Window is taller than screen, just position at screen top edge
        newY = screenRect.top();
    } else {
        newY = qBound(screenRect.top(), windowRect.y(), maxY);
    }

    move(newX, newY);
}

