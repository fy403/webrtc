#!/bin/bash
# =============================================================================
# WebRTC Receiver 跨平台启动脚本（Linux / macOS / Windows）
# 自动检测平台并选择默认的视频 / 音频输出目标
#
# 用法：
#   ./run.sh --remote-id DEVICE_ID
#   ./run.sh -r DEVICE_ID -s ws://host:8000
#   ./run.sh -v /dev/video5          # Linux：指定 v4l2loopback 设备
#   ./run.sh -v /tmp/cam.fifo        # macOS：指定 FIFO
#   ./run.sh -v '\\.\pipe\webrtc_camera.y4m'  # Windows：指定命名管道
#   ./run.sh -v null                 # 关闭视频输出（仅接收统计）
#   ./run.sh -a webrtc_receiver_sink # Linux：指定 PulseAudio sink
#
# Windows 请在 Git Bash / MSYS2 / WSL 中运行（或双击 run.bat）
# =============================================================================

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"

# shellcheck source=scripts/platform.sh
source "${SCRIPT_DIR}/scripts/platform.sh"

CONFIG="${SCRIPT_DIR}/config.txt"
REMOTE_ID=""
SIGNALING_URL=""
VIDEO_DEVICE=""
AUDIO_SINK=""
EXTRA_ARGS=()

while [[ $# -gt 0 ]]; do
    case "$1" in
        --remote-id|-r)
            REMOTE_ID="$2"; shift 2 ;;
        --signaling-url|-s)
            SIGNALING_URL="$2"; shift 2 ;;
        --video-device|-v)
            VIDEO_DEVICE="$2"; shift 2 ;;
        --audio-sink|-a)
            AUDIO_SINK="$2"; shift 2 ;;
        --config|-c)
            CONFIG="$2"; shift 2 ;;
        --help|-h)
            echo "Usage: $0 [OPTIONS]"
            echo ""
            echo "Platform: ${PF_OS_LABEL} (${PF_ARCH}, ${PF_ENV})"
            echo "  默认视频输出: $(pf_default_video_device)"
            echo "  默认音频输出: $(pf_default_audio_sink)"
            echo ""
            echo "Options:"
            echo "  -r, --remote-id ID       Remote peer ID to connect to"
            echo "  -s, --signaling-url URL  Signaling server URL"
            echo "  -v, --video-device DEV   Video output target (auto by platform)"
            echo "  -a, --audio-sink NAME    Audio output sink (Linux: PulseAudio sink)"
            echo "  -c, --config FILE        Config file path"
            echo "  -h, --help               Show this help"
            exit 0
            ;;
        *)
            EXTRA_ARGS+=("$1"); shift ;;
    esac
done

# 查找可执行文件（兼容 Windows 多配置生成器）
BINARY="$(pf_binary_path "${SCRIPT_DIR}/build" || true)"
if [ -z "${BINARY}" ]; then
    echo "[x] 未找到可执行文件：${SCRIPT_DIR}/build/webrtc_receiver"
    echo "    请先编译：./install.sh build"
    exit 1
fi

# 注意：未显式指定时不传 --video-device / --audio-sink，
# 让程序按 config.txt（含 *_linux / *_macos / *_windows 覆盖）+ 平台默认值解析，
# 避免脚本默认值覆盖用户配置。
echo "========================================"
echo " WebRTC Receiver — ${PF_OS_LABEL}"
echo "========================================"
echo "  Binary : ${BINARY}"
echo "  Config : ${CONFIG}"
echo "  Video  : ${VIDEO_DEVICE:-自动选择（$(pf_default_video_device)）}"
echo "  Audio  : ${AUDIO_SINK:-自动选择（$(pf_default_audio_sink)）}"
echo ""

# 运行前检查（仅提示）
if [ -n "${VIDEO_DEVICE}" ]; then
    pf_check_video_device "${VIDEO_DEVICE}" || true
else
    pf_check_video_device "$(pf_default_video_device)" || true
fi

ARGS=("--config" "${CONFIG}")
[ -n "${REMOTE_ID}" ]     && ARGS+=("--remote-id" "${REMOTE_ID}")
[ -n "${SIGNALING_URL}" ] && ARGS+=("--signaling-url" "${SIGNALING_URL}")
[ -n "${VIDEO_DEVICE}" ]  && ARGS+=("--video-device" "${VIDEO_DEVICE}")
[ -n "${AUDIO_SINK}" ]    && ARGS+=("--audio-sink" "${AUDIO_SINK}")
if [ ${#EXTRA_ARGS[@]} -gt 0 ]; then
    ARGS+=("${EXTRA_ARGS[@]}")
fi

# macOS / Windows / WSL：给出查看画面的命令提示
case "${PF_OS}" in
    macos|windows)
        echo "[i] 查看画面（另开终端，分辨率按实际替换）:"
        echo "    ffplay -i '${VIDEO_DEVICE:-$(pf_default_video_device)}'   # Y4M 自带分辨率"
        echo ""
        ;;
esac

echo "启动中... (Ctrl+C 停止)"
exec "${BINARY}" "${ARGS[@]}"
