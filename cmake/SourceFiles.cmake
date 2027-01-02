# SourceFiles.cmake - Source files definitions

# Common source files for all platforms
set(COMMON_SOURCES
    global.h
    main.cpp
)

# Openterface_Core Qt bridge (platform backends + contexts) — required
list(APPEND COMMON_SOURCES
    core/qt_platform_backend.cpp core/qt_platform_backend.h
    core/qt_hid_context.cpp core/qt_hid_context.h
    core/qt_serial_context.cpp core/qt_serial_context.h
    core/serial_io_bridge.cpp core/serial_io_bridge.h
    core/serial_endpoint.h
    target/InputAdapter.cpp target/InputAdapter.h
    serial/ProtocolAdapter.cpp serial/ProtocolAdapter.h
    video/ChipControllerAdapter.cpp video/ChipControllerAdapter.h
    video/ChipRegisterAdapter.cpp video/ChipRegisterAdapter.h
    serial/watchdog/CoreWatchdogBridge.cpp serial/watchdog/CoreWatchdogBridge.h
)

# Add Windows resource file for icon
if(WIN32)
    list(APPEND COMMON_SOURCES openterfaceQT.rc)
endif()

# Add dlopen_wrapper.c only for static builds on Linux (not needed on Windows)
if(OPENTERFACE_BUILD_STATIC AND NOT WIN32)
    list(APPEND COMMON_SOURCES dlopen_wrapper.c)
endif()

# Device management
set(DEVICE_SOURCES
    device/DeviceInfo.cpp device/DeviceInfo.h
    device/DeviceManager.cpp device/DeviceManager.h
    device/DeviceSession.h
    device/DeviceLifecycleManager.cpp device/DeviceLifecycleManager.h
    device/HotplugMonitor.cpp device/HotplugMonitor.h
    device/HotplugDebounceManager.cpp device/HotplugDebounceManager.h
    device/platform/AbstractPlatformDeviceManager.cpp device/platform/AbstractPlatformDeviceManager.h
    device/platform/DeviceFactory.cpp device/platform/DeviceFactory.h
)

if(WIN32)
    list(APPEND DEVICE_SOURCES
        device/platform/WindowsDeviceManager.cpp device/platform/WindowsDeviceManager.h
        device/platform/windows/WinDeviceEnumerator.cpp device/platform/windows/WinDeviceEnumerator.h
        device/platform/windows/IDeviceEnumerator.h
        device/platform/windows/discoverers/IDeviceDiscoverer.h
        device/platform/windows/discoverers/BaseDeviceDiscoverer.cpp device/platform/windows/discoverers/BaseDeviceDiscoverer.h
        device/platform/windows/discoverers/BotherDeviceDiscoverer.cpp device/platform/windows/discoverers/BotherDeviceDiscoverer.h
        device/platform/windows/discoverers/Generation3Discoverer.cpp device/platform/windows/discoverers/Generation3Discoverer.h
        device/platform/windows/discoverers/DeviceDiscoveryManager.cpp device/platform/windows/discoverers/DeviceDiscoveryManager.h
    )
endif()

# Host management
set(HOST_SOURCES
    host/HostManager.cpp host/HostManager.h
    host/audiomanager.cpp host/audiomanager.h
    host/audiothread.cpp host/audiothread.h
    host/cameramanager.cpp host/cameramanager.h
    host/adaptive/AdaptiveStreamController.cpp host/adaptive/AdaptiveStreamController.h
    host/usbcontrol.cpp host/usbcontrol.h
    host/UsbPortResetter.cpp host/UsbPortResetter.h
    host/multimediabackend.cpp host/multimediabackend.h
    host/imagecapturer.cpp host/imagecapturer.h
    host/backend/ffmpegbackendhandler.cpp host/backend/ffmpegbackendhandler.h
    host/backend/qtmultimediabackendhandler.cpp host/backend/qtmultimediabackendhandler.h
    host/backend/qtbackendhandler.cpp host/backend/qtbackendhandler.h
    host/backend/ffmpeg/capturethread.cpp host/backend/ffmpeg/capturethread.h
    host/backend/ffmpeg/ffmpeg_hardware_accelerator.cpp host/backend/ffmpeg/ffmpeg_hardware_accelerator.h
    host/backend/ffmpeg/ffmpeg_device_manager.cpp host/backend/ffmpeg/ffmpeg_device_manager.h
    host/backend/ffmpeg/ffmpeg_frame_processor.cpp host/backend/ffmpeg/ffmpeg_frame_processor.h
    host/backend/ffmpeg/pi_v4l2_mjpeg_decoder.cpp host/backend/ffmpeg/pi_v4l2_mjpeg_decoder.h
    host/backend/ffmpeg/ffmpeg_recorder.cpp host/backend/ffmpeg/ffmpeg_recorder.h
    host/backend/ffmpeg/ffmpeg_device_validator.cpp host/backend/ffmpeg/ffmpeg_device_validator.h
    host/backend/ffmpeg/ffmpeg_hotplug_handler.cpp host/backend/ffmpeg/ffmpeg_hotplug_handler.h
    host/backend/ffmpeg/ffmpeg_capture_manager.cpp host/backend/ffmpeg/ffmpeg_capture_manager.h
    host/backend/ffmpeg/ffmpeg_amd_detector.cpp host/backend/ffmpeg/ffmpeg_amd_detector.h
    host/backend/ffmpeg/icapture_frame_reader.h
    host/backend/ffmpeg/ffmpegutils.h
)

# Add GStreamer backend only on Linux
if(NOT WIN32)
    list(APPEND HOST_SOURCES
        host/backend/gstreamerbackendhandler.cpp
        host/backend/gstreamer/sinkselector.cpp
        host/backend/gstreamer/queueconfigurator.cpp
        host/backend/gstreamer/videooverlaymanager.cpp
        host/backend/gstreamer/pipelinebuilder.cpp
        host/backend/gstreamer/pipelinefactory.cpp
        host/backend/gstreamer/gstreamerhelpers.cpp
        host/backend/gstreamer/inprocessgstrunner.cpp
        host/backend/gstreamer/inprocessgstrunner.h
        host/backend/gstreamer/externalgstrunner.cpp
        host/backend/gstreamer/externalgstrunner.h
        host/backend/gstreamer/recordingmanager.cpp
        host/backend/gstreamer/recordingmanager.h
        host/backend/gstreamerbackendhandler.h
        host/backend/gstreamer/sinkselector.h
        host/backend/gstreamer/queueconfigurator.h
        host/backend/gstreamer/videooverlaymanager.h
        host/backend/gstreamer/pipelinebuilder.h
        host/backend/gstreamer/pipelinefactory.h
        host/backend/gstreamer/gstreamerhelpers.h
    )
endif()

# Add Media Foundation backend on Windows
if(WIN32)
    list(APPEND HOST_SOURCES
        host/backend/mf/mfbackendhandler.cpp host/backend/mf/mfbackendhandler.h
        host/backend/mf/mf_capture_manager.cpp host/backend/mf/mf_capture_manager.h
        host/backend/mf/mf_device_enumerator.cpp host/backend/mf/mf_device_enumerator.h
        host/backend/mf/mf_frame_processor.cpp host/backend/mf/mf_frame_processor.h
    )
endif()

# Regex sources
set(REGEX_SOURCES
    regex/RegularExpression.cpp regex/RegularExpression.h
)

# Resource sources
set(RESOURCE_SOURCES
    resources/version.h
)

# Script sources
set(SCRIPT_SOURCES
    scripts/KeyboardMouse.cpp scripts/KeyboardMouse.h
    scripts/SendKeyMaps.h
    scripts/Lexer.cpp scripts/Lexer.h
    scripts/Parser.cpp scripts/Parser.h
    scripts/SendCommandBuilder.cpp scripts/SendCommandBuilder.h
    scripts/semanticAnalyzer.cpp scripts/semanticAnalyzer.h
    scripts/scriptExecutor.cpp scripts/scriptExecutor.h
    scripts/scriptRunner.cpp scripts/scriptRunner.h
    scripts/scriptEditor.cpp scripts/scriptEditor.h
)

# SysKeyBlocker — system keyboard capture
set(SYSKEYBLOCKER_SOURCES
    SysKeyBlocker/SystemKeyBlocker.cpp SysKeyBlocker/SystemKeyBlocker.h
)

if(WIN32)
    list(APPEND SYSKEYBLOCKER_SOURCES
        SysKeyBlocker/SystemKeyBlocker_win.cpp
    )
elseif(UNIX AND NOT APPLE)
    list(APPEND SYSKEYBLOCKER_SOURCES
        SysKeyBlocker/SystemKeyBlocker_x11.cpp
    )
endif()

# Serial sources
set(SERIAL_SOURCES
    serial/SerialPortManager.cpp serial/SerialPortManager.h
    serial/SerialCommandCoordinator.cpp serial/SerialCommandCoordinator.h
    serial/SerialStateManager.cpp serial/SerialStateManager.h
    serial/SerialStatistics.cpp serial/SerialStatistics.h
    serial/FactoryResetManager.cpp serial/FactoryResetManager.h
    serial/serial_hotplug_handler.cpp serial/serial_hotplug_handler.h
    serial/ch9329.h
    serial/chipstrategy/IChipStrategy.h
    serial/chipstrategy/CH9329Strategy.cpp serial/chipstrategy/CH9329Strategy.h
    serial/chipstrategy/CH32V208Strategy.cpp serial/chipstrategy/CH32V208Strategy.h
    serial/chipstrategy/ChipStrategyFactory.cpp serial/chipstrategy/ChipStrategyFactory.h
    serial/protocol/SerialProtocol.cpp serial/protocol/SerialProtocol.h
    serial/watchdog/ConnectionWatchdog.cpp serial/watchdog/ConnectionWatchdog.h
)

# Server sources
set(SERVER_SOURCES
    server/tcpServer.cpp server/tcpServer.h
    server/tcpResponse.cpp server/tcpResponse.h
    server/mcp/mcpServer.cpp server/mcp/mcpServer.h
    server/mcp/mcpProtocol.cpp server/mcp/mcpProtocol.h
    server/mcp/mcpToolHandler.cpp server/mcp/mcpToolHandler.h
    server/mcp/mcpConstants.h
    server/mcp/mcpSseTransport.cpp server/mcp/mcpSseTransport.h
    server/mcp/screenAnalyzer.cpp server/mcp/screenAnalyzer.h
    server/mcp/tesseractApi.cpp server/mcp/tesseractApi.h
    server/vnc/vncServer.cpp server/vnc/vncServer.h
    server/vnc/piJpegEncoder.cpp server/vnc/piJpegEncoder.h
    server/vnc/vncClient.cpp server/vnc/vncClient.h
    server/vnc/vncFramebuffer.cpp server/vnc/vncFramebuffer.h
    server/vnc/vncEncoding.cpp server/vnc/vncEncoding.h
    server/vnc/vncAuth.cpp server/vnc/vncAuth.h
    server/vnc/vncKeyMap.cpp server/vnc/vncKeyMap.h
    server/vnc/vncPixelFormat.h
    server/vnc/vncConstants.h
    server/vnc/d3des.c server/vnc/d3des.h
    server/webrtc/webRtcServer.cpp server/webrtc/webRtcServer.h
    server/webrtc/webRtcSignalingServer.cpp server/webrtc/webRtcSignalingServer.h
    server/rustdesk/rustDeskServer.cpp server/rustdesk/rustDeskServer.h
    server/rustdesk/rdBitstream.cpp server/rustdesk/rdBitstream.h
    server/rustdesk/rdCodecNegotiator.cpp server/rustdesk/rdCodecNegotiator.h
    server/rustdesk/rdCrypto.cpp server/rustdesk/rdCrypto.h
    server/rustdesk/rdHandshake.cpp server/rustdesk/rdHandshake.h
    server/rustdesk/rdInputRouter.cpp server/rustdesk/rdInputRouter.h
    server/rustdesk/rdMessages.cpp server/rustdesk/rdMessages.h
    server/rustdesk/rdPasswordAuth.cpp server/rustdesk/rdPasswordAuth.h
    server/rustdesk/rdProtobuf.cpp server/rustdesk/rdProtobuf.h
    server/rustdesk/rdRelayIdentity.cpp server/rustdesk/rdRelayIdentity.h
    server/rustdesk/rdRendezvous.cpp server/rustdesk/rdRendezvous.h
    server/rustdesk/rdRendezvousClient.cpp server/rustdesk/rdRendezvousClient.h
    server/rustdesk/rdTransport.cpp server/rustdesk/rdTransport.h
    server/rustdesk/rdVideoEncoder.cpp server/rustdesk/rdVideoEncoder.h
    server/client/remoteclientsession.cpp server/client/remoteclientsession.h
    server/client/remoteclientmanager.cpp server/client/remoteclientmanager.h
    server/client/vncclientworker.cpp server/client/vncclientworker.h
    server/client/vncclientsession.cpp server/client/vncclientsession.h
    server/client/webrtcclientworker.cpp server/client/webrtcclientworker.h
    server/client/webrtclientsession.cpp server/client/webrtclientsession.h
    server/client/rdclientworker.cpp server/client/rdclientworker.h
    server/client/rdclientsession.cpp server/client/rdclientsession.h
)

# Target sources
set(TARGET_SOURCES
    target/KeyboardLayouts.cpp target/KeyboardLayouts.h
    target/SystemKeyboardLayout.cpp target/SystemKeyboardLayout.h
    target/KeyboardManager.cpp target/KeyboardManager.h
    target/Keymapping.h
    target/HIDScancodeReference.h
    target/MouseManager.cpp target/MouseManager.h
    target/mouseeventdto.cpp target/mouseeventdto.h
)

# Video sources
set(VIDEO_SOURCES
    video/videohid.cpp video/videohid.h
    video/videohid_register.cpp
    video/videohid_eeprom.cpp
    video/deviceaccessguard.cpp video/deviceaccessguard.h
    video/firmwarewriter.cpp video/firmwarewriter.h
    video/firmwarereader.cpp video/firmwarereader.h
    video/firmwareoperationmanager.cpp video/firmwareoperationmanager.h
    video/ms2109.h
    video/videohidchip.cpp video/videohidchip.h
    video/detection/ChipDetector.cpp video/detection/ChipDetector.h
    video/firmware/FirmwareNetworkClient.cpp video/firmware/FirmwareNetworkClient.h
    video/transport/IHIDTransport.h
    video/transport/WindowsHIDTransport.cpp video/transport/WindowsHIDTransport.h
    video/transport/LinuxHIDTransport.cpp video/transport/LinuxHIDTransport.h
)

# UI core sources
set(UI_CORE_SOURCES
    ui/TaskManager.cpp ui/TaskManager.h
    ui/globalsetting.cpp ui/globalsetting.h
    ui/inputhandler.cpp ui/inputhandler.h
    ui/loghandler.cpp ui/loghandler.h
    ui/mainwindow.cpp ui/mainwindow.h ui/mainwindow.ui
    ui/ShortcutManager.cpp ui/ShortcutManager.h
    ui/videopane.cpp ui/videopane.h
    ui/languagemanager.cpp ui/languagemanager.h
    ui/screensavermanager.cpp ui/screensavermanager.h
    ui/screenscale.h ui/screenscale.cpp
    ui/splashscreen.cpp ui/splashscreen.h
    ui/statusevents.h
)

# UI coordinator sources
set(UI_COORDINATOR_SOURCES
    ui/coordinator/devicecoordinator.cpp ui/coordinator/devicecoordinator.h
    ui/coordinator/menucoordinator.cpp ui/coordinator/menucoordinator.h
    ui/coordinator/windowlayoutcoordinator.cpp ui/coordinator/windowlayoutcoordinator.h
)

# UI help sources
set(UI_HELP_SOURCES
    ui/help/helppane.cpp ui/help/helppane.h
    ui/help/versioninfomanager.cpp ui/help/versioninfomanager.h
)

# UI advance sources
set(UI_ADVANCE_SOURCES
    ui/advance/scripttool.cpp ui/advance/scripttool.h
    ui/advance/serialportdebugdialog.cpp ui/advance/serialportdebugdialog.h
    ui/advance/DeviceSelectorDialog.cpp ui/advance/DeviceSelectorDialog.h
    ui/advance/devicediagnosticsdialog.cpp ui/advance/devicediagnosticsdialog.h
    ui/advance/diagnostics/diagnosticsmanager.cpp ui/advance/diagnostics/diagnosticsmanager.h ui/advance/diagnostics/diagnostics_constants.h ui/advance/diagnostics/LogWriter.cpp ui/advance/diagnostics/LogWriter.h ui/advance/diagnostics/SupportEmailDialog.cpp ui/advance/diagnostics/SupportEmailDialog.h
    ui/advance/envdialog.cpp ui/advance/envdialog.h ui/advance/envdialog.ui
    ui/advance/renamedisplaydialog.cpp ui/advance/renamedisplaydialog.h
    ui/advance/updatedisplaysettingsdialog.cpp ui/advance/updatedisplaysettingsdialog.h
    ui/advance/edid/edidutils.cpp ui/advance/edid/edidutils.h
    ui/advance/edid/firmwareutils.cpp ui/advance/edid/firmwareutils.h
    ui/advance/edid/edidresolutionparser.cpp ui/advance/edid/edidresolutionparser.h
    ui/advance/edid/resolutionmodel.cpp ui/advance/edid/resolutionmodel.h
    ui/advance/edid/edidprocessor.cpp ui/advance/edid/edidprocessor.h
    ui/advance/edid/edididentity.cpp ui/advance/edid/edididentity.h
    ui/advance/edid/edidsettingsmanager.cpp ui/advance/edid/edidsettingsmanager.h
    ui/advance/edid/edididentitycache.cpp ui/advance/edid/edididentitycache.h
    ui/advance/recordingsettingsdialog.cpp ui/advance/recordingsettingsdialog.h
    ui/advance/firmwaremanagerdialog.cpp ui/advance/firmwaremanagerdialog.h
    ui/advance/firmwareupdatedialog.cpp ui/advance/firmwareupdatedialog.h
    ui/advance/wchflash/WCHFlashWorker.cpp ui/advance/wchflash/WCHFlashWorker.h
    ui/advance/wchflash/WCHFlashDialog.cpp ui/advance/wchflash/WCHFlashDialog.h
    ui/advance/keyboardmapeditor.cpp ui/advance/keyboardmapeditor.h
)

# WCH ISP flashing backend
set(WCH_SOURCES
    wch/WCHProtocol.cpp wch/WCHProtocol.h
    wch/WCHDevice.cpp wch/WCHDevice.h
    wch/WCHUSBTransport.cpp wch/WCHUSBTransport.h
    wch/WCHHexParser.cpp wch/WCHHexParser.h
    wch/WCHFlasher.cpp wch/WCHFlasher.h
)

# UI initializer sources
set(UI_INITIALIZER_SOURCES
    ui/initializer/mainwindowinitializer.cpp ui/initializer/mainwindowinitializer.h
)

# UI statusbar sources
set(UI_STATUSBAR_SOURCES
    ui/statusbar/statusbarmanager.cpp ui/statusbar/statusbarmanager.h
    ui/statusbar/statuswidget.cpp ui/statusbar/statuswidget.h
)

# UI corner widget sources
set(UI_CORNERWIDGET_SOURCES
    ui/cornerwidget/cornerwidgetmanager.h ui/cornerwidget/cornerwidgetmanager.cpp
)

# UI window control sources
set(UI_WINDOWCONTROL_SOURCES
    ui/windowcontrolmanager.h ui/windowcontrolmanager.cpp
)

# UI toolbar sources
set(UI_TOOLBAR_SOURCES
    ui/toolbar/toggleswitch.cpp ui/toolbar/toggleswitch.h
    ui/toolbar/toolbarmanager.cpp ui/toolbar/toolbarmanager.h
)

# UI virtual keyboard sources
set(UI_VIRTUALKEYBOARD_SOURCES
    ui/virtualkeyboard/VirtualKeyboardDialog.cpp ui/virtualkeyboard/VirtualKeyboardDialog.h
    ui/virtualkeyboard/ShiftedKeyButton.cpp ui/virtualkeyboard/ShiftedKeyButton.h
)

# UI recording sources
set(UI_RECORDING_SOURCES
    ui/recording/recordingcontroller.cpp ui/recording/recordingcontroller.h
)

# UI floating window sources
set(UI_FLOATING_WINDOW_SOURCES
    ui/floatingwindow/floatingwindow.cpp ui/floatingwindow/floatingwindow.h
)

# UI custom key sources
set(UI_CUSTOMKEY_SOURCES
    ui/customkey/customkeymanager.cpp ui/customkey/customkeymanager.h
    ui/customkey/customkeydialog.cpp ui/customkey/customkeydialog.h
    ui/customkey/virtualkeyboardpage.cpp ui/customkey/virtualkeyboardpage.h
)

# UI preferences sources
set(UI_PREFERENCES_SOURCES
    ui/preferences/preferencepagebase.cpp ui/preferences/preferencepagebase.h
    ui/preferences/cameraadjust.cpp ui/preferences/cameraadjust.h
    ui/preferences/fpsspinbox.cpp ui/preferences/fpsspinbox.h
    ui/preferences/settingdialog.cpp ui/preferences/settingdialog.h ui/preferences/settingdialog.ui
    ui/preferences/firmwarepage.cpp ui/preferences/firmwarepage.h
    ui/preferences/controlchipfirmwarepage.cpp ui/preferences/controlchipfirmwarepage.h
    ui/preferences/logpage.cpp ui/preferences/logpage.h
    ui/preferences/videopage.cpp ui/preferences/videopage.h
    ui/preferences/audiopage.cpp ui/preferences/audiopage.h
    ui/preferences/mcppage.cpp ui/preferences/mcppage.h
    ui/preferences/vncpage.cpp ui/preferences/vncpage.h
    ui/preferences/webrtcpage.cpp ui/preferences/webrtcpage.h
    ui/preferences/rustdeskpage.cpp ui/preferences/rustdeskpage.h
    ui/preferences/targetcontrolpage.cpp ui/preferences/targetcontrolpage.h
    ui/preferences/edidconfigpage.cpp ui/preferences/edidconfigpage.h
)

# Log infrastructure
set(LOG_SOURCES
    log/logcategoryregistry.cpp log/logcategoryregistry.h
    log/opflogging.h
)

# AI chat backend sources
set(AI_SOURCES
    ai/ChatTypes.h
    ai/ChatApiClient.cpp ai/ChatApiClient.h
    ai/ChatManager.cpp ai/ChatManager.h
    ai/ChatInputRouter.cpp ai/ChatInputRouter.h
    ai/ChatScreenCapture.cpp ai/ChatScreenCapture.h
    ai/SharedToolExecutor.cpp ai/SharedToolExecutor.h
    ai/ChatConversationBuilder.cpp ai/ChatConversationBuilder.h
    ai/ChatToolExecution.cpp ai/ChatToolExecution.h
    ai/ChatAgentTypes.cpp ai/ChatAgentTypes.h
    ai/ChatPersistence.cpp ai/ChatPersistence.h
    ai/ChatTracing.cpp ai/ChatTracing.h
    ai/ChatSkillManager.cpp ai/ChatSkillManager.h
    ai/ChatGuideMode.cpp ai/ChatGuideMode.h
    ai/ChatTaskScheduler.cpp ai/ChatTaskScheduler.h
    ai/ChatSchedulerPersistence.cpp ai/ChatSchedulerPersistence.h
    ai/WebSearchProvider.h
    ai/WebSearchProviders.cpp ai/WebSearchProviders.h
    ai/WebSearchManager.cpp ai/WebSearchManager.h
    ai/bios_focus_detector/bios_focus_detector.c
    ai/bios_focus_detector/bios_focus_detector.h
)

# AI chat UI sources
set(UI_CHAT_SOURCES
    ui/chat/ChatWindow.cpp ui/chat/ChatWindow.h
    ui/chat/ChatBubbleWidget.cpp ui/chat/ChatBubbleWidget.h
    ui/chat/ChatInputWidget.cpp ui/chat/ChatInputWidget.h
    ui/chat/ChatPlanCardWidget.cpp ui/chat/ChatPlanCardWidget.h
    ui/chat/ChatSkillBar.cpp ui/chat/ChatSkillBar.h
    ui/chat/ChatEmptyStateWidget.cpp ui/chat/ChatEmptyStateWidget.h
    ui/chat/ChatTraceDialog.cpp ui/chat/ChatTraceDialog.h
    ui/chat/ChatSettingsPage.cpp ui/chat/ChatSettingsPage.h
    ui/chat/ToolsSettingsPage.cpp ui/chat/ToolsSettingsPage.h
    ui/chat/QuickReplyWidget.h
)

# Hotplug test framework
set(UI_HOTPLUG_SOURCES
    ui/hotplug/HotplugTestWizard.cpp ui/hotplug/HotplugTestWizard.h
    ui/hotplug/HotplugTestDialog.cpp ui/hotplug/HotplugTestDialog.h
)

# Combine all source files
set(SOURCE_FILES
    ${COMMON_SOURCES}
    ${LOG_SOURCES}
    ${DEVICE_SOURCES}
    ${HOST_SOURCES}
    ${REGEX_SOURCES}
    ${RESOURCE_SOURCES}
    ${SCRIPT_SOURCES}
    ${SERIAL_SOURCES}
    ${SERVER_SOURCES}
    ${TARGET_SOURCES}
    ${VIDEO_SOURCES}
    ${UI_CORE_SOURCES}
    ${UI_HELP_SOURCES}
    ${UI_ADVANCE_SOURCES}
    ${UI_STATUSBAR_SOURCES}
    ${UI_INITIALIZER_SOURCES}
    ${UI_COORDINATOR_SOURCES}
    ${UI_CORNERWIDGET_SOURCES}
    ${UI_WINDOWCONTROL_SOURCES}
    ${UI_TOOLBAR_SOURCES}
    ${UI_VIRTUALKEYBOARD_SOURCES}
    ${UI_RECORDING_SOURCES}
    ${UI_PREFERENCES_SOURCES}
    ${UI_FLOATING_WINDOW_SOURCES}
    ${UI_CUSTOMKEY_SOURCES}
    ${SYSKEYBLOCKER_SOURCES}
    ${WCH_SOURCES}
    ${AI_SOURCES}
    ${UI_CHAT_SOURCES}
    ${UI_HOTPLUG_SOURCES}
)

# Print source files summary
message(STATUS "Source files configured:")
message(STATUS "  Device sources: ${DEVICE_SOURCES}")
message(STATUS "  Host sources: ${HOST_SOURCES}")
message(STATUS "  UI sources: ${UI_CORE_SOURCES}")
message(STATUS "  Total source files: ${SOURCE_FILES}")
