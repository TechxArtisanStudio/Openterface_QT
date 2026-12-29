# Unit tests. Either opt in from the main build
#   cmake -DOPENTERFACE_BUILD_UNIT_TESTS=ON -S . -B build && ctest --test-dir build
# or build this directory standalone:
#   cmake -S tests/unit -B build-tests && cmake --build build-tests && ctest --test-dir build-tests
cmake_minimum_required(VERSION 3.16)
if(NOT PROJECT_NAME)
    project(openterface_unit_tests LANGUAGES CXX)
    set(CMAKE_CXX_STANDARD 17)
    set(CMAKE_CXX_STANDARD_REQUIRED ON)
    enable_testing()
endif()
get_filename_component(OPF_REPO_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)

find_package(Qt6 REQUIRED COMPONENTS Core Test Gui Widgets Svg SerialPort)

add_executable(tst_edididentity
    tst_edididentity.cpp
    ${OPF_REPO_ROOT}/ui/advance/edid/edididentity.cpp
    ${OPF_REPO_ROOT}/ui/advance/edid/edidutils.cpp
    ${OPF_REPO_ROOT}/ui/advance/edid/edidresolutionparser.cpp
)
target_include_directories(tst_edididentity PRIVATE ${OPF_REPO_ROOT})
target_link_libraries(tst_edididentity PRIVATE Qt6::Core Qt6::Test)
set_target_properties(tst_edididentity PROPERTIES AUTOMOC ON)
add_test(NAME edididentity COMMAND tst_edididentity)

add_executable(tst_deviceinfo
    tst_deviceinfo.cpp
    ${OPF_REPO_ROOT}/device/DeviceInfo.cpp
)
target_include_directories(tst_deviceinfo PRIVATE ${OPF_REPO_ROOT})
target_link_libraries(tst_deviceinfo PRIVATE Qt6::Core Qt6::Test)
set_target_properties(tst_deviceinfo PROPERTIES AUTOMOC ON)
add_test(NAME deviceinfo COMMAND tst_deviceinfo)

add_executable(tst_cornerwidget_portrait
    tst_cornerwidget_portrait.cpp
    ${OPF_REPO_ROOT}/ui/cornerwidget/cornerwidgetmanager.cpp
    ${OPF_REPO_ROOT}/ui/toolbar/toggleswitch.cpp
    ${OPF_REPO_ROOT}/ui/toolbar/toggleswitch.h
)
target_include_directories(tst_cornerwidget_portrait PRIVATE ${OPF_REPO_ROOT})
target_sources(tst_cornerwidget_portrait PRIVATE ${OPF_REPO_ROOT}/ui/mainwindow.qrc)
target_link_libraries(tst_cornerwidget_portrait PRIVATE Qt6::Core Qt6::Test Qt6::Widgets Qt6::Gui Qt6::Svg)
set_target_properties(tst_cornerwidget_portrait PROPERTIES AUTOMOC ON)
add_test(NAME cornerwidget_portrait COMMAND tst_cornerwidget_portrait)

add_executable(test_aspect_ratio_logic
    test_aspect_ratio_logic.cpp
)
target_include_directories(test_aspect_ratio_logic PRIVATE ${OPF_REPO_ROOT})
target_link_libraries(test_aspect_ratio_logic PRIVATE Qt6::Core Qt6::Test)
set_target_properties(test_aspect_ratio_logic PROPERTIES AUTOMOC ON)
add_test(NAME aspect_ratio_logic COMMAND test_aspect_ratio_logic)

# ── Openterface_Core integration tests ─────────────────────────────────────
if(TARGET openterface_core)
    add_executable(tst_core_link
        ../core_integration/tst_core_link.cpp
    )
    target_include_directories(tst_core_link PRIVATE ${OPF_REPO_ROOT})
    target_link_libraries(tst_core_link PRIVATE Qt6::Core Qt6::Test openterface_core)
    set_target_properties(tst_core_link PROPERTIES AUTOMOC ON)
    add_test(NAME core_link COMMAND tst_core_link)

    add_executable(tst_platform_backend
        ../core_integration/tst_platform_backend.cpp
        ../core_integration/mock/MockHidIo.h
        ../core_integration/mock/MockSerialIo.h
        ${OPF_REPO_ROOT}/core/qt_platform_backend.cpp
        ${OPF_REPO_ROOT}/core/qt_hid_context.cpp
        ${OPF_REPO_ROOT}/core/qt_serial_context.cpp
    )
    target_include_directories(tst_platform_backend PRIVATE
        ${OPF_REPO_ROOT}
        ${OPF_REPO_ROOT}/tests/core_integration
    )
    target_link_libraries(tst_platform_backend PRIVATE
        Qt6::Core Qt6::Test Qt6::SerialPort openterface_core)
    if(WIN32)
        target_link_libraries(tst_platform_backend PRIVATE hid)
    endif()
    set_target_properties(tst_platform_backend PROPERTIES AUTOMOC ON)
    add_test(NAME platform_backend COMMAND tst_platform_backend)

    add_executable(tst_input_adapter
        ../core_integration/tst_input_adapter.cpp
        ${OPF_REPO_ROOT}/target/InputAdapter.cpp
    )
    target_include_directories(tst_input_adapter PRIVATE ${OPF_REPO_ROOT})
    target_link_libraries(tst_input_adapter PRIVATE Qt6::Core Qt6::Test openterface_core)
    set_target_properties(tst_input_adapter PROPERTIES AUTOMOC ON)
    add_test(NAME input_adapter COMMAND tst_input_adapter)

    add_executable(tst_mouse_extension
        tst_mouse_extension.cpp
        ${OPF_REPO_ROOT}/target/InputAdapter.cpp
        ${OPF_REPO_ROOT}/target/MouseManager.cpp
        ${OPF_REPO_ROOT}/serial/ProtocolAdapter.cpp
        ${OPF_REPO_ROOT}/log/logcategoryregistry.cpp
    )
    target_include_directories(tst_mouse_extension PRIVATE ${OPF_REPO_ROOT})
    target_link_libraries(tst_mouse_extension PRIVATE Qt6::Core Qt6::Test openterface_core)
    set_target_properties(tst_mouse_extension PROPERTIES AUTOMOC ON)
    add_test(NAME mouse_extension COMMAND tst_mouse_extension)

    add_executable(tst_protocol_adapter
        ../core_integration/tst_protocol_adapter.cpp
        ${OPF_REPO_ROOT}/serial/ProtocolAdapter.cpp
    )
    target_include_directories(tst_protocol_adapter PRIVATE ${OPF_REPO_ROOT})
    target_link_libraries(tst_protocol_adapter PRIVATE Qt6::Core Qt6::Test openterface_core)
    set_target_properties(tst_protocol_adapter PROPERTIES AUTOMOC ON)
    add_test(NAME protocol_adapter COMMAND tst_protocol_adapter)

    add_executable(tst_script_packets
        ../core_integration/tst_script_packets.cpp
        ${OPF_REPO_ROOT}/target/InputAdapter.cpp
        ${OPF_REPO_ROOT}/serial/ProtocolAdapter.cpp
    )
    target_include_directories(tst_script_packets PRIVATE ${OPF_REPO_ROOT})
    target_link_libraries(tst_script_packets PRIVATE Qt6::Core Qt6::Test openterface_core)
    set_target_properties(tst_script_packets PROPERTIES AUTOMOC ON)
    add_test(NAME script_packets COMMAND tst_script_packets)

    add_executable(tst_chip_controller
        ../core_integration/tst_chip_controller.cpp
        ${OPF_REPO_ROOT}/video/ChipControllerAdapter.cpp
    )
    target_include_directories(tst_chip_controller PRIVATE ${OPF_REPO_ROOT})
    target_link_libraries(tst_chip_controller PRIVATE Qt6::Core Qt6::Test openterface_core)
    set_target_properties(tst_chip_controller PROPERTIES AUTOMOC ON)
    add_test(NAME chip_controller COMMAND tst_chip_controller)

    add_executable(tst_chip_register
        ../core_integration/tst_chip_register.cpp
        ../core_integration/mock/MockHidIo.h
        ${OPF_REPO_ROOT}/video/ChipRegisterAdapter.cpp
        ${OPF_REPO_ROOT}/core/qt_platform_backend.cpp
        ${OPF_REPO_ROOT}/core/qt_hid_context.cpp
        ${OPF_REPO_ROOT}/core/qt_serial_context.cpp
    )
    target_include_directories(tst_chip_register PRIVATE
        ${OPF_REPO_ROOT}
        ${OPF_REPO_ROOT}/tests/core_integration
    )
    target_link_libraries(tst_chip_register PRIVATE
        Qt6::Core Qt6::Test Qt6::SerialPort openterface_core)
    if(WIN32)
        target_link_libraries(tst_chip_register PRIVATE hid)
    endif()
    set_target_properties(tst_chip_register PROPERTIES AUTOMOC ON)
    add_test(NAME chip_register COMMAND tst_chip_register)

    add_executable(tst_core_watchdog
        ../core_integration/tst_core_watchdog.cpp
        ${OPF_REPO_ROOT}/serial/watchdog/CoreWatchdogBridge.cpp
    )
    target_include_directories(tst_core_watchdog PRIVATE ${OPF_REPO_ROOT})
    target_link_libraries(tst_core_watchdog PRIVATE Qt6::Core Qt6::Test openterface_core)
    set_target_properties(tst_core_watchdog PROPERTIES AUTOMOC ON)
    add_test(NAME core_watchdog COMMAND tst_core_watchdog)

    add_executable(tst_serial_transport
        ../core_integration/tst_serial_transport.cpp
        ../core_integration/mock/StubSerialEndpoint.h
        ${OPF_REPO_ROOT}/core/serial_io_bridge.cpp
        ${OPF_REPO_ROOT}/core/qt_platform_backend.cpp
        ${OPF_REPO_ROOT}/core/qt_hid_context.cpp
        ${OPF_REPO_ROOT}/core/qt_serial_context.cpp
    )
    target_include_directories(tst_serial_transport PRIVATE
        ${OPF_REPO_ROOT}
        ${OPF_REPO_ROOT}/tests/core_integration
    )
    target_link_libraries(tst_serial_transport PRIVATE
        Qt6::Core Qt6::Test Qt6::SerialPort openterface_core)
    if(WIN32)
        target_link_libraries(tst_serial_transport PRIVATE hid)
    endif()
    set_target_properties(tst_serial_transport PROPERTIES AUTOMOC ON)
    add_test(NAME serial_transport COMMAND tst_serial_transport)

    # Live hardware check (needs a real device and exclusive port).
    # Not part of the default ctest run; execute the binary manually.
    add_executable(tst_target_status_live
        ../core_integration/tst_target_status_live.cpp
        ${OPF_REPO_ROOT}/serial/ProtocolAdapter.cpp
    )
    target_include_directories(tst_target_status_live PRIVATE ${OPF_REPO_ROOT})
    target_link_libraries(tst_target_status_live PRIVATE
        Qt6::Core Qt6::Test Qt6::SerialPort openterface_core)
    set_target_properties(tst_target_status_live PROPERTIES AUTOMOC ON)
endif()

add_executable(tst_keyboard_layouts
    tst_keyboard_layouts.cpp
    ${OPF_REPO_ROOT}/target/KeyboardLayouts.cpp
    ${OPF_REPO_ROOT}/target/SystemKeyboardLayout.cpp
    ${OPF_REPO_ROOT}/log/logcategoryregistry.cpp
)
target_include_directories(tst_keyboard_layouts PRIVATE ${OPF_REPO_ROOT})
target_compile_definitions(tst_keyboard_layouts PRIVATE OPF_KEYBOARDS_DIR="${OPF_REPO_ROOT}/config/keyboards")
target_link_libraries(tst_keyboard_layouts PRIVATE Qt6::Core Qt6::Gui Qt6::Test)
set_target_properties(tst_keyboard_layouts PROPERTIES AUTOMOC ON)
add_test(NAME keyboard_layouts COMMAND tst_keyboard_layouts)

add_executable(tst_sendcommand
    tst_sendcommand.cpp
    ${OPF_REPO_ROOT}/scripts/SendCommandBuilder.cpp
)
target_include_directories(tst_sendcommand PRIVATE ${OPF_REPO_ROOT})
target_link_libraries(tst_sendcommand PRIVATE Qt6::Core Qt6::Test)
set_target_properties(tst_sendcommand PROPERTIES AUTOMOC ON)
add_test(NAME sendcommand COMMAND tst_sendcommand)

