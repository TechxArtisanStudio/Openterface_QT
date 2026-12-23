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

find_package(Qt6 REQUIRED COMPONENTS Core Test Gui Widgets Svg)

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
