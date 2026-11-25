cmake_minimum_required(VERSION 3.21)

project(SigDigger
    VERSION 0.1.0
    DESCRIPTION "IQ signal analyzer"
    HOMEPAGE_URL "https://github.com/mohamadmovahed/SigDigger"
    LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

option(SIGDIGGER_BUILD_TESTS "Build unit tests" ON)
option(SIGDIGGER_BUILD_GUI "Build the Qt application (off: core, DSP and tools only)" ON)
option(SIGDIGGER_WITH_PYTHON "Embed Python for scripting (needs Python 3 development files and pybind11)" ON)
option(SIGDIGGER_WITH_DVBS2 "Build the DVB-S2/S2X receiver tool (third_party/dvbs2rx and third_party/ldpc)" ON)

if(MSVC)
    add_compile_options(/W4 /permissive- /utf-8 /Zc:__cplusplus)
    add_compile_definitions(NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS _USE_MATH_DEFINES)
else()
    add_compile_options(-Wall -Wextra -Wpedantic)
endif()

if(SIGDIGGER_BUILD_GUI)
    find_package(Qt6 6.4 REQUIRED COMPONENTS Core Gui Widgets)
    qt_standard_project_setup()
endif()

set(CMAKE_POSITION_INDEPENDENT_CODE ON) # core is also linked into plugin modules

if(SIGDIGGER_WITH_PYTHON)
    find_package(Python3 3.8 COMPONENTS Interpreter Development.Embed)
    if(Python3_FOUND)
        find_package(pybind11 CONFIG)
    endif()
    if(NOT Python3_FOUND OR NOT pybind11_FOUND)
        message(WARNING "Python 3 development files or pybind11 not found: building without Python scripting")
        set(SIGDIGGER_WITH_PYTHON OFF)
    else()
        message(STATUS "Python scripting: Python ${Python3_VERSION}, pybind11 ${pybind11_VERSION}")
    endif()
endif()

if(SIGDIGGER_WITH_DVBS2)
    # Standalone DVB-S2/S2X receiver library and its LDPC decoder, copied from upstream (third_party/README.md).
    set(DVBS2RX_LDPC_DIR "${CMAKE_CURRENT_SOURCE_DIR}/third_party/ldpc" CACHE PATH "ldpc source used by dvbs2rx" FORCE)
    set(DVBS2RX_BUILD_TESTS OFF CACHE BOOL "dvbs2rx unit tests (GoogleTest)" FORCE)
    add_subdirectory(third_party/dvbs2rx EXCLUDE_FROM_ALL)
endif()

add_subdirectory(src/core)
add_subdirectory(src/dsp)
add_subdirectory(src/tools)
add_subdirectory(src/python)
if(SIGDIGGER_BUILD_GUI)
    add_subdirectory(src/gui)
    add_subdirectory(src/app)
    add_subdirectory(plugins/example)
endif()

if(SIGDIGGER_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()

# ---- Packaging ---------------------------------------------------------------
# Windows: SigDigger-<version>-win64.exe (installer with Start menu shortcut and uninstaller) and a portable ZIP.
# Linux: tar.gz.
set(CPACK_PACKAGE_NAME "SigDigger")
set(CPACK_PACKAGE_VENDOR "SigDigger project")
set(CPACK_PACKAGE_DESCRIPTION_SUMMARY "IQ signal analyzer")
set(CPACK_PACKAGE_VERSION "${PROJECT_VERSION}")
set(CPACK_RESOURCE_FILE_LICENSE "${CMAKE_CURRENT_SOURCE_DIR}/LICENSE")
set(CPACK_PACKAGE_INSTALL_DIRECTORY "SigDigger")
set(CPACK_PACKAGE_EXECUTABLES "SigDigger;SigDigger")
if(WIN32)
    set(CPACK_GENERATOR "NSIS;ZIP")
    set(CPACK_PACKAGE_FILE_NAME "SigDigger-${PROJECT_VERSION}-win64")
    file(TO_NATIVE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/assets/sigdigger.ico" _ico)
    string(REPLACE "\\" "\\\\" _ico "${_ico}")
    set(CPACK_NSIS_MUI_ICON "${_ico}")
    set(CPACK_NSIS_MUI_UNIICON "${_ico}")
    set(CPACK_NSIS_INSTALLED_ICON_NAME "bin\\\\SigDigger.exe")
    set(CPACK_NSIS_DISPLAY_NAME "SigDigger ${PROJECT_VERSION}")
    set(CPACK_NSIS_PACKAGE_NAME "SigDigger")
    set(CPACK_NSIS_URL_INFO_ABOUT "https://github.com/mohamadmovahed/SigDigger")
    set(CPACK_NSIS_ENABLE_UNINSTALL_BEFORE_INSTALL ON)
    set(CPACK_NSIS_MODIFY_PATH OFF)
    set(CPACK_NSIS_CREATE_ICONS_EXTRA
        "CreateShortCut '$DESKTOP\\\\SigDigger.lnk' '$INSTDIR\\\\bin\\\\SigDigger.exe'")
    set(CPACK_NSIS_DELETE_ICONS_EXTRA "Delete '$DESKTOP\\\\SigDigger.lnk'")
else()
    set(CPACK_GENERATOR "TGZ")
endif()
include(CPack)
