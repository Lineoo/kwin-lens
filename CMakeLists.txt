cmake_minimum_required(VERSION 3.20)

project(kwin_lens VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

# The plugin must end up next to KWin's own effect plugins.
if(CMAKE_INSTALL_PREFIX_INITIALIZED_TO_DEFAULT)
    set(CMAKE_INSTALL_PREFIX "/usr" CACHE PATH "Install prefix" FORCE)
endif()

find_package(Qt6 6.4 REQUIRED COMPONENTS Core Gui DBus Qml)

# This project intentionally does not use find_package(KWin): that pulls in ECM
# and a full KDE development environment. The effect plugin only needs KWin's
# headers and libkwin, both of which are shipped by the kwin package.
find_path(KWIN_INCLUDE_DIR
    NAMES effect/effect.h
    HINTS /usr/include/kwin /usr/local/include/kwin
)
find_library(KWIN_LIBRARY
    NAMES kwin
    HINTS /usr/lib /usr/lib64 /usr/local/lib
)

find_path(KF6_COREADDONS_INCLUDE_DIR
    NAMES KPluginFactory
    HINTS /usr/include/KF6/KCoreAddons /usr/local/include/KF6/KCoreAddons
)
find_path(KF6_CONFIGCORE_INCLUDE_DIR
    NAMES KSharedConfig
    HINTS /usr/include/KF6/KConfigCore /usr/local/include/KF6/KConfigCore
)
# kconfig_version.h is installed into the umbrella KConfig directory, not into
# KConfigCore, so both include directories are needed.
find_path(KF6_CONFIG_INCLUDE_DIR
    NAMES kconfig_version.h
    HINTS /usr/include/KF6/KConfig /usr/local/include/KF6/KConfig
)
find_path(KF6_GLOBALACCEL_INCLUDE_DIR
    NAMES KGlobalAccel
    HINTS /usr/include/KF6/KGlobalAccel /usr/local/include/KF6/KGlobalAccel
)

find_library(KF6_COREADDONS_LIBRARY NAMES KF6CoreAddons)
find_library(KF6_CONFIGCORE_LIBRARY NAMES KF6ConfigCore)
find_library(KF6_GLOBALACCEL_LIBRARY NAMES KF6GlobalAccel)

if(NOT KWIN_INCLUDE_DIR OR NOT KWIN_LIBRARY)
    message(FATAL_ERROR
        "KWin development files not found.\n"
        "On Arch Linux they are part of the 'kwin' package: pacman -S --needed kwin\n"
        "Searched headers: ${KWIN_INCLUDE_DIR}\n"
        "Searched library: ${KWIN_LIBRARY}")
endif()

if(NOT KF6_COREADDONS_INCLUDE_DIR OR NOT KF6_CONFIGCORE_INCLUDE_DIR OR NOT KF6_CONFIG_INCLUDE_DIR OR NOT KF6_GLOBALACCEL_INCLUDE_DIR)
    message(FATAL_ERROR
        "KDE Frameworks 6 development files not found.\n"
        "On Arch Linux install: pacman -S --needed kcoreaddons kconfig kglobalaccel")
endif()

# ${QT6_INSTALL_PLUGINS} is relative to the install prefix, e.g. lib/qt6/plugins.
set(KWIN_EFFECT_PLUGIN_DESTINATION
    "${QT6_INSTALL_PLUGINS}/kwin/effects/plugins"
    CACHE STRING "Directory (relative to the install prefix) for the effect plugin"
)

add_library(kwin_lens MODULE
    src/lens.cpp
)
set_target_properties(kwin_lens PROPERTIES PREFIX "" OUTPUT_NAME "kwin_lens")

target_include_directories(kwin_lens PRIVATE
    ${KWIN_INCLUDE_DIR}
    ${KF6_COREADDONS_INCLUDE_DIR}
    ${KF6_CONFIGCORE_INCLUDE_DIR}
    ${KF6_CONFIG_INCLUDE_DIR}
    ${KF6_GLOBALACCEL_INCLUDE_DIR}
)

target_link_libraries(kwin_lens PRIVATE
    ${KWIN_LIBRARY}
    ${KF6_COREADDONS_LIBRARY}
    ${KF6_CONFIGCORE_LIBRARY}
    ${KF6_GLOBALACCEL_LIBRARY}
    Qt6::Core
    Qt6::Gui
    Qt6::DBus
    Qt6::Qml
)

target_compile_options(kwin_lens PRIVATE -Wall -Wextra)

install(TARGETS kwin_lens
    LIBRARY DESTINATION ${KWIN_EFFECT_PLUGIN_DESTINATION}
)
