#!/bin/bash
# =============================================================================
# WebRTC Receiver 跨平台安装脚本（Linux / macOS / Windows）
# 通过 scripts/platform.sh 自动检测系统并适配：
#   - 包管理器：apt / dnf / yum / pacman / zypper / apk / brew / vcpkg / winget
#   - 视频输出：Linux v4l2loopback，macOS FIFO，Windows 命名管道
#   - 音频输出：Linux PulseAudio，macOS CoreAudio，Windows WinMM
#
# 用法：
#   ./install.sh              # 全部：依赖 + libdatachannel + 编译 + 设备配置
#   ./install.sh deps         # 仅安装系统依赖
#   ./install.sh libdatachannel
#   ./install.sh build        # 仅编译
#   ./install.sh video        # 配置虚拟摄像头（按平台）
#   ./install.sh audio        # 配置音频输出（按平台）
#   ./install.sh info         # 打印环境检测结果
#
# Windows 请在 Git Bash / MSYS2 / WSL 中执行（或直接双击 install.bat）
# =============================================================================

set -e

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
BUILD_DIR="${SCRIPT_DIR}/build"

# shellcheck source=scripts/platform.sh
source "${SCRIPT_DIR}/scripts/platform.sh"

echo "========================================"
echo " WebRTC Receiver Installer (跨平台)"
echo "========================================"

pf_print_info

# -----------------------------------------------------------------------------
# 各步骤
# -----------------------------------------------------------------------------
install_dependencies() {
    pf_install_deps
}

install_libdatachannel() {
    pf_install_libdatachannel
}

build_project() {
    pf_build_project "${SCRIPT_DIR}" "${BUILD_DIR}"
}

setup_video() {
    pf_setup_video_device "$(pf_default_video_device)"
}

setup_audio() {
    pf_setup_audio_device "$(pf_default_audio_sink)"
}

print_usage() {
    local bin
    bin="$(pf_binary_path "${BUILD_DIR}" 2>/dev/null || echo "${BUILD_DIR}/webrtc_receiver")"

    echo ""
    echo "========================================"
    echo " 安装完成！平台: ${PF_OS_LABEL}"
    echo "========================================"
    echo ""
    echo "启动:"
    echo "  ./run.sh                              # 使用 config.txt"
    echo "  ./run.sh --remote-id DEVICE_ID        # 连接指定设备"
    echo "  ${bin}                                # 直接运行"
    echo ""
    echo "当前平台输出方案:"
    echo "  视频: $(pf_default_video_device)"
    echo "        $(video_hint)"
    echo "  音频: $(pf_default_audio_sink)"
    echo "        $(audio_hint)"
    echo ""
    echo "查看画面（macOS / Windows / WSL）:"
    echo "  ffplay -i $(pf_default_video_device)   # Y4M 自带分辨率，无需 -video_size"
    echo ""
    echo "Linux 下可直接被 OBS / Zoom / 浏览器识别为摄像头:"
    echo "  v4l2-ctl --list-devices"
    echo ""
}

video_hint() {
    case "${PF_OS}" in
        linux)   echo "v4l2loopback 虚拟摄像头 (/dev/video10)" ;;
        macos)   echo "FIFO + Y4M 流（ffplay -i 直接播放，系统级虚拟摄像头需插件）" ;;
        windows) echo "命名管道 + Y4M 流（ffplay -i 直接播放，系统级摄像头需插件）" ;;
        *)       echo "未知" ;;
    esac
}

audio_hint() {
    case "${PF_OS}" in
        linux)   echo "PulseAudio 虚拟 sink（可作虚拟麦克风）" ;;
        macos)   echo "CoreAudio 默认输出（虚拟麦克风需 BlackHole/Loopback）" ;;
        windows) echo "WinMM 默认输出（虚拟麦克风需 VB-CABLE）" ;;
        *)       echo "未知" ;;
    esac
}

# -----------------------------------------------------------------------------
# 主流程
# -----------------------------------------------------------------------------
case "${1:-all}" in
    deps|dependencies)
        install_dependencies
        ;;
    libdatachannel|datachannel)
        install_libdatachannel
        ;;
    build)
        build_project
        ;;
    video|v4l2|camera)
        setup_video
        ;;
    audio|pulseaudio|pulse)
        setup_audio
        ;;
    info|detect)
        ;;   # 环境信息已在脚本开头打印

    all|"")
        install_dependencies
        install_libdatachannel
        build_project
        setup_video
        setup_audio
        print_usage
        ;;
    -h|--help|help)
        sed -n '1,30p' "${BASH_SOURCE[0]}"
        ;;
    *)
        echo "未知子命令: $1"
        echo "可用: deps | libdatachannel | build | video | audio | info | all"
        exit 1
        ;;
esac
