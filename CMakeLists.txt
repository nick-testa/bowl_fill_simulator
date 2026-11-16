cmake_minimum_required(VERSION 3.21)

# src/core parses numbers with std::from_chars on double, which Apple's libc++ only
# ships from macOS 26. Must be set before project().
set(CMAKE_OSX_DEPLOYMENT_TARGET "26.0" CACHE STRING "Oldest macOS the app runs on")
project(bowl_fill_simulator VERSION 1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_INCLUDE_CURRENT_DIR ON)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "" FORCE)
endif()

# lab37's env.sh puts its vendored Qt 6.3 on CMAKE_PREFIX_PATH. That build ships no
# Wayland platform plugin, so on a Wayland session the app falls back to XWayland and
# the compositor bitmap-upscales it -- which looks like blurry text on a HiDPI screen.
# Prefer the system Qt unless the caller pins one with -DCMAKE_PREFIX_PATH.
option(BOWLFILL_PREFER_SYSTEM_QT "Look for Qt6 in system prefixes first" ON)
if(BOWLFILL_PREFER_SYSTEM_QT AND NOT Qt6_DIR AND NOT DEFINED CACHE{CMAKE_PREFIX_PATH})
  list(PREPEND CMAKE_PREFIX_PATH /usr /usr/local)
endif()

find_package(Qt6 REQUIRED COMPONENTS Core Widgets Network)
qt_standard_project_setup()

get_target_property(_qt_core_lib Qt6::Core LOCATION)
get_filename_component(_qt_prefix "${_qt_core_lib}" DIRECTORY)
message(STATUS "bowl-fill-simulator: Qt ${Qt6_VERSION} from ${_qt_prefix}")
file(GLOB _wayland_plugin "${_qt_prefix}/qt6/plugins/platforms/libqwayland*.so"
                          "${_qt_prefix}/../plugins/platforms/libqwayland*.so")
if(NOT _wayland_plugin AND DEFINED ENV{WAYLAND_DISPLAY})
  message(WARNING
    "This Qt has no Wayland platform plugin, so the app will run under XWayland and "
    "the compositor will upscale it -- text will look soft on a HiDPI display. "
    "Configure a fresh build directory with -DCMAKE_PREFIX_PATH=/usr to use the "
    "system Qt instead.")
endif()

# nlohmann/json reads the menu dumps. lab37 builds against 3.12; use an installed
# copy when there is one, otherwise fetch the release.
find_package(nlohmann_json 3.11 QUIET)
if(NOT nlohmann_json_FOUND)
  include(FetchContent)
  FetchContent_Declare(nlohmann_json
    URL https://github.com/nlohmann/json/releases/download/v3.12.0/json.tar.xz
    URL_HASH SHA256=42f6e95cad6ec532fd372391373363b62a14af6d771056dbfc86160e6dfff7aa
    DOWNLOAD_EXTRACT_TIMESTAMP ON)
  FetchContent_MakeAvailable(nlohmann_json)
endif()

# Simulation core: plain C++20 and the standard library, no Qt, so it can move into
# lab37 as it is. nlohmann/json is private to the menu loader.
add_library(bowlfill_core STATIC
  src/core/text.cc
  src/core/menu_loader.cc
  src/core/manual_entry.cc
  src/core/curves.cc
  src/core/fitted_curves.cc
  src/core/simulator.cc
  src/core/costs.cc
  src/core/feasibility.cc
  src/core/sweep.cc
  src/core/step_table.cc
  src/core/portioner.cc
  src/core/takt.cc
  src/core/volume_fill_export.cc
  src/core/plan_api.cc
  src/core/bowl_data.cc
  src/core/measurements.cc
)
target_include_directories(bowlfill_core PUBLIC src)
target_link_libraries(bowlfill_core PRIVATE nlohmann_json::nlohmann_json)
target_compile_options(bowlfill_core PRIVATE -Wall -Wextra -Wpedantic)

qt_add_executable(bowl-fill-simulator
  src/main.cc
  src/ui/main_window.cc
  src/ui/chip_picker.cc
  src/ui/report_dialog.cc
  src/ui/mapping_dialog.cc
  src/ui/sweep_dialog.cc
  src/ui/ramp_chart.cc
  src/ui/curve_chart.cc
  src/ui/bowl_diagram.cc
  src/ui/bowl_builder.cc
  src/ui/bowl_editor.cc
  src/ui/ingredient_colours.cc
  src/ui/theme.cc
  src/ui/units.cc
  src/ui/manual_entry_settings.cc
  src/ui/plan_server.cc
)
target_link_libraries(bowl-fill-simulator PRIVATE bowlfill_core Qt6::Widgets Qt6::Network)
# The Crystal Bowl icon, built in so the window and header never depend on the asset dir.
qt_add_resources(bowl-fill-simulator "icon"
  PREFIX "/"
  FILES better_crystal_bowl.png
)
target_compile_options(bowl-fill-simulator PRIVATE -Wall -Wextra)

# Where menus/, data/ and photos/ live. Overridable so an installed copy can point
# elsewhere; the app also accepts --assets on the command line.
target_compile_definitions(bowl-fill-simulator PRIVATE
  BOWLFILL_ASSET_DIR="${CMAKE_CURRENT_SOURCE_DIR}"
)

# On macOS, build a double-clickable "Bowl Fill Simulator.app" that carries its own
# copy of menus/, data/ and photos/. main.cc copies them to Application Support on
# first launch (and again when the stamp changes), since the bundle is read-only.
# macdeployqt then copies Qt in; see .github/workflows/mac-app.yml.
if(APPLE)
  set_target_properties(bowl-fill-simulator PROPERTIES
    MACOSX_BUNDLE ON
    OUTPUT_NAME "Bowl Fill Simulator"
    MACOSX_BUNDLE_BUNDLE_NAME "Bowl Fill Simulator"
    MACOSX_BUNDLE_GUI_IDENTIFIER "us.lab37.bowl-fill-simulator"
    MACOSX_BUNDLE_BUNDLE_VERSION "${PROJECT_VERSION}"
    MACOSX_BUNDLE_SHORT_VERSION_STRING "${PROJECT_VERSION}"
  )
  # Identifies this build's assets, so a newer app replaces the menus it copied out.
  execute_process(
    COMMAND git describe --tags --always --dirty
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
    OUTPUT_VARIABLE _asset_stamp OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
  string(TIMESTAMP _built "%Y-%m-%dT%H:%M:%S")
  file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/asset_stamp" "${_asset_stamp} ${_built}\n")
  set(_assets "$<TARGET_BUNDLE_CONTENT_DIR:bowl-fill-simulator>/Resources/assets")
  add_custom_command(TARGET bowl-fill-simulator POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E rm -rf "${_assets}"
    COMMAND ${CMAKE_COMMAND} -E copy_directory
            "${CMAKE_CURRENT_SOURCE_DIR}/menus" "${_assets}/menus"
    COMMAND ${CMAKE_COMMAND} -E copy_directory
            "${CMAKE_CURRENT_SOURCE_DIR}/data" "${_assets}/data"
    COMMAND ${CMAKE_COMMAND} -E copy_directory
            "${CMAKE_CURRENT_SOURCE_DIR}/photos" "${_assets}/photos"
    COMMAND ${CMAKE_COMMAND} -E copy
            "${CMAKE_CURRENT_BINARY_DIR}/asset_stamp" "${_assets}/.stamp"
    VERBATIM)
endif()

# Plain C++ like the core it checks: no Qt.
add_executable(bowlfill-verify tests/verify.cc)
target_link_libraries(bowlfill-verify PRIVATE bowlfill_core)
target_compile_options(bowlfill-verify PRIVATE -Wall -Wextra)
target_compile_definitions(bowlfill-verify PRIVATE
  BOWLFILL_ASSET_DIR="${CMAKE_CURRENT_SOURCE_DIR}"
)

enable_testing()
add_test(NAME verify COMMAND bowlfill-verify)

# Headless romaine fill sweep: solves romaine to a fill target per menu combination.
add_executable(romaine-fill tools/romaine_fill.cc)
# Reads the window's saved settings, so it keeps Qt for those and its command line.
target_link_libraries(romaine-fill PRIVATE bowlfill_core Qt6::Core)
target_compile_options(romaine-fill PRIVATE -Wall -Wextra)
target_compile_definitions(romaine-fill PRIVATE
  BOWLFILL_ASSET_DIR="${CMAKE_CURRENT_SOURCE_DIR}"
)
