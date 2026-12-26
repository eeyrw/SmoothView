cmake_minimum_required(VERSION 3.21)

project(SmoothView
    VERSION 0.7.14
    DESCRIPTION "A direct-manipulation oscilloscope waveform UI built on SDL3"
    LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

include(GNUInstallDirs)

option(SMOOTHVIEW_BUILD_TESTS "Build SmoothView unit tests" ON)
option(SMOOTHVIEW_INSTALL_DESKTOP "Install Linux desktop entry and icons" ON)
option(SMOOTHVIEW_ENABLE_HARDWARE_SOURCE "Build the DSCope USB acquisition source when libusb-1.0 is available" ON)
option(SMOOTHVIEW_BUILD_HARDWARE_PROBE "Build the optional DSCope USB protocol probe (requires libusb-1.0)" ON)

# Optional project-local development prefix. This keeps the repository clean
# while still allowing a checkout to build without system-wide packages.
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/.deps/usr")
    list(PREPEND CMAKE_PREFIX_PATH "${CMAKE_CURRENT_SOURCE_DIR}/.deps/usr")
    if(CMAKE_LIBRARY_ARCHITECTURE)
        set(SMOOTHVIEW_LOCAL_LIBDIR
            "${CMAKE_CURRENT_SOURCE_DIR}/.deps/usr/lib/${CMAKE_LIBRARY_ARCHITECTURE}")
    endif()
endif()

function(smoothview_enable_warnings target)
    if(MSVC)
        target_compile_options(${target} PRIVATE /W4)
    elseif(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic)
    endif()
endfunction()

find_package(SDL3 CONFIG REQUIRED)
find_package(SDL3_ttf CONFIG REQUIRED)
find_package(PkgConfig QUIET)

set(SMOOTHVIEW_LIBUSB_FOUND OFF)
if(SMOOTHVIEW_ENABLE_HARDWARE_SOURCE OR SMOOTHVIEW_BUILD_HARDWARE_PROBE)
    if(PkgConfig_FOUND)
        pkg_check_modules(LIBUSB QUIET IMPORTED_TARGET libusb-1.0)
        if(LIBUSB_FOUND)
            set(SMOOTHVIEW_LIBUSB_FOUND ON)
        endif()
    endif()
endif()
if(NOT SMOOTHVIEW_LIBUSB_FOUND)
    message(STATUS "SmoothView: libusb-1.0 not found; DSCope USB source and dscope_probe are disabled")
endif()

set(SMOOTHVIEW_FFTW3_FOUND OFF)
if(PkgConfig_FOUND)
    pkg_check_modules(FFTW3F QUIET IMPORTED_TARGET fftw3f)
    if(FFTW3F_FOUND)
        set(SMOOTHVIEW_FFTW3_FOUND ON)
    endif()
endif()
if(SMOOTHVIEW_FFTW3_FOUND)
    message(STATUS "SmoothView: FFT acceleration enabled (FFTW3 float)")
else()
    message(STATUS "SmoothView: FFTW3 float not found; using built-in radix-2 FFT")
endif()

add_library(smoothview_core STATIC
    src/waveform/Waveform.cpp
    src/waveform/Analysis.cpp
    src/hardware/DscopeProtocol.cpp
)
target_include_directories(smoothview_core
    PUBLIC
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
    PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/src"
)
target_compile_features(smoothview_core PUBLIC cxx_std_20)
target_compile_definitions(smoothview_core PRIVATE
    SMOOTHVIEW_BUNDLED_BITSTREAM="${CMAKE_CURRENT_SOURCE_DIR}/firmware/DSCopeU2P20.bin")
configure_file("${CMAKE_CURRENT_SOURCE_DIR}/firmware/DSCopeU2P20.bin"
               "${CMAKE_BINARY_DIR}/firmware/DSCopeU2P20.bin" COPYONLY)
if(SMOOTHVIEW_FFTW3_FOUND)
    target_compile_definitions(smoothview_core PRIVATE SMOOTHVIEW_HAVE_FFTW3=1)
    target_link_libraries(smoothview_core PUBLIC PkgConfig::FFTW3F)
endif()

add_library(smoothview_render STATIC
    src/render/sdl/SdlRenderBackend.cpp
)
target_include_directories(smoothview_render
    PUBLIC
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
    PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/src"
)
target_link_libraries(smoothview_render
    PUBLIC
        SDL3::SDL3
        SDL3_ttf::SDL3_ttf
)
smoothview_enable_warnings(smoothview_core)
smoothview_enable_warnings(smoothview_render)

function(smoothview_configure_rpath target)
    if(SMOOTHVIEW_LOCAL_LIBDIR AND EXISTS "${SMOOTHVIEW_LOCAL_LIBDIR}")
        set_target_properties(${target} PROPERTIES BUILD_RPATH "${SMOOTHVIEW_LOCAL_LIBDIR}")
    endif()
    if(UNIX AND NOT APPLE)
        set_target_properties(${target} PROPERTIES
            INSTALL_RPATH "$ORIGIN/../${CMAKE_INSTALL_LIBDIR}")
    endif()
endfunction()

add_library(smoothview_ui STATIC
    src/app/App.cpp
)
target_include_directories(smoothview_ui
    PUBLIC
        "${CMAKE_CURRENT_SOURCE_DIR}/src"
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
)
target_link_libraries(smoothview_ui PUBLIC smoothview_core smoothview_render)
smoothview_enable_warnings(smoothview_ui)

add_executable(SmoothView src/main.cpp)
target_include_directories(SmoothView PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(SmoothView PRIVATE smoothview_ui)
smoothview_enable_warnings(SmoothView)
smoothview_configure_rpath(SmoothView)

if(SMOOTHVIEW_LIBUSB_FOUND)
    message(STATUS "SmoothView: DSCope USB source enabled (libusb ${LIBUSB_VERSION})")
    target_sources(SmoothView PRIVATE src/hardware/DscopeSource.cpp)
    target_compile_definitions(SmoothView PRIVATE SMOOTHVIEW_HAVE_LIBUSB=1)
    target_link_libraries(SmoothView PRIVATE PkgConfig::LIBUSB)
endif()

install(TARGETS SmoothView RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}")
install(FILES firmware/DSCopeU2P20.bin
        DESTINATION "${CMAKE_INSTALL_DATADIR}/smoothview/firmware")

# Bundle the local SDL3_ttf shared library when the build used .deps, so an
# installed binary remains portable without the source tree. System SDL3 and
# the other runtime libraries are declared as package dependencies below.
if(UNIX AND NOT APPLE AND SMOOTHVIEW_LOCAL_LIBDIR)
    file(GLOB _smoothview_local_ttf "${SMOOTHVIEW_LOCAL_LIBDIR}/libSDL3_ttf.so.0.*")
    if(_smoothview_local_ttf)
        list(GET _smoothview_local_ttf 0 _smoothview_ttf_lib)
        install(FILES "${_smoothview_ttf_lib}"
                DESTINATION "${CMAKE_INSTALL_LIBDIR}"
                RENAME "libSDL3_ttf.so.0")
    endif()
endif()

if(UNIX AND NOT APPLE AND SMOOTHVIEW_INSTALL_DESKTOP)
    install(FILES assets/smoothview.svg
            DESTINATION "${CMAKE_INSTALL_DATADIR}/icons/hicolor/scalable/apps"
            RENAME smoothview.svg)
    foreach(_smoothview_icon_size IN ITEMS 16 24 32 48 64 128 256)
        if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/assets/icons/smoothview-${_smoothview_icon_size}.png")
            install(FILES "assets/icons/smoothview-${_smoothview_icon_size}.png"
                    DESTINATION "${CMAKE_INSTALL_DATADIR}/icons/hicolor/${_smoothview_icon_size}x${_smoothview_icon_size}/apps"
                    RENAME smoothview.png)
        endif()
    endforeach()
    set(SMOOTHVIEW_DESKTOP_BINDIR "${CMAKE_INSTALL_BINDIR}")
    set(SMOOTHVIEW_DESKTOP_DATADIR "${CMAKE_INSTALL_DATADIR}")
    configure_file(
        "${CMAKE_CURRENT_SOURCE_DIR}/packaging/InstallDesktop.cmake.in"
        "${CMAKE_BINARY_DIR}/InstallDesktop.cmake"
        @ONLY)
    install(SCRIPT "${CMAKE_BINARY_DIR}/InstallDesktop.cmake")
endif()

if(SMOOTHVIEW_BUILD_HARDWARE_PROBE AND SMOOTHVIEW_LIBUSB_FOUND)
    message(STATUS "SmoothView: building optional dscope_probe (libusb ${LIBUSB_VERSION})")
    add_executable(dscope_probe tools/dscope_probe.cpp)
    target_link_libraries(dscope_probe PRIVATE smoothview_core PkgConfig::LIBUSB)
    smoothview_enable_warnings(dscope_probe)
    smoothview_configure_rpath(dscope_probe)
    install(TARGETS dscope_probe RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}")
endif()

if(SMOOTHVIEW_BUILD_TESTS)
    enable_testing()
    add_executable(smoothview_tests tests/test_main.cpp)
    target_include_directories(smoothview_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    target_link_libraries(smoothview_tests PRIVATE smoothview_core)
    smoothview_enable_warnings(smoothview_tests)
    add_test(NAME smoothview_tests COMMAND smoothview_tests)

    add_executable(smoothview_ui_tests
        tests/ui_test_main.cpp
        tests/DemoTestSource.cpp
    )
    target_include_directories(smoothview_ui_tests PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/src"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests"
    )
    target_link_libraries(smoothview_ui_tests PRIVATE smoothview_ui smoothview_render)
    smoothview_configure_rpath(smoothview_ui_tests)
    smoothview_enable_warnings(smoothview_ui_tests)
    add_test(NAME smoothview_ui_tests COMMAND smoothview_ui_tests)
endif()

# Packaging: `cpack --config build/CPackConfig.cmake -G DEB` / `-G TGZ`.
set(CPACK_PACKAGE_NAME "smoothview")
set(CPACK_PACKAGE_DISPLAY_NAME "SmoothView")
set(CPACK_PACKAGE_DESCRIPTION_SUMMARY "Direct-manipulation oscilloscope UI for DSCope U2P20")
set(CPACK_PACKAGE_VENDOR "SmoothView")
set(CPACK_PACKAGE_CONTACT "SmoothView Maintainers <eeyrw@users.noreply.github.com>")
set(CPACK_PACKAGE_HOMEPAGE_URL "https://github.com/eeyrw/SmoothView")
set(CPACK_PACKAGE_VERSION "${PROJECT_VERSION}")
set(CPACK_PACKAGE_FILE_NAME "smoothview-${PROJECT_VERSION}-linux-${CMAKE_SYSTEM_PROCESSOR}")
set(CPACK_PACKAGE_DIRECTORY "${CMAKE_BINARY_DIR}/dist")
set(CPACK_GENERATOR "TGZ")
if(UNIX AND NOT APPLE)
    find_program(SMOOTHVIEW_DPKG_DEB dpkg-deb)
    if(SMOOTHVIEW_DPKG_DEB)
        list(APPEND CPACK_GENERATOR "DEB")
        set(CPACK_DEBIAN_PACKAGE_SECTION "science")
        set(CPACK_DEBIAN_PACKAGE_PRIORITY "optional")
        set(CPACK_DEBIAN_PACKAGE_MAINTAINER "SmoothView Maintainers <eeyrw@users.noreply.github.com>")
        set(CPACK_DEBIAN_PACKAGE_DEPENDS
            "libc6, libstdc++6, libusb-1.0-0, libfftw3-single3, libsdl3-0")
        set(CPACK_DEBIAN_FILE_NAME DEB-DEFAULT)
    endif()
endif()
include(CPack)
