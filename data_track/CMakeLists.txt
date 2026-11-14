cmake_minimum_required(VERSION 3.10)
project(WebRTCPublisher)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Find pkg-config
find_package(PkgConfig REQUIRED)

# BlueZ GATT（BLE 串口）通过 GDBus 访问；缺库时只禁用 BLE，有线串口仍可构建
pkg_check_modules(GLIB2 QUIET IMPORTED_TARGET glib-2.0 gio-unix-2.0)

# Find libdatachannel
find_library(LIBDATACHANNEL_LIBRARY
        NAMES datachannel
        PATHS /usr/local/lib
        NO_DEFAULT_PATH
        REQUIRED
)

find_path(LIBDATACHANNEL_INCLUDE_DIR
        NAMES rtc/rtc.h
        PATHS /usr/local/include
        NO_DEFAULT_PATH
        REQUIRED
)

message(STATUS "Found libdatachannel library: ${LIBDATACHANNEL_LIBRARY}")

# Add executable
add_executable(webrtc_publisher
        src/4g_tty.cpp
        src/ble_serial_port.cpp
        src/config_parser.cpp
        src/cpu_monitor.cpp
        src/gsm_monitor.cpp
        src/main.cpp
        src/network_monitor.cpp
        src/rc_client.cpp
        src/service_monitor.cpp
        src/motor_controller.cpp
        src/system_monitor.cpp
        src/crsf_transport.cpp
        src/crsf_driver.cpp
        src/pwm_motor_driver.cpp
        src/dummy_motor_driver.cpp
        src/gps_nmea_monitor.cpp
        src/async_monitor.cpp
        src/memory_monitor.cpp
)

# Include directories
target_include_directories(webrtc_publisher PRIVATE
        ${LIBDATACHANNEL_INCLUDE_DIR}
        include
)

# Link libraries
target_link_libraries(webrtc_publisher
        ${LIBDATACHANNEL_LIBRARY}
        ssl
        crypto
)

target_link_libraries(webrtc_publisher
        pthread
)

# C++17 is already set globally, but you can also set it per target
target_compile_features(webrtc_publisher PRIVATE cxx_std_17)

if(GLIB2_FOUND)
    message(STATUS "GLib/GDBus found: BLE serial (BlueZ NUS) enabled")
    target_compile_definitions(webrtc_publisher PRIVATE HAVE_GLIB=1)
    target_link_libraries(webrtc_publisher PkgConfig::GLIB2)
else()
    message(WARNING "glib-2.0/gio-unix-2.0 not found: BLE 串口已禁用，请安装 libglib2.0-dev 后重新构建")
endif()