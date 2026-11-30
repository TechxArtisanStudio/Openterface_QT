#!/bin/bash
# OpenterfaceQT Launcher - Sets up bundled library paths
# This script ensures bundled Qt6, FFmpeg, and GStreamer libraries are loaded with proper priority

# ============================================
# Error Handling & Logging
# ============================================
LAUNCHER_LOG="/tmp/openterfaceqt-launcher-$(date +%s).log"
CLEANUP_HANDLER_RAN=0

{
    echo "=== OpenterfaceQT Launcher Started at $(date) ==="
    echo "Script PID: $$"
    echo "Arguments: $@"
} | tee "$LAUNCHER_LOG"

# Trap errors and log them (but don't use set -e to allow graceful library lookups)
# Only trap real errors, not expected return codes from find_library function
trap 'if [ $? -ne 1 ] && [ $? -ne 143 ] && [ $? -ne 137 ]; then echo "ERROR at line $LINENO: $BASH_COMMAND" | tee -a "$LAUNCHER_LOG"; fi' ERR

# ============================================
# Library Path Setup (CRITICAL for bundled libs)
# ============================================
# Ensure bundled Qt6 and FFmpeg libraries are found FIRST (before system libraries)
# This guarantees we use our bundled versions, not system versions

# Bundled library paths in priority order
BUNDLED_LIB_PATHS=(
    "/usr/lib/openterfaceqt/qt6"
    "/usr/lib/openterfaceqt/ffmpeg"
    "/usr/lib/openterfaceqt/gstreamer"
    "/usr/lib/openterfaceqt"
)

# Fedora system library paths (fallback for system dependencies)
FEDORA_SYSTEM_LIB_PATHS=(
    "/usr/lib64"
    "/usr/lib"
    "/usr/local/lib64"
    "/usr/local/lib"
)

# Build LD_LIBRARY_PATH with bundled libraries at the front
LD_LIBRARY_PATH_NEW=""
for lib_path in "${BUNDLED_LIB_PATHS[@]}"; do
    if [ -d "$lib_path" ]; then
        if [ -z "$LD_LIBRARY_PATH_NEW" ]; then
            LD_LIBRARY_PATH_NEW="${lib_path}"
        else
            LD_LIBRARY_PATH_NEW="${LD_LIBRARY_PATH_NEW}:${lib_path}"
        fi
    fi
done

# Append existing LD_LIBRARY_PATH (if any)
if [ -n "$LD_LIBRARY_PATH" ]; then
    LD_LIBRARY_PATH_NEW="${LD_LIBRARY_PATH_NEW}:${LD_LIBRARY_PATH}"
fi

# Append Fedora system library paths at the end
for lib_path in "${FEDORA_SYSTEM_LIB_PATHS[@]}"; do
    if [ -d "$lib_path" ]; then
        LD_LIBRARY_PATH_NEW="${LD_LIBRARY_PATH_NEW}:${lib_path}"
    fi
done

export LD_LIBRARY_PATH="${LD_LIBRARY_PATH_NEW}"

# ============================================
# LD_PRELOAD Setup (MOST CRITICAL - Override binary's RPATH)
# ============================================
# CRITICAL: The binary was compiled with RPATH pointing to system Qt libraries.
# LD_PRELOAD must force bundled Qt libraries to load FIRST before any others.
# This is THE KEY to avoiding "version `Qt_6_PRIVATE_API' not found" errors.

PRELOAD_LIBS=()

# Qt6 core libraries - MUST be preloaded in correct order
# The order is critical: Core first, then Gui, then everything else
QT6_CORE_LIBS=(
    "libQt6Core"      # MUST be first
    "libQt6Gui"       # Must be before other modules
)

# Qt6 module libraries - COMPREHENSIVE list including all possible Qt6 libraries
# This ensures no system Qt libraries can sneak in through hidden dependencies
# CRITICAL: Multimedia must come early to prevent system Multimedia from loading
QT6_MODULE_LIBS=(
    "libQt6Multimedia"       # CRITICAL: Must load bundled multimedia BEFORE other modules
    "libQt6MultimediaWidgets"  # Must follow Multimedia
    "libQt6Widgets"
    "libQt6SerialPort"
    "libQt6Network"
    "libQt6OpenGL"
    "libQt6Xml"
    "libQt6Concurrent"
    "libQt6DBus"
    "libQt6Svg"
    "libQt6SvgWidgets"      # CRITICAL: Must be preloaded to prevent system version from loading
    "libQt6Quick"
    "libQt6Qml"
    "libQt6QuickWidgets"
    "libQt6PrintSupport"
    "libQt6QmlModels"          # CRITICAL: Prevents system Qt6 QmlModels from loading
    "libQt6QmlWorkerScript"    # QML worker script support
    # ========== CRITICAL PLATFORM PLUGINS ==========
    "libQt6XcbQpa"             # CRITICAL: X11/XCB platform support (required by xcb plugin)
    "libQt6WaylandClient"      # Wayland client support
)

# Helper function to find library with any version suffix
find_library() {
    local lib_base="$1"
    local lib_dir="$2"
    
    if [ ! -d "$lib_dir" ]; then
        return 1
    fi
    
    # Try to find the library with various version suffixes in priority order
    # Most specific versions first (e.g., .so.6.6.3), then generic versions
    local found_lib=""
    
    # Try exact library files (prefer versioned over generic)
    for pattern in "$lib_base.so.*" "$lib_base.so"; do
        # Use find instead of ls to avoid issues with globbing and spaces
        found_lib=$(find "$lib_dir" -maxdepth 1 -name "$pattern" -type f 2>/dev/null | head -n 1)
        if [ -n "$found_lib" ]; then
            echo "$found_lib"
            return 0
        fi
    done
    
    return 1
}

# Load core libraries first
for lib in "${QT6_CORE_LIBS[@]}"; do
    lib_path=$(find_library "$lib" "/usr/lib/openterfaceqt/qt6")
    if [ -n "$lib_path" ]; then
        PRELOAD_LIBS+=("$lib_path")
    fi
done

# Then load module libraries
for lib in "${QT6_MODULE_LIBS[@]}"; do
    lib_path=$(find_library "$lib" "/usr/lib/openterfaceqt/qt6")
    if [ -n "$lib_path" ]; then
        PRELOAD_LIBS+=("$lib_path")
    fi
done

# GStreamer libraries - essential for media handling
GSTREAMER_LIBS=(
    "libgstreamer-1.0"
    "libgstbase-1.0"
    "libgstapp-1.0"
    "libgstvideo-1.0"
    "libgstaudio-1.0"
    "libgstcodecs-1.0"
    "libgstcodecparsers-1.0"
    "libgstpbutils-1.0"
    "libgsttag-1.0"
    "liborc-0.4"
)

# Load GStreamer libraries
for lib in "${GSTREAMER_LIBS[@]}"; do
    lib_path=$(find_library "$lib" "/usr/lib/openterfaceqt/gstreamer")
    if [ -n "$lib_path" ]; then
        PRELOAD_LIBS+=("$lib_path")
    else
        # Log missing libraries for debugging (suppress in non-debug mode)
        if [ "${OPENTERFACE_DEBUG}" = "1" ] || [ "${OPENTERFACE_DEBUG}" = "true" ]; then
            echo "⚠️  GStreamer library not found: $lib" >&2
        fi
    fi
done

# FFmpeg libraries - essential for video/audio encoding and decoding
FFMPEG_LIBS=(
    "libavformat"
    "libavcodec"
    "libavutil"
    "libswscale"
    "libswresample"
    "libavfilter"
    "libavdevice"
)

# Load FFmpeg libraries
for lib in "${FFMPEG_LIBS[@]}"; do
    lib_path=$(find_library "$lib" "/usr/lib/openterfaceqt/ffmpeg")
    if [ -n "$lib_path" ]; then
        PRELOAD_LIBS+=("$lib_path")
    else
        # Log missing libraries for debugging (suppress in non-debug mode)
        if [ "${OPENTERFACE_DEBUG}" = "1" ] || [ "${OPENTERFACE_DEBUG}" = "true" ]; then
            echo "⚠️  FFmpeg library not found: $lib" >&2
        fi
    fi
done

# Common/System libraries - essential support libraries
COMMON_LIBS=(
    "libusb-1.0"
    "libgudev-1.0"
    "libv4l1"
    "libv4l2"
    "libv4l2rds"
    "libv4lconvert"
    "libXv"
)

# Load common libraries
for lib in "${COMMON_LIBS[@]}"; do
    lib_path=$(find_library "$lib" "/usr/lib/openterfaceqt")
    if [ -z "$lib_path" ]; then
        # Try gstreamer subdirectory for v4l libraries
        lib_path=$(find_library "$lib" "/usr/lib/openterfaceqt/gstreamer")
    fi
    if [ -n "$lib_path" ]; then
        PRELOAD_LIBS+=("$lib_path")
    else
        # Log missing libraries for debugging (suppress in non-debug mode)
        if [ "${OPENTERFACE_DEBUG}" = "1" ] || [ "${OPENTERFACE_DEBUG}" = "true" ]; then
            echo "⚠️  Common library not found: $lib" >&2
        fi
    fi
done

# ============================================
# Platform Support Libraries (CRITICAL!)
# ============================================
# These are needed by platform plugins (xcb, wayland, etc)
# Try to find them in bundled first, then system
PLATFORM_SUPPORT_LIBS=(
    "libQt6XcbQpa"             # X11/XCB support
    "libQt6WaylandClient"      # Wayland support
)

# Search for platform libraries in bundled location first, then system
for lib in "${PLATFORM_SUPPORT_LIBS[@]}"; do
    # Try bundled first
    lib_path=$(find_library "$lib" "/usr/lib/openterfaceqt/qt6")
    
    # If not in bundled, try system location (as fallback)
    if [ -z "$lib_path" ]; then
        lib_path=$(find_library "$lib" "/lib64")
        if [ -z "$lib_path" ]; then
            lib_path=$(find_library "$lib" "/usr/lib64")
        fi
    fi
    
    # Add to preload if found
    if [ -n "$lib_path" ]; then
        PRELOAD_LIBS+=("$lib_path")
    else
        if [ "${OPENTERFACE_DEBUG}" = "1" ] || [ "${OPENTERFACE_DEBUG}" = "true" ]; then
            echo "⚠️  Platform library not found: $lib" >&2
        fi
    fi
done

# ============================================
# X11/XCB Support Libraries
# ============================================
# Required by xcb platform plugin to connect to X11 display
# CRITICAL: libxcb-cursor is required by Qt6 >= 6.5.0 for xcb platform plugin
XCB_SUPPORT_LIBS=(
    "libxcb"
    "libX11"
    "libxcb-cursor"        # CRITICAL for Qt6 >= 6.5.0
    "libxcb-render"
    "libxcb-xkb"
    "libxkbcommon"
    "libxkbcommon-x11"
    "libXv"
)

# Search for XCB libraries in system locations (not bundled)
MISSING_XCB_LIBS=()
for lib in "${XCB_SUPPORT_LIBS[@]}"; do
    lib_path=$(find_library "$lib" "/lib64")
    if [ -z "$lib_path" ]; then
        lib_path=$(find_library "$lib" "/usr/lib64")
    fi
    
    # Add to preload if found
    if [ -n "$lib_path" ]; then
        PRELOAD_LIBS+=("$lib_path")
    else
        # Track missing libraries, especially critical ones
        if [ "$lib" = "libxcb-cursor" ]; then
            MISSING_XCB_LIBS+=("$lib (CRITICAL for Qt6 >= 6.5.0)")
        else
            MISSING_XCB_LIBS+=("$lib")
        fi
        
        if [ "${OPENTERFACE_DEBUG}" = "1" ] || [ "${OPENTERFACE_DEBUG}" = "true" ]; then
            echo "⚠️  XCB library not found: $lib" >&2
        fi
    fi
done

# ============================================
# Wayland Support Libraries (FEDORA OPTIMIZED)
# ============================================
# CRITICAL: Required for Wayland platform plugin support
# On modern Fedora systems, Wayland is the default and preferred display server
# These libraries are essential for Qt6 on Wayland-based systems
WAYLAND_SUPPORT_LIBS=(
    "libwayland-client"        # Core Wayland client library
    "libwayland-cursor"        # Cursor support on Wayland
    "libwayland-egl"           # OpenGL on Wayland
    "libxkbcommon"             # Keyboard layout support (used by Wayland)
    "libxkbcommon-x11"         # X11 integration with XKB (may be needed for hybrid setups)
)

# Search for Wayland libraries in system locations (multiple search paths)
MISSING_WAYLAND_LIBS=()
for lib in "${WAYLAND_SUPPORT_LIBS[@]}"; do
    lib_path=""
    
    # Search in multiple standard locations
    for search_dir in /lib64 /usr/lib64 /usr/lib /lib /usr/local/lib; do
        lib_path=$(find_library "$lib" "$search_dir" 2>/dev/null)
        if [ -n "$lib_path" ]; then
            break
        fi
    done
    
    # Add to preload if found
    if [ -n "$lib_path" ]; then
        PRELOAD_LIBS+=("$lib_path")
    else
        MISSING_WAYLAND_LIBS+=("$lib")
        
        if [ "${OPENTERFACE_DEBUG}" = "1" ] || [ "${OPENTERFACE_DEBUG}" = "true" ]; then
            echo "⚠️  Wayland library not found: $lib" >&2
        fi
    fi
done

# Build LD_PRELOAD string with proper precedence
if [ ${#PRELOAD_LIBS[@]} -gt 0 ]; then
    PRELOAD_STR=$(IFS=':'; echo "${PRELOAD_LIBS[*]}")
    # PREPEND to any existing LD_PRELOAD to ensure our libs take priority
    if [ -z "$LD_PRELOAD" ]; then
        export LD_PRELOAD="$PRELOAD_STR"
    else
        export LD_PRELOAD="$PRELOAD_STR:$LD_PRELOAD"
    fi
    
    # CRITICAL: Force removal of system Qt library paths from search
    # This prevents the loader from finding system Qt libraries as fallback
    # We do this by preloading the bundled Qt library which intercepts symbol lookups
    unset LD_LIBRARY_PATH_APPEND
    
    # Always log comprehensive preload info
    {
        echo "========================================"
        echo "LD_PRELOAD Configuration (${#PRELOAD_LIBS[@]} libraries)"
        echo "========================================"
        for ((i=0; i<${#PRELOAD_LIBS[@]}; i++)); do
            echo "  [$((i+1))/${#PRELOAD_LIBS[@]}] ${PRELOAD_LIBS[$i]}"
        done
        echo "========================================"
    } | tee -a "$LAUNCHER_LOG"
else
    {
        echo "⚠️  Warning: No Qt6 libraries found for LD_PRELOAD" >&2
    } | tee -a "$LAUNCHER_LOG"
fi

# ============================================
# Qt Plugin Path Setup
# ============================================
if [ -z "$QT_PLUGIN_PATH" ]; then
    QT_PLUGIN_PATHS=()
    
    # Check bundled location first
    if [ -d "/usr/lib/openterfaceqt/qt6/plugins" ]; then
        QT_PLUGIN_PATHS+=("/usr/lib/openterfaceqt/qt6/plugins")
    fi
    
    # Add system locations as fallback
    if [ -d "/usr/lib/qt6/plugins" ]; then
        QT_PLUGIN_PATHS+=("/usr/lib/qt6/plugins")
    fi
    
    # Join with colons
    QT_PLUGIN_PATH=$(printf '%s:' "${QT_PLUGIN_PATHS[@]}" | sed 's/:$//')
    export QT_PLUGIN_PATH="${QT_PLUGIN_PATH}"
    
    # Export multimedia plugin path explicitly (CRITICAL FIX)
    # This ensures Qt Multimedia backends can be found
    export QT_MULTIMEDIA_PLUGINS="/usr/lib/openterfaceqt/qt6/plugins/multimedia"
fi

# ============================================
# Qt Platform Plugin Path Setup (CRITICAL)
# ============================================
if [ -z "$QT_QPA_PLATFORM_PLUGIN_PATH" ]; then
    QT_PLATFORM_PLUGIN_PATHS=()
    
    # Check bundled location first
    if [ -d "/usr/lib/openterfaceqt/qt6/plugins/platforms" ]; then
        QT_PLATFORM_PLUGIN_PATHS+=("/usr/lib/openterfaceqt/qt6/plugins/platforms")
    fi
    
    # Add system locations as fallback
    if [ -d "/usr/lib/qt6/plugins/platforms" ]; then
        QT_PLATFORM_PLUGIN_PATHS+=("/usr/lib/qt6/plugins/platforms")
    fi
    
    # Join with colons
    QT_QPA_PLATFORM_PLUGIN_PATH=$(printf '%s:' "${QT_PLATFORM_PLUGIN_PATHS[@]}" | sed 's/:$//')
    export QT_QPA_PLATFORM_PLUGIN_PATH="${QT_QPA_PLATFORM_PLUGIN_PATH}"
fi

# ============================================
# QML Import Path Setup
# ============================================
if [ -z "$QML2_IMPORT_PATH" ]; then
    QML_IMPORT_PATHS=()
    
    # Check bundled location first
    if [ -d "/usr/lib/openterfaceqt/qt6/qml" ]; then
        QML_IMPORT_PATHS+=("/usr/lib/openterfaceqt/qt6/qml")
    fi
    
    # Add system locations as fallback
    if [ -d "/usr/lib/qt6/qml" ]; then
        QML_IMPORT_PATHS+=("/usr/lib/qt6/qml")
    fi
    
    if [ -d "/usr/lib64/qt6/qml" ]; then
        QML_IMPORT_PATHS+=("/usr/lib64/qt6/qml")
    fi
    
    # Join with colons
    QML2_IMPORT_PATH=$(printf '%s:' "${QML_IMPORT_PATHS[@]}" | sed 's/:$//')
    export QML2_IMPORT_PATH="${QML2_IMPORT_PATH}"
fi

# ============================================
# GStreamer Plugin Path Setup (CRITICAL FOR RPM)
# ============================================
# CRITICAL: Force bundled GStreamer plugins ONLY for RPM packages
# System GStreamer plugins will conflict with bundled Qt Multimedia
GST_PLUGIN_PATHS=()

# Bundled GStreamer plugins (PRIMARY - MUST be first)
if [ -d "/usr/lib/openterfaceqt/gstreamer/gstreamer-1.0" ]; then
    GST_PLUGIN_PATHS+=("/usr/lib/openterfaceqt/gstreamer/gstreamer-1.0")
fi

# Join with colons (do NOT add system plugins - they cause version conflicts)
GST_PLUGIN_PATH=$(printf '%s:' "${GST_PLUGIN_PATHS[@]}" | sed 's/:$//')
export GST_PLUGIN_PATH="${GST_PLUGIN_PATH}"
# GStreamer 1.24+ only honours the versioned variable; the old
# GST_PLUGIN_SYSTEM_PATH is ignored, which let host plugins mix with the
# bundled 1.26 set and deadlock gst_init on duplicate element GTypes.
export GST_PLUGIN_SYSTEM_PATH_1_0="${GST_PLUGIN_PATH}"

# Use the bundled scanner so plugins are scanned out-of-process even on systems
# without a GStreamer installation (in-process scanning deadlocks on GType races).
if [ -x "/usr/lib/openterfaceqt/libexec/gstreamer-1.0/gst-plugin-scanner" ]; then
    export GST_PLUGIN_SCANNER="/usr/lib/openterfaceqt/libexec/gstreamer-1.0/gst-plugin-scanner"
fi

# ============================================
# Qt Platform Hints - Fedora Optimized
# ============================================
# Try to detect available platform and set appropriate hint
# Common platforms: xcb (X11), wayland, offscreen, linuxfb
# 
# FEDORA OPTIMIZATION: Prefer Wayland over X11/XCB
# - Modern Fedora systems default to Wayland (RHEL/Fedora 21+)
# - Wayland is more secure, modern, and recommended for new apps
# - XCB/X11 is used as fallback for compatibility
# - Offscreen is last resort for headless/display-less environments
if [ -z "$QT_QPA_PLATFORM" ]; then
    # Check if we're in a graphical environment
    if [ -z "$DISPLAY" ] && [ -z "$WAYLAND_DISPLAY" ]; then
        # No display - use offscreen rendering (safe fallback)
        export QT_QPA_PLATFORM="offscreen"
        
        if [ "${OPENTERFACE_DEBUG}" = "1" ] || [ "${OPENTERFACE_DEBUG}" = "true" ]; then
            {
                echo "⚠️  WARNING: No DISPLAY or WAYLAND_DISPLAY detected!"
                echo "Using offscreen rendering as fallback."
                echo ""
                echo "This usually happens when:"
                echo "  1. Running from a cron job or service (no X11/Wayland connection)"
                echo "  2. SSH connection without X11 forwarding (-X flag)"
                echo "  3. Running as a different user (try: sudo -E openterfaceQT)"
                echo ""
                echo "To connect to your display, try:"
                echo "  # For X11:"
                echo "  export DISPLAY=:0"
                echo "  openterfaceQT"
                echo ""
                echo "  # Or for Wayland:"
                echo "  export WAYLAND_DISPLAY=wayland-0"
                echo "  openterfaceQT"
                echo ""
            } | tee -a "$LAUNCHER_LOG"
        fi
    else
        # ========================================
        # FEDORA PRIORITY: XCB > Wayland > Auto-detect
        # ========================================
        # On modern Fedora systems, Wayland is the default and preferred platform
        # Only fall back to XCB if explicitly needed or if Wayland is not available
        
        if [ -n "$DISPLAY" ]; then
            export QT_QPA_PLATFORM="xcb"
            export OPENTERFACE_LAUNCHER_PLATFORM="xcb"
            
            if [ "${OPENTERFACE_DEBUG}" = "1" ] || [ "${OPENTERFACE_DEBUG}" = "true" ]; then
                {
                    echo ""
                    echo "⚠️  Platform Detection: Using XCB (Wayland not detected by ANY method)"
                    echo "   DISPLAY=$DISPLAY"
                    echo "   XDG_SESSION_TYPE=${XDG_SESSION_TYPE:-unknown}"
                    echo "   LD_PRELOAD contains libwayland-client: $(echo "$LD_PRELOAD" | grep -q "libwayland-client" && echo "YES" || echo "NO")"
                    echo "   Setting QT_QPA_PLATFORM=xcb"
                    echo ""
                    echo "   To use Wayland instead, set:"
                    echo "   export WAYLAND_DISPLAY=wayland-0"
                    echo "   export QT_QPA_PLATFORM=wayland"
                } | tee -a "$LAUNCHER_LOG"
            fi
        elif [ -n "$WAYLAND_DISPLAY" ]; then
            # Wayland is explicitly requested - use it (HIGHEST PRIORITY)
            export QT_QPA_PLATFORM="wayland"
            
            if [ "${OPENTERFACE_DEBUG}" = "1" ] || [ "${OPENTERFACE_DEBUG}" = "true" ]; then
                {
                    echo "✅ Platform Detection: Using Wayland (explicitly requested)"
                    echo "   WAYLAND_DISPLAY=$WAYLAND_DISPLAY"
                } | tee -a "$LAUNCHER_LOG"
            fi
        fi
    fi
fi


# ============================================
# Debug Mode
# ============================================
if [ "${OPENTERFACE_DEBUG}" = "1" ] || [ "${OPENTERFACE_DEBUG}" = "true" ]; then
    {
        echo "========================================" 
        echo "OpenterfaceQT Runtime Environment Setup" 
        echo "========================================" 
        echo "LD_LIBRARY_PATH=$LD_LIBRARY_PATH" 
        echo "LD_PRELOAD=$LD_PRELOAD" 
        echo "QT_PLUGIN_PATH=$QT_PLUGIN_PATH" 
        echo "QT_QPA_PLATFORM_PLUGIN_PATH=$QT_QPA_PLATFORM_PLUGIN_PATH"
        echo "QT_QPA_PLATFORM=$QT_QPA_PLATFORM"
        echo "QML2_IMPORT_PATH=$QML2_IMPORT_PATH" 
        echo "GST_PLUGIN_PATH=$GST_PLUGIN_PATH" 
        echo "========================================"
        echo ""
        echo "System Qt6 Libraries (should NOT be used):"
        find /lib64 /usr/lib64 -name "libQt6*.so*" -type f 2>/dev/null | head -10 || echo "(none)"
        echo ""
        echo "Bundled Qt6 Libraries (should be used):"
        ls -1 /usr/lib/openterfaceqt/qt6/libQt6*.so* 2>/dev/null | head -10 || echo "(none)"
        echo ""
        echo "Special Check - libQt6QmlModels:"
        echo "  System locations: $(find /lib64 /usr/lib64 -name "*QmlModels*" 2>/dev/null | wc -l) found"
        echo "  Bundled locations: $(find /usr/lib/openterfaceqt -name "*QmlModels*" 2>/dev/null | wc -l) found"
        echo "========================================"
    } | tee -a "$LAUNCHER_LOG"
else
    # Log env vars to file even in non-debug mode for troubleshooting
    {
        echo "LD_LIBRARY_PATH=$LD_LIBRARY_PATH" 
        echo "LD_PRELOAD=$LD_PRELOAD" 
        echo "QT_PLUGIN_PATH=$QT_PLUGIN_PATH" 
        echo "QT_QPA_PLATFORM_PLUGIN_PATH=$QT_QPA_PLATFORM_PLUGIN_PATH" 
        echo "QT_QPA_PLATFORM=$QT_QPA_PLATFORM"
        echo "QML2_IMPORT_PATH=$QML2_IMPORT_PATH" 
        echo "GST_PLUGIN_PATH=$GST_PLUGIN_PATH" 
    } >> "$LAUNCHER_LOG"
fi

# ============================================
# Cleanup Handler - Force Kill on Exit
# ============================================
# This trap ensures that lingering binary processes are properly terminated
cleanup_handler() {
    # Prevent handler from running multiple times
    if [ $CLEANUP_HANDLER_RAN -eq 1 ]; then
        return
    fi
    CLEANUP_HANDLER_RAN=1
    
    local exit_code=$?
    
    {
        echo ""
        echo "=== Cleanup Handler Triggered ===" 
        echo "App PID: $APP_PID"
        echo "Exit Code: $exit_code"
        echo "Time: $(date)"
    } | tee -a "$LAUNCHER_LOG"
    
    # Kill the app if it's still running (gracefully first, then forcefully)
    if [ -n "$APP_PID" ] && kill -0 "$APP_PID" 2>/dev/null; then
        {
            echo "Application process still running (PID: $APP_PID). Attempting graceful termination..."
        } | tee -a "$LAUNCHER_LOG"
        
        # Try graceful termination first (SIGTERM)
        kill -TERM "$APP_PID" 2>/dev/null
        
        # Wait up to 3 seconds for graceful shutdown
        local wait_count=0
        while [ $wait_count -lt 30 ] && kill -0 "$APP_PID" 2>/dev/null; do
            sleep 0.1
            wait_count=$((wait_count + 1))
        done
        
        # If still running, force kill (SIGKILL)
        if kill -0 "$APP_PID" 2>/dev/null; then
            {
                echo "Process did not terminate gracefully. Force killing (SIGKILL)..."
            } | tee -a "$LAUNCHER_LOG"
            kill -KILL "$APP_PID" 2>/dev/null
            sleep 0.5
        fi
    fi
    
    # Kill any remaining child processes of the launcher
    local child_pids=$(pgrep -P $$ 2>/dev/null)
    if [ -n "$child_pids" ]; then
        {
            echo "Killing remaining child processes: $child_pids"
        } | tee -a "$LAUNCHER_LOG"
        kill -KILL $child_pids 2>/dev/null
    fi
    
    # Also try killing any openterfaceQT.bin processes that may have been orphaned
    local orphaned_pids=$(pgrep -f "openterfaceQT\\.bin|openterfaceQT-bin" 2>/dev/null | grep -v "^$$")
    if [ -n "$orphaned_pids" ]; then
        {
            echo "Killing orphaned openterface processes: $orphaned_pids"
        } | tee -a "$LAUNCHER_LOG"
        echo "$orphaned_pids" | xargs kill -KILL 2>/dev/null
    fi
    
    {
        echo "=== Cleanup Complete ===" 
    } | tee -a "$LAUNCHER_LOG"
    
    # Exit with the captured exit code
    exit $exit_code
}

# Set up cleanup trap for normal exit and signals
trap cleanup_handler EXIT INT TERM

# ============================================
# Application Execution
# ============================================
# Locate and execute the OpenterfaceQT binary
# NOTE: The binary is at /usr/bin/openterfaceQT-bin (with -bin extension for RPM)
# This ensures LD_PRELOAD and environment variables are ALWAYS applied

# Try multiple locations for the binary (with fallbacks)
# NOTE: The spec file installs the binary as /usr/bin/openterfaceQT-bin
# This launcher script searches for it in this primary location first
# Do NOT include the launcher path itself (/usr/local/bin/openterfaceQT)
# to avoid infinite recursion. The launcher should be named openterfaceQT or openterfaceQT-launcher.sh
# and the actual binary should be named openterfaceQT-bin or openterfaceQT.bin
OPENTERFACE_BIN=""
for bin_path in \
    "/usr/bin/openterfaceQT-bin" \
    "/usr/local/bin/openterfaceQT.bin" \
    "/usr/bin/openterfaceQT.bin" \
    "/opt/openterface/bin/openterfaceQT.bin" \
    "/usr/local/bin/openterfaceQT-bin" \
    "/opt/openterface/bin/openterfaceQT-bin"; do
    if [ -f "$bin_path" ] && [ -x "$bin_path" ]; then
        OPENTERFACE_BIN="$bin_path"
        break
    fi
done

if [ -z "$OPENTERFACE_BIN" ]; then
    {
        echo "ERROR: OpenterfaceQT binary not found in standard locations" >&2
        echo "Searched:" >&2
        echo "  - /usr/bin/openterfaceQT-bin (PRIMARY - installed by RPM spec)" >&2
        echo "  - /usr/local/bin/openterfaceQT.bin" >&2
        echo "  - /usr/bin/openterfaceQT.bin" >&2
        echo "  - /opt/openterface/bin/openterfaceQT.bin" >&2
        echo "  - /usr/local/bin/openterfaceQT-bin" >&2
        echo "  - /opt/openterface/bin/openterfaceQT-bin" >&2
        echo "" >&2
        echo "NOTE: The RPM spec file installs the binary as /usr/bin/openterfaceQT-bin" >&2
        echo "The launcher script should be installed as /usr/lib/openterfaceqt/launcher.sh" >&2
        echo "Symlink: /usr/local/bin/openterfaceQT -> /usr/lib/openterfaceqt/launcher.sh" >&2
        echo "Launcher log: $LAUNCHER_LOG" >&2
    } | tee -a "$LAUNCHER_LOG"
    exit 1
fi

# Debug: Show what will be executed
{
    echo ""
    echo "========================================" 
    echo "Launcher Execution Summary"
    echo "========================================" 
    echo "Executing: $OPENTERFACE_BIN $@"
    echo "Launcher log: $LAUNCHER_LOG"
    echo ""
    
    # CRITICAL: Check for missing libxcb-cursor
    if [ ${#MISSING_XCB_LIBS[@]} -gt 0 ]; then
        echo "⚠️  WARNING: Missing XCB Libraries!"
        echo "========================================"
        for missing_lib in "${MISSING_XCB_LIBS[@]}"; do
            echo "  ❌ $missing_lib"
        done
        echo ""
        
        # Only show this warning if we're actually using XCB
        if [ "$QT_QPA_PLATFORM" = "xcb" ]; then
            echo "CRITICAL: Qt6 >= 6.5.0 requires XCB libraries for xcb platform plugin!"
            echo ""
            echo "Fix: Install missing libraries with:"
            if command -v dnf >/dev/null 2>&1; then
                # Fedora/RHEL: use xorg-x11-libs which provides all XCB libraries
                echo "  sudo dnf install -y xorg-x11-libs"
                echo ""
                echo "Install all Qt6 platform dependencies:"
                echo "  sudo dnf install -y xorg-x11-libs libxkbcommon libxkbcommon-x11 libwayland-client mesa-libEGL mesa-libGL mesa-libGLES pulseaudio-libs libv4l"
            elif command -v yum >/dev/null 2>&1; then
                # RHEL/CentOS: use xorg-x11-libs
                echo "  sudo yum install -y xorg-x11-libs"
                echo ""
                echo "Install all Qt6 platform dependencies:"
                echo "  sudo yum install -y xorg-x11-libs libxkbcommon libxkbcommon-x11 libwayland-client mesa-libEGL mesa-libGL mesa-libGLES pulseaudio-libs libv4l"
            elif command -v apt >/dev/null 2>&1; then
                # Debian/Ubuntu: individual package names
                echo "  sudo apt install -y libxcb1 libxcb-cursor0 libxcb-icccm4 libxcb-image0 libxcb-keysyms1 libxcb-randr0 libxcb-util1 libxcb-xkb1 libxkbcommon0 libxkbcommon-x11-0 libwayland-client0"
            fi
            echo ""
        else
            echo "Note: XCB libraries are missing, but currently using $QT_QPA_PLATFORM platform."
            echo "These libraries are only needed if you switch to X11/XCB mode."
            echo ""
        fi
        echo "========================================"
        echo ""
    fi
    
    # Check for missing Wayland libraries if using Wayland
    if [ "$QT_QPA_PLATFORM" = "wayland" ] && [ ${#MISSING_WAYLAND_LIBS[@]} -gt 0 ]; then
        echo "⚠️  WARNING: Missing Wayland Libraries!"
        echo "========================================"
        for missing_lib in "${MISSING_WAYLAND_LIBS[@]}"; do
            echo "  ❌ $missing_lib"
        done
        echo ""
        echo "Note: Some Wayland libraries are missing. This may cause issues."
        echo ""
        echo "Fix: Install missing libraries with:"
        if command -v dnf >/dev/null 2>&1; then
            echo "  sudo dnf install -y libwayland-client libwayland-cursor libxkbcommon libxkbcommon-x11"
        elif command -v yum >/dev/null 2>&1; then
            echo "  sudo yum install -y libwayland-client libwayland-cursor libxkbcommon libxkbcommon-x11"
        elif command -v apt >/dev/null 2>&1; then
            echo "  sudo apt install -y libwayland-client0 libwayland-cursor0 libxkbcommon0 libxkbcommon-x11-0"
        fi
        echo ""
        echo "========================================"
        echo ""
    fi
    
    echo "LD_LIBRARY_PATH:"
    echo "  $LD_LIBRARY_PATH" | tr ':' '\n' | sed 's/^/    /'
    echo ""
    echo "LD_PRELOAD (first 5):"
    echo "$LD_PRELOAD" | tr ':' '\n' | head -5 | sed 's/^/    /'
    echo "  ... ($(echo "$LD_PRELOAD" | tr ':' '\n' | wc -l) total libraries)"
    echo ""
    echo "QT_PLUGIN_PATH: $QT_PLUGIN_PATH"
    echo "QT_QPA_PLATFORM_PLUGIN_PATH: $QT_QPA_PLATFORM_PLUGIN_PATH"
    echo "QT_QPA_PLATFORM: $QT_QPA_PLATFORM (🔑 Will use this platform)"
    echo "QML2_IMPORT_PATH: $QML2_IMPORT_PATH"
    echo "GST_PLUGIN_PATH: $GST_PLUGIN_PATH"
    echo "QT_MULTIMEDIA_PLUGINS: $QT_MULTIMEDIA_PLUGINS"
    echo ""
    echo "Environment Detection:"
    echo "  DISPLAY: ${DISPLAY:-'(not set - headless)'}"
    echo "  WAYLAND_DISPLAY: ${WAYLAND_DISPLAY:-'(not set)'}"
    echo "  XDG_SESSION_TYPE: ${XDG_SESSION_TYPE:-'(not set)'}"
    echo ""
    
    echo "🔍 PLATFORM DIAGNOSTICS:"
    echo "========================================"
    
    if [ "$QT_QPA_PLATFORM" = "wayland" ]; then
        echo "✅ WAYLAND MODE: Using Wayland as display server"
        echo ""
        echo "Wayland Environment Check:"
        echo "  WAYLAND_DISPLAY: $WAYLAND_DISPLAY"
        if systemctl --user is-active --quiet wayland-session.target 2>/dev/null; then
            echo "  Wayland session: ✅ ACTIVE (systemd wayland-session.target)"
        else
            echo "  Wayland session: ⚠️  Not running (may still work via WAYLAND_DISPLAY)"
        fi
        
        echo ""
        echo "Wayland Libraries Availability:"
        for lib in "${WAYLAND_SUPPORT_LIBS[@]}"; do
            lib_check=$(find /lib64 /usr/lib64 /usr/lib -name "${lib}*.so*" -type f 2>/dev/null | head -1)
            if [ -n "$lib_check" ]; then
                echo "  ✅ $lib"
            else
                echo "  ❌ $lib (MISSING)"
            fi
        done
        
    elif [ "$QT_QPA_PLATFORM" = "xcb" ]; then
        echo "⚠️  X11/XCB MODE: Using X11 display server (Wayland not detected)"
        echo ""
        echo "X11 Environment Check:"
        echo "  DISPLAY: $DISPLAY"
        if [ -n "$DISPLAY" ]; then
            # Try to connect to the X display
            if timeout 1 xset q >/dev/null 2>&1; then
                echo "  X11 connection: ✅ ACTIVE"
            else
                echo "  X11 connection: ⚠️  Cannot connect to display (may still be usable)"
            fi
        fi
        
        echo ""
        echo "XCB Libraries Availability:"
        for lib in "${XCB_SUPPORT_LIBS[@]}"; do
            lib_check=$(find /lib64 /usr/lib64 /usr/lib -name "${lib}*.so*" -type f 2>/dev/null | head -1)
            if [ -n "$lib_check" ]; then
                echo "  ✅ $lib"
            else
                echo "  ❌ $lib"
            fi
        done
        
        if [ ${#MISSING_XCB_LIBS[@]} -gt 0 ]; then
            echo ""
            echo "⚠️  To switch to Wayland (recommended for Fedora):"
            echo "  export WAYLAND_DISPLAY=wayland-0"
            echo "  $OPENTERFACE_BIN"
        fi
    fi
    
    echo "========================================"
    echo ""
    
    # ========================================
    # COMPREHENSIVE DIAGNOSTIC SECTION
    # ========================================
    echo "DIAGNOSTIC: Checking for Qt Library Conflicts"
    echo "=================================================="
    echo ""
    echo "System Qt6 Libraries in standard locations:"
    SYSTEM_QT_COUNT=$(find /lib64 /usr/lib64 -name "libQt6*.so*" -type f 2>/dev/null | wc -l)
    echo "  Total found: $SYSTEM_QT_COUNT"
    find /lib64 /usr/lib64 -name "libQt6*.so*" -type f 2>/dev/null | head -5 | sed 's/^/    /'
    if [ $SYSTEM_QT_COUNT -gt 5 ]; then
        echo "    ... and $((SYSTEM_QT_COUNT - 5)) more"
    fi
    echo ""
    
    echo "Bundled Qt6 Libraries in /usr/lib/openterfaceqt/qt6/:"
    BUNDLED_QT_COUNT=$(find /usr/lib/openterfaceqt/qt6 -name "libQt6*.so*" -type f 2>/dev/null | wc -l)
    echo "  Total found: $BUNDLED_QT_COUNT"
    find /usr/lib/openterfaceqt/qt6 -name "libQt6*.so*" -type f 2>/dev/null | head -5 | sed 's/^/    /'
    if [ $BUNDLED_QT_COUNT -gt 5 ]; then
        echo "    ... and $((BUNDLED_QT_COUNT - 5)) more"
    fi
    echo ""
    
    # Critical: Check for QmlModels - this is the known problem!
    echo "🔍 CRITICAL: libQt6QmlModels location check:"
    SYSTEM_QML=$(find /lib64 /usr/lib64 -name "*QmlModels*" 2>/dev/null | wc -l)
    BUNDLED_QML=$(find /usr/lib/openterfaceqt -name "*QmlModels*" 2>/dev/null | wc -l)
    echo "  System locations: $SYSTEM_QML"
    echo "  Bundled locations: $BUNDLED_QML"
    find /lib64 /usr/lib64 -name "*QmlModels*" 2>/dev/null | sed 's/^/    System: /'
    find /usr/lib/openterfaceqt -name "*QmlModels*" 2>/dev/null | sed 's/^/    Bundled: /'
    echo ""
    
    if [ $SYSTEM_QML -gt 0 ] && [ $BUNDLED_QML -eq 0 ]; then
        echo "⚠️  WARNING: libQt6QmlModels found only in system, not in bundled!"
        echo "    This WILL cause version conflicts. Need to either:"
        echo "    1. Add libQt6QmlModels to bundled directory, OR"
        echo "    2. Remove system Qt libraries with: sudo yum remove -y 'qt6-*'"
        echo ""
    fi
    
    echo "=================================================="
    echo ""
    
    # ========================================
    # MULTIMEDIA BACKEND DIAGNOSTICS (CRITICAL FIX)
    # ========================================
    echo "🔍 MULTIMEDIA BACKEND DIAGNOSTICS:"
    echo "=================================================="
    echo ""
    
    echo "Qt Multimedia Library Versions:"
    echo "  Bundled: $(find /usr/lib/openterfaceqt/qt6 -name "libQt6Multimedia.so*" -exec grep -o "6\.[0-9]\.[0-9]*" {} \; | head -1 || echo 'unknown')"
    echo "  System:  $(find /lib64 /usr/lib64 -name "libQt6Multimedia.so*" -exec grep -o "6\.[0-9]\.[0-9]*" {} \; | head -1 || echo 'not found')"
    echo ""
    
    echo "Multimedia Plugin Availability:"
    if [ -d "/usr/lib/openterfaceqt/qt6/plugins/multimedia" ]; then
        MM_PLUGINS=$(find /usr/lib/openterfaceqt/qt6/plugins/multimedia -name "*.so" 2>/dev/null | wc -l)
        echo "  Bundled plugins: ✅ Found ($MM_PLUGINS backends)"
        find /usr/lib/openterfaceqt/qt6/plugins/multimedia -name "*.so" 2>/dev/null | sed 's/^/    - /'
    else
        echo "  Bundled plugins: ❌ Directory not found"
    fi
    echo ""
    
    if [ -d "/usr/lib/qt6/plugins/multimedia" ]; then
        SYSTEM_MM_PLUGINS=$(find /usr/lib/qt6/plugins/multimedia -name "*.so" 2>/dev/null | wc -l)
        echo "  System plugins: ⚠️  Found ($SYSTEM_MM_PLUGINS backends - may conflict)"
        find /usr/lib/qt6/plugins/multimedia -name "*.so" 2>/dev/null | head -3 | sed 's/^/    - /'
    else
        echo "  System plugins: ✅ Not found (no conflicts)"
    fi
    echo ""
    
    echo "Critical Check: libQt6Multimedia in LD_PRELOAD"
    if echo "$LD_PRELOAD" | grep -q "libQt6Multimedia"; then
        echo "  Status: ✅ YES (bundled multimedia should take priority)"
    else
        echo "  Status: ❌ NO (system multimedia may be loaded!)"
        echo "  ERROR: libQt6Multimedia must be in LD_PRELOAD!"
    fi
    echo ""
    
    echo "=================================================="
    echo ""
} | tee -a "$LAUNCHER_LOG"

# Capture binary output and error for debugging
APP_LOG="/tmp/openterfaceqt-app-$(date +%s).log"
{
    echo "=== OpenterfaceQT Application Started at $(date) ===" 
    echo "Binary: $OPENTERFACE_BIN"
    echo "Binary Type: $(file "$OPENTERFACE_BIN" 2>/dev/null || echo 'unknown')"
    echo ""
    echo "Qt Platform Configuration:"
    echo "  QT_QPA_PLATFORM: $QT_QPA_PLATFORM"
    echo "  QT_QPA_PLATFORM_PLUGIN_PATH: $QT_QPA_PLATFORM_PLUGIN_PATH"
    echo ""
    echo ""
    echo "Binary Dependencies (ldd output):"
    echo "--- Attempting to resolve dependencies ---"
    ldd "$OPENTERFACE_BIN" 2>&1 || echo "(ldd failed - may be expected)"
    echo ""
    echo "Environment Variables at Execution:"
    echo "  LD_LIBRARY_PATH=$LD_LIBRARY_PATH"
    echo "  LD_PRELOAD=$LD_PRELOAD"
    echo "  QT_PLUGIN_PATH=$QT_PLUGIN_PATH"
    echo "  QT_QPA_PLATFORM_PLUGIN_PATH=$QT_QPA_PLATFORM_PLUGIN_PATH"
    echo "  QML2_IMPORT_PATH=$QML2_IMPORT_PATH"
    echo "  GST_PLUGIN_PATH=$GST_PLUGIN_PATH"
    echo ""
    echo "Available Bundled Qt6 Libraries:"
    ls -1 /usr/lib/openterfaceqt/qt6/libQt6*.so* 2>/dev/null | head -10 || echo "(not found)"
    echo ""
    echo "System Qt6 Libraries (should NOT be used):"
    find /lib64 /usr/lib64 -name "libQt6*.so*" -type f 2>/dev/null | head -5 || echo "(checking...)"
    echo ""
    echo "=== Application Output ===" 
} > "$APP_LOG" 2>&1

# Execute the binary with all passed arguments
# Redirect output to both log file and console for monitoring
"$OPENTERFACE_BIN" "$@" 2>&1 | tee -a "$APP_LOG" &
APP_PID=$!

{
    echo "Application started with PID: $APP_PID"
    echo "Application log: $APP_LOG"
} | tee -a "$LAUNCHER_LOG"

# Wait for application to finish and capture exit code
# Use wait with error suppression since the process might be killed by cleanup handler
wait $APP_PID 2>/dev/null
APP_EXIT_CODE=$?

{
    echo ""
    echo "=== Application Exited ===" 
    echo "Exit Code: $APP_EXIT_CODE"
    echo "Time: $(date)"
} | tee -a "$LAUNCHER_LOG"
