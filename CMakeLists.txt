cmake_minimum_required(VERSION 3.21)

project(SmoothView
    VERSION 0.5.4
    DESCRIPTION "A direct-manipulation oscilloscope waveform UI built on SDL3"
    LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

option(SMOOTHVIEW_BUILD_TESTS "Build SmoothView unit tests" ON)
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
if(SMOOTHVIEW_LOCAL_LIBDIR AND EXISTS "${SMOOTHVIEW_LOCAL_LIBDIR}")
    target_link_options(smoothview_render PUBLIC "-Wl,-rpath,${SMOOTHVIEW_LOCAL_LIBDIR}")
endif()
smoothview_enable_warnings(smoothview_core)
smoothview_enable_warnings(smoothview_render)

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

if(SMOOTHVIEW_LIBUSB_FOUND)
    message(STATUS "SmoothView: DSCope USB source enabled (libusb ${LIBUSB_VERSION})")
    target_sources(SmoothView PRIVATE src/hardware/DscopeSource.cpp)
    target_compile_definitions(SmoothView PRIVATE SMOOTHVIEW_HAVE_LIBUSB=1)
    target_link_libraries(SmoothView PRIVATE PkgConfig::LIBUSB)
endif()

include(GNUInstallDirs)
install(TARGETS SmoothView RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}")
install(FILES firmware/DSCopeU2P20.bin
        DESTINATION "${CMAKE_INSTALL_DATADIR}/smoothview/firmware")

if(SMOOTHVIEW_BUILD_HARDWARE_PROBE AND SMOOTHVIEW_LIBUSB_FOUND)
    message(STATUS "SmoothView: building optional dscope_probe (libusb ${LIBUSB_VERSION})")
    add_executable(dscope_probe tools/dscope_probe.cpp)
    target_link_libraries(dscope_probe PRIVATE smoothview_core PkgConfig::LIBUSB)
    smoothview_enable_warnings(dscope_probe)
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
    smoothview_enable_warnings(smoothview_ui_tests)
    add_test(NAME smoothview_ui_tests COMMAND smoothview_ui_tests)
endif()
