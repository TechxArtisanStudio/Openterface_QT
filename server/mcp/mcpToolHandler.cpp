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

#include "mcpToolHandler.h"
#include "mcpProtocol.h"
#include "screenAnalyzer.h"
#include "global.h"
#include "ai/SharedToolExecutor.h"
#include "host/HostManager.h"
#include "ui/globalsetting.h"
#include "host/cameramanager.h"
#include "server/webrtc/webRtcServer.h"
#include "server/rustdesk/rustDeskServer.h"
#include "host/backend/ffmpegbackendhandler.h"
#include "target/MouseManager.h"
#include "target/KeyboardManager.h"
#include "scripts/KeyboardMouse.h"
#include "scripts/scriptRunner.h"
#include "scripts/scriptExecutor.h"
#include "scripts/Lexer.h"
#include "scripts/Parser.h"
#include "scripts/AST.h"
#include "serial/SerialPortManager.h"
#include "video/videohid.h"
#include "video/firmwareoperationmanager.h"
#include "ui/advance/edid/edidsettingsmanager.h"
#include "ui/advance/edid/edididentitycache.h"
#include "ui/coordinator/devicecoordinator.h"
#include "ui/globalsetting.h"
#include "device/DeviceManager.h"
#include "device/DeviceInfo.h"
#include "server/vnc/vncServer.h"
#include "server/client/remoteclientmanager.h"

#include <QBuffer>
#include <QJsonDocument>
#include <QLoggingCategory>
#include <QImage>
#include <QHostAddress>
#include <QTcpServer>
#include <QFile>
#include <QDir>
#include <QStandardPaths>
#include <QEventLoop>
#include <QTimer>
#include <QElapsedTimer>
#include <QThread>
#include <QCoreApplication>
#include "log/opflogging.h"

OPF_LOGGING_CATEGORY(log_server_mcp_tool, "opf.server.mcp.tool")

namespace {

enum class ScriptRunWait {
    Success,
    Failed,
    Timeout,
};

// ScriptRunner::runTree() analyses and executes asynchronously on a worker
// thread and reports the outcome through ScriptRunner::analysisFinished().
// Callers that need the result must spin a local event loop until that
// signal arrives; otherwise they observe the initial `false` state and report
// failure while the script is still running in the background.
//
// runTree() can also emit analysisFinished() synchronously (e.g. a script is
// already running), so the loop is only entered if no result has arrived yet.
// The loop object is passed as originSender so results from runs started by
// other callers (e.g. the script editor UI) are not mistaken for ours.
ScriptRunWait runTreeAndWait(ScriptRunner* runner, std::shared_ptr<ASTNode> tree, int timeoutMs)
{
    QEventLoop loop;
    bool done = false;
    bool success = false;
    bool timedOut = false;

    QObject::connect(runner, &ScriptRunner::analysisFinished, &loop,
                     [&](QObject* originSender, bool result) {
        if (originSender != &loop)
            return;
        success = result;
        done = true;
        loop.quit();
    });

    QTimer timeout;
    timeout.setSingleShot(true);
    QObject::connect(&timeout, &QTimer::timeout, &loop, [&]() {
        timedOut = true;
        loop.quit();
    });
    timeout.start(timeoutMs);

    runner->runTree(std::move(tree), &loop);
    if (!done)
        loop.exec();

    if (done)
        return success ? ScriptRunWait::Success : ScriptRunWait::Failed;
    if (timedOut)
        return ScriptRunWait::Timeout;
    return ScriptRunWait::Failed;
}

} // namespace

McpToolHandler::McpToolHandler(QObject *parent)
    : QObject(parent)
    , m_screenAnalyzer(new ScreenAnalyzer())
{
}

McpToolHandler::~McpToolHandler()
{
    delete m_screenAnalyzer;
    m_screenAnalyzer = nullptr;
}

void McpToolHandler::setCameraManager(CameraManager* cam) {
    m_cameraManager = cam;
}

void McpToolHandler::setScriptRunner(ScriptRunner* runner) {
    m_scriptRunner = runner;
}

void McpToolHandler::setScriptExecutor(ScriptExecutor* executor) {
    m_scriptExecutor = executor;
}

void McpToolHandler::setDeviceCoordinator(DeviceCoordinator* coordinator)
{
    m_deviceCoordinator = coordinator;
}

void McpToolHandler::setVncServer(VncServer* vncServer)
{
    m_vncServer = vncServer;
}

void McpToolHandler::setWebRtcServer(WebRtcServer* webRtcServer)
{
    m_webRtcServer = webRtcServer;
}

void McpToolHandler::setRustDeskServer(RustDeskServer* rustDeskServer)
{
    m_rustDeskServer = rustDeskServer;
}

// ---------------------------------------------------------------------------
// tools/list — return all tool definitions
// ---------------------------------------------------------------------------
QJsonArray McpToolHandler::listTools() const
{
    QJsonArray tools;

    // ---- Mouse Tools ----
    {
        QJsonObject tool;
        tool["name"] = MCP_TOOL_MOUSE_MOVE_ABSOLUTE;
        tool["description"] = "Move the mouse cursor to an absolute position on the target computer. Coordinates are in the range 0-4096, where (0,0) is the top-left corner and (4096,4096) is the bottom-right corner. Convert from pixel coordinates: MCP_x = pixel_x / screen_width * 4096, MCP_y = pixel_y / screen_height * 4096. Example: on a 1920x1080 screen, pixel (960, 540) = MCP (2048, 2048).";

        QJsonObject schema;
        schema["type"] = "object";
        QJsonObject props;
        props["x"] = QJsonObject{{"type", "integer"}, {"description", "X coordinate (0-4096). Formula: pixel_x / screen_width * 4096"}, {"minimum", 0}, {"maximum", 4096}};
        props["y"] = QJsonObject{{"type", "integer"}, {"description", "Y coordinate (0-4096). Formula: pixel_y / screen_height * 4096"}, {"minimum", 0}, {"maximum", 4096}};
        schema["properties"] = props;
        schema["required"] = QJsonArray{"x", "y"};
        tool["inputSchema"] = schema;
        tools.append(tool);
    }

    {
        QJsonObject tool;
        tool["name"] = MCP_TOOL_MOUSE_CLICK;
        tool["description"] = "Click the mouse at a specific position on the target computer. Coordinate range: 0-4096. Convert from pixel coordinates: MCP_x = pixel_x / screen_width * 4096, MCP_y = pixel_y / screen_height * 4096. Supports left, right, and middle clicks, as well as double-click.";

        QJsonObject schema;
        schema["type"] = "object";
        QJsonObject props;
        props["x"] = QJsonObject{{"type", "integer"}, {"description", "X coordinate (0-4096). Formula: pixel_x / screen_width * 4096"}, {"minimum", 0}, {"maximum", 4096}};
        props["y"] = QJsonObject{{"type", "integer"}, {"description", "Y coordinate (0-4096). Formula: pixel_y / screen_height * 4096"}, {"minimum", 0}, {"maximum", 4096}};
        props["button"] = QJsonObject{{"type", "string"}, {"description", "Mouse button to click"}, {"enum", QJsonArray{"left", "right", "middle"}}, {"default", "left"}};
        props["count"] = QJsonObject{{"type", "integer"}, {"description", "Number of clicks (1 = single, 2 = double-click)"}, {"default", 1}, {"minimum", 1}, {"maximum", 10}};
        schema["properties"] = props;
        schema["required"] = QJsonArray{"x", "y"};
        tool["inputSchema"] = schema;
        tools.append(tool);
    }

    {
        QJsonObject tool;
        tool["name"] = MCP_TOOL_MOUSE_MOVE_RELATIVE;
        tool["description"] = "Move the mouse cursor relative to its current position on the target computer. Positive dx moves right, positive dy moves down.";

        QJsonObject schema;
        schema["type"] = "object";
        QJsonObject props;
        props["dx"] = QJsonObject{{"type", "integer"}, {"description", "Horizontal delta (positive = right)"}};
        props["dy"] = QJsonObject{{"type", "integer"}, {"description", "Vertical delta (positive = down)"}};
        schema["properties"] = props;
        schema["required"] = QJsonArray{"dx", "dy"};
        tool["inputSchema"] = schema;
        tools.append(tool);
    }

    {
        QJsonObject tool;
        tool["name"] = MCP_TOOL_MOUSE_SCROLL;
        tool["description"] = "Scroll the mouse wheel on the target computer.";

        QJsonObject schema;
        schema["type"] = "object";
        QJsonObject props;
        props["direction"] = QJsonObject{{"type", "string"}, {"description", "Scroll direction"}, {"enum", QJsonArray{"up", "down"}}};
        props["lines"] = QJsonObject{{"type", "integer"}, {"description", "Number of scroll lines"}, {"default", 1}, {"minimum", 1}};
        schema["properties"] = props;
        schema["required"] = QJsonArray{"direction"};
        tool["inputSchema"] = schema;
        tools.append(tool);
    }

    // ---- Keyboard Tools ----
    {
        QJsonObject tool;
        tool["name"] = MCP_TOOL_KEYBOARD_PRESS_KEY;
        tool["description"] = "Press or release a keyboard key on the target computer. Accepts a Qt key code (integer) or a key name (string). Common names: A-Z, 0-9, Enter/Return, Escape, Tab, Backspace, Delete, Space, Up, Down, Left, Right, Home, End, PageUp, PageDown, Insert, F1-F12, Shift, Control, Alt, Meta/Super. Modifiers are a bitmask: 1=Shift, 2=Ctrl, 4=Alt, 8=Meta/Win.";

        QJsonObject schema;
        schema["type"] = "object";
        QJsonObject props;
        props["key"] = QJsonObject{{"type", "string"}, {"description", "Qt key code (integer) or key name (string, e.g. 'A', 'Enter', 'Escape', 'Tab', 'F1', 'Control', 'Shift', 'Alt')"}};
        props["modifiers"] = QJsonObject{{"type", "integer"}, {"description", "Qt::KeyboardModifiers bitfield, as KeyboardManager expects: Shift=33554432 (0x02000000), Ctrl=67108864 (0x04000000), Alt=134217728 (0x08000000), Meta/Win=268435456 (0x10000000); OR them together. (Not 1/2/4/8.)"}, {"default", 0}};
        props["isKeyDown"] = QJsonObject{{"type", "boolean"}, {"description", "true = press, false = release"}, {"default", true}};
        props["side"] = QJsonObject{{"type", "string"}, {"description", "Which side of the keyboard for modifier keys: 'left' or 'right'. Only applies to Shift, Ctrl, Alt keys."}, {"enum", QJsonArray{"left", "right"}}};
        props["autoRelease"] = QJsonObject{{"type", "boolean"}, {"description", "If true (default), auto-release the key after press. Set false to hold the key (useful for modifier combos)."}, {"default", true}};
        schema["properties"] = props;
        schema["required"] = QJsonArray{"key"};
        tool["inputSchema"] = schema;
        tools.append(tool);
    }

    {
        QJsonObject tool;
        tool["name"] = MCP_TOOL_KEYBOARD_TYPE_TEXT;
        tool["description"] = "Type a string of text on the target computer. The text will be pasted using keyboard emulation.";

        QJsonObject schema;
        schema["type"] = "object";
        QJsonObject props;
        props["text"] = QJsonObject{{"type", "string"}, {"description", "Text to type on the target computer"}};
        schema["properties"] = props;
        schema["required"] = QJsonArray{"text"};
        tool["inputSchema"] = schema;
        tools.append(tool);
    }

    {
        QJsonObject tool;
        tool["name"] = MCP_TOOL_KEYBOARD_SEND_KEYS;
        tool["description"] = "Send keystrokes using AutoHotkey-like syntax. Examples: \"Hello World\", \"^c\" (Ctrl+C), \"!{Tab}\" (Alt+Tab), \"{Enter}\", \"#r\" (Win+R). See AutoHotkey Send documentation for full syntax.";

        QJsonObject schema;
        schema["type"] = "object";
        QJsonObject props;
        props["keys"] = QJsonObject{{"type", "string"}, {"description", "Keystroke sequence in AutoHotkey-like syntax"}};
        schema["properties"] = props;
        schema["required"] = QJsonArray{"keys"};
        tool["inputSchema"] = schema;
        tools.append(tool);
    }

    {
        QJsonObject tool;
        tool["name"] = MCP_TOOL_KEYBOARD_FUNCTION_KEY;
        tool["description"] = "Send a function key (F1-F12) to the target computer.";

        QJsonObject schema;
        schema["type"] = "object";
        QJsonObject props;
        props["key"] = QJsonObject{{"type", "string"}, {"description", "Function key to send"}, {"enum", QJsonArray{"F1", "F2", "F3", "F4", "F5", "F6", "F7", "F8", "F9", "F10", "F11", "F12"}}};
        schema["properties"] = props;
        schema["required"] = QJsonArray{"key"};
        tool["inputSchema"] = schema;
        tools.append(tool);
    }

    {
        QJsonObject tool;
        tool["name"] = MCP_TOOL_KEYBOARD_CTRL_ALT_DEL;
        tool["description"] = "Send the Ctrl+Alt+Del key combination to the target computer (equivalent to pressing Ctrl+Alt+Delete).";

        QJsonObject schema;
        schema["type"] = "object";
        schema["properties"] = QJsonObject();
        schema["required"] = QJsonArray();
        tool["inputSchema"] = schema;
        tools.append(tool);
    }

    {
        QJsonObject tool;
        tool["name"] = MCP_TOOL_KEYBOARD_SET_LAYOUT;
        tool["description"] = "Switch the keyboard layout used by Openterface for the target computer. Layout names depend on the loaded keyboard layout files (e.g., \"us\", \"de\", \"fr\", \"jp\").";

        QJsonObject schema;
        schema["type"] = "object";
        QJsonObject props;
        props["layout"] = QJsonObject{{"type", "string"}, {"description", "Keyboard layout name (e.g., \"us\", \"de\", \"fr\", \"jp\")"}};
        schema["properties"] = props;
        schema["required"] = QJsonArray{"layout"};
        tool["inputSchema"] = schema;
        tools.append(tool);
    }

    // ---- Screen Capture Tools ----
    {
        QJsonObject tool;
        tool["name"] = MCP_TOOL_CAPTURE_SCREEN;
        tool["description"] = "Capture the current screen from the target computer via the video input. Returns a JPEG image encoded in base64.";

        QJsonObject schema;
        schema["type"] = "object";
        QJsonObject props;
        props["quality"] = QJsonObject{{"type", "integer"}, {"description", "JPEG quality (1-100)"}, {"default", 90}, {"minimum", 1}, {"maximum", 100}};
        schema["properties"] = props;
        schema["required"] = QJsonArray();
        tool["inputSchema"] = schema;
        tools.append(tool);
    }

    {
        QJsonObject tool;
        tool["name"] = MCP_TOOL_CAPTURE_LAST_IMAGE;
        tool["description"] = "Retrieve the last captured/saved image file from the local pictures folder (Openterface screenshots). Returns a JPEG/PNG image encoded in base64.";

        QJsonObject schema;
        schema["type"] = "object";
        schema["properties"] = QJsonObject();
        schema["required"] = QJsonArray();
        tool["inputSchema"] = schema;
        tools.append(tool);
    }

    // ---- USB Control Tools ----
    {
        QJsonObject tool;
        tool["name"] = MCP_TOOL_USB_SWITCH;
        tool["description"] = "Switch the USB connection between host (control computer) and target (controlled computer). Use this to ensure keyboard/mouse data is sent to the correct destination.";

        QJsonObject schema;
        schema["type"] = "object";
        QJsonObject props;
        props["target"] = QJsonObject{{"type", "string"}, {"description", "USB target: 'host' for control computer, 'target' for controlled computer"}, {"enum", QJsonArray{"host", "target"}}};
        schema["properties"] = props;
        schema["required"] = QJsonArray{"target"};
        tool["inputSchema"] = schema;
        tools.append(tool);
    }

    // ---- Screen Analysis Tools ----
    {
        QJsonObject tool;
        tool["name"] = MCP_TOOL_SCREEN_TO_MARKDOWN;
        tool["description"] = "Capture the target screen and convert it to a structured Markdown representation with OCR-detected text and UI element locations. Returns coordinates (0-4096 range) for all detected elements, making it easy for AI to find buttons, menus, and interactive elements without needing vision. For a text console (shell, boot log, BIOS text screen) pass mode='terminal', which reads the screen as lines of text and OCRs only the region that changed since the previous call. Requires Tesseract OCR to be installed and the feature to be enabled in Preferences -> MCP Server.";

        QJsonObject schema;
        schema["type"] = "object";
        QJsonObject props;
        props["detail_level"] = QJsonObject{{"type", "string"}, {"description", "Level of detail in output: 'basic' (only interactive elements) or 'detailed' (full breakdown with all text)"}, {"enum", QJsonArray{"basic", "detailed"}}, {"default", "detailed"}};
        props["mode"] = QJsonObject{{"type", "string"}, {"description", "Analysis mode: 'general' for a graphical UI (text and UI elements with coordinates), or 'terminal' for a text console (line-oriented text, differential OCR of the changed region only). Ignored by detail_level."}, {"enum", QJsonArray{"general", "terminal"}}, {"default", "general"}};
        schema["properties"] = props;
        schema["required"] = QJsonArray();
        tool["inputSchema"] = schema;
        tools.append(tool);
    }

    // ---- Cursor Detection ----
    {
        QJsonObject tool;
        tool["name"] = MCP_TOOL_DETECT_CURSOR;
        tool["description"] = "Detect whether the target terminal is waiting for user input by combining three independent signals: (1) cursor blink detection via temporal frame differencing — captures 5 frames at 350ms intervals and looks for a small region toggling on/off at a fixed position, (2) screen stability — measures total change ratio across frames to distinguish idle from active output, and (3) shell prompt detection via OCR on the bottom line. Returns cursor position (pixel and MCP coordinates), confidence, individual signal details, and a status: 'idle' (terminal waiting for input), 'likely_idle' (screen stable but cursor blink or prompt not confirmed), 'outputting' (content still flowing), or 'unknown'. Best used after running a command to check if it has finished and the shell is ready for the next input.";

        QJsonObject schema;
        schema["type"] = "object";
        QJsonObject props;
        props["samples"] = QJsonObject{{"type", "integer"}, {"description", "Number of frames to capture (minimum 3). 5 frames gives 4 diffs across 1.4s — enough to catch slow blink rates (up to ~2s period). More = higher confidence but slower."}, {"default", 5}, {"minimum", 3}, {"maximum", 8}};
        props["interval_ms"] = QJsonObject{{"type", "integer"}, {"description", "Milliseconds between frame captures. 350ms avoids synchronizing with typical blink periods (500ms, 1000ms, 1200ms)."}, {"default", 350}, {"minimum", 200}, {"maximum", 1000}};
        schema["properties"] = props;
        schema["required"] = QJsonArray();
        tool["inputSchema"] = schema;
        tools.append(tool);
    }

    // ---- Run Command and Wait ----
    {
        QJsonObject tool;
        tool["name"] = MCP_TOOL_RUN_COMMAND_AND_WAIT;
        tool["description"] = "Type a command in the terminal and wait until the terminal is idle (ready for next input). Combines keyboard_type_text + polling detect_cursor in a loop. Returns when terminal status is 'idle' or timeout is reached. Use this for long-running commands where you need to wait for completion before sending the next command.";

        QJsonObject schema;
        schema["type"] = "object";
        QJsonObject props;
        props["command"] = QJsonObject{{"type", "string"}, {"description", "Command text to type. A newline is appended automatically if not present."}};
        props["max_wait_ms"] = QJsonObject{{"type", "integer"}, {"description", "Maximum time to wait for terminal to become idle (milliseconds)."}, {"default", 30000}, {"minimum", 5000}, {"maximum", 120000}};
        props["poll_interval_ms"] = QJsonObject{{"type", "integer"}, {"description", "Time between detect_cursor polls (milliseconds)."}, {"default", 2000}, {"minimum", 500}, {"maximum", 10000}};
        props["initial_delay_ms"] = QJsonObject{{"type", "integer"}, {"description", "Delay after typing command before first poll (lets output start)."}, {"default", 1500}, {"minimum", 0}, {"maximum", 10000}};
        props["samples"] = QJsonObject{{"type", "integer"}, {"description", "Frames per detect_cursor call."}, {"default", 5}, {"minimum", 3}, {"maximum", 8}};
        props["detect_interval_ms"] = QJsonObject{{"type", "integer"}, {"description", "Interval between frames in detect_cursor."}, {"default", 350}, {"minimum", 200}, {"maximum", 1000}};
        schema["properties"] = props;
        schema["required"] = QJsonArray{"command"};
        tool["inputSchema"] = schema;
        tools.append(tool);
    }

    // ---- Screen Diff ----
    {
        QJsonObject tool;
        tool["name"] = MCP_TOOL_SCREEN_DIFF;
        tool["description"] = "Differential screen analysis — returns WHAT CHANGED on screen since the last capture, not a full description of what IS on screen. MUCH cheaper and more accurate than capture_screen for iterative navigation tasks (BIOS menus, terminal output). The report includes: (1) a BEFORE/AFTER text diff of the changed region, (2) the text currently highlighted/selected (BIOS reverse-video detection with foreground and background colors), and (3) the change ratio. Use this INSTEAD of capture_screen when navigating menus or monitoring terminal output — it tells you exactly what changed without requiring vision. No arguments.";

        QJsonObject schema;
        schema["type"] = "object";
        schema["properties"] = QJsonObject();
        schema["required"] = QJsonArray();
        tool["inputSchema"] = schema;
        tools.append(tool);
    }

    // ---- Navigate to Menu Item ----
    {
        QJsonObject tool;
        tool["name"] = MCP_TOOL_NAVIGATE_TO_MENU_ITEM;
        tool["description"] = "Navigate through a BIOS/TextUI menu to a SPECIFIC item by pressing an arrow key until that item is highlighted. Handles the press-and-verify loop for you using BIOS reverse-video detection. Use this INSTEAD of manually doing repeated press_key+screen_diff when moving to a known menu item. Args: target (string, REQUIRED — the menu item text to navigate to, e.g. \"ACPI Settings\"), direction (string, optional: \"up\", \"down\", \"left\", or \"right\", default \"down\"), max_steps (int, optional: max key presses before giving up, default 30). Returns success + the highlighted item text when reached, or a clear failure message if not found.";

        QJsonObject schema;
        schema["type"] = "object";
        QJsonObject props;
        props["target"] = QJsonObject{{"type", "string"}, {"description", "The menu item text to navigate to (e.g., \"Advanced\", \"ACPI Settings\", \"Boot\")"}};
        props["direction"] = QJsonObject{{"type", "string"}, {"description", "Arrow key direction to press: up, down, left, or right"}, {"enum", QJsonArray{"up", "down", "left", "right"}}, {"default", "down"}};
        props["max_steps"] = QJsonObject{{"type", "integer"}, {"description", "Maximum number of key presses before giving up"}, {"default", 30}, {"minimum", 1}, {"maximum", 200}};
        schema["properties"] = props;
        schema["required"] = QJsonArray{"target"};
        tool["inputSchema"] = schema;
        tools.append(tool);
    }

    // ---- Script Execution ----
    {
        QJsonObject tool;
        tool["name"] = MCP_TOOL_EXECUTE_SCRIPT;
        tool["description"] = "Execute a script using the built-in AutoHotkey-like scripting engine. Supports commands like: Click, MouseMove, Send, Sleep, Scroll, FullScreenCapture, AreaScreenCapture, SetCapsLockState, SetNumLockState, SetScrollLockState.";

        QJsonObject schema;
        schema["type"] = "object";
        QJsonObject props;
        props["script"] = QJsonObject{{"type", "string"}, {"description", "Script text in AutoHotkey-like syntax"}};
        schema["properties"] = props;
        schema["required"] = QJsonArray{"script"};
        tool["inputSchema"] = schema;
        tools.append(tool);
    }

    // ---- Script Validation ----
    {
        QJsonObject tool;
        tool["name"] = MCP_TOOL_VALIDATE_SCRIPT;
        tool["description"] = "Validate an AutoHotkey-like script without executing it. Returns detailed information about syntax errors, invalid commands, and parameter issues.";

        QJsonObject schema;
        schema["type"] = "object";
        QJsonObject props;
        props["script"] = QJsonObject{{"type", "string"}, {"description", "Script text to validate"}};
        schema["properties"] = props;
        schema["required"] = QJsonArray{"script"};
        tool["inputSchema"] = schema;
        tools.append(tool);
    }

    // ---- Firmware Tools ----
    {
        QJsonObject tool;
        tool["name"] = MCP_TOOL_FIRMWARE_CHECK;
        tool["description"] = "Check the video chip firmware version against the latest published release. Reports the current version, the latest version and whether an update is available. Downloads the latest firmware binary into memory as a side effect.";

        QJsonObject schema;
        schema["type"] = "object";
        schema["properties"] = QJsonObject();
        schema["required"] = QJsonArray();
        tool["inputSchema"] = schema;
        tools.append(tool);
    }

    {
        QJsonObject tool;
        tool["name"] = MCP_TOOL_FIRMWARE_UPDATE;
        tool["description"] = "Update the video chip firmware. Without arguments it updates to the latest published release; pass file=<absolute path to .bin> to flash a local image (version check bypassed). Stops all video/HID/serial activity, writes the firmware EEPROM and blocks until the write completes (up to 5 minutes). After success the app must be restarted and the device fully power-cycled (host USB power AND target power); video and control are dead until then.";

        QJsonObject schema;
        schema["type"] = "object";
        QJsonObject props;
        props["force"] = QJsonObject{{"type", "boolean"}, {"description", "Re-flash even if the device already reports the latest version (default false)"}};
        props["file"] = QJsonObject{{"type", "string"}, {"description", "Absolute path to a local firmware .bin to write instead of the online latest release. Bypasses the version check; use with care."}};
        schema["properties"] = props;
        schema["required"] = QJsonArray();
        tool["inputSchema"] = schema;
        tools.append(tool);
    }

    // ---- EDID identity tools ----
    {
        QJsonObject tool;
        tool["name"] = MCP_TOOL_EDID_INFO;
        tool["description"] = "Read the EDID identity stored in the video chip EEPROM: display name (0xFC descriptor), serial string (0xFF), PNP manufacturer id, product code and 32-bit serial. This is the identity a target computer sees as 'the monitor', and the only per-unit identifier readable from the host. HID polling pauses for a few seconds while the image is read.";

        QJsonObject schema;
        schema["type"] = "object";
        schema["properties"] = QJsonObject();
        schema["required"] = QJsonArray();
        tool["inputSchema"] = schema;
        tools.append(tool);
    }

    {
        QJsonObject tool;
        tool["name"] = MCP_TOOL_EDID_SET;
        tool["description"] = "Write the EDID display name and/or serial string into the video chip EEPROM (same operation as Advanced -> Update Display Settings). Reads the image, saves a pre-write backup, applies the change, writes, then reads back and verifies. The device only presents the new EDID after a full power cycle (host USB power off/on); the app keeps running.";

        QJsonObject schema;
        schema["type"] = "object";
        QJsonObject props;
        QJsonObject nameProp;
        nameProp["type"] = "string";
        nameProp["description"] = "New display name, 1-13 printable ASCII characters. Omit to leave unchanged.";
        props["display_name"] = nameProp;
        QJsonObject serialProp;
        serialProp["type"] = "string";
        serialProp["description"] = "New serial string, 1-13 printable ASCII characters. Omit to leave unchanged.";
        props["serial_number"] = serialProp;
        schema["properties"] = props;
        schema["required"] = QJsonArray();
        tool["inputSchema"] = schema;
        tools.append(tool);
    }

    // ---- Device selection tools ----
    {
        QJsonObject tool;
        tool["name"] = MCP_TOOL_DEVICE_LIST;
        tool["description"] = "List the attached Openterface units (one entry per unit, the same list as Control -> Device): port_chain, label, edid_name (if learned), current, and which interfaces were found. All other tools act on the current unit; use device_select to change it.";
        QJsonObject schema;
        schema["type"] = "object";
        schema["properties"] = QJsonObject();
        schema["required"] = QJsonArray();
        tool["inputSchema"] = schema;
        tools.append(tool);
    }
    {
        QJsonObject tool;
        tool["name"] = MCP_TOOL_DEVICE_SELECT;
        tool["description"] = "Make another attached unit the current one (same operation as choosing it in Control -> Device): switches HID, serial, camera and audio. Pass exactly one of port_chain (from device_list) or name (an EDID display name already learned in this process). The unit's EDID name is re-read ~15 s after the switch.";
        QJsonObject schema;
        schema["type"] = "object";
        QJsonObject props;
        props["port_chain"] = QJsonObject{{"type", "string"}, {"description", "Port chain as listed by device_list, e.g. \"1-3\""}};
        props["name"] = QJsonObject{{"type", "string"}, {"description", "EDID display name, e.g. \"BRAIN-G3-KVM\" (must already be known: see device_list)"}};
        schema["properties"] = props;
        schema["required"] = QJsonArray();
        tool["inputSchema"] = schema;
        tools.append(tool);
    }

    // ---- Video backend tools ----
    {
        QJsonObject tool;
        tool["name"] = MCP_TOOL_VIDEO_BACKEND_GET;
        tool["description"] = "Report the multimedia backend used for the video stream: the backend actually decoding right now (active), the persisted preference (configured, used on the next launch), the list of supported values, and live stream stats: frame size as delivered to the pane (frame_width), the mode opened on the device (capture_width), the mode the target sends as reported over HID (signal_width), and whether frames and the stream are alive. Also reports capture_mode (\"auto\" = backend picks the largest mode, \"signal\" = capture at the target's mode).";
        QJsonObject schema;
        schema["type"] = "object";
        schema["properties"] = QJsonObject();
        schema["required"] = QJsonArray();
        tool["inputSchema"] = schema;
        tools.append(tool);
    }
    {
        QJsonObject tool;
        tool["name"] = MCP_TOOL_VIDEO_BACKEND_SET;
        tool["description"] = "Switch the video backend at runtime: \"ffmpeg\" or \"gstreamer\" on Linux/macOS, \"ffmpeg\" (DirectShow) or \"mediafoundation\" on Windows. Persists the choice for the next launch, recreates the backend handler and restarts capture on the same device, so no restart of the app is needed. Also accepts capture_mode: \"auto\" (default, the backend opens the largest mode the device offers, e.g. 1920x1080) or \"signal\" (open the mode the target actually sends, e.g. 1024x768, which avoids decoding the bridge's upscale). Also accepts mjpeg_decoder for the FFmpeg backend: \"auto\" (default: probe the Raspberry Pi V4L2 M2M hardware MJPEG decoder and keep it only while it sustains at least 90% of the incoming frame rate, otherwise fall back to TurboJPEG; the probe re-runs when the stream resolution changes), \"v4l2m2m\" (force hardware MJPEG decode via /dev/video10) or \"software\" (force TurboJPEG/CPU). Any argument may be sent alone; a capture_mode change restarts capture even when the backend stays the same. Values outside the supported list are rejected without touching the running capture, and a switch whose capture does not come back is rolled back to the previous backend. Switching takes a few seconds: poll video_backend_get afterwards to confirm frames are arriving again.";
        QJsonObject schema;
        schema["type"] = "object";
        QJsonObject props;
#ifdef Q_OS_WIN
        // Keep the advertised enum identical to what this platform can switch to;
        // a stale list makes well-behaved clients reject the valid values.
        props["backend"] = QJsonObject{{"type", "string"}, {"description", "Backend identifier to activate: \"ffmpeg\" (DirectShow) or \"mediafoundation\""},
                                       {"enum", QJsonArray{"ffmpeg", "mediafoundation"}}};
#else
        props["backend"] = QJsonObject{{"type", "string"}, {"description", "Backend identifier to activate: \"ffmpeg\" or \"gstreamer\""},
                                       {"enum", QJsonArray{"ffmpeg", "gstreamer"}}};
#endif
        props["capture_mode"] = QJsonObject{{"type", "string"},
            {"description", "Capture mode: \"auto\" (backend opens the largest mode the device offers) or \"signal\" (open the mode the target sends, as reported over HID). Optional; omit to leave the persisted setting untouched."},
            {"enum", QJsonArray{"auto", "signal"}}};
        props["mjpeg_decoder"] = QJsonObject{{"type", "string"},
            {"description", "FFmpeg MJPEG decoder mode: \"auto\" (probe Pi V4L2 M2M hardware decoder and keep it only while it keeps up with the incoming frame rate, otherwise use TurboJPEG; re-probed on resolution change), \"v4l2m2m\" (force hardware /dev/video10 decoder) or \"software\" (force TurboJPEG/CPU). Optional; omit to leave the persisted setting untouched."},
            {"enum", QJsonArray{"auto", "v4l2m2m", "software"}}};
        schema["properties"] = props;
        // Neither argument is mandatory on its own: backend changes the backend,
        // capture_mode changes the mode, and sending both does both.
        schema["required"] = QJsonArray();
        tool["inputSchema"] = schema;
        tools.append(tool);
    }

    // ---- Adaptive stream quality tools (old MS2109 + FFmpeg) ----
    {
        QJsonObject tool;
        tool["name"] = MCP_TOOL_VIDEO_ADAPTIVE_GET;
        tool["description"] = "Report the adaptive stream quality setting for old MS2109 devices (the 'Enable adaptive stream quality' switch in Preferences -> Video): configured (persisted preference, default true), active (whether the adaptive controller is running on the current stream), eligible (old MS2109 chip with the FFmpeg backend), env_override when OPENTERFACE_ADAPTIVE_STREAM forces on/off, current profile on the ladder, and the current capture mode. Adaptive streaming watches for structurally corrupt MJPEG frames and steps capture down 1080p30 -> 1080p20 -> 720p30, then probes back up to 1080p30 when the stream stays clean.";
        QJsonObject schema;
        schema["type"] = "object";
        schema["properties"] = QJsonObject();
        schema["required"] = QJsonArray();
        tool["inputSchema"] = schema;
        tools.append(tool);
    }
    {
        QJsonObject tool;
        tool["name"] = MCP_TOOL_VIDEO_ADAPTIVE_SET;
        tool["description"] = "Enable or disable adaptive stream quality at runtime (same as the 'Enable adaptive stream quality' checkbox in Preferences -> Video), and persist the choice for the next launch. Takes effect immediately without restarting the app: enabling starts the 1080p30 -> 1080p20 -> 720p30 fallback on an active 1080p30 stream; disabling stops adaptation and restores 1080p30 if the controller had downgraded capture. A change may pause video for about 1-2 s. Only affects old MS2109 devices using the FFmpeg backend; other chips and backends are untouched. OPENTERFACE_ADAPTIVE_STREAM=0/1 in the environment still overrides the stored setting.";
        QJsonObject schema;
        schema["type"] = "object";
        QJsonObject props;
        props["enabled"] = QJsonObject{{"type", "boolean"},
            {"description", "true to enable adaptive stream quality, false to disable it"}};
        schema["properties"] = props;
        schema["required"] = QJsonArray{"enabled"};
        tool["inputSchema"] = schema;
        tools.append(tool);
    }

    // ---- Built-in remote-access server tools (VNC / WebRTC / RustDesk) ----
    {
        QJsonObject tool;
        tool["name"] = MCP_TOOL_SERVER_STATUS;
        tool["description"] = "Report the status of the built-in remote-access servers: VNC (RFB), WebRTC and the RustDesk-compatible server. server=\"all\" returns every server; otherwise pass \"vnc\", \"webrtc\" or \"rustdesk\". VNC: running, port, bind address, clients, password, fps, encoding/encoder, hardware JPEG status, resolution and transfer statistics. WebRTC: state, port, access token / browser URL, codec, encoder, resolution, fps, bitrate, framesSent. RustDesk: running, port, local IP, clients, encoded width/height, fps, gop, quality, active codec/bitrate, active encoder (v4l2h264enc or openh264enc) and hardwareH264 setting, one-time/permanent password, relay registration state and device ID, framesSent.";
        QJsonObject schema;
        schema["type"] = "object";
        QJsonObject props;
        props["server"] = QJsonObject{{"type", "string"},
            {"description", "Server to query: \"all\" (default), \"vnc\", \"webrtc\" or \"rustdesk\""}};
        schema["properties"] = props;
        schema["required"] = QJsonArray();
        tool["inputSchema"] = schema;
        tools.append(tool);
    }
    {
        QJsonObject tool;
        tool["name"] = MCP_TOOL_SERVER_START;
        tool["description"] = "Start (or restart) one of the built-in remote-access servers so the target video can be viewed and controlled remotely. \"vnc\": any VNC client (RFB), hardware JPEG via the Raspberry Pi V4L2 M2M encoder when available (hardwareJpeg). \"webrtc\": browsers via the bundled WebRTC page (http://<bind>:<port>/?token=<token>), hardware H.264 via v4l2h264enc (hardwareH264). \"rustdesk\": official RustDesk clients connect directly to <ip>:<port> (default 21118) with the one-time or permanent password, or through a RustDesk ID/relay server (hbbs/hbbr) when relay=true; hardware H.264 via v4l2h264enc (hardwareH264). All servers stream the KVM capture and forward pointer/keyboard input to the target through the normal HID path. If a server is already running it is restarted. Omitted arguments use the saved Preferences values for this session only.";
        QJsonObject schema;
        schema["type"] = "object";
        QJsonObject props;
        props["server"] = QJsonObject{{"type", "string"},
            {"description", "Server to start: \"vnc\", \"webrtc\", \"rustdesk\" or \"all\""}};
        props["port"] = QJsonObject{{"type", "integer"},
            {"description", "TCP port to listen on (1-65535). Defaults: vnc 5900, webrtc 8090, rustdesk 21118"}};
        props["password"] = QJsonObject{{"type", "string"},
            {"description", "VNC password (max 8 characters are used; empty disables auth) or RustDesk permanent password (empty = one-time password only)"}};
        props["fps"] = QJsonObject{{"type", "integer"},
            {"description", "Frame rate in frames per second (1-60)"}};
        props["encoding"] = QJsonObject{{"type", "string"},
            {"description", "VNC preferred encoding: auto, tight, zrle, zlib, hextile or raw"}};
        props["hardwareJpeg"] = QJsonObject{{"type", "boolean"},
            {"description", "VNC: use the Raspberry Pi hardware JPEG encoder (/dev/video31) for Tight/JPEG updates"}};
        props["jpegQuality"] = QJsonObject{{"type", "integer"},
            {"description", "VNC: JPEG quality 1-95 for hardware-encoded Tight updates"}};
        props["mjpegDecoder"] = QJsonObject{{"type", "string"},
            {"description", "Camera / VNC: MJPEG decoder mode: auto (probe hardware, fall back to software), v4l2m2m (Raspberry Pi hardware /dev/video10) or software (TurboJPEG/CPU)"}};
        props["token"] = QJsonObject{{"type", "string"},
            {"description", "WebRTC: access token required by the browser page (empty = keep/generate)"}};
        props["width"] = QJsonObject{{"type", "integer"},
            {"description", "WebRTC: encoded width (160-3840). RustDesk: source width hint (0 = detect from camera)"}};
        props["height"] = QJsonObject{{"type", "integer"},
            {"description", "WebRTC: encoded height (120-2160). RustDesk: source height hint (0 = detect from camera)"}};
        props["bitrateKbps"] = QJsonObject{{"type", "integer"},
            {"description", "WebRTC: target video bitrate in kbit/s (100-50000, default 4000)"}};
        props["encoder"] = QJsonObject{{"type", "string"},
            {"description", "WebRTC video encoder: auto, h264 or vp8"}};
        props["hardwareH264"] = QJsonObject{{"type", "boolean"},
            {"description", "WebRTC / RustDesk: prefer the V4L2 hardware H.264 encoder (v4l2h264enc) when available (default true); false forces the software OpenH264 encoder"}};
        props["stun"] = QJsonObject{{"type", "string"},
            {"description", "WebRTC: STUN server (stun:host:port, empty disables)"}};
        props["quality"] = QJsonObject{{"type", "string"},
            {"description", "RustDesk image quality: low, balanced (default) or best"}};
        props["codec"] = QJsonObject{{"type", "string"},
            {"description", "RustDesk video codec: auto (default), h264, h265 or vp8"}};
        props["gop"] = QJsonObject{{"type", "integer"},
            {"description", "RustDesk keyframe interval in seconds (1-10, default 3)"}};
        props["relay"] = QJsonObject{{"type", "boolean"},
            {"description", "RustDesk: register with the ID server (hbbs) and allow relay (hbbr) connections"}};
        props["id_server"] = QJsonObject{{"type", "string"},
            {"description", "RustDesk: ID server address (host[:port], default port 21116)"}};
        props["relay_server"] = QJsonObject{{"type", "string"},
            {"description", "RustDesk: relay server address (host[:port], default port 21117; empty = from ID server)"}};
        props["key"] = QJsonObject{{"type", "string"},
            {"description", "RustDesk: relay key (hbbs -k)"}};
        props["device_id"] = QJsonObject{{"type", "string"},
            {"description", "RustDesk: requested device ID (empty = saved/generated ID)"}};
        props["stop_others"] = QJsonObject{{"type", "boolean"},
            {"description", "Stop the other servers after starting the requested one(s)"}};
        schema["properties"] = props;
        schema["required"] = QJsonArray{"server"};
        tool["inputSchema"] = schema;
        tools.append(tool);
    }
    {
        QJsonObject tool;
        tool["name"] = MCP_TOOL_SERVER_STOP;
        tool["description"] = "Stop the built-in remote-access server(s) (VNC, WebRTC and/or RustDesk) and disconnect all clients. Any held keys/buttons are released on the target.";
        QJsonObject schema;
        schema["type"] = "object";
        QJsonObject props;
        props["server"] = QJsonObject{{"type", "string"},
            {"description", "Server to stop: \"vnc\", \"webrtc\", \"rustdesk\" or \"all\" (default \"all\")"}};
        schema["properties"] = props;
        schema["required"] = QJsonArray();
        tool["inputSchema"] = schema;
        tools.append(tool);
    }

    // ---- Remote client (viewer) tools: connect the host app to a remote desktop ----
    {
        QJsonObject tool;
        tool["name"] = MCP_TOOL_CLIENT_STATUS;
        tool["description"] = "Report the status of the remote client (viewer) session: whether the app is connected to a remote VNC / WebRTC / RustDesk peer, its state, host, port, remote desktop name, frame size, update/frame counters and last error. While connected, remote frames are shown in the main window, capture_screen returns the remote screen, and mouse_*/keyboard_* tools are routed to the remote peer.";
        QJsonObject schema;
        schema["type"] = "object";
        schema["properties"] = QJsonObject();
        schema["required"] = QJsonArray();
        tool["inputSchema"] = schema;
        tools.append(tool);
    }
    {
        QJsonObject tool;
        tool["name"] = MCP_TOOL_CLIENT_CONNECT;
        tool["description"] = "Connect the app as a client (viewer) to a remote desktop and take over the main window display and input routing. \"vnc\": standard RFB 3.8 servers (Tight/JPEG, ZRLE, Zlib, Hextile, Raw, CopyRect) with optional VncAuth password. While connected, local mouse/keyboard and the mouse_*/keyboard_* MCP tools are forwarded to the remote server instead of the local USB KVM target, and capture_screen shows the remote screen. Use client_disconnect to return to the local KVM preview and HID control.";
        QJsonObject schema;
        schema["type"] = "object";
        QJsonObject props;
        props["type"] = QJsonObject{{"type", "string"},
            {"description", "Client protocol: \"vnc\" (default), \"webrtc\" or \"rustdesk\""}};
        props["host"] = QJsonObject{{"type", "string"},
            {"description", "Remote server host name or IP address"}};
        props["port"] = QJsonObject{{"type", "integer"},
            {"description", "Remote server TCP port (defaults: vnc 5900, webrtc 8090, rustdesk 21118)"}};
        props["password"] = QJsonObject{{"type", "string"},
            {"description", "VNC password for VncAuth (max 8 characters used); RustDesk permanent password; empty for none"}};
        props["token"] = QJsonObject{{"type", "string"},
            {"description", "WebRTC access token (optional)"}};
        schema["properties"] = props;
        schema["required"] = QJsonArray{"host"};
        tool["inputSchema"] = schema;
        tools.append(tool);
    }
    {
        QJsonObject tool;
        tool["name"] = MCP_TOOL_CLIENT_DISCONNECT;
        tool["description"] = "Disconnect the active remote client (viewer) session and restore the local USB KVM preview, capture_screen and HID input routing. Any held remote keys/buttons are released.";
        QJsonObject schema;
        schema["type"] = "object";
        schema["properties"] = QJsonObject();
        schema["required"] = QJsonArray();
        tool["inputSchema"] = schema;
        tools.append(tool);
    }

    return tools;
}

// ---------------------------------------------------------------------------
// tools/call — dispatch to the right handler
// ---------------------------------------------------------------------------
QJsonObject McpToolHandler::callTool(const QString& name, const QJsonObject& arguments)
{
    if (name == MCP_TOOL_MOUSE_MOVE_ABSOLUTE)      return toolMouseMoveAbsolute(arguments);
    if (name == MCP_TOOL_MOUSE_CLICK)               return toolMouseClick(arguments);
    if (name == MCP_TOOL_MOUSE_MOVE_RELATIVE)        return toolMouseMoveRelative(arguments);
    if (name == MCP_TOOL_MOUSE_SCROLL)               return toolMouseScroll(arguments);
    if (name == MCP_TOOL_KEYBOARD_PRESS_KEY)         return toolKeyboardPressKey(arguments);
    if (name == MCP_TOOL_KEYBOARD_TYPE_TEXT)         return toolKeyboardTypeText(arguments);
    if (name == MCP_TOOL_KEYBOARD_SEND_KEYS)         return toolKeyboardSendKeys(arguments);
    if (name == MCP_TOOL_KEYBOARD_FUNCTION_KEY)      return toolKeyboardFunctionKey(arguments);
    if (name == MCP_TOOL_KEYBOARD_CTRL_ALT_DEL)      return toolKeyboardCtrlAltDel(arguments);
    if (name == MCP_TOOL_KEYBOARD_SET_LAYOUT)        return toolKeyboardSetLayout(arguments);
    if (name == MCP_TOOL_CAPTURE_SCREEN)             return toolCaptureScreen(arguments);
    if (name == MCP_TOOL_CAPTURE_LAST_IMAGE)         return toolCaptureLastImage(arguments);
    if (name == MCP_TOOL_EXECUTE_SCRIPT)             return toolExecuteScript(arguments);
    if (name == MCP_TOOL_VALIDATE_SCRIPT)             return toolValidateScript(arguments);
    if (name == MCP_TOOL_SYSTEM_STATUS)              return toolSystemStatus(arguments);
    if (name == MCP_TOOL_USB_SWITCH)                 return toolUsbSwitch(arguments);
    if (name == MCP_TOOL_SCREEN_TO_MARKDOWN)         return toolScreenToMarkdown(arguments);
    if (name == MCP_TOOL_DETECT_CURSOR)              return toolDetectCursor(arguments);
    if (name == MCP_TOOL_RUN_COMMAND_AND_WAIT)       return toolRunCommandAndWait(arguments);
    if (name == MCP_TOOL_FIRMWARE_CHECK)             return toolFirmwareCheck(arguments);
    if (name == MCP_TOOL_FIRMWARE_UPDATE)            return toolFirmwareUpdate(arguments);
    if (name == MCP_TOOL_SCREEN_DIFF)                return toolScreenDiff(arguments);
    if (name == MCP_TOOL_NAVIGATE_TO_MENU_ITEM)      return toolNavigateToMenuItem(arguments);
    if (name == MCP_TOOL_EDID_INFO)                  return toolEdidInfo(arguments);
    if (name == MCP_TOOL_EDID_SET)                   return toolEdidSet(arguments);
    if (name == MCP_TOOL_DEVICE_LIST)                return toolDeviceList(arguments);
    if (name == MCP_TOOL_DEVICE_SELECT)              return toolDeviceSelect(arguments);
    if (name == MCP_TOOL_VIDEO_BACKEND_GET)          return toolVideoBackendGet(arguments);
    if (name == MCP_TOOL_VIDEO_BACKEND_SET)          return toolVideoBackendSet(arguments);
    if (name == MCP_TOOL_VIDEO_ADAPTIVE_GET)         return toolVideoAdaptiveGet(arguments);
    if (name == MCP_TOOL_VIDEO_ADAPTIVE_SET)         return toolVideoAdaptiveSet(arguments);
    if (name == MCP_TOOL_SERVER_STATUS)              return toolServerStatus(arguments);
    if (name == MCP_TOOL_SERVER_START)               return toolServerStart(arguments);
    if (name == MCP_TOOL_SERVER_STOP)                return toolServerStop(arguments);
    if (name == MCP_TOOL_CLIENT_STATUS)              return toolClientStatus(arguments);
    if (name == MCP_TOOL_CLIENT_CONNECT)             return toolClientConnect(arguments);
    if (name == MCP_TOOL_CLIENT_DISCONNECT)          return toolClientDisconnect(arguments);

    return errorResult("Unknown tool: " + name);
}

// ==========================================================================
// Mouse Tool Implementations
// ==========================================================================

QJsonObject McpToolHandler::toolMouseMoveAbsolute(const QJsonObject& args)
{
    QJsonObject result = SharedToolExecutor::instance().mouseMoveAbsolute(args);
    if (result.contains("error")) {
        return errorResult(result["error"].toString());
    }
    int x = result["x"].toInt();
    int y = result["y"].toInt();
    return textResult(QString("Mouse moved to absolute position (%1, %2)").arg(x).arg(y));
}

QJsonObject McpToolHandler::toolMouseClick(const QJsonObject& args)
{
    QJsonObject result = SharedToolExecutor::instance().mouseClick(args);
    if (result.contains("error")) {
        return errorResult(result["error"].toString());
    }
    int count = result["count"].toInt();
    int x = result["x"].toInt();
    int y = result["y"].toInt();
    return textResult(QString("Mouse %1-click at (%2, %3)").arg(count).arg(x).arg(y));
}

QJsonObject McpToolHandler::toolMouseMoveRelative(const QJsonObject& args)
{
    int dx = args.value("dx").toInt();
    int dy = args.value("dy").toInt();

    MouseManager& mm = HostManager::getInstance().getMouseManager();
    mm.handleRelativeMouseAction(dx, dy, 0, 0);

    // Add delay to allow CH32V208 to process the command
    QThread::msleep(30);

    return textResult(QString("Mouse moved relative by (%1, %2)").arg(dx).arg(dy));
}

QJsonObject McpToolHandler::toolMouseScroll(const QJsonObject& args)
{
    QString direction = args.value("direction").toString();
    int lines = args.value("lines").toInt(1);

    int dir = (direction == "up") ? 1 : -1;

    MouseManager& mm = HostManager::getInstance().getMouseManager();
    mm.scrollWheel(dir, lines);

    return textResult(QString("Scrolled %1 %2 lines").arg(direction).arg(lines));
}

// ==========================================================================
// Keyboard Tool Implementations
// ==========================================================================

static int resolveKey(const QJsonValue& keyArg)
{
    if (keyArg.isDouble()) {
        return keyArg.toInt();
    }
    QString name = keyArg.toString().toUpper();
    if (name.isEmpty()) {
        return 0;
    }
    static const QMap<QString, int> keyNameMap = {
        {"ENTER", Qt::Key_Return}, {"RETURN", Qt::Key_Return},
        {"ESCAPE", Qt::Key_Escape}, {"ESC", Qt::Key_Escape},
        {"TAB", Qt::Key_Tab},
        {"BACKSPACE", Qt::Key_Backspace},
        {"DELETE", Qt::Key_Delete},
        {"SPACE", Qt::Key_Space},
        {"UP", Qt::Key_Up}, {"DOWN", Qt::Key_Down},
        {"LEFT", Qt::Key_Left}, {"RIGHT", Qt::Key_Right},
        {"HOME", Qt::Key_Home}, {"END", Qt::Key_End},
        {"PAGEUP", Qt::Key_PageUp}, {"PAGEDOWN", Qt::Key_PageDown},
        {"INSERT", Qt::Key_Insert},
        {"PRINT", Qt::Key_Print}, {"PRINTSCREEN", Qt::Key_Print},
        {"PAUSE", Qt::Key_Pause}, {"BREAK", Qt::Key_Pause},
        {"MENU", Qt::Key_Menu}, {"CONTEXTMENU", Qt::Key_Menu},
        {"CAPSLOCK", Qt::Key_CapsLock}, {"CAPS", Qt::Key_CapsLock},
        {"NUMLOCK", Qt::Key_NumLock},
        {"SCROLLLOCK", Qt::Key_ScrollLock},
        {"F1", Qt::Key_F1}, {"F2", Qt::Key_F2}, {"F3", Qt::Key_F3},
        {"F4", Qt::Key_F4}, {"F5", Qt::Key_F5}, {"F6", Qt::Key_F6},
        {"F7", Qt::Key_F7}, {"F8", Qt::Key_F8}, {"F9", Qt::Key_F9},
        {"F10", Qt::Key_F10}, {"F11", Qt::Key_F11}, {"F12", Qt::Key_F12},
        {"F13", Qt::Key_F13}, {"F14", Qt::Key_F14}, {"F15", Qt::Key_F15},
        {"SHIFT", Qt::Key_Shift},
        {"CONTROL", Qt::Key_Control}, {"CTRL", Qt::Key_Control},
        {"ALT", Qt::Key_Alt}, {"ALTGR", Qt::Key_AltGr},
        {"META", Qt::Key_Meta}, {"SUPER", Qt::Key_Meta}, {"WIN", Qt::Key_Meta},
        {"COMMAND", Qt::Key_Meta},
    };
    if (keyNameMap.contains(name)) {
        return keyNameMap[name];
    }
    if (name.length() == 1) {
        QChar c = name[0];
        if (c.isLetter()) {
            return Qt::Key_A + (c.toUpper().unicode() - 'A');
        }
        if (c.isDigit()) {
            return Qt::Key_0 + (c.unicode() - '0');
        }
    }
    return 0;
}

QJsonObject McpToolHandler::toolKeyboardPressKey(const QJsonObject& args)
{
    QJsonValue keyArg = args.value("key");
    int keyCode = resolveKey(keyArg);

    if (keyArg.isString() && keyCode == 0) {
        return errorResult("Unknown key name: " + keyArg.toString());
    }

    int modifiers = args.value("modifiers").toInt(0);
    bool isKeyDown = args.value("isKeyDown").toBool(true);
    bool autoRelease = args.value("autoRelease").toBool(true);

    // Extract the "side" parameter if present
    QString side = args.value("side").toString(""); // empty string by default
    unsigned int nativeVirtualKey = 0;

    // Map side parameter to nativeVirtualKey values
    // Windows virtual key codes for left/right modifiers
    if (!side.isEmpty()) {
        if (keyCode == Qt::Key_Shift) {
            if (side == "left") {
                nativeVirtualKey = 0xA0; // VK_LSHIFT
            } else if (side == "right") {
                nativeVirtualKey = 0xA1; // VK_RSHIFT
            }
        } else if (keyCode == Qt::Key_Control) {
            if (side == "left") {
                nativeVirtualKey = 0xA2; // VK_LCONTROL
            } else if (side == "right") {
                nativeVirtualKey = 0xA3; // VK_RCONTROL
            }
        } else if (keyCode == Qt::Key_Alt || keyCode == Qt::Key_AltGr) {
            if (side == "left") {
                nativeVirtualKey = 0xA4; // VK_LMENU
            } else if (side == "right") {
                nativeVirtualKey = 0xA5; // VK_RMENU
            }
        }
    }

    // DIAGNOSTIC: Check serial port state
    SerialPortManager& spm = SerialPortManager::getInstance();
    fprintf(stderr, "[MCP-DIAG] toolKeyboardPressKey: keyCode=%d (0x%x) modifiers=%d (0x%x) side='%s' nativeVirtualKey=0x%x\n",
            keyCode, keyCode, modifiers, modifiers, side.toUtf8().constData(), nativeVirtualKey);
    fflush(stderr);
    qWarning() << "[MCP] SerialPortManager ready:" << spm.isPortReady()
               << "isOpen:" << spm.isPortOpen()
               << "portPath:" << spm.getCurrentSerialPortPath();

    HostManager::getInstance().handleKeyboardAction(keyCode, modifiers, isKeyDown, nativeVirtualKey);

    // Add delay to allow CH32V208 to process the command
    QThread::msleep(30);

    // Auto-release: if key was pressed and autoRelease is true, send release after short delay
    if (isKeyDown && autoRelease) {
        QThread::msleep(50); // 50ms hold time for target to register
        HostManager::getInstance().handleKeyboardAction(keyCode, modifiers, false, nativeVirtualKey);
        QThread::msleep(30);
    }

    QString keyName = keyArg.isString() ? keyArg.toString().toUpper() : QString::number(keyCode);
    QString sideStr = !side.isEmpty() ? QString(", side=%1").arg(side) : "";
    QString actionStr = isKeyDown ? (autoRelease ? "pressed+released" : "pressed") : "released";
    return textResult(QString("Key %1 (name=%2, code=%3, mods=%4%5)")
                     .arg(actionStr)
                     .arg(keyName).arg(keyCode).arg(modifiers).arg(sideStr));
}

// Convenience method: send Enter key as press+release atomically
QJsonObject McpToolHandler::toolKeyboardEnterKey()
{
    HostManager& hm = HostManager::getInstance();
    // Press Enter (Qt::Key_Return = 16777220)
    hm.handleKeyboardAction(Qt::Key_Return, 0, true);
    QThread::msleep(10);
    // Release Enter
    hm.handleKeyboardAction(Qt::Key_Return, 0, false);
    return textResult("Enter key pressed and released");
}

QJsonObject McpToolHandler::toolKeyboardTypeText(const QJsonObject& args)
{
    QString text = args.value("text").toString();

    {
        SerialPortManager& spm = SerialPortManager::getInstance();
        qCDebug(log_server_mcp_tool) << "toolKeyboardTypeText:" << text
                                << "thread" << QThread::currentThreadId()
                                << "serial ready" << spm.isPortReady()
                                << "open" << spm.isPortOpen()
                                << "path" << spm.getCurrentSerialPortPath();
    }

    QJsonObject result = SharedToolExecutor::instance().typeTextCommand(args);
    if (result.contains("error")) {
        return errorResult(result["error"].toString());
    }
    int chars = result["chars_typed"].toInt();
    return textResult(QString("Typed text (%1 chars): %2").arg(chars).arg(text));
}

QJsonObject McpToolHandler::toolKeyboardSendKeys(const QJsonObject& args)
{
    QString keys = args.value("keys").toString();
    if (keys.isEmpty()) {
        return errorResult("Empty keystroke sequence");
    }

    // Use the script engine: create a "Send" command and route through Lexer/Parser/ScriptRunner
    QString script = QString("Send \"%1\"").arg(keys);

    // Lex & Parse
    Lexer lexer;
    lexer.setSource(script.toStdString());
    std::vector<Token> tokens = lexer.tokenize();

    Parser parser(tokens);
    std::unique_ptr<ASTNode> tree = parser.parse();

    if (!tree) {
        return errorResult("Failed to parse keystroke sequence");
    }

    // Execute via ScriptRunner
    if (m_scriptRunner) {
        switch (runTreeAndWait(m_scriptRunner, std::move(tree), 30000)) {
        case ScriptRunWait::Success:
            return textResult("Keystroke sequence executed successfully");
        case ScriptRunWait::Timeout:
            return errorResult("Keystroke sequence execution timed out after 30s");
        case ScriptRunWait::Failed:
        default:
            return errorResult("Keystroke sequence execution failed");
        }
    }

    return errorResult("ScriptRunner not available");
}

QJsonObject McpToolHandler::toolKeyboardFunctionKey(const QJsonObject& args)
{
    QString key = args.value("key").toString().toUpper();

    static const QMap<QString, int> functionKeyMap = {
        {"F1", Qt::Key_F1}, {"F2", Qt::Key_F2}, {"F3", Qt::Key_F3},
        {"F4", Qt::Key_F4}, {"F5", Qt::Key_F5}, {"F6", Qt::Key_F6},
        {"F7", Qt::Key_F7}, {"F8", Qt::Key_F8}, {"F9", Qt::Key_F9},
        {"F10", Qt::Key_F10}, {"F11", Qt::Key_F11}, {"F12", Qt::Key_F12},
    };

    if (!functionKeyMap.contains(key)) {
        return errorResult("Invalid function key: " + key);
    }

    int keyCode = functionKeyMap[key];
    HostManager::getInstance().handleFunctionKey(keyCode, 0);

    return textResult("Sent " + key);
}

QJsonObject McpToolHandler::toolKeyboardCtrlAltDel(const QJsonObject& args)
{
    Q_UNUSED(args);
    HostManager::getInstance().sendCtrlAltDel();
    return textResult("Sent Ctrl+Alt+Del");
}

QJsonObject McpToolHandler::toolKeyboardSetLayout(const QJsonObject& args)
{
    QString layout = args.value("layout").toString();
    if (layout.isEmpty()) {
        return errorResult("Layout name is empty");
    }

    HostManager::getInstance().setKeyboardLayout(layout);
    return textResult("Keyboard layout set to: " + layout);
}

// ==========================================================================
// Screen Capture Tool Implementations
// ==========================================================================

QJsonObject McpToolHandler::toolCaptureScreen(const QJsonObject& args)
{
    int quality = args.value("quality").toInt(90);
    quality = qBound(1, quality, 100);

    // Get the current frame via shared executor
    QImage frame = SharedToolExecutor::instance().captureFrame();
    if (frame.isNull()) {
        return errorResult("No frame available from camera");
    }

    // Encode as JPEG
    QBuffer buffer;
    buffer.open(QIODevice::WriteOnly);
    if (!frame.save(&buffer, "JPEG", quality)) {
        return errorResult("Failed to encode frame as JPEG");
    }

    QByteArray jpegData = buffer.data();
    buffer.close();

    QByteArray base64Data = jpegData.toBase64();

    QJsonObject content = McpProtocol::imageContent(base64Data, "image/jpeg");
    QJsonArray contents{ content };

    return McpProtocol::toolResult(contents);
}

QJsonObject McpToolHandler::toolCaptureLastImage(const QJsonObject& args)
{
    Q_UNUSED(args);

    // Find the newest image in the Openterface pictures folder
    QString picturesPath = QStandardPaths::writableLocation(QStandardPaths::PicturesLocation);
    if (picturesPath.isEmpty())
        picturesPath = QDir::homePath() + "/Pictures";
    QString folderPath = picturesPath + "/openterface";

    QDir dir(folderPath);
    if (!dir.exists()) {
        return errorResult("No captured images found. Use capture_screen first or take a screenshot.");
    }

    QFileInfoList files = dir.entryInfoList(
        QStringList() << "*.jpg" << "*.jpeg" << "*.png",
        QDir::Files, QDir::Time
    );

    if (files.isEmpty()) {
        return errorResult("No image files found in " + folderPath);
    }

    QString latestPath = files.first().absoluteFilePath();
    QFile file(latestPath);
    if (!file.open(QIODevice::ReadOnly)) {
        return errorResult("Could not open image file: " + latestPath);
    }

    QByteArray imageData = file.readAll();
    file.close();

    QByteArray base64Data = imageData.toBase64();

    // Determine mime type from extension
    QString suffix = files.first().suffix().toLower();
    QString mimeType = (suffix == "png") ? "image/png" : "image/jpeg";

    QJsonObject content = McpProtocol::imageContent(base64Data, mimeType);
    QJsonArray contents{ content };

    return McpProtocol::toolResult(contents);
}

// ==========================================================================
// Script Execution Tool
// ==========================================================================

QJsonObject McpToolHandler::toolExecuteScript(const QJsonObject& args)
{
    QString scriptText = args.value("script").toString();
    if (scriptText.isEmpty()) {
        return errorResult("Script text is empty");
    }

    // Lex & Parse
    Lexer lexer;
    lexer.setSource(scriptText.toStdString());
    std::vector<Token> tokens = lexer.tokenize();

    Parser parser(tokens);
    std::unique_ptr<ASTNode> tree = parser.parse();

    if (!tree) {
        return errorResult("Failed to parse script");
    }

    // Execute via ScriptRunner
    if (m_scriptRunner) {
        switch (runTreeAndWait(m_scriptRunner, std::move(tree), 60000)) {
        case ScriptRunWait::Success:
            return textResult("Script executed successfully");
        case ScriptRunWait::Timeout:
            return errorResult("Script execution timed out after 60s");
        case ScriptRunWait::Failed:
        default:
            return errorResult("Script execution failed");
        }
    }

    return errorResult("ScriptRunner not available");
}

// ==========================================================================
// Script Validation Tool
// ==========================================================================

QJsonObject McpToolHandler::toolValidateScript(const QJsonObject& args)
{
    QString scriptText = args.value("script").toString();

    // 1. Check if script is empty
    if (scriptText.isEmpty()) {
        return errorResult("Script text is empty");
    }

    // 2. Try to tokenize (catch lexer errors)
    try {
        Lexer lexer;
        lexer.setSource(scriptText.toStdString());
        std::vector<Token> tokens = lexer.tokenize();

        // 3. Try to parse (catch parser errors)
        Parser parser(tokens);
        std::unique_ptr<ASTNode> tree = parser.parse();

        if (!tree) {
            return errorResult("Failed to parse script: syntax error");
        }

        // 4. Return success with validation details
        QJsonObject result;
        result["valid"] = true;
        result["message"] = "Script validation successful";
        result["tokenCount"] = static_cast<qint64>(tokens.size());

        // Count commands in the AST
        int commandCount = 0;
        // Simple traversal to count CommandStatement nodes
        // This is a basic implementation - could be enhanced later
        if (auto statementList = dynamic_cast<StatementListNode*>(tree.get())) {
            for (const auto& stmt : statementList->getChildren()) {
                if (dynamic_cast<CommandStatementNode*>(stmt.get())) {
                    commandCount++;
                }
            }
        }
        result["commandCount"] = commandCount;

        return textResult(QJsonDocument(result).toJson(QJsonDocument::Compact));

    } catch (const std::exception& e) {
        // Catch lexer/parser errors
        QJsonObject result;
        result["valid"] = false;
        result["error"] = QString::fromStdString(e.what());
        return textResult(QJsonDocument(result).toJson(QJsonDocument::Compact));
    }
}

// ==========================================================================
// System Status Tool
// ==========================================================================

QJsonObject McpToolHandler::toolSystemStatus(const QJsonObject& args)
{
    Q_UNUSED(args);
    QJsonObject status;

    // --- MCP Server ---
    status["mcp_server"] = "running";

    // --- Serial Port / HID ---
    SerialPortManager& spm = SerialPortManager::getInstance();
    QString portPath = spm.getCurrentSerialPortPath();
    bool serialConnected = !portPath.isEmpty();

    QJsonObject serial;
    serial["connected"]    = serialConnected;
    serial["port_path"]    = portPath;
    serial["port_chain"]   = spm.getCurrentSerialPortChain();

    QString chipName;
    switch (spm.getCurrentChipType()) {
        case ChipType::CH9329:   chipName = "CH9329"; break;
        case ChipType::CH32V208: chipName = "CH32V208"; break;
        default:                 chipName = "unknown"; break;
    }
    serial["chip_type"] = chipName;
    status["serial"] = serial;

    // --- Unit identity (cached EDID display name; no HID traffic here) ---
    status["edid_name"] = edid::EdidIdentityCache::instance().currentDisplayName();
    status["port_chain"] = GlobalSetting::instance().getOpenterfacePortChain();

    // --- Camera ---
    QJsonObject camera;
    if (m_cameraManager) {
        bool camActive = m_cameraManager->hasActiveCameraDevice();
        camera["active"]  = camActive;
        if (m_cameraManager->isFFmpegBackend()) {
            camera["backend"] = "ffmpeg";
        } else if (m_cameraManager->isGStreamerBackend()) {
            camera["backend"] = "gstreamer";
        } else {
            camera["backend"] = "qt";
        }
        QImage lastFrame = m_cameraManager->getLatestOriginalFrame();
        camera["frame_available"] = !lastFrame.isNull();
        if (!lastFrame.isNull()) {
            camera["frame_width"]  = lastFrame.width();
            camera["frame_height"] = lastFrame.height();
        }
    } else {
        camera["active"] = false;
        camera["backend"] = "not_loaded";
    }
    status["camera"] = camera;

    // --- Host Manager (mouse/keyboard) ---
    QJsonObject host;
    host["mouse_ready"]    = true;   // HostManager singleton is always ready
    host["keyboard_ready"] = true;
    status["host"] = host;

    // --- Summary ---
    bool allOk = serialConnected && camera["active"].toBool();
    status["all_ready"] = allOk;

    return textResult(QJsonDocument(status).toJson(QJsonDocument::Compact));
}

// ==========================================================================
// USB Control Tool
// ==========================================================================

QJsonObject McpToolHandler::toolUsbSwitch(const QJsonObject& args)
{
    QString target = args.value("target").toString().toLower();

    SerialPortManager& spm = SerialPortManager::getInstance();

    if (target == "target") {
        qCInfo(log_server_mcp_tool) << "Switching USB to TARGET (controlled computer)";
        spm.switchUsbToTargetViaSerial();
        QThread::msleep(100);  // Allow time for switch to take effect
        return textResult("USB switched to target (controlled computer). Keyboard/mouse data will now be sent to the target.");
    } else if (target == "host") {
        qCInfo(log_server_mcp_tool) << "Switching USB to HOST (control computer)";
        spm.switchUsbToHostViaSerial();
        QThread::msleep(100);
        return textResult("USB switched to host (control computer).");
    } else {
        return errorResult("Invalid USB target: '" + target + "'. Use 'host' or 'target'.");
    }
}

// ==========================================================================
// Screen Analysis Tool
// ==========================================================================

QJsonObject McpToolHandler::toolScreenToMarkdown(const QJsonObject& args)
{
    // Check if the feature is enabled in settings
    GlobalSetting &settings = GlobalSetting::instance();
    if (!settings.getMcpScreenToMarkdown()) {
        return errorResult("Screen to Markdown feature is disabled. Enable it in Preferences -> MCP Server.");
    }

    QJsonObject result = SharedToolExecutor::instance().screenToMarkdown(args);
    if (result.contains("error")) {
        return errorResult(result["error"].toString());
    }
    return textResult(result["markdown"].toString());
}

// ==========================================================================
// Cursor Detection Tool
// ==========================================================================

QJsonObject McpToolHandler::toolDetectCursor(const QJsonObject& args)
{
    QJsonObject result = SharedToolExecutor::instance().detectCursor(args);
    if (result.contains("error")) {
        return errorResult(result["error"].toString());
    }
    return textResult(QJsonDocument(result).toJson(QJsonDocument::Compact));
}

// ==========================================================================
// Run Command and Wait Implementation
// ==========================================================================

QJsonObject McpToolHandler::toolRunCommandAndWait(const QJsonObject& args)
{
    QJsonObject result = SharedToolExecutor::instance().runCommandAndWait(args);
    if (result.contains("error")) {
        return errorResult(result["error"].toString());
    }
    return textResult(QJsonDocument(result).toJson(QJsonDocument::Compact));
}

// ==========================================================================
// Firmware Tool Implementations
// ==========================================================================

QJsonObject McpToolHandler::toolFirmwareCheck(const QJsonObject& args)
{
    Q_UNUSED(args);
    VideoHid& hid = VideoHid::getInstance();
    FirmwareResult r = hid.isLatestFirmware();

    QString status;
    switch (r) {
    case FirmwareResult::Latest:      status = "latest"; break;
    case FirmwareResult::Upgradable:  status = "upgradable"; break;
    case FirmwareResult::Timeout:     status = "network_timeout"; break;
    case FirmwareResult::CheckFailed: status = "check_failed"; break;
    default:                          status = "unknown"; break;
    }

    return textResult(QString("firmware status: %1 (current: %2, latest: %3)")
        .arg(status,
             QString::fromStdString(hid.getCurrentFirmwareVersion()),
             QString::fromStdString(hid.getLatestFirmwareVersion())));
}

QJsonObject McpToolHandler::toolFirmwareUpdate(const QJsonObject& args)
{
    bool force = args.value("force").toBool(false);
    const QString localFile = args.value("file").toString().trimmed();

    VideoHid& hid = VideoHid::getInstance();
    const QString cur = QString::fromStdString(hid.getCurrentFirmwareVersion());

    const bool localMode = !localFile.isEmpty();
    QByteArray localData;
    QString chipName;
    QString latest;

    if (localMode) {
        QFile f(localFile);
        if (!f.open(QIODevice::ReadOnly)) {
            return errorResult(QString("Cannot open local firmware file: %1").arg(localFile));
        }
        localData = f.readAll();
        f.close();
        if (localData.isEmpty() || localData.size() > 64 * 1024) {
            return errorResult(QString("Invalid local firmware size: %1 bytes").arg(localData.size()));
        }

        const VideoChipType chip = hid.getChipType();
        switch (chip) {
        case VideoChipType::MS2109:  chipName = "MS2109";  break;
        case VideoChipType::MS2109S: chipName = "MS2109S"; break;
        case VideoChipType::MS2130S: chipName = "MS2130S"; break;
        default:
            return errorResult("Video chip type unknown; refusing to flash a local image.");
        }
        qCInfo(log_server_mcp_tool) << "Local firmware flash requested:" << localFile
                                    << localData.size() << "bytes, chip:" << chipName
                                    << "current:" << cur;
    } else {
        FirmwareResult r = hid.isLatestFirmware();
        latest = QString::fromStdString(hid.getLatestFirmwareVersion());

        if (r == FirmwareResult::Timeout || r == FirmwareResult::CheckFailed) {
            return errorResult(QString("Firmware check failed (%1); no flash attempted. Current version: %2")
                .arg(r == FirmwareResult::Timeout ? "network timeout" : "check failed", cur));
        }
        if (r == FirmwareResult::Latest && !force) {
            return textResult(QString("Firmware already at latest version %1; nothing flashed. "
                "Pass force=true to re-flash.").arg(cur));
        }
        qCInfo(log_server_mcp_tool) << "Firmware update starting:" << cur << "->" << latest;
    }

    // Same shutdown sequence as FirmwarePage::onCheckForUpdatesClicked():
    // the EEPROM write must not compete with HID polling or serial traffic.
    hid.stop();
    hid.stopPollingOnly();
    QThread::msleep(300);
    SerialPortManager::getInstance().closePort();
    QThread::msleep(200);

    FirmwareOperationManager* mgr = hid.getFirmwareOperationManager();

    QEventLoop loop;
    bool done = false;
    bool ok = false;
    int lastPct = 0;
    QMetaObject::Connection cProg = connect(mgr, &FirmwareOperationManager::progress,
        &loop, [&lastPct](int pct) { lastPct = pct; });
    QMetaObject::Connection cDone = connect(mgr, &FirmwareOperationManager::writeCompleted,
        &loop, [&ok, &done, &loop](bool success) { ok = success; done = true; loop.quit(); });

    QTimer timeout;
    timeout.setSingleShot(true);
    connect(&timeout, &QTimer::timeout, &loop, &QEventLoop::quit);
    timeout.start(300000);

    if (localMode) {
        mgr->writeFirmware(localData, QString());
    } else {
        hid.loadFirmwareToEeprom();
    }
    if (!done)
        loop.exec();

    disconnect(cProg);
    disconnect(cDone);

    if (!done) {
        return errorResult(QString("%1 write TIMED OUT after 300s at %2%. "
            "Device state unknown -- retry or investigate before power-cycling.")
            .arg(localMode ? "Local firmware" : "Firmware").arg(lastPct));
    }
    if (!ok) {
        return errorResult(localMode
            ? QString("Local firmware write FAILED at %1% (%2). Retry before power-cycling the device.")
                  .arg(lastPct).arg(localFile)
            : QString("Firmware write FAILED at %1% (%2 -> %3). Retry before power-cycling the device.")
                  .arg(lastPct).arg(cur, latest));
    }
    return textResult(localMode
        ? QString("Local firmware flash SUCCESSFUL: %1 (%2 bytes, chip %3). "
                  "REQUIRED next steps: quit this app, power off BOTH ends of the KVM "
                  "(host USB power and target power), then re-energize the KVM before booting the target.")
              .arg(localFile).arg(localData.size()).arg(chipName)
        : QString("Firmware update SUCCESSFUL: %1 -> %2. "
                  "REQUIRED next steps: quit this app, power off BOTH ends of the KVM "
                  "(host USB power and target power), then re-energize the KVM before booting the target.")
              .arg(cur, latest));
}

QJsonObject McpToolHandler::toolEdidInfo(const QJsonObject& args)
{
    Q_UNUSED(args);
    edid::EdidSettingsManager mgr;

    QEventLoop loop;
    bool done = false, ok = false;
    edid::EdidIdentity identity;
    QString error;
    connect(&mgr, &edid::EdidSettingsManager::identityRead, &loop,
        [&](bool success, const edid::EdidIdentity& id, const QString& err) {
            ok = success; identity = id; error = err; done = true; loop.quit();
        });

    QTimer timeout;
    timeout.setSingleShot(true);
    connect(&timeout, &QTimer::timeout, &loop, &QEventLoop::quit);
    timeout.start(60000);

    mgr.readIdentity();
    if (!done)
        loop.exec();

    if (!done) {
        mgr.cancel();
        return errorResult("EDID read TIMED OUT after 60s.");
    }
    if (!ok) {
        return errorResult(QString("EDID read failed: %1").arg(error));
    }
    return textResult(QString("EDID identity: %1").arg(identity.summary()));
}

QJsonObject McpToolHandler::toolEdidSet(const QJsonObject& args)
{
    const QString newName   = args.value("display_name").toString().trimmed();
    const QString newSerial = args.value("serial_number").toString().trimmed();
    if (newName.isEmpty() && newSerial.isEmpty()) {
        return errorResult("Nothing to set: pass display_name and/or serial_number.");
    }
    QString err;
    if (!newName.isEmpty() && !edid::EdidSettingsManager::validateField(newName, "display_name", err)) {
        return errorResult(err);
    }
    if (!newSerial.isEmpty() && !edid::EdidSettingsManager::validateField(newSerial, "serial_number", err)) {
        return errorResult(err);
    }

    qCInfo(log_server_mcp_tool) << "EDID set requested: display_name=" << newName << "serial_number=" << newSerial;

    edid::EdidSettingsManager mgr;

    QEventLoop loop;
    bool done = false, ok = false, verified = false;
    edid::EdidIdentity before, after;
    QString error;
    int lastPct = 0;
    connect(&mgr, &edid::EdidSettingsManager::progress, &loop, [&lastPct](int pct) { lastPct = pct; });
    connect(&mgr, &edid::EdidSettingsManager::settingsApplied, &loop,
        [&](bool success, bool isVerified, const edid::EdidIdentity& b, const edid::EdidIdentity& a, const QString& e) {
            ok = success; verified = isVerified; before = b; after = a; error = e; done = true; loop.quit();
        });

    QTimer timeout;
    timeout.setSingleShot(true);
    connect(&timeout, &QTimer::timeout, &loop, &QEventLoop::quit);
    timeout.start(120000);

    mgr.applySettings(newName, newSerial);
    if (!done)
        loop.exec();

    const QString backupNote = mgr.backupPath().isEmpty()
        ? QString()
        : QString(" Pre-write image saved at %1.").arg(mgr.backupPath());

    if (!done) {
        mgr.cancel();
        return errorResult(QString("EDID write TIMED OUT after 120s at %1%. Device state unknown; "
                                   "run edid_info before retrying.%2").arg(lastPct).arg(backupNote));
    }
    if (!ok) {
        return errorResult(QString("EDID write FAILED: %1%2").arg(error, backupNote));
    }
    if (!verified) {
        return errorResult(QString("EDID write completed but NOT VERIFIED: %1 Before: %2. Read-back: %3.%4")
            .arg(error, before.summary(), after.summary(), backupNote));
    }
    // Let the menu / window title follow the rename without a restart.
    edid::EdidIdentityCache::instance().refreshCurrent();

    return textResult(QString("EDID updated and verified by read-back. Before: %1. After: %2.%3 "
                              "REQUIRED next step: power-cycle the KVM (host USB power off, then on) -- "
                              "the video chip only presents the new EDID after a restart.")
        .arg(before.summary(), after.summary(), backupNote));
}

// ---------------------------------------------------------------------------
// Device selection tools -- the same list and the same switch path as the
// Control -> Device menu (DeviceCoordinator::selectDevice in GUI mode).
// ---------------------------------------------------------------------------
QJsonObject McpToolHandler::toolDeviceList(const QJsonObject& args)
{
    Q_UNUSED(args);
    const QString current = GlobalSetting::instance().getOpenterfacePortChain();
    const auto& cache = edid::EdidIdentityCache::instance();

    QJsonArray list;
    for (const DeviceInfo& d : DeviceManager::getInstance().listSelectableDevices(/*rediscover=*/false)) {
        QString label = QString("Port %1").arg(DeviceInfo::displayPortChain(d.portChain));
        if (!d.serialPortPath.isEmpty()) {
            label += QString(" (%1)").arg(d.serialPortPath);
        }
        const QString name = cache.displayName(d.portChain);
        QJsonObject o;
        o["port_chain"]  = d.portChain;
        o["label"]       = edid::decorateLabel(label, name);
        o["edid_name"]   = name;
        o["current"]     = (d.portChain == current);
        o["serial_port"] = d.serialPortPath;
        o["camera"]      = d.cameraDevicePath;
        o["hid"]         = d.hasHidDevice();
        o["audio"]       = !d.audioDevicePath.isEmpty();
        list.append(o);
    }
    QJsonObject out;
    out["devices"] = list;
    out["current_port_chain"] = current;
    return textResult(QJsonDocument(out).toJson(QJsonDocument::Compact));
}

QJsonObject McpToolHandler::toolDeviceSelect(const QJsonObject& args)
{
    QString portChain = args.value("port_chain").toString().trimmed();
    const QString name = args.value("name").toString().trimmed();
    if (portChain.isEmpty() == name.isEmpty()) {
        return errorResult("Pass exactly one of port_chain or name.");
    }

    const QList<DeviceInfo> devices = DeviceManager::getInstance().listSelectableDevices(/*rediscover=*/false);
    if (!name.isEmpty()) {
        QStringList known;
        for (const DeviceInfo& d : devices) {
            const QString n = edid::EdidIdentityCache::instance().displayName(d.portChain);
            if (!n.isEmpty()) known << QString("%1=%2").arg(n, d.portChain);
            if (n.compare(name, Qt::CaseInsensitive) == 0) portChain = d.portChain;
        }
        if (portChain.isEmpty()) {
            return errorResult(QString("No attached unit with EDID name \"%1\" is known in this process "
                                       "(names are learned when a unit is selected). Known: %2. "
                                       "Select by port_chain instead; see device_list.")
                               .arg(name, known.isEmpty() ? "none" : known.join(", ")));
        }
    }
    bool attached = false;
    QStringList chains;
    for (const DeviceInfo& d : devices) { chains << d.portChain; if (d.portChain == portChain) attached = true; }
    if (!attached) {
        return errorResult(QString("No attached unit at port chain \"%1\". Attached: %2")
                           .arg(portChain, chains.isEmpty() ? "none" : chains.join(", ")));
    }

    qCInfo(log_server_mcp_tool) << "device_select:" << portChain;
    DeviceManager::DeviceSwitchResult r{};
    if (m_deviceCoordinator) {
        // GUI mode: exactly what a click in Control -> Device does.
        r = m_deviceCoordinator->selectDevice(portChain);
    } else {
        // Headless mode: the same two steps the coordinator performs.
        r = DeviceManager::getInstance().switchToDeviceByPortChainWithCamera(portChain, m_cameraManager);
        if (r.hidSuccess) {
            edid::EdidIdentityCache::instance().refresh(portChain);
        }
    }

    QJsonObject out;
    out["port_chain"] = portChain;
    out["success"]    = r.success;
    out["camera"]     = r.cameraSuccess;
    out["hid"]        = r.hidSuccess;
    out["serial"]     = r.serialSuccess;
    out["audio"]      = r.audioSuccess;
    out["message"]    = r.statusMessage;
    // Units without an audio interface always report a "partial" switch;
    // for control purposes camera + HID + serial is what matters.
    const bool usable = r.cameraSuccess && r.hidSuccess && r.serialSuccess;
    out["usable"]     = usable;
    out["note"]       = "The unit's EDID name (system_status.edid_name) is re-read about 15 s after a switch.";
    const QString text = QJsonDocument(out).toJson(QJsonDocument::Compact);
    return usable ? textResult(text) : errorResult(text);
}

// ---- Screen Diff ----
QJsonObject McpToolHandler::toolScreenDiff(const QJsonObject& args)
{
    Q_UNUSED(args)

    // Delegate to SharedToolExecutor's screenDiff method
    QJsonObject result = SharedToolExecutor::instance().screenDiff(args);
    // SharedToolExecutor returns a bare JSON object (or {"error": ...}); wrap it in
    // MCP tool-result content so clients actually receive the payload. Returning the
    // raw object produced an empty response (no "content" field) for MCP clients.
    return jsonResult(result);
}

// ---- Navigate to Menu Item ----
QJsonObject McpToolHandler::toolNavigateToMenuItem(const QJsonObject& args)
{
    // Delegate to SharedToolExecutor's navigateToMenuItem method
    QJsonObject result = SharedToolExecutor::instance().navigateToMenuItem(args);
    // Same wrapping requirement as toolScreenDiff: never return a bare JSON object.
    return jsonResult(result);
}

// ==========================================================================
// Video backend (FFmpeg / GStreamer)
// ==========================================================================

QJsonObject McpToolHandler::toolVideoBackendGet(const QJsonObject& args)
{
    Q_UNUSED(args);

    if (!m_cameraManager) {
        return errorResult("Camera manager is not available in this mode");
    }

    QJsonObject out;
    const QString active = m_cameraManager->currentBackendName();
    if (active.isEmpty()) {
        out["active"] = QJsonValue(QJsonValue::Null);
    } else {
        out["active"] = active;
    }
    out["configured"] = m_cameraManager->configuredBackendName();
#ifdef Q_OS_WIN
    // Windows links FFmpeg (DirectShow) and Media Foundation only.
    out["supported"]  = QJsonArray{"ffmpeg", "mediafoundation"};
#else
    out["supported"]  = QJsonArray{"ffmpeg", "gstreamer"};
#endif
    out["port_chain"] = m_cameraManager->getCurrentCameraPortChain();
    out["streaming"]  = m_cameraManager->isCameraStreaming();

    const QImage frame = m_cameraManager->getLatestOriginalFrame();
    out["has_frame"] = !frame.isNull();
    if (!frame.isNull()) {
        out["frame_width"]  = frame.width();
        out["frame_height"] = frame.height();
    }

    // Two different sizes matter and they are easy to confuse:
    //  - signal_width/height: the mode the target actually sends, reported by the
    //    KVM over HID. It is the *input*, not the size captured over USB.
    //  - capture_width/height: the mode the active backend asked the device for.
    //    FFmpeg's direct path opens the largest mode (typically 1920x1080, an
    //    upscale of a 1024x768 signal) unless video/captureMode is "signal".
    // frame_width/height is the QImage handed to the pane; GStreamer scales it to
    // the overlay, so it differs from both when a video overlay is in use.
    const QSize capture = m_cameraManager->currentCaptureResolution();
    if (capture.isValid()) {
        out["capture_width"]  = capture.width();
        out["capture_height"] = capture.height();
    }
    const int captureFps = m_cameraManager->currentCaptureFramerate();
    if (captureFps > 0) {
        out["capture_fps"] = captureFps;
    }
    const QString captureFormat = m_cameraManager->currentCaptureFormatName();
    if (!captureFormat.isEmpty()) {
        out["capture_format"] = captureFormat;
    }
    const int signalWidth = GlobalVar::instance().getInputWidth();
    const int signalHeight = GlobalVar::instance().getInputHeight();
    if (signalWidth > 0 && signalHeight > 0) {
        out["signal_width"]  = signalWidth;
        out["signal_height"] = signalHeight;
    }
    out["capture_mode"] = GlobalSetting::instance().getCaptureMode();

    // Backend specific knobs that affect how frames reach the screen.
    if (active == QLatin1String("gstreamer")) {
        out["gstreamer_sink_priority"] =
            QJsonArray::fromStringList(GlobalSetting::instance().getGStreamerSinkPriority());
        out["note"] = "GStreamer renders through VideoPane (QImage). Sink order is "
                      "'video/gstreamerSinkPriority' in the settings file. "
                      "frame_width/frame_height is the scaled overlay size; "
                      "capture_width/capture_height is the pipeline mode, "
                      "signal_width/signal_height is what the target sends.";
    } else if (active == QLatin1String("ffmpeg")) {
        out["ffmpeg_hw_accel"] = GlobalSetting::instance().getHardwareAcceleration();
        out["ffmpeg_mjpeg_decoder"] = GlobalSetting::instance().getMjpegDecoder();
        if (const MultimediaBackendHandler* handler = m_cameraManager->getBackendHandler()) {
            const QString decStatus = handler->mjpegDecoderStatus();
            if (!decStatus.isEmpty()) {
                out["ffmpeg_mjpeg_decoder_status"] = decStatus;
            }
        }
        out["note"] = "FFmpeg renders through VideoPane (QImage). Hardware acceleration is "
                      "'video/hardwareAcceleration' in the settings file. "
                      "MJPEG decoder mode is 'video/mjpegDecoder' (auto/v4l2m2m/software): "
                      "auto probes the Raspberry Pi V4L2 M2M decoder, keeps it only while it keeps up "
                      "with the input frame rate and re-probes when the stream resolution changes. "
                      "capture_width/capture_height is the mode opened on the device; "
                      "with capture_mode=auto that is the largest mode it offers, "
                      "not the target signal mode.";
    } else if (active == QLatin1String("mediafoundation")) {
        out["note"] = "Media Foundation reports the negotiated native mode in "
                      "capture_width/capture_height/capture_fps and the sample format in "
                      "capture_format (e.g. NV12 or MJPG). Capture prefers the highest "
                      "native frame rate up to 60 fps at the requested resolution.";
    }

    return jsonResult(out);
}

QJsonObject McpToolHandler::toolVideoBackendSet(const QJsonObject& args)
{
    if (!m_cameraManager) {
        return errorResult("Camera manager is not available in this mode");
    }

    const QString requestedArg = args.value("backend").toString().trimmed().toLower();
    const QString modeArg = args.value("capture_mode").toString().trimmed().toLower();
    const QString decArg = args.value("mjpeg_decoder").toString().trimmed().toLower();

    if (requestedArg.isEmpty() && modeArg.isEmpty() && decArg.isEmpty()) {
        return errorResult("Missing argument: pass backend (\"ffmpeg\" / \"gstreamer\"), "
                           "capture_mode (\"auto\" / \"signal\") and/or "
                           "mjpeg_decoder (\"auto\" / \"v4l2m2m\" / \"software\")");
    }
    if (!modeArg.isEmpty() && modeArg != QLatin1String("auto")
        && modeArg != QLatin1String("signal")) {
        return errorResult(QString("Invalid capture_mode '%1' (supported: auto, signal)")
                               .arg(modeArg));
    }
    if (!decArg.isEmpty() && decArg != QLatin1String("auto")
        && decArg != QLatin1String("v4l2m2m") && decArg != QLatin1String("hardware")
        && decArg != QLatin1String("software")) {
        return errorResult(QString("Invalid mjpeg_decoder '%1' (supported: auto, v4l2m2m, software)")
                               .arg(decArg));
    }

    if (!decArg.isEmpty()) {
        GlobalSetting::instance().setMjpegDecoder(decArg);
    }

    QString requested = requestedArg;
    if (requested.isEmpty() && !modeArg.isEmpty()) {
        // Only the capture mode changes: keep the backend that is running.
        requested = m_cameraManager->currentBackendName();
        if (requested.isEmpty()) {
            requested = m_cameraManager->configuredBackendName();
        }
        if (requested.isEmpty()) {
            return errorResult("No active backend; pass backend explicitly");
        }
    }
    if (requested.isEmpty() && !decArg.isEmpty()) {
        // Only the MJPEG decoder mode changes: apply it to the running FFmpeg backend.
        if (FFmpegBackendHandler* ff = m_cameraManager->getFFmpegBackend()) {
            ff->updatePreferredHardwareAcceleration();
        }
        QJsonObject out;
        out["mjpeg_decoder"] = GlobalSetting::instance().getMjpegDecoder();
        const MultimediaBackendHandler* handler = m_cameraManager->getBackendHandler();
        if (handler) {
            out["mjpeg_decoder_status"] = handler->mjpegDecoderStatus();
        }
        out["applied"] = true;
        out["note"] = "FFmpeg MJPEG decoder mode updated and persisted; takes effect on the next "
                      "frame / capture start. In auto mode the hardware decoder is probed for "
                      "~1.5 s and kept only if it delivers at least 90% of the input frame rate; "
                      "the probe is repeated when the stream resolution changes.";
        return jsonResult(out);
    }

    const QString previousMode = GlobalSetting::instance().getCaptureMode();
    const bool modeChanged = !modeArg.isEmpty() && modeArg != previousMode;
    if (modeChanged) {
        GlobalSetting::instance().setCaptureMode(modeArg);
    }

    // A capture mode change needs the device to be re-opened even when the
    // backend stays the same, so ask for a restart in that case.
    const bool forceRestart = modeChanged
        && requested == m_cameraManager->currentBackendName().toLower();

    QString error;
    const bool ok = m_cameraManager->switchBackend(requested, &error, forceRestart);
    const QString active = m_cameraManager->currentBackendName();

    if (!ok) {
        // Do not leave the machine with a capture mode it cannot run: put the old
        // one back and re-open capture once so the picture returns.
        if (modeChanged) {
            GlobalSetting::instance().setCaptureMode(previousMode);
            if (!active.isEmpty()) {
                m_cameraManager->switchBackend(active, nullptr, /*forceRestart=*/true);
            }
        }
        return errorResult(QString("Backend switch to '%1' failed: %2 (active: %3, configured: %4)")
                               .arg(requested,
                                    error.isEmpty() ? QStringLiteral("unknown error") : error,
                                    active.isEmpty() ? QStringLiteral("none") : active,
                                    m_cameraManager->configuredBackendName()));
    }

    QJsonObject out;
    out["requested"]     = requested;
    out["active"]        = active;
    out["configured"]    = m_cameraManager->configuredBackendName();
    out["capture_mode"]  = GlobalSetting::instance().getCaptureMode();
    out["mjpeg_decoder"] = GlobalSetting::instance().getMjpegDecoder();
    out["switched"]      = true;
    const QSize capture = m_cameraManager->currentCaptureResolution();
    if (capture.isValid()) {
        out["capture_width"]  = capture.width();
        out["capture_height"] = capture.height();
    }
    out["has_frame"]  = !m_cameraManager->getLatestOriginalFrame().isNull();
    out["note"] = "Capture restarted on the same device. Frames may take a few seconds to "
                  "reappear; call video_backend_get to confirm.";
    return jsonResult(out);
}

QJsonObject McpToolHandler::toolVideoAdaptiveGet(const QJsonObject& args)
{
    Q_UNUSED(args);
    QJsonObject out;
    out["configured"] = GlobalSetting::instance().getAdaptiveStreamEnabled();

    const QString env = qEnvironmentVariable("OPENTERFACE_ADAPTIVE_STREAM").trimmed().toLower();
    if (env == QLatin1String("0") || env == QLatin1String("false")
        || env == QLatin1String("off") || env == QLatin1String("no")) {
        out["env_override"] = "off";
    } else if (env == QLatin1String("1") || env == QLatin1String("true")
               || env == QLatin1String("on") || env == QLatin1String("yes")) {
        out["env_override"] = "on";
    }

    const VideoChipType chip = VideoHid::getInstance().getChipType();
    QString chipName;
    switch (chip) {
    case VideoChipType::MS2109:  chipName = QStringLiteral("MS2109"); break;
    case VideoChipType::MS2109S: chipName = QStringLiteral("MS2109S"); break;
    case VideoChipType::MS2130S: chipName = QStringLiteral("MS2130S"); break;
    default: break;
    }
    if (!chipName.isEmpty()) {
        out["chip"] = chipName;
    }

    QString backend;
    if (m_cameraManager) {
        out["active"] = m_cameraManager->isAdaptiveStreamActive();
        backend = m_cameraManager->currentBackendName();
        if (backend.isEmpty()) {
            backend = m_cameraManager->configuredBackendName();
        }
        const QString profile = m_cameraManager->adaptiveStreamProfile();
        if (!profile.isEmpty()) {
            out["profile"] = profile;
        }
        const QSize capture = m_cameraManager->currentCaptureResolution();
        if (capture.isValid()) {
            out["capture_width"]  = capture.width();
            out["capture_height"] = capture.height();
        }
        const int captureFps = m_cameraManager->currentCaptureFramerate();
        if (captureFps > 0) {
            out["capture_fps"] = captureFps;
        }
    } else {
        out["active"] = false;
    }

    if (!backend.isEmpty()) {
        out["backend"] = backend;
    }
    out["eligible"] = (chip == VideoChipType::MS2109)
                      && backend.compare(QLatin1String("ffmpeg"), Qt::CaseInsensitive) == 0;
    out["note"] = "configured is the persisted preference; active is whether the adaptive controller "
                  "is running now. The controller is only eligible on old MS2109 (534d:2109) with the "
                  "FFmpeg backend and starts only when the capture is 1080p30. env_override, when "
                  "present, is OPENTERFACE_ADAPTIVE_STREAM and wins over the stored setting.";
    return jsonResult(out);
}

QJsonObject McpToolHandler::toolVideoAdaptiveSet(const QJsonObject& args)
{
    if (!m_cameraManager) {
        return errorResult("Camera manager is not available in this mode");
    }
    if (!args.contains("enabled") || !args.value("enabled").isBool()) {
        return errorResult("Missing or invalid argument: pass enabled (true or false)");
    }
    const bool enabled = args.value("enabled").toBool();
    const bool previous = GlobalSetting::instance().getAdaptiveStreamEnabled();

    const bool ok = m_cameraManager->setAdaptiveStreamEnabled(enabled);

    QJsonObject out;
    out["requested"]    = enabled;
    out["previous"]     = previous;
    out["configured"]   = GlobalSetting::instance().getAdaptiveStreamEnabled();
    out["applied"]      = ok;
    out["active"]       = m_cameraManager->isAdaptiveStreamActive();
    const QString profile = m_cameraManager->adaptiveStreamProfile();
    if (!profile.isEmpty()) {
        out["profile"] = profile;
    }
    const QSize capture = m_cameraManager->currentCaptureResolution();
    if (capture.isValid()) {
        out["capture_width"]  = capture.width();
        out["capture_height"] = capture.height();
    }
    const int captureFps = m_cameraManager->currentCaptureFramerate();
    if (captureFps > 0) {
        out["capture_fps"] = captureFps;
    }
    const QString env = qEnvironmentVariable("OPENTERFACE_ADAPTIVE_STREAM").trimmed().toLower();
    if (env == QLatin1String("0") || env == QLatin1String("false")
        || env == QLatin1String("off") || env == QLatin1String("no")) {
        out["env_override"] = "off";
    } else if (env == QLatin1String("1") || env == QLatin1String("true")
               || env == QLatin1String("on") || env == QLatin1String("yes")) {
        out["env_override"] = "on";
    }
    out["note"] = "Preference saved and applied immediately (no app restart). Enabling starts "
                  "adaptation only on old MS2109 + FFmpeg with a 1080p30 capture; disabling stops "
                  "adaptation and restores 1080p30 if the controller had downgraded capture. A mode "
                  "change may pause video for about 1-2 s. An env_override, when present, still "
                  "wins over this setting at runtime.";
    return jsonResult(out);
}

// ==========================================================================
// Built-in VNC server tools (server_status / server_start / server_stop)
// ==========================================================================

namespace {

QJsonObject vncStatusJson(VncServer* vnc)
{
    QJsonObject o;
    if (!vnc) {
        o["running"] = false;
        o["initialized"] = false;
        return o;
    }
    o["initialized"] = true;
    o["running"] = vnc->isRunning();
    o["port"] = vnc->port();
    o["bindAddress"] = vnc->bindAddress();
    o["clientConnected"] = vnc->isClientConnected();
    o["connectedClientIp"] = vnc->connectedClientIp();
    QJsonArray clients;
    for (const QString& ip : vnc->clientAddresses()) {
        clients.append(ip);
    }
    o["clients"] = clients;
    o["clientCount"] = vnc->clientCount();
    o["hasPassword"] = vnc->hasPassword();
    o["password"] = vnc->password();
    o["fps"] = vnc->fps();
    o["encoding"] = vnc->encoding();
    o["encodingPreference"] = vnc->encodingPreference();
    o["hardwareJpegEnabled"] = vnc->hardwareJpegEnabled();
    o["hardwareJpegActive"] = vnc->hardwareJpegActive();
    o["encoder"] = vnc->encoderName();
    o["jpegQuality"] = vnc->jpegQuality();
    o["mjpegDecoder"] = GlobalSetting::instance().getMjpegDecoder();
    o["jpegFrames"] = static_cast<double>(vnc->jpegFrames());
    o["jpegAvgMs"] = static_cast<double>(vnc->jpegAvgMs());
    const QSize res = vnc->resolution();
    QJsonObject resObj;
    resObj["width"] = res.width();
    resObj["height"] = res.height();
    o["resolution"] = resObj;
    o["framesSent"] = static_cast<double>(vnc->framesSent());
    o["bytesSent"] = static_cast<double>(vnc->bytesSent());
    o["uptimeSeconds"] = static_cast<double>(vnc->uptimeSeconds());
    return o;
}

QJsonObject webrtcStatusJson(WebRtcServer* webrtc)
{
    if (!webrtc) {
        QJsonObject o;
        o["running"] = false;
        o["initialized"] = false;
        return o;
    }
    QJsonObject o = webrtc->statusJson();
    o["initialized"] = true;
    return o;
}

QJsonObject rustDeskStatusJson(RustDeskServer* rustDesk)
{
    if (!rustDesk) {
        QJsonObject o;
        o["running"] = false;
        o["initialized"] = false;
        return o;
    }
    QJsonObject o = rustDesk->statusJson();
    o["initialized"] = true;
    return o;
}

// True when a TCP listener can currently bind to the port on all interfaces.
bool tcpPortAvailable(quint16 port)
{
    QTcpServer probe;
    return probe.listen(QHostAddress::Any, port);
}

// Returns the first available port in [startPort, startPort + maxTries), or 0.
int nextAvailableTcpPort(int startPort, int maxTries = 20)
{
    for (int p = qMax(1, startPort); p < startPort + maxTries && p <= 65535; ++p) {
        if (tcpPortAvailable(static_cast<quint16>(p))) {
            return p;
        }
    }
    return 0;
}

bool parseServerArg(const QString& server, bool* doVnc, bool* doWebRtc, bool* doRustDesk)
{
    const bool all = server.isEmpty() || server == QLatin1String("all");
    *doVnc = all || server == QLatin1String("vnc");
    *doWebRtc = all || server == QLatin1String("webrtc");
    *doRustDesk = all || server == QLatin1String("rustdesk");
    return *doVnc || *doWebRtc || *doRustDesk;
}

} // namespace

QJsonObject McpToolHandler::toolServerStatus(const QJsonObject& args)
{
    const QString server = args.value("server").toString().trimmed().toLower();
    bool doVnc = false, doWebRtc = false, doRustDesk = false;
    if (!parseServerArg(server, &doVnc, &doWebRtc, &doRustDesk)) {
        return errorResult(QString("Unsupported server '%1' (use 'all', 'vnc', 'webrtc' or 'rustdesk')").arg(server));
    }
    QJsonObject out;
    out["server"] = server.isEmpty() ? QStringLiteral("all") : server;
    if (doVnc) out["vnc"] = vncStatusJson(m_vncServer);
    if (doWebRtc) out["webrtc"] = webrtcStatusJson(m_webRtcServer);
    if (doRustDesk) out["rustdesk"] = rustDeskStatusJson(m_rustDeskServer);
    return jsonResult(out);
}

QJsonObject McpToolHandler::toolServerStart(const QJsonObject& args)
{
    const QString server = args.value("server").toString().trimmed().toLower();
    if (server.isEmpty()) {
        return errorResult("Missing required argument: server (use \"vnc\", \"webrtc\", \"rustdesk\" or \"all\")");
    }
    bool doVnc = false, doWebRtc = false, doRustDesk = false;
    if (!parseServerArg(server, &doVnc, &doWebRtc, &doRustDesk)) {
        return errorResult(QString("Unsupported server '%1' (use 'vnc', 'webrtc', 'rustdesk' or 'all')").arg(server));
    }

    GlobalSetting& settings = GlobalSetting::instance();
    QJsonObject out;

    // ---- VNC ----
    if (doVnc) {
        if (!m_vncServer) {
            return errorResult("VNC server is not initialized");
        }
        int port = settings.getVncPort();
        if (args.contains("port")) {
            port = args.value("port").toInt(port);
        }
        if (port <= 0 || port > 65535) {
            return errorResult("Invalid port: must be 1..65535");
        }
        QString password = args.contains("password") ? args.value("password").toString()
                                                     : settings.getVncPassword();
        int fps = args.contains("fps") ? args.value("fps").toInt(settings.getVncFps())
                                       : settings.getVncFps();
        fps = qBound(1, fps, 60);
        QString encoding = args.contains("encoding") ? args.value("encoding").toString()
                                                     : settings.getVncEncoding();
        bool hwJpeg = args.contains("hardwareJpeg") ? args.value("hardwareJpeg").toBool()
                                                    : settings.getVncHardwareJpeg();
        int jpegQuality = args.contains("jpegQuality") ? args.value("jpegQuality").toInt(settings.getVncJpegQuality())
                                                       : settings.getVncJpegQuality();
        m_vncServer->setHardwareJpeg(hwJpeg, jpegQuality);

        // MJPEG hardware decoder selection lives in the camera pipeline (and on
        // the VNC Preferences page next to the JPEG encoder option).
        if (args.contains("mjpegDecoder")) {
            QString mode = args.value("mjpegDecoder").toString().trimmed().toLower();
            if (mode == QLatin1String("hardware")) mode = QStringLiteral("v4l2m2m");
            if (mode != QLatin1String("auto") && mode != QLatin1String("v4l2m2m")
                && mode != QLatin1String("software")) {
                return errorResult(QString("Invalid mjpegDecoder '%1' (supported: auto, v4l2m2m, software)")
                                       .arg(args.value("mjpegDecoder").toString()));
            }
            settings.setMjpegDecoder(mode);
            if (m_cameraManager) {
                if (FFmpegBackendHandler* ff = m_cameraManager->getFFmpegBackend()) {
                    ff->updatePreferredHardwareAcceleration();
                }
            }
        }

        QHostAddress bind(settings.getVncBindAddress());
        if (bind.isNull()) {
            bind = QHostAddress::Any;
        }

        const bool wasRunning = m_vncServer->isRunning();
        if (!m_vncServer->start(static_cast<quint16>(port), bind, password, fps, encoding)) {
            return errorResult(QString("Failed to start VNC server on %1:%2").arg(bind.toString()).arg(port));
        }
        out["status"] = wasRunning ? "restarted" : "started";
        out["vnc"] = vncStatusJson(m_vncServer);
    }

    // ---- WebRTC ----
    if (doWebRtc) {
        if (!m_webRtcServer) {
            return errorResult("WebRTC server is not initialized");
        }
        WebRtcServerConfig cfg;
        cfg.bindAddress = settings.getWebRtcBindAddress();
        if (cfg.bindAddress.trimmed().isEmpty()) cfg.bindAddress = QStringLiteral("0.0.0.0");
        const bool explicitPort = args.contains("port");
        int port = explicitPort ? args.value("port").toInt(settings.getWebRtcPort())
                                : settings.getWebRtcPort();
        if (port <= 0 || port > 65535) {
            return errorResult("Invalid port: must be 1..65535");
        }
        // Older configurations saved the WebRTC port as 8080, which is also the MCP
        // SSE server's default port. When no explicit port was requested and the saved
        // port is already taken (typically by MCP itself), move to the next free port
        // so "server_start all" works without the caller knowing about the conflict.
        // A restart of our own running server is not a conflict: its listener stays
        // open until start() stops it, so keep the current port in that case.
        const bool ownPort = m_webRtcServer->isRunning()
                             && static_cast<int>(m_webRtcServer->port()) == port;
        if (!explicitPort && !ownPort && !tcpPortAvailable(static_cast<quint16>(port))) {
            const int fallback = nextAvailableTcpPort(qMax(port + 1, 8090));
            if (fallback > 0) {
                qWarning() << "MCP server_start: WebRTC port" << port << "is in use, using"
                           << fallback << "instead";
                port = fallback;
            }
        }
        cfg.port = static_cast<quint16>(port);
        cfg.accessToken = args.contains("token") ? args.value("token").toString()
                                                 : settings.getWebRtcAccessToken();
        int fps = args.contains("fps") ? args.value("fps").toInt(settings.getWebRtcFps())
                                       : settings.getWebRtcFps();
        cfg.fps = qBound(1, fps, 60);
        cfg.width = args.contains("width") ? args.value("width").toInt(settings.getWebRtcWidth())
                                           : settings.getWebRtcWidth();
        cfg.height = args.contains("height") ? args.value("height").toInt(settings.getWebRtcHeight())
                                             : settings.getWebRtcHeight();
        int kbps = settings.getWebRtcBitrateKbps();
        if (args.contains("bitrateKbps")) kbps = args.value("bitrateKbps").toInt(kbps);
        else if (args.contains("bitrate")) kbps = args.value("bitrate").toInt(kbps);
        cfg.bitrateKbps = qBound(100, kbps, 50000);
        cfg.encoder = args.contains("encoder") ? args.value("encoder").toString().trimmed().toLower()
                                               : settings.getWebRtcEncoder();
        if (cfg.encoder.isEmpty()) cfg.encoder = QStringLiteral("auto");
        cfg.hardwareH264 = args.contains("hardwareH264") ? args.value("hardwareH264").toBool()
                                                         : settings.getWebRtcHardwareH264();
        if (args.contains("stun")) cfg.stunServer = args.value("stun").toString();
        else if (args.contains("stunServer")) cfg.stunServer = args.value("stunServer").toString();
        else cfg.stunServer = settings.getWebRtcStunServer();

        const bool wasRunning = m_webRtcServer->isRunning();
        if (!m_webRtcServer->start(cfg)) {
            return errorResult(QString("Failed to start WebRTC server on port %1").arg(cfg.port));
        }
        out["status"] = wasRunning ? "restarted" : "started";
        out["webrtc"] = webrtcStatusJson(m_webRtcServer);
    }

    // ---- RustDesk ----
    if (doRustDesk) {
        if (!m_rustDeskServer) {
            return errorResult("RustDesk server is not initialized");
        }
        RustDeskServerConfig cfg;
        cfg.bindAddress = settings.getRustDeskBindAddress();
        if (cfg.bindAddress.trimmed().isEmpty()) cfg.bindAddress = QStringLiteral("0.0.0.0");
        int port = args.contains("port") ? args.value("port").toInt(settings.getRustDeskPort())
                                         : settings.getRustDeskPort();
        if (port <= 0 || port > 65535) {
            return errorResult("Invalid port: must be 1..65535");
        }
        cfg.port = static_cast<quint16>(port);
        cfg.password = args.contains("password") ? args.value("password").toString()
                                                 : settings.getRustDeskPassword();
        int fps = args.contains("fps") ? args.value("fps").toInt(settings.getRustDeskFps())
                                       : settings.getRustDeskFps();
        cfg.fps = qBound(1, fps, 60);
        int gop = settings.getRustDeskGopSeconds();
        if (args.contains("gop")) gop = args.value("gop").toInt(gop);
        else if (args.contains("gopSeconds")) gop = args.value("gopSeconds").toInt(gop);
        cfg.gopSeconds = qBound(1, gop, 10);
        cfg.quality = args.contains("quality") ? args.value("quality").toString().trimmed().toLower()
                                               : settings.getRustDeskQuality();
        if (cfg.quality != QLatin1String("low") && cfg.quality != QLatin1String("balanced")
            && cfg.quality != QLatin1String("best")) {
            cfg.quality = QStringLiteral("balanced");
        }
        cfg.codec = args.contains("codec") ? args.value("codec").toString().trimmed().toLower()
                                           : settings.getRustDeskCodec();
        if (cfg.codec != QLatin1String("auto") && cfg.codec != QLatin1String("h264")
            && cfg.codec != QLatin1String("h265") && cfg.codec != QLatin1String("vp8")) {
            cfg.codec = QStringLiteral("auto");
        }
        cfg.hardwareH264 = args.contains("hardwareH264") ? args.value("hardwareH264").toBool()
                                                         : settings.getRustDeskHardwareH264();
        if (args.contains("width")) cfg.width = qMax(0, args.value("width").toInt(0));
        if (args.contains("height")) cfg.height = qMax(0, args.value("height").toInt(0));
        if ((cfg.width > 0) != (cfg.height > 0)) {
            return errorResult("width and height must be given together (or omit both to auto-detect)");
        }
        cfg.relayEnabled = args.contains("relay") ? args.value("relay").toBool()
                                                  : settings.getRustDeskRelayEnabled();
        cfg.idServer = args.contains("id_server") ? args.value("id_server").toString()
                                                  : settings.getRustDeskIdServer();
        cfg.relayServer = args.contains("relay_server") ? args.value("relay_server").toString()
                                                         : settings.getRustDeskRelayServer();
        cfg.key = args.contains("key") ? args.value("key").toString() : settings.getRustDeskKey();
        cfg.deviceId = args.contains("device_id") ? args.value("device_id").toString()
                                                  : settings.getRustDeskDeviceId();
        if (cfg.relayEnabled && cfg.idServer.trimmed().isEmpty()) {
            return errorResult("RustDesk relay mode requires an ID server address (id_server)");
        }

        const bool wasRunning = m_rustDeskServer->isRunning();
        if (wasRunning) {
            m_rustDeskServer->stop();
        }
        if (!m_rustDeskServer->start(cfg)) {
            return errorResult(QString("Failed to start RustDesk server on %1:%2")
                                   .arg(cfg.bindAddress).arg(cfg.port));
        }
        out["status"] = wasRunning ? "restarted" : "started";
        out["rustdesk"] = rustDeskStatusJson(m_rustDeskServer);
    }

    // The caller can request starting only one server and stopping the others.
    if (args.value("stop_others").toBool(false)) {
        if (!doVnc && m_vncServer && m_vncServer->isRunning()) m_vncServer->stop();
        if (!doWebRtc && m_webRtcServer && m_webRtcServer->isRunning()) m_webRtcServer->stop();
        if (!doRustDesk && m_rustDeskServer && m_rustDeskServer->isRunning()) m_rustDeskServer->stop();
    }

    if (server == QLatin1String("all")) {
        out["vnc"] = vncStatusJson(m_vncServer);
        out["webrtc"] = webrtcStatusJson(m_webRtcServer);
        out["rustdesk"] = rustDeskStatusJson(m_rustDeskServer);
    }

    out["server"] = server;
    return jsonResult(out);
}

QJsonObject McpToolHandler::toolServerStop(const QJsonObject& args)
{
    const QString server = args.value("server").toString().trimmed().toLower();
    bool doVnc = false, doWebRtc = false, doRustDesk = false;
    if (!parseServerArg(server, &doVnc, &doWebRtc, &doRustDesk)) {
        return errorResult(QString("Unsupported server '%1' (use 'all', 'vnc', 'webrtc' or 'rustdesk')").arg(server));
    }
    if (doVnc && !m_vncServer) {
        return errorResult("VNC server is not initialized");
    }

    bool anyWasRunning = false;
    QJsonObject out;
    if (doVnc) {
        anyWasRunning = anyWasRunning || m_vncServer->isRunning();
        m_vncServer->stop();
        out["vnc"] = vncStatusJson(m_vncServer);
    }
    if (doWebRtc) {
        if (m_webRtcServer) {
            anyWasRunning = anyWasRunning || m_webRtcServer->isRunning();
            m_webRtcServer->stop();
        }
        out["webrtc"] = webrtcStatusJson(m_webRtcServer);
    }
    if (doRustDesk) {
        if (m_rustDeskServer) {
            anyWasRunning = anyWasRunning || m_rustDeskServer->isRunning();
            m_rustDeskServer->stop();
        }
        out["rustdesk"] = rustDeskStatusJson(m_rustDeskServer);
    }
    out["status"] = anyWasRunning ? "stopped" : "not_running";
    out["server"] = server.isEmpty() ? QStringLiteral("all") : server;
    return jsonResult(out);
}

// ==========================================================================
// Remote client (viewer) tools: client_status / client_connect / client_disconnect
// ==========================================================================

QJsonObject McpToolHandler::toolClientStatus(const QJsonObject& args)
{
    Q_UNUSED(args);
    QJsonObject out = RemoteClientManager::instance().statusJson();
    out["status"] = RemoteClientManager::instance().isConnected() ? QStringLiteral("connected")
                 : RemoteClientManager::instance().isConnecting() ? QStringLiteral("connecting")
                 : QStringLiteral("disconnected");
    return jsonResult(out);
}

QJsonObject McpToolHandler::toolClientConnect(const QJsonObject& args)
{
    QString type = args.value("type").toString().trimmed().toLower();
    if (type.isEmpty()) {
        type = QStringLiteral("vnc");
    }
    const QString host = args.value("host").toString().trimmed();
    if (host.isEmpty()) {
        return errorResult("Missing required argument: host");
    }
    if (type != QLatin1String("vnc") && type != QLatin1String("webrtc") && type != QLatin1String("rustdesk")) {
        return errorResult(QString("Unsupported client type '%1' (use 'vnc', 'webrtc' or 'rustdesk')").arg(type));
    }
    int port = args.value("port").toInt(0);
    if (port <= 0) {
        port = RemoteClientManager::defaultPort(type);
    }
    if (port <= 0 || port > 65535) {
        return errorResult(QString("Invalid port %1").arg(port));
    }
    QString password = args.value("password").toString();
    // VNC VncAuth only uses the first 8 characters by protocol.
    if (type == QLatin1String("vnc") && password.size() > 8) {
        password = password.left(8);
    }
    const QString token = args.value("token").toString();

    RemoteClientManager &rc = RemoteClientManager::instance();
    if (rc.isConnected() || rc.isConnecting()) {
        rc.disconnectSession();
    }

    QJsonObject out;
    out["type"] = type;
    out["host"] = host;
    out["port"] = port;
    if (!rc.connectTo(type, host, static_cast<quint16>(port), password, token)) {
        out["error"] = QString("Failed to start %1 client to %2:%3").arg(type, host).arg(port);
        return jsonResult(out);
    }
    out["status"] = QStringLiteral("connecting");
    out["message"] = QString("Connecting %1 client to %2:%3").arg(type, host).arg(port);
    return jsonResult(out);
}

QJsonObject McpToolHandler::toolClientDisconnect(const QJsonObject& args)
{
    Q_UNUSED(args);
    RemoteClientManager &rc = RemoteClientManager::instance();
    const bool wasActive = rc.isConnected() || rc.isConnecting();
    rc.disconnectSession();
    QJsonObject out;
    out["status"] = QStringLiteral("disconnected");
    out["wasActive"] = wasActive;
    return jsonResult(out);
}

// ==========================================================================
// Helpers
// ==========================================================================

QJsonObject McpToolHandler::textResult(const QString& text)
{
    QJsonObject content = McpProtocol::textContent(text);
    QJsonArray contents{ content };
    return McpProtocol::toolResult(contents);
}

QJsonObject McpToolHandler::errorResult(const QString& message)
{
    return McpProtocol::toolError(message);
}

// Wrap a bare JSON object into MCP tool-result content. SharedToolExecutor returns
// plain QJsonObjects; MCP clients require {"content":[{type,text}], "isError"?}.
QJsonObject McpToolHandler::jsonResult(const QJsonObject& obj)
{
    if (obj.contains("error")) {
        return errorResult(obj.value("error").toString());
    }
    const QString text = QString::fromUtf8(
        QJsonDocument(obj).toJson(QJsonDocument::Compact));
    return textResult(text);
}

int McpToolHandler::parseMouseButton(const QString& button)
{
    if (button == "right") return Qt::RightButton;
    if (button == "middle") return Qt::MiddleButton;
    return Qt::LeftButton;  // default
}
