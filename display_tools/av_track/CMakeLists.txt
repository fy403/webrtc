cmake_minimum_required(VERSION 3.13)

project(WebRTCReceiver LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

# =============================================================================
# 1. 平台自动检测
# =============================================================================
if(WIN32)
    set(PLATFORM_WINDOWS TRUE)
    set(PLATFORM_NAME "Windows")
elseif(APPLE)
    set(PLATFORM_MACOS TRUE)
    set(PLATFORM_NAME "macOS")
elseif(UNIX)
    set(PLATFORM_LINUX TRUE)
    set(PLATFORM_NAME "Linux")
else()
    set(PLATFORM_NAME "Unknown")
endif()

message(STATUS "========================================")
message(STATUS " Platform: ${PLATFORM_NAME} (${CMAKE_SYSTEM_NAME} ${CMAKE_SYSTEM_PROCESSOR})")
message(STATUS " Compiler: ${CMAKE_CXX_COMPILER_ID} ${CMAKE_CXX_COMPILER_VERSION}")
message(STATUS "========================================")

# Homebrew (Apple Silicon: /opt/homebrew, Intel: /usr/local)
if(PLATFORM_MACOS)
    foreach(prefix /opt/homebrew /usr/local)
        if(IS_DIRECTORY ${prefix})
            list(APPEND CMAKE_PREFIX_PATH ${prefix})
        endif()
    endforeach()
endif()

find_package(Threads REQUIRED)
find_package(PkgConfig QUIET)

# =============================================================================
# 2. FFmpeg（全平台必需）
# =============================================================================
set(FFMPEG_MODULES libavformat libavcodec libavutil libswscale libswresample)
set(FFMPEG_LIB_NAMES avformat avcodec avutil swscale swresample)

if(PKG_CONFIG_FOUND)
    pkg_check_modules(FFMPEG QUIET ${FFMPEG_MODULES})
endif()

if(NOT FFMPEG_FOUND)
    message(STATUS "pkg-config 未找到 FFmpeg，改用手动查找 (可设置 FFMPEG_ROOT)")
    find_path(FFMPEG_INCLUDE_DIR
        NAMES libavcodec/avcodec.h
        HINTS ENV FFMPEG_ROOT $ENV{FFMPEG_ROOT}
        PATH_SUFFIXES include
    )
    set(FFMPEG_LIBRARIES "")
    set(FFMPEG_LIBRARY_DIRS "")
    foreach(lib ${FFMPEG_LIB_NAMES})
        find_library(FFMPEG_LIB_${lib}
            NAMES ${lib}
            HINTS ENV FFMPEG_ROOT $ENV{FFMPEG_ROOT}
            PATH_SUFFIXES lib lib64 bin
        )
        if(FFMPEG_LIB_${lib})
            list(APPEND FFMPEG_LIBRARIES ${FFMPEG_LIB_${lib}})
        endif()
    endforeach()
    if(FFMPEG_INCLUDE_DIR AND FFMPEG_LIBRARIES)
        set(FFMPEG_FOUND TRUE)
    endif()
endif()

if(NOT FFMPEG_FOUND)
    message(FATAL_ERROR
        "FFmpeg 未找到。请按平台安装：\n"
        "  Linux  : sudo apt-get install -y libavformat-dev libavcodec-dev libavutil-dev libswscale-dev libswresample-dev\n"
        "  macOS  : brew install ffmpeg\n"
        "  Windows: vcpkg install ffmpeg:x64-windows   (并设置 CMAKE_TOOLCHAIN_FILE)")
endif()
message(STATUS "FFmpeg libs: ${FFMPEG_LIBRARIES}")

# =============================================================================
# 3. libdatachannel（全平台必需）
# =============================================================================
find_path(DATACHANNEL_INCLUDE_DIR
    NAMES rtc/rtc.h rtc/rtc.hpp
    HINTS ENV DATACHANNEL_ROOT
    PATH_SUFFIXES include
)
find_library(DATACHANNEL_LIBRARY
    NAMES datachannel libdatachannel
    HINTS ENV DATACHANNEL_ROOT
    PATH_SUFFIXES lib lib64 bin
)

if(NOT DATACHANNEL_LIBRARY OR NOT DATACHANNEL_INCLUDE_DIR)
    message(FATAL_ERROR
        "libdatachannel 未找到。请先安装：\n"
        "  Linux  : ./install.sh libdatachannel\n"
        "  macOS  : brew install libdatachannel\n"
        "  Windows: vcpkg install libdatachannel:x64-windows\n"
        "（也可用 -DDATACHANNEL_ROOT=<prefix> 指定安装前缀）")
endif()
message(STATUS "libdatachannel: ${DATACHANNEL_LIBRARY}")

# =============================================================================
# 3.1 nlohmann/json（header-only，全平台必需）
# =============================================================================
find_path(NLOHMANN_JSON_INCLUDE_DIR
    NAMES nlohmann/json.hpp
    HINTS ENV NLOHMANN_JSON_ROOT
    PATH_SUFFIXES include
)

if(NOT NLOHMANN_JSON_INCLUDE_DIR)
    if(PLATFORM_LINUX)
        set(NLOHMANN_HINT
            "sudo apt-get install -y nlohmann-json3-dev   # 其它发行版: nlohmann-json-devel / nlohmann-json")
    elseif(PLATFORM_MACOS)
        set(NLOHMANN_HINT "brew install nlohmann-json")
    elseif(PLATFORM_WINDOWS)
        set(NLOHMANN_HINT "vcpkg install nlohmann-json:x64-windows")
    else()
        set(NLOHMANN_HINT "请安装 nlohmann/json 单头文件库")
    endif()
    message(FATAL_ERROR
        "未找到 nlohmann/json.hpp。请安装：\n"
        "  ${NLOHMANN_HINT}\n"
        "（也可用 -DNLOHMANN_JSON_ROOT=<prefix> 指定安装前缀，或运行 ./install.sh deps）")
endif()
message(STATUS "nlohmann/json: ${NLOHMANN_JSON_INCLUDE_DIR}")

# =============================================================================
# 4. 平台可选依赖
# =============================================================================
set(PLATFORM_LIBS "")
set(PLATFORM_DEFINITIONS "")

if(PLATFORM_LINUX)
    # V4L2（v4l2loopback 虚拟摄像头）
    if(PKG_CONFIG_FOUND)
        pkg_check_modules(LIBV4L2 QUIET libv4l2)
    endif()
    if(LIBV4L2_FOUND)
        list(APPEND PLATFORM_LIBS ${LIBV4L2_LIBRARIES})
        list(APPEND PLATFORM_DEFINITIONS HAVE_LIBV4L2)
        message(STATUS "V4L2: enabled (${LIBV4L2_LIBRARIES})")
    else()
        message(STATUS "V4L2: libv4l2 未找到，仍使用内核 V4L2 头文件(ioctl) 直接输出")
    endif()

    # PulseAudio / PipeWire（虚拟麦克风）
    if(PKG_CONFIG_FOUND)
        pkg_check_modules(PULSEAUDIO QUIET libpulse libpulse-simple)
    endif()
    if(PULSEAUDIO_FOUND)
        list(APPEND PLATFORM_LIBS ${PULSEAUDIO_LIBRARIES})
        list(APPEND PLATFORM_DEFINITIONS HAVE_PULSEAUDIO)
        message(STATUS "PulseAudio: enabled")
    else()
        message(STATUS "PulseAudio: libpulse 未找到，音频将使用 null 后端")
    endif()

    find_package(OpenSSL QUIET)
    if(OPENSSL_FOUND)
        list(APPEND PLATFORM_LIBS OpenSSL::SSL OpenSSL::Crypto)
        list(APPEND PLATFORM_DEFINITIONS HAVE_OPENSSL)
    else()
        find_library(SSL_LIBRARY ssl)
        find_library(CRYPTO_LIBRARY crypto)
        if(SSL_LIBRARY)
            list(APPEND PLATFORM_LIBS ${SSL_LIBRARY})
        endif()
        if(CRYPTO_LIBRARY)
            list(APPEND PLATFORM_LIBS ${CRYPTO_LIBRARY})
        endif()
    endif()

elseif(PLATFORM_MACOS)
    find_library(AUDIOTOOLBOX_LIBRARY AudioToolbox)
    find_library(COREFOUNDATION_LIBRARY CoreFoundation)
    find_library(COREAUDIO_LIBRARY CoreAudio)
    foreach(fw ${AUDIOTOOLBOX_LIBRARY} ${COREFOUNDATION_LIBRARY} ${COREAUDIO_LIBRARY})
        if(fw)
            list(APPEND PLATFORM_LIBS ${fw})
        endif()
    endforeach()
    list(APPEND PLATFORM_DEFINITIONS HAVE_COREAUDIO)
    message(STATUS "CoreAudio: enabled")

elseif(PLATFORM_WINDOWS)
    list(APPEND PLATFORM_DEFINITIONS
        HAVE_WINMM
        _WIN32_WINNT=0x0A00
        WIN32_LEAN_AND_MEAN
        NOMINMAX
        _CRT_SECURE_NO_WARNINGS
    )
    list(APPEND PLATFORM_LIBS winmm ws2_32 iphlpapi bcrypt)
    message(STATUS "WinMM: enabled")
endif()

# =============================================================================
# 5. 源文件（按平台自动选择后端）
# =============================================================================
set(RECV_SOURCES
    src/main.cpp
    src/webrtc_receiver.cpp
    src/signaling_client.cpp
    src/video_pipeline.cpp
    src/audio_pipeline.cpp
    src/config_parser.cpp
    src/latency_tracker.cpp
    src/platform.cpp
    src/video_output.cpp
    src/file_video_output.cpp
    src/audio_output.cpp
)

if(PLATFORM_LINUX)
    list(APPEND RECV_SOURCES src/v4l2_output.cpp)
    if(PULSEAUDIO_FOUND)
        list(APPEND RECV_SOURCES src/pulse_audio_output.cpp)
    endif()
elseif(PLATFORM_MACOS)
    list(APPEND RECV_SOURCES src/core_audio_output.cpp)
elseif(PLATFORM_WINDOWS)
    list(APPEND RECV_SOURCES src/winmm_audio_output.cpp)
endif()

add_executable(webrtc_receiver ${RECV_SOURCES})

target_include_directories(webrtc_receiver PRIVATE
    ${FFMPEG_INCLUDE_DIRS}
    ${LIBV4L2_INCLUDE_DIRS}
    ${PULSEAUDIO_INCLUDE_DIRS}
    ${DATACHANNEL_INCLUDE_DIR}
    ${NLOHMANN_JSON_INCLUDE_DIR}
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

if(PLATFORM_WINDOWS)
    list(APPEND PLATFORM_DEFINITIONS PLATFORM_WINDOWS)
elseif(PLATFORM_MACOS)
    list(APPEND PLATFORM_DEFINITIONS PLATFORM_MACOS)
else()
    list(APPEND PLATFORM_DEFINITIONS PLATFORM_LINUX)
endif()

target_compile_definitions(webrtc_receiver PRIVATE ${PLATFORM_DEFINITIONS})

target_link_libraries(webrtc_receiver PRIVATE
    ${FFMPEG_LIBRARIES}
    ${DATACHANNEL_LIBRARY}
    ${PLATFORM_LIBS}
    Threads::Threads
)

if(FFMPEG_LIBRARY_DIRS)
    target_link_directories(webrtc_receiver PRIVATE ${FFMPEG_LIBRARY_DIRS})
endif()

# =============================================================================
# 6. 编译选项
# =============================================================================
if(MSVC)
    target_compile_options(webrtc_receiver PRIVATE /W3 /utf-8 /EHsc)
else()
    target_compile_options(webrtc_receiver PRIVATE -Wall -Wextra -O2)
endif()

install(TARGETS webrtc_receiver RUNTIME DESTINATION bin)

if(PLATFORM_LINUX)
    set(VIDEO_BACKEND_SUMMARY "v4l2(v4l2loopback) + fifo/file/null 回退")
    if(PULSEAUDIO_FOUND)
        set(AUDIO_BACKEND_SUMMARY "pulseaudio + null 回退")
    else()
        set(AUDIO_BACKEND_SUMMARY "null (未找到 libpulse)")
    endif()
elseif(PLATFORM_MACOS)
    set(VIDEO_BACKEND_SUMMARY "fifo/file/stdout + null 回退")
    set(AUDIO_BACKEND_SUMMARY "coreaudio(AudioQueue) + null 回退")
elseif(PLATFORM_WINDOWS)
    set(VIDEO_BACKEND_SUMMARY "named pipe/file/stdout + null 回退")
    set(AUDIO_BACKEND_SUMMARY "winmm(waveOut) + null 回退")
else()
    set(VIDEO_BACKEND_SUMMARY "file/null")
    set(AUDIO_BACKEND_SUMMARY "null")
endif()

message(STATUS "----------------------------------------")
message(STATUS "Video backend : ${VIDEO_BACKEND_SUMMARY}")
message(STATUS "Audio backend : ${AUDIO_BACKEND_SUMMARY}")
message(STATUS "----------------------------------------")
