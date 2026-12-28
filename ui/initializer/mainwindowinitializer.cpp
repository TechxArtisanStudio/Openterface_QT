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

#include "mainwindowinitializer.h"
#include "../advance/edid/edididentitycache.h"
#include "../mainwindow.h"
#include "mainwindow_ui_access.h"
#include "../../global.h"
#include "../globalsetting.h"
#include "../statusbar/statusbarmanager.h"
#include "../../host/HostManager.h"
#include "../../host/cameramanager.h"
#include "../recording/recordingcontroller.h"
#include "../../serial/SerialPortManager.h"
#include "../../device/DeviceManager.h"
#include "../../device/HotplugMonitor.h"
#include "../../device/DeviceLifecycleManager.h"
#include "../help/helppane.h"
#include "../videopane.h"
#include "../../video/videohid.h"
#include <QThread>
#include "ui/TaskManager.h"
#include "../coordinator/windowlayoutcoordinator.h"
#include "../toolbar/toolbarmanager.h"
#include "../windowcontrolmanager.h"
#include "../cornerwidget/cornerwidgetmanager.h"
#include "../coordinator/devicecoordinator.h"
#include "../coordinator/menucoordinator.h"
#include "../../ui/advance/scripttool.h"
#include "../../target/MouseManager.h"
#include "../../scripts/KeyboardMouse.h"
#include "../../scripts/scriptRunner.h"
#include "../../scripts/scriptExecutor.h"
#include "../../host/audiomanager.h"
#include "../../server/tcpServer.h"
#include "../../SysKeyBlocker/SystemKeyBlocker.h"
#include "../customkey/customkeymanager.h"
#include "../ShortcutManager.h"
#include "../virtualkeyboard/VirtualKeyboardDialog.h"

#include <QTimer>
#include <QStackedLayout>
#include <QShortcut>
#include "log/opflogging.h"

// Define the logging category
OPF_LOGGING_CATEGORY(log_ui_mainwindowinitializer, "opf.ui.mainwindowinitializer")

MainWindowInitializer::MainWindowInitializer(MainWindow *mainWindow, QObject *parent)
    : QObject(parent)
    , m_mainWindow(mainWindow)
    , m_ui(mainWindow->ui)
    , m_stackedLayout(mainWindow->stackedLayout)
    , m_videoPane(mainWindow->videoPane)
    , m_cameraManager(mainWindow->m_cameraManager)
    , m_statusBarManager(nullptr)  // Will be created during initialization
    , m_cornerWidgetManager(mainWindow->m_cornerWidgetManager)
    , m_virtualKeyboardDialog(nullptr)
    , m_windowLayoutCoordinator(mainWindow->m_windowLayoutCoordinator)
    , m_toolbarManager(mainWindow->toolbarManager)
    , m_windowControlManager(nullptr)  // Will be created during initialization
    , m_deviceCoordinator(nullptr)  // Will be created during initialization
    , m_menuCoordinator(nullptr)  // Will be created during initialization
    , m_languageManager(mainWindow->m_languageManager)
    , m_mouseEdgeTimer(nullptr)  // Will be created during initialization
    , m_hidThread(nullptr)  // Will be created during initialization
{
    qCDebug(log_ui_mainwindowinitializer) << "MainWindowInitializer created";
}

MainWindowInitializer::~MainWindowInitializer()
{
    qCDebug(log_ui_mainwindowinitializer) << "MainWindowInitializer destroyed";
}

void MainWindowInitializer::initialize()
{
    qCDebug(log_ui_mainwindowinitializer) << "Starting initialization sequence...";
    
    setupCentralWidget();
    setupCoordinators();  // Create coordinators (lightweight)
    connectCornerWidgetSignals();
    connectDeviceManagerSignals();
    connectActionSignals();
    setupToolbar();
    connectCameraSignals();
    connectVideoHidSignals();
    // Defer initializeCamera (blocks startup) - will be called after window shown
    setupScriptComponents();
    setupEventCallbacks();
    setupKeyboardShortcuts();
    finalize();

    // Initialize MCP server if enabled in settings
    QTimer::singleShot(1000, m_mainWindow, [this]() {
        m_mainWindow->onMcpSettingsApplied();
    });

    qCDebug(log_ui_mainwindowinitializer) << "Initialization sequence complete - deferred operations scheduled";
}

void MainWindowInitializer::setupCentralWidget()
{
    qCDebug(log_ui_mainwindowinitializer) << "Setting up central widget...";
    // Use the existing central widget from the .ui file (created by ui->setupUi(this))
    // This avoids the QLayout conflict warning:
    //   "QLayout: Attempting to add QLayout to MainWindow which already has a layout"
    QWidget *centralWidget = m_mainWindow->centralWidget();
    if (!centralWidget) {
        // Fallback: create a new central widget only if .ui file didn't provide one
        qCDebug(log_ui_mainwindowinitializer) << "No central widget from .ui file, creating new one";
        centralWidget = new QWidget(m_mainWindow);
        m_mainWindow->setCentralWidget(centralWidget);
    } else {
        // Remove the empty grid layout from the .ui file's central widget
        // before installing our QStackedLayout
        QLayout *existingLayout = centralWidget->layout();
        if (existingLayout) {
            // Steal child widgets so they aren't destroyed when layout is deleted
            QLayoutItem *item;
            while ((item = existingLayout->takeAt(0)) != nullptr) {
                // Don't delete - managed elsewhere
                delete item;
            }
            delete existingLayout;
        }
    }
    centralWidget->setLayout(m_stackedLayout);
    centralWidget->setMouseTracking(true);

    HelpPane *helpPane = new HelpPane(centralWidget);
    m_stackedLayout->addWidget(helpPane);

    m_videoPane->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    m_stackedLayout->addWidget(m_videoPane);

    m_stackedLayout->setCurrentIndex(0);
}

void MainWindowInitializer::setupCoordinators()
{
    qCDebug(log_ui_mainwindowinitializer) << "Setting up coordinators...";
    // WindowLayoutCoordinator is initialized early in MainWindow constructor
    
    m_deviceCoordinator = new DeviceCoordinator(m_ui->menuDevice, m_cameraManager, m_mainWindow);
    m_mainWindow->m_deviceCoordinator = m_deviceCoordinator;

    m_menuCoordinator = new MenuCoordinator(m_ui->menuLanguages, m_ui->menuBaudrate, m_languageManager, m_mainWindow, m_mainWindow);
    m_mainWindow->m_menuCoordinator = m_menuCoordinator;

    if (m_windowLayoutCoordinator) {
        m_windowLayoutCoordinator->checkInitSize();
    }
    
    // Setup hotplug monitor connection immediately (lightweight, needed for device detection)
    DeviceManager& deviceManager = DeviceManager::getInstance();
    HotplugMonitor* hotplugMonitor = deviceManager.getHotplugMonitor();

    if (m_deviceCoordinator) {
        m_deviceCoordinator->connectHotplugMonitor(hotplugMonitor);
        // Device menu setup is deferred - call deferredSetupCoordinators() after window shown
    }
    
    if (m_menuCoordinator) {
        m_menuCoordinator->setupLanguageMenu();
        
        // CRITICAL FIX: Capture specific pointer instead of 'this'
        MenuCoordinator* menuCoordinator = m_menuCoordinator;
        connect(m_menuCoordinator, &MenuCoordinator::baudrateChanged, [menuCoordinator](int baudrate) {
            if (menuCoordinator) {
                menuCoordinator->updateBaudrateMenu(baudrate);
            }
        });
    }
}

void MainWindowInitializer::deferredSetupCoordinators()
{
    qCDebug(log_ui_mainwindowinitializer) << "Deferred: Setting up device menu (device enumeration)...";
    
    // This is the heavy operation - enumerate and populate device menu
    if (m_deviceCoordinator) {
        m_deviceCoordinator->setupDeviceMenu();
    }
    
    qCDebug(log_ui_mainwindowinitializer) << "Deferred: Device menu setup complete";
}

void MainWindowInitializer::connectCornerWidgetSignals()
{
    qCDebug(log_ui_mainwindowinitializer) << "Connecting corner widget signals...";
    m_cornerWidgetManager->setMenuBar(m_ui->menubar);

    // CRITICAL FIX: Capture specific pointers instead of 'this' to avoid dangling reference
    // MainWindowInitializer is destroyed after constructor completes, so capturing 'this' causes crash
    WindowLayoutCoordinator* coordinator = m_windowLayoutCoordinator;
    MainWindow* mainWindow = m_mainWindow;
    
    connect(m_cornerWidgetManager, &CornerWidgetManager::zoomInClicked, m_mainWindow, [coordinator, mainWindow]() {
        if (coordinator) {
            coordinator->zoomIn();
            if (mainWindow && mainWindow->mouseEdgeTimer) {
                mainWindow->mouseEdgeTimer->start(mainWindow->edgeDuration);
            }
        }
    });
    connect(m_cornerWidgetManager, &CornerWidgetManager::zoomOutClicked, m_mainWindow, [coordinator]() {
        if (coordinator) {
            coordinator->zoomOut();
        }
    });
    connect(m_cornerWidgetManager, &CornerWidgetManager::zoomReductionClicked, m_mainWindow, [coordinator, mainWindow]() {
        if (coordinator) {
            coordinator->zoomReduction();
            if (mainWindow && mainWindow->mouseEdgeTimer && mainWindow->mouseEdgeTimer->isActive()) {
                mainWindow->mouseEdgeTimer->stop();
            }
        }
    });
    connect(m_cornerWidgetManager, &CornerWidgetManager::screenScaleClicked, m_mainWindow, &MainWindow::configScreenScale);
    connect(m_cornerWidgetManager, &CornerWidgetManager::virtualKeyboardClicked, m_mainWindow, &MainWindow::onToggleVirtualKeyboard);
    connect(m_cornerWidgetManager, &CornerWidgetManager::captureClicked, m_mainWindow, &MainWindow::takeImageDefault);
    
    connect(m_cornerWidgetManager, &CornerWidgetManager::fullScreenClicked, m_mainWindow, [coordinator]() {
        if (coordinator) {
            qCDebug(log_ui_mainwindowinitializer) << "*** Fullscreen button clicked - toggling fullscreen ***";
            coordinator->fullScreen();
        }
    });
    
    connect(m_cornerWidgetManager, &CornerWidgetManager::pasteClicked, m_mainWindow, &MainWindow::onActionPasteToTarget);
    connect(m_cornerWidgetManager, &CornerWidgetManager::screensaverClicked, m_mainWindow, &MainWindow::onActionScreensaver);
    connect(m_cornerWidgetManager, &CornerWidgetManager::toggleSwitchChanged, m_mainWindow, &MainWindow::onToggleSwitchStateChanged);
    connect(m_cornerWidgetManager, &CornerWidgetManager::keyboardLayoutChanged, m_mainWindow, &MainWindow::onKeyboardLayoutCombobox_Changed);

    // Also update virtual keyboard when layout changes from main header dropdown
    connect(m_cornerWidgetManager, &CornerWidgetManager::keyboardLayoutChanged, this, [this](const QString& layoutName) {
        qCInfo(log_ui_mainwindowinitializer) << "Corner widget layout changed to:" << layoutName;
        if (m_virtualKeyboardDialog) {
            qCInfo(log_ui_mainwindowinitializer) << "Recreating virtual keyboard dialog with layout:" << layoutName;

            // Disconnect the destroyed signal from the old dialog to prevent it from nulling out our pointer
            disconnect(m_virtualKeyboardDialog, &QObject::destroyed, this, nullptr);

            // Hide and delete the old dialog
            m_virtualKeyboardDialog->hide();
            m_virtualKeyboardDialog->deleteLater();
            m_virtualKeyboardDialog = nullptr;

            // Create new dialog with the new layout
            m_virtualKeyboardDialog = new VirtualKeyboardDialog(m_mainWindow, layoutName);
            // Connect physical keyboard input to virtual keyboard feedback
            if (m_videoPane && m_videoPane->getInputHandler()) {
                connect(m_videoPane->getInputHandler(), &InputHandler::keyPressed,
                        m_virtualKeyboardDialog, [this](int keyCode) {
                            m_virtualKeyboardDialog->showKeyPressFeedback(keyCode, 150);
                        });
            }
            // Connect to destroyed signal to null out our pointer when dialog is deleted
            connect(m_virtualKeyboardDialog, &QObject::destroyed, this, [this]() {
                m_virtualKeyboardDialog = nullptr;
            });

            // Show the new dialog
            m_virtualKeyboardDialog->show();
            m_virtualKeyboardDialog->raise();
            m_virtualKeyboardDialog->activateWindow();
        }
        // Also update toolbar's layout combo box to stay in sync
        if (m_toolbarManager) {
            qCInfo(log_ui_mainwindowinitializer) << "Syncing toolbar layout to:" << layoutName;
            m_toolbarManager->setCurrentLayout(layoutName);
        }
    });

    connect(m_cornerWidgetManager, &CornerWidgetManager::recordingToggled, m_mainWindow, &MainWindow::toggleRecording);
    connect(m_cornerWidgetManager, &CornerWidgetManager::muteToggled, m_mainWindow, &MainWindow::toggleMute);
    connect(m_cornerWidgetManager, &CornerWidgetManager::volumeChanged, m_mainWindow, [this](int volume) {
        // Convert volume percentage (0-100) to qreal (0.0-1.0) for AudioManager
        qreal audioVolume = static_cast<qreal>(volume) / 100.0;
        if (m_mainWindow->m_audioManager) {
            m_mainWindow->m_audioManager->setVolume(audioVolume);
        }
        // Save volume setting
        GlobalSetting::instance().setAudioVolume(volume);
        qCDebug(log_ui_mainwindowinitializer) << "Volume changed to:" << volume << "% (" << audioVolume << ")";
    });
    connect(m_cornerWidgetManager, &CornerWidgetManager::aiChatToggled, m_mainWindow, [this]() {
        // Toggle the AI Chat window - sync both the menu action and magic wand button
        bool willShow = !m_mainWindow->isChatWindowVisible();
        m_mainWindow->toggleChatWindow(willShow);
        // Sync menu action
        m_ui->actionAIChat->blockSignals(true);
        m_ui->actionAIChat->setChecked(willShow);
        m_ui->actionAIChat->blockSignals(false);
    });

    // Connect SerialPortManager USB status changes to CornerWidgetManager
    connect(&SerialPortManager::getInstance(), &SerialPortManager::usbStatusChanged,
            m_cornerWidgetManager, &CornerWidgetManager::updateUSBStatus, Qt::QueuedConnection);

    connect(&SerialPortManager::getInstance(), &SerialPortManager::keyStatesChanged,
            m_mainWindow, &MainWindow::onKeyStatesChanged, Qt::QueuedConnection);
    connect(&SerialPortManager::getInstance(), &SerialPortManager::serialPortReset,
            m_mainWindow, &MainWindow::serialPortReset, Qt::QueuedConnection);
    connect(&SerialPortManager::getInstance(), &SerialPortManager::statusUpdate,
            m_mainWindow, &MainWindow::onStatusUpdate, Qt::QueuedConnection);
    connect(&SerialPortManager::getInstance(), &SerialPortManager::connectedPortChanged,
            m_mainWindow, &MainWindow::onPortConnected, Qt::QueuedConnection);
    connect(&SerialPortManager::getInstance(), &SerialPortManager::factoryReset,
            m_mainWindow, &MainWindow::factoryReset, Qt::QueuedConnection);

    // Connect layout changes to update corner widget position
    // CRITICAL FIX: Capture specific pointers instead of 'this' to avoid dangling reference
    CornerWidgetManager* cornerWidgetManager = m_cornerWidgetManager;
    QMenuBar* menuBar = m_ui->menubar;
    connect(coordinator, &WindowLayoutCoordinator::layoutChanged, cornerWidgetManager, [cornerWidgetManager, menuBar, coordinator](const QSize &size) {
        double aspectRatio = GlobalSetting::instance().getScreenRatio();
        bool isPortraitMode = (aspectRatio < 1.0);
        cornerWidgetManager->updatePosition(size.width(), size.height(), menuBar->height(), coordinator->isFullScreenMode(), isPortraitMode);
    });
}

void MainWindowInitializer::connectDeviceManagerSignals()
{
    qCDebug(log_ui_mainwindowinitializer) << "Connecting device manager signals...";
    m_statusBarManager = new StatusBarManager(m_ui->statusbar, m_mainWindow);
    m_mainWindow->m_statusBarManager = m_statusBarManager;

    // Connect SerialPortManager signals directly to StatusBarManager (thread-safe)
    connect(&SerialPortManager::getInstance(), &SerialPortManager::targetUSBStatus,
            m_statusBarManager, &StatusBarManager::setTargetUsbConnected, Qt::QueuedConnection);
    connect(&SerialPortManager::getInstance(), &SerialPortManager::keyStatesChanged,
            m_statusBarManager, &StatusBarManager::setKeyStates, Qt::QueuedConnection);
    connect(&SerialPortManager::getInstance(), &SerialPortManager::connectedPortChanged,
            m_statusBarManager, &StatusBarManager::setConnectedPort, Qt::QueuedConnection);
    connect(&SerialPortManager::getInstance(), &SerialPortManager::statusUpdate,
            m_statusBarManager, &StatusBarManager::setStatusUpdate, Qt::QueuedConnection);
    
    DeviceManager& deviceManager = DeviceManager::getInstance();
    HotplugMonitor* hotplugMonitor = deviceManager.getHotplugMonitor();
    if (hotplugMonitor) {
        // CRITICAL FIX: Capture specific pointers instead of 'this' to avoid dangling reference
        StatusBarManager* statusBarManager = m_statusBarManager;
        CameraManager* cameraManager = m_cameraManager;
        QStackedLayout* stackedLayout = m_stackedLayout;
        VideoPane* videoPane = m_videoPane;

        connect(hotplugMonitor, &HotplugMonitor::newDevicePluggedIn,
                m_statusBarManager, [statusBarManager](const DeviceInfo& device) {
                    if (statusBarManager) {
                        qCDebug(log_ui_mainwindowinitializer) << "Received newDevicePluggedIn for port:" << device.portChain;
                        statusBarManager->showNewDevicePluggedIn(device.portChain);
                    }
                });
        connect(hotplugMonitor, &HotplugMonitor::deviceUnplugged,
                m_statusBarManager, [statusBarManager](const DeviceInfo& device) {
                    if (statusBarManager) {
                        qCDebug(log_ui_mainwindowinitializer) << "Received deviceUnplugged for port:" << device.portChain;
                        statusBarManager->showDeviceUnplugged(device.portChain);
                    }
                });

        // FIX: Use cameraActiveChanged signal for display switching instead of
        // duplicating CameraManager's auto-switch logic. Previously, both
        // CameraManager and MainWindowInitializer called tryAutoSwitchToNewDevice()
        // on newDevicePluggedIn, causing conflicts during rapid hotplug (e.g.,
        // first deferred handler activates camera, second handler sees it's active
        // and skips, but stackedLayout never updates → video stream hidden).
        //
        // Now CameraManager is the single owner of camera auto-switch (with
        // debouncing). MainWindowInitializer only reacts to camera state changes
        // to update the stackedLayout — a clean separation of concerns.
        if (cameraManager && stackedLayout && videoPane) {
            connect(cameraManager, &CameraManager::cameraActiveChanged,
                    m_mainWindow, [stackedLayout, videoPane](bool active) {
                        if (active) {
                            qCDebug(log_ui_mainwindowinitializer) << "Camera active → showing video pane";
                            stackedLayout->setCurrentIndex(stackedLayout->indexOf(videoPane));
                        } else {
                            qCDebug(log_ui_mainwindowinitializer) << "Camera inactive → showing placeholder";
                            stackedLayout->setCurrentIndex(0);
                        }
                    });
        }

        qCDebug(log_ui_mainwindowinitializer) << "Connected hotplug monitor signals";
    } else {
        qCWarning(log_ui_mainwindowinitializer) << "Failed to get hotplug monitor";
    }
}

void MainWindowInitializer::connectActionSignals()
{
    qCDebug(log_ui_mainwindowinitializer) << "Connecting action signals...";
    connect(m_ui->actionRelative, &QAction::triggered, m_mainWindow, &MainWindow::onActionRelativeTriggered);
    connect(m_ui->actionAbsolute, &QAction::triggered, m_mainWindow, &MainWindow::onActionAbsoluteTriggered);
    connect(m_ui->actionMouseAutoHide, &QAction::triggered, m_mainWindow, &MainWindow::onActionMouseAutoHideTriggered);
    connect(m_ui->actionMouseAlwaysShow, &QAction::triggered, m_mainWindow, &MainWindow::onActionMouseAlwaysShowTriggered);
    connect(m_ui->actionFactory_reset_HID, &QAction::triggered, m_mainWindow, &MainWindow::onActionFactoryResetHIDTriggered);
    connect(m_ui->actionResetSerialPort, &QAction::triggered, m_mainWindow, &MainWindow::onActionResetSerialPortTriggered);
    connect(m_ui->actionTo_Host, &QAction::triggered, m_mainWindow, &MainWindow::onActionSwitchToHostTriggered);
    connect(m_ui->actionTo_Target, &QAction::triggered, m_mainWindow, &MainWindow::onActionSwitchToTargetTriggered);
    connect(m_ui->actionPaste, &QAction::triggered, m_mainWindow, &MainWindow::onActionPasteToTarget);
    
    // Make TCP Server action checkable to show running state
    m_ui->actionTCPServer->setCheckable(true);
    m_ui->actionTCPServer->setChecked(false);
    
    connect(m_ui->actionTCPServer, &QAction::triggered, m_mainWindow, &MainWindow::startServer);
    connect(m_ui->actionScriptTool, &QAction::triggered, m_mainWindow, &MainWindow::showScriptTool);
    connect(m_ui->actionRecordingSettings, &QAction::triggered, m_mainWindow, &MainWindow::showRecordingSettings);
    connect(m_ui->actionHardwareDiagnostics, &QAction::triggered, m_mainWindow, &MainWindow::showHardwareDiagnostics);
    connect(m_ui->actionHotplugTest, &QAction::triggered, m_mainWindow, &MainWindow::showHotplugTest);
    connect(m_ui->actionAIChat, &QAction::toggled, m_mainWindow, [this](bool checked) {
        m_mainWindow->toggleChatWindow(checked);
        // Sync the magic wand button checked state
        if (m_cornerWidgetManager && m_cornerWidgetManager->aiChatButton) {
            m_cornerWidgetManager->aiChatButton->blockSignals(true);
            m_cornerWidgetManager->aiChatButton->setChecked(checked);
            m_cornerWidgetManager->aiChatButton->blockSignals(false);
        }
    });
    // Connect baudrate actions to the MenuCoordinator which handles baudrate logic
    // Use the QActionGroup triggered(QAction*) signal to call the MenuCoordinator slot.
    // We use the string-based SIGNAL/SLOT so that the private slot onBaudrateMenuTriggered
    // in MenuCoordinator (declared as private slots) can be invoked via the Qt meta-object.
    if (m_menuCoordinator && m_ui->actionGroup) {
        connect(m_ui->actionGroup, SIGNAL(triggered(QAction*)), m_menuCoordinator, SLOT(onBaudrateMenuTriggered(QAction*)));
    }
}

void MainWindowInitializer::setupToolbar()
{
    qCDebug(log_ui_mainwindowinitializer) << "Setting up toolbar...";
    m_mainWindow->addToolBar(Qt::TopToolBarArea, m_toolbarManager->getToolbar());
    m_toolbarManager->getToolbar()->setVisible(false);

    // Connect toolbar config button to open Settings → Virtual Keyboard page
    connect(m_toolbarManager, &ToolbarManager::openCustomKeyConfig, m_mainWindow, [this]() {
        m_mainWindow->configureSettings();
        QTimer::singleShot(100, [this]() {
            if (m_mainWindow->settingDialog) {
                m_mainWindow->settingDialog->selectPage(tr("Virtual Keyboard"));
            }
        });
    });

    // Connect virtual keyboard button to show/hide virtual keyboard dialog
    connect(m_toolbarManager, &ToolbarManager::openVirtualKeyboard, m_mainWindow, [this]() {
        if (!m_virtualKeyboardDialog) {
            // Get current layout from toolbar manager
            QString currentLayout = m_toolbarManager->getCurrentLayout();
            qCInfo(log_ui_mainwindowinitializer) << "Creating virtual keyboard dialog with layout:" << currentLayout;
            m_virtualKeyboardDialog = new VirtualKeyboardDialog(m_mainWindow, currentLayout);
            // Connect physical keyboard input to virtual keyboard feedback
            if (m_videoPane && m_videoPane->getInputHandler()) {
                connect(m_videoPane->getInputHandler(), &InputHandler::keyPressed,
                        m_virtualKeyboardDialog, [this](int keyCode) {
                            m_virtualKeyboardDialog->showKeyPressFeedback(keyCode, 150);
                        });
            }
            // Connect to destroyed signal to null out our pointer when dialog is deleted
            connect(m_virtualKeyboardDialog, &QObject::destroyed, this, [this]() {
                m_virtualKeyboardDialog = nullptr;
            });
        }
        if (m_virtualKeyboardDialog->isVisible()) {
            qCInfo(log_ui_mainwindowinitializer) << "Hiding virtual keyboard dialog";
            m_virtualKeyboardDialog->hide();
        } else {
            qCInfo(log_ui_mainwindowinitializer) << "Showing virtual keyboard dialog";
            m_virtualKeyboardDialog->show();
            m_virtualKeyboardDialog->raise();
            m_virtualKeyboardDialog->activateWindow();
        }
    });

    // Connect layout changes to update virtual keyboard
    connect(m_toolbarManager, &ToolbarManager::layoutChanged, m_mainWindow, [this](const QString& layoutName) {
        qCInfo(log_ui_mainwindowinitializer) << "Toolbar layout changed to:" << layoutName;
        // Apply to the physical keyboard path (HostManager) and keep the corner combo in sync;
        // previously only the virtual keyboard picked up toolbar layout changes.
        m_mainWindow->changeKeyboardLayout(layoutName);
        if (m_cornerWidgetManager) {
            m_cornerWidgetManager->setCurrentKeyboardLayout(layoutName);
        }
        if (m_virtualKeyboardDialog) {
            qCInfo(log_ui_mainwindowinitializer) << "Recreating virtual keyboard dialog with layout:" << layoutName;

            // Disconnect the destroyed signal from the old dialog to prevent it from nulling out our pointer
            disconnect(m_virtualKeyboardDialog, &QObject::destroyed, this, nullptr);

            // Hide and delete the old dialog
            m_virtualKeyboardDialog->hide();
            m_virtualKeyboardDialog->deleteLater();
            m_virtualKeyboardDialog = nullptr;

            // Create new dialog with the new layout
            m_virtualKeyboardDialog = new VirtualKeyboardDialog(m_mainWindow, layoutName);
            // Connect physical keyboard input to virtual keyboard feedback
            if (m_videoPane && m_videoPane->getInputHandler()) {
                connect(m_videoPane->getInputHandler(), &InputHandler::keyPressed,
                        m_virtualKeyboardDialog, [this](int keyCode) {
                            m_virtualKeyboardDialog->showKeyPressFeedback(keyCode, 150);
                        });
            }
            // Connect to destroyed signal to null out our pointer when dialog is deleted
            connect(m_virtualKeyboardDialog, &QObject::destroyed, this, [this]() {
                m_virtualKeyboardDialog = nullptr;
            });

            // Show the new dialog
            m_virtualKeyboardDialog->show();
            m_virtualKeyboardDialog->raise();
            m_virtualKeyboardDialog->activateWindow();
        } else {
            // Virtual keyboard dialog not open, no need to recreate
        }
    });

    // Connect CustomKeyManager signal to rebuild toolbar live
    connect(&CustomKeyManager::getInstance(), &CustomKeyManager::keysChanged,
            m_toolbarManager, &ToolbarManager::rebuildToolbar);

    if (m_windowLayoutCoordinator) {
        m_windowLayoutCoordinator->setToolbarManager(m_toolbarManager);
    }
    
    // Note: Passing m_mainWindow as both window and parent is correct:
    // - First param: the window to monitor/control
    // - Third param: QObject parent for memory management
    m_windowControlManager = new WindowControlManager(m_mainWindow, m_toolbarManager->getToolbar(), m_mainWindow);
    m_mainWindow->m_windowControlManager = m_windowControlManager;
    
    m_windowControlManager->setAutoHideEnabled(true);
    m_windowControlManager->setAutoHideDelay(5000);  // 5 seconds auto-hide delay
    m_windowControlManager->setEdgeDetectionThreshold(5);
    m_windowControlManager->setAnimationDuration(300);
    
    // Connect toolbar visibility changes
    // Note: Only connect WindowControlManager's signal to avoid duplicate calls
    // WindowControlManager emits after both manual toggles and auto-hide operations
    connect(m_windowControlManager, &WindowControlManager::toolbarVisibilityChanged,
            m_mainWindow, &MainWindow::onToolbarVisibilityChanged);
            
    // Set up the recording controller
    setupRecordingController();
}

void MainWindowInitializer::connectCameraSignals()
{
    qCDebug(log_ui_mainwindowinitializer) << "Connecting camera signals...";
    connect(m_cameraManager, &CameraManager::cameraActiveChanged, m_mainWindow, &MainWindow::updateCameraActive);
    connect(m_cameraManager, &CameraManager::cameraError, m_mainWindow, &MainWindow::displayCameraError);
    connect(m_cameraManager, &CameraManager::frameTimeout, m_mainWindow, &MainWindow::onFrameTimeout);
    connect(m_cameraManager, &CameraManager::imageCaptured, m_mainWindow, &MainWindow::processCapturedImage);
    connect(m_deviceCoordinator, &DeviceCoordinator::deviceSwitchCompleted, m_mainWindow, &MainWindow::onDeviceSwitchCompleted);
    connect(m_deviceCoordinator, &DeviceCoordinator::deviceSelected, m_mainWindow, &MainWindow::onDeviceSelected);
    connect(m_cameraManager, &CameraManager::resolutionsUpdated, m_mainWindow, &MainWindow::onResolutionsUpdated);
    
    // This lambda only does logging, so it's safe, but fix for consistency
    connect(m_cameraManager, &CameraManager::newDeviceAutoConnected, m_mainWindow, [](const QCameraDevice&, const QString& portChain) {
        qCInfo(log_ui_mainwindowinitializer) << "Camera auto-connected to new device at port:" << portChain;
    });
    
    connect(m_cameraManager, &CameraManager::cameraDeviceSwitching, 
            m_statusBarManager, &StatusBarManager::showCameraSwitching);
    connect(m_cameraManager, &CameraManager::cameraDeviceSwitchComplete, 
            m_statusBarManager, &StatusBarManager::showCameraSwitchComplete);
    
    // Connect fpsChanged signal from CameraManager to StatusBarManager
    connect(m_cameraManager, &CameraManager::fpsChanged,
            m_statusBarManager, &StatusBarManager::setFps);
    
    connect(m_cameraManager, &CameraManager::cameraDeviceSwitching,
            m_videoPane, &VideoPane::onCameraDeviceSwitching);
    connect(m_cameraManager, &CameraManager::cameraDeviceSwitchComplete,
            m_videoPane, &VideoPane::onCameraDeviceSwitchComplete);
    connect(m_cameraManager, &CameraManager::cameraActiveChanged,
            m_videoPane, &VideoPane::onCameraActiveChanged);
}

void MainWindowInitializer::connectVideoHidSignals()
{
    qCDebug(log_ui_mainwindowinitializer) << "Connecting video HID signals...";

    // Move VideoHid to a dedicated thread so its operations don't block the UI main thread.
    // This must be done before start() is called and before any event-loop-dependent cross-thread
    // connections are established. Direct calls from other threads (e.g. FirmwareWriter) are still
    // guarded by VideoHid's QRecursiveMutex.
    m_hidThread = new QThread(m_mainWindow);
    m_hidThread->setObjectName("VideoHidThread");
    VideoHid::getInstance().moveToThread(m_hidThread);
    m_hidThread->start();
    qCDebug(log_ui_mainwindowinitializer) << "VideoHid moved to dedicated thread";

    connect(m_videoPane, &VideoPane::mouseMoved,
            m_statusBarManager, &StatusBarManager::onLastMouseLocation);
    connect(&VideoHid::getInstance(), &VideoHid::inputResolutionChanged, m_mainWindow, &MainWindow::onInputResolutionChanged);
    connect(&VideoHid::getInstance(), &VideoHid::resolutionChangeUpdate, m_mainWindow, &MainWindow::onResolutionChange);
    connect(&VideoHid::getInstance(), &VideoHid::gpio0StatusChanged, m_mainWindow, &MainWindow::onGpio0StatusChanged);
    connect(&VideoHid::getInstance(), &VideoHid::gpio0StatusChanged, m_cornerWidgetManager, &CornerWidgetManager::updateUSBStatus);
}

void MainWindowInitializer::setupRecordingController()
{
    qCDebug(log_ui_mainwindowinitializer) << "Setting up recording controller...";
    
    // Create the recording controller with status bar manager (no UI widget)
    m_mainWindow->m_recordingController = new RecordingController(m_cameraManager, m_statusBarManager, m_mainWindow);

    // Sync recording button icon when recording state changes (e.g. triggered via shortcut)
    connect(m_mainWindow->m_recordingController, &RecordingController::recordingStateChanged,
            m_cornerWidgetManager, &CornerWidgetManager::updateRecordingState);

    qCDebug(log_ui_mainwindowinitializer) << "✓ Recording controller initialized with status bar integration (no UI blocking)";
}

void MainWindowInitializer::initializeCamera()
{
    qCDebug(log_ui_mainwindowinitializer) << "Camera initialization deferred to after window shown";
    // This function is now a no-op, actual initialization happens in deferredInitializeCamera()
}

void MainWindowInitializer::deferredInitializeCamera()
{
    qCDebug(log_ui_mainwindowinitializer) << "Deferred: Starting VideoHid on HID thread...";
    // Start VideoHid on its dedicated thread — same deferred pattern as camera/audio.
    // m_hidThread was started in connectVideoHidSignals(); QueuedConnection posts the
    // call to that thread's event loop so start() never blocks the UI main thread.
    QMetaObject::invokeMethod(&VideoHid::getInstance(), []() {
        VideoHid::getInstance().start();
        qInfo() << "VideoHid started (on HID thread)";
        // start() does not emit hidDeviceConnected for an already-resolved
        // device; ask the identity cache (main thread) to read it.
        QMetaObject::invokeMethod(&edid::EdidIdentityCache::instance(), "refreshCurrent", Qt::QueuedConnection);
    }, Qt::QueuedConnection);

    qCDebug(log_ui_mainwindowinitializer) << "Deferred: Initializing camera...";
    m_mainWindow->initCamera();
    
    // Set up VideoPane with FFmpeg backend BEFORE device auto-selection
    // This ensures the video pipeline is ready when the device is switched
    CameraManager* cameraManager = m_cameraManager;
    VideoPane* videoPane = m_videoPane;
    
    // Initialize camera video pipeline WITHOUT starting capture yet
    // The device auto-selection will start the capture with the correct device
    bool success = cameraManager->initializeCameraWithVideoOutput(videoPane, false);
    if (success) {
        qCDebug(log_ui_mainwindowinitializer) << "✓ Camera video pipeline initialized (waiting for device selection)";
    } else {
        qCWarning(log_ui_mainwindowinitializer) << "Failed to initialize camera video pipeline";
    }

    // Capture audioManager pointer directly to avoid dangling reference
    AudioManager* audioManager = m_mainWindow->m_audioManager;
    CornerWidgetManager* cornerWidgetManager = m_cornerWidgetManager;
    QTimer::singleShot(300, m_mainWindow, [audioManager, cornerWidgetManager]() {
        audioManager->initializeAudio();

        // Restore mute state from settings
        bool isMuted = GlobalSetting::instance().getAudioMuted();
        if (isMuted) {
            audioManager->setVolume(0.0);
        } else {
            // Restore volume from settings
            int savedVolume = GlobalSetting::instance().getAudioVolume();
            qreal audioVolume = static_cast<qreal>(savedVolume) / 100.0;
            audioManager->setVolume(audioVolume);
        }

        // Update the corner widget to reflect the saved state
        if (cornerWidgetManager) {
            cornerWidgetManager->restoreMuteState(isMuted);
            // Restore volume slider position
            int savedVolume = GlobalSetting::instance().getAudioVolume();
            cornerWidgetManager->setVolume(savedVolume);
        }
    });

    // Perform initial device discovery — detect already-connected devices and start
    // the DeviceLifecycleManager state machine. This must run after all subsystems
    // (SerialPortManager, VideoHid, CameraManager) have connected to the lifecycle manager.
    // Use a longer delay (2s) to allow USB enumeration to complete for all composite
    // device interfaces (CH32V208 serial, HID, camera may enumerate at different times).
    QTimer::singleShot(2000, m_mainWindow, []() {
        qInfo() << "Triggering initial device discovery via DeviceLifecycleManager...";
        DeviceLifecycleManager::getInstance().performInitialDiscovery();
    });
}

void MainWindowInitializer::setupScriptComponents()
{
    qCDebug(log_ui_mainwindowinitializer) << "Setting up script components...";
    m_mainWindow->mouseManager = std::make_unique<MouseManager>();
    m_mainWindow->keyboardMouse = std::make_unique<KeyboardMouse>();

    // Script tool UI
    m_mainWindow->scriptTool = new ScriptTool(m_mainWindow);
    connect(m_mainWindow, &MainWindow::emitScriptStatus, m_mainWindow->scriptTool, &ScriptTool::resetCommmandLine);

    // Script executor lives in main thread and executes UI/mouse/keyboard commands
    m_mainWindow->scriptExecutor = std::make_unique<ScriptExecutor>(m_mainWindow);
    m_mainWindow->scriptExecutor->setMouseManager(m_mainWindow->mouseManager.get());
    m_mainWindow->scriptExecutor->setKeyboardMouse(m_mainWindow->keyboardMouse.get());
    connect(m_mainWindow->scriptExecutor.get(), &ScriptExecutor::captureImg, m_mainWindow, &MainWindow::takeImage, Qt::QueuedConnection);
    connect(m_mainWindow->scriptExecutor.get(), &ScriptExecutor::captureAreaImg, m_mainWindow, &MainWindow::takeAreaImage, Qt::QueuedConnection);

    // Script runner handles worker threads and analysis
    m_mainWindow->scriptRunner = std::make_unique<ScriptRunner>(m_mainWindow->scriptTool, m_mainWindow->scriptExecutor.get());
    {
        MainWindow* mainWindow = m_mainWindow;
        connect(m_mainWindow->scriptRunner.get(), &ScriptRunner::analysisFinished, m_mainWindow, [mainWindow](QObject* originSender, bool success){
            mainWindow->emitScriptStatus(success);
            if (originSender == mainWindow->tcpServer) mainWindow->emitTCPCommandStatus(success);
        });
    }
}

void MainWindowInitializer::setupEventCallbacks()
{
    qCDebug(log_ui_mainwindowinitializer) << "Setting up event callbacks...";
    HostManager::getInstance().setEventCallback(m_mainWindow);
    VideoHid::getInstance().setEventCallback(m_mainWindow);
    qApp->installEventFilter(m_mainWindow);
    AudioManager::getInstance().start();
}

void MainWindowInitializer::setupKeyboardShortcuts()
{
    qCDebug(log_ui_mainwindowinitializer) << "Setting up keyboard shortcuts...";

    ShortcutManager &shortcutMgr = ShortcutManager::instance();

    // Alt+F11: Toggle fullscreen
    QShortcut *fullscreenShortcut = new QShortcut(QKeySequence(Qt::ALT | Qt::Key_F11), m_mainWindow);
    shortcutMgr.registerShortcut(fullscreenShortcut);

    // Ctrl+Shift+A: Open Screen Aspect Ratio dialog
    QShortcut *aspectRatioShortcut = new QShortcut(QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_A), m_mainWindow);
    shortcutMgr.registerShortcut(aspectRatioShortcut);

    // Zoom shortcuts
    QShortcut *zoomInShortcut = new QShortcut(QKeySequence(Qt::CTRL | Qt::Key_Plus), m_mainWindow);
    shortcutMgr.registerShortcut(zoomInShortcut);
    QShortcut *zoomOutShortcut = new QShortcut(QKeySequence(Qt::CTRL | Qt::Key_Minus), m_mainWindow);
    shortcutMgr.registerShortcut(zoomOutShortcut);
    QShortcut *actualSizeShortcut = new QShortcut(QKeySequence(Qt::CTRL | Qt::Key_0), m_mainWindow);
    shortcutMgr.registerShortcut(actualSizeShortcut);

    // Screenshot shortcut
    QShortcut *screenshotShortcut = new QShortcut(QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_S), m_mainWindow);
    shortcutMgr.registerShortcut(screenshotShortcut);

    // Paste to target shortcut
    QShortcut *pasteShortcut = new QShortcut(QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_V), m_mainWindow);
    shortcutMgr.registerShortcut(pasteShortcut);

    // Ctrl+Shift+F10: Toggle mouse dance (screensaver)
    QShortcut *mouseDanceShortcut = new QShortcut(QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_F10), m_mainWindow);
    shortcutMgr.registerShortcut(mouseDanceShortcut);

    // Ctrl+Shift+F11: Toggle recording
    QShortcut *recordingShortcut = new QShortcut(QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_F11), m_mainWindow);
    shortcutMgr.registerShortcut(recordingShortcut);

    // Ctrl+Shift+F9: Toggle mute audio
    QShortcut *muteShortcut = new QShortcut(QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_F9), m_mainWindow);
    shortcutMgr.registerShortcut(muteShortcut);

    // Ctrl+Shift+K: Toggle function key and composite key toolbar
    QShortcut *virtualKeyboardShortcut = new QShortcut(QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_K), m_mainWindow);
    shortcutMgr.registerShortcut(virtualKeyboardShortcut);

    // // Ctrl+F: Find/Search or Fullscreen toggle
    // QKeySequence findSeq(Qt::CTRL | Qt::Key_F);
    // QShortcut *findShortcut = new QShortcut(findSeq, m_mainWindow);

    // Ctrl+P: Open preferences/settings dialog (explicit shortcut — .ui file has this via auto-connect but add QShortcut for reliability)
    QShortcut *preferencesShortcut = new QShortcut(QKeySequence(Qt::CTRL | Qt::Key_P), m_mainWindow);
    shortcutMgr.registerShortcut(preferencesShortcut);

    // CRITICAL FIX: Capture specific pointers instead of 'this' to avoid dangling reference
    // MainWindowInitializer is destroyed after constructor completes, so capturing 'this' causes crash
    MainWindow* mainWindow = m_mainWindow;
    WindowLayoutCoordinator* coordinator = m_windowLayoutCoordinator;

    // Add debug logging for when shortcut is activated
    QObject::connect(fullscreenShortcut, &QShortcut::activated, [mainWindow, coordinator]() {
        if (!mainWindow || !coordinator) {
            qCCritical(log_ui_mainwindowinitializer) << "CRITICAL: mainWindow or coordinator is null in shortcut handler!";
            return;
        }

        qCDebug(log_ui_mainwindowinitializer) << "*** Alt+F11 SHORTCUT ACTIVATED - Toggling fullscreen ***";
        qCDebug(log_ui_mainwindowinitializer) << "Window state BEFORE fullScreen() call:" << mainWindow->windowState();
        qCDebug(log_ui_mainwindowinitializer) << "Window ID BEFORE fullScreen() call:" << mainWindow->winId();
        qCDebug(log_ui_mainwindowinitializer) << "Window geometry BEFORE fullScreen() call:" << mainWindow->geometry();
        qCDebug(log_ui_mainwindowinitializer) << "Window isVisible BEFORE fullScreen() call:" << mainWindow->isVisible();
        coordinator->fullScreen();
    });

    QObject::connect(preferencesShortcut, &QShortcut::activated, mainWindow, &MainWindow::configureSettings);

    // Connect Ctrl+Shift+A shortcut to open screen aspect ratio dialog
    QObject::connect(aspectRatioShortcut, &QShortcut::activated, mainWindow, &MainWindow::configScreenScale);
    
    // Connect zoom shortcuts to corresponding functions
    QObject::connect(zoomInShortcut, &QShortcut::activated, mainWindow, &MainWindow::zoomIn);
    QObject::connect(zoomOutShortcut, &QShortcut::activated, mainWindow, &MainWindow::zoomOut);
    QObject::connect(actualSizeShortcut, &QShortcut::activated, mainWindow, &MainWindow::actualSize);
    
    // Connect screenshot shortcut to takeImageDefault function
    QObject::connect(screenshotShortcut, &QShortcut::activated, mainWindow, &MainWindow::takeImageDefault);
    
    // Connect paste shortcut to paste to target function
    QObject::connect(pasteShortcut, &QShortcut::activated, mainWindow, &MainWindow::onActionPasteToTarget);

    // Connect Ctrl+Shift+M shortcut to toggle mouse dance
    QObject::connect(mouseDanceShortcut, &QShortcut::activated, mainWindow, &MainWindow::onActionScreensaver);

    // Connect Ctrl+Shift+F11 shortcut to toggle recording
    QObject::connect(recordingShortcut, &QShortcut::activated, mainWindow, &MainWindow::toggleRecording);

    // Connect Ctrl+Shift+F9 shortcut to toggle mute audio
    QObject::connect(muteShortcut, &QShortcut::activated, mainWindow, &MainWindow::toggleMute);

    // Connect Ctrl+Shift+K shortcut to toggle function key and composite key toolbar
    QObject::connect(virtualKeyboardShortcut, &QShortcut::activated, mainWindow, &MainWindow::onToggleVirtualKeyboard);
    
    // // Connect Ctrl+F shortcut to activate file menu
    // QObject::connect(findShortcut, &QShortcut::activated, mainWindow, &MainWindow::activateFileMenu);

    qCDebug(log_ui_mainwindowinitializer) << "Registered Alt+F11 shortcut for fullscreen toggle";
    qCDebug(log_ui_mainwindowinitializer) << "Registered Ctrl+Shift+A shortcut for screen aspect ratio";
    // qCDebug(log_ui_mainwindowinitializer) << "Registered Ctrl+F shortcut for find/search";
    qCDebug(log_ui_mainwindowinitializer) << "Registered Ctrl+P shortcut for preferences (QShortcut created)";
    qCDebug(log_ui_mainwindowinitializer) << "Fullscreen shortcut context:" << fullscreenShortcut->context();
    qCDebug(log_ui_mainwindowinitializer) << "Fullscreen shortcut enabled:" << fullscreenShortcut->isEnabled();
    qCDebug(log_ui_mainwindowinitializer) << "Registered Ctrl+Shift+F10 shortcut for mouse dance toggle";
    qCDebug(log_ui_mainwindowinitializer) << "Registered Ctrl+Shift+F11 shortcut for toggle recording";
    qCDebug(log_ui_mainwindowinitializer) << "Registered Ctrl+Shift+F9 shortcut for toggle mute audio";
    qCDebug(log_ui_mainwindowinitializer) << "Registered Ctrl+Shift+K shortcut for toggle virtual keyboard toolbar";
}

void MainWindowInitializer::finalize()
{
    qCDebug(log_ui_mainwindowinitializer) << "Finalizing initialization...";
    // "Openterface - <version>[ - <EDID name>]": the name of the current unit
    // is learned asynchronously (EdidIdentityCache), so set the plain title
    // now and follow identity/device changes.
    MainWindow *mainWindow = m_mainWindow;
    auto applyTitle = [mainWindow]() {
        mainWindow->setWindowTitle(edid::windowTitle(
            QString(APP_VERSION), edid::EdidIdentityCache::instance().currentDisplayName()));
    };
    applyTitle();
    QObject::connect(&edid::EdidIdentityCache::instance(), &edid::EdidIdentityCache::identityChanged,
                     m_mainWindow, [applyTitle](const QString &, const edid::EdidIdentity &) { applyTitle(); });
    QObject::connect(&edid::EdidIdentityCache::instance(), &edid::EdidIdentityCache::currentChanged,
                     m_mainWindow, [applyTitle](const QString &) { applyTitle(); });

    m_mainWindow->mouseEdgeTimer = new QTimer(m_mainWindow);
    connect(m_mainWindow->mouseEdgeTimer, &QTimer::timeout, m_mainWindow, &MainWindow::checkMousePosition);

    connect(m_languageManager, &LanguageManager::languageChanged, m_mainWindow, &MainWindow::updateUI);

    connect(&SerialPortManager::getInstance(), &SerialPortManager::connectedPortChanged, m_mainWindow, &MainWindow::onPortConnected);
    connect(&SerialPortManager::getInstance(), &SerialPortManager::armBaudratePerformanceRecommendation, m_mainWindow, &MainWindow::onArmBaudratePerformanceRecommendation);
    connect(&SerialPortManager::getInstance(), &SerialPortManager::driverInstallationRequired, m_mainWindow, &MainWindow::onDriverInstallationRequired);

    // Connect SystemKeyBlocker keyCaptured signal to VideoPane's handleCapturedKey slot.
    // This unifies both keyboard paths:
    //   Path 1 (blocker OFF): QKeyEvent → VideoPane::keyPressEvent → InputHandler → HostManager
    //   Path 2 (blocker ON):  keyCaptured → VideoPane::handleCapturedKey → InputHandler → HostManager
    // Both paths go through the same InputHandler → HostManager pipeline, ensuring
    // consistent key mapping, Esc timer handling, and status bar updates.
    if (m_videoPane) {
        connect(&SystemKeyBlocker::instance(), &SystemKeyBlocker::keyCaptured,
                m_videoPane, &VideoPane::handleCapturedKey);
        qCDebug(log_ui_mainwindowinitializer) << "SystemKeyBlocker keyCaptured signal connected to VideoPane (unified path)";
    }

    connect(qApp, &QApplication::applicationStateChanged, m_mainWindow,
        [](Qt::ApplicationState state) {
            if (state != Qt::ApplicationActive) {
                qCDebug(log_ui_mainwindowinitializer) << "Application became inactive; releasing guest keys";
                HostManager::getInstance().releaseAllKeys();
            }
        });

    // SystemKeyBlocker is NOT started automatically on launch.
    // By default, keyboard events flow through VideoPane::keyPressEvent → InputHandler → HostManager.
    // SystemKeyBlocker is an optional feature that the user can enable from Settings.
    // When enabled, it intercepts keyboard events at the OS level (useful for capturing
    // system keys like Super/Alt+Tab on X11/Windows).
    qCInfo(log_ui_mainwindowinitializer) << "SystemKeyBlocker not auto-started — keyboard events flow through VideoPane::keyPressEvent by default";

    // Focus-based shortcut disabling: when VideoPane has focus and the
    // SystemBlocker swallow is OFF, disable all QShortcut/QAction objects
    // so keys reach VideoPane and get forwarded to the target instead of
    // being intercepted by the app's own menu shortcuts (e.g. Ctrl+V).
    connect(qApp, &QApplication::focusChanged,
            m_mainWindow, &MainWindow::syncShortcutsState);
    // Also re-sync when capture state changes (e.g. hook start/stop on X11)
    connect(&SystemKeyBlocker::instance(), &SystemKeyBlocker::captureStateChanged,
            m_mainWindow, &MainWindow::syncShortcutsState);

    m_mainWindow->onLastKeyPressed("");
    m_mainWindow->onLastMouseLocation(QPoint(0, 0), "");

    GlobalVar::instance().setMouseAutoHide(GlobalSetting::instance().getMouseAutoHideEnable());
    m_mainWindow->initializeKeyboardLayouts();
    
#ifndef OPENTERFACE_NO_UPDATE_CHECK
    // Perform a non-forced update check after initialization completes.
    // Delay execution to ensure any waiting/splash window has closed.
    QTimer::singleShot(500, m_mainWindow, [this]() {
        if (GlobalSetting::instance().getUpdateNeverRemind()) {
            qCDebug(log_ui_mainwindowinitializer) << "Startup update check skipped: 'never remind' is set";
            return;
        }
        qCDebug(log_ui_mainwindowinitializer) << "Startup: invoking VersionInfoManager::checkForUpdates after initialization";
        m_mainWindow->m_versionInfoManager->checkForUpdates(false);
    });
#endif

    // Show floating window at startup if enabled in settings
    QTimer::singleShot(200, m_mainWindow, [this]() {
        if (GlobalSetting::instance().getFloatingWindowEnabled()) {
            m_mainWindow->showFloatingWindow();
        }
    });
    
    qCDebug(log_ui_mainwindowinitializer) << "Finalization complete";
}
