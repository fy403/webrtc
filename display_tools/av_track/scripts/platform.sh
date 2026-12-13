#!/usr/bin/env bash
# =============================================================================
# platform.sh —— 跨平台公共库（Linux / macOS / Windows 自动检测与适配）
# =============================================================================
# 用法：
#   source "$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)/scripts/platform.sh"
#
# 提供能力：
#   * 操作系统 / 架构 / 运行环境（WSL、MSYS、Git Bash）自动检测
#   * 包管理器自动检测（apt/dnf/yum/pacman/zypper/apk/brew/vcpkg/winget/choco）
#   * 依赖安装、源码构建 libdatachannel、CMake 配置与编译
#   * 虚拟摄像头 / 虚拟声卡的按平台配置与回退方案
#   * 平台默认设备路径、可执行文件路径查找
#
# 约束：Windows 下请在 Git Bash / MSYS2 / WSL 中运行（.bat 会自动调用本脚本）
# =============================================================================

# -----------------------------------------------------------------------------
# 变量（检测完成后可直接读取）
# -----------------------------------------------------------------------------
PF_OS="unknown"          # linux | macos | windows | unknown
PF_OS_LABEL="Unknown"
PF_ARCH="unknown"        # x86_64 | arm64 | ...
PF_ENV="native"          # native | wsl | msys | cygwin
PF_PKG="none"            # apt | dnf | yum | pacman | zypper | apk | brew | vcpkg | winget | choco | none
PF_SUDO="sudo"           # 提权前缀（Windows 下为空）
PF_CMAKE_EXTRA_ARGS=()   # 附加给 cmake 的参数（如 vcpkg toolchain）

# -----------------------------------------------------------------------------
# 日志
# -----------------------------------------------------------------------------
pf_info()  { echo "[*] $*"; }
pf_ok()    { echo "[+] $*"; }
pf_warn()  { echo "[!] $*"; }
pf_err()   { echo "[x] $*" >&2; }
pf_title() { echo ""; echo "=== $* ==="; }

pf_has() { command -v "$1" >/dev/null 2>&1; }

# -----------------------------------------------------------------------------
# 平台检测
# -----------------------------------------------------------------------------
pf_detect() {
    local uname_s
    uname_s="$(uname -s 2>/dev/null || echo unknown)"

    case "${uname_s}" in
        Darwin*)
            PF_OS="macos"
            PF_OS_LABEL="macOS"
            ;;
        Linux*)
            PF_OS="linux"
            PF_OS_LABEL="Linux"
            if grep -qi "microsoft" /proc/version 2>/dev/null; then
                PF_ENV="wsl"
                PF_OS_LABEL="Linux(WSL)"
            fi
            ;;
        MINGW*|MSYS*|CYGWIN*|Windows_NT*)
            PF_OS="windows"
            PF_OS_LABEL="Windows"
            if [[ "${uname_s}" == CYGWIN* ]]; then
                PF_ENV="cygwin"
            else
                PF_ENV="msys"
            fi
            ;;
        *)
            PF_OS="unknown"
            PF_OS_LABEL="Unknown(${uname_s})"
            ;;
    esac

    local uname_m
    uname_m="$(uname -m 2>/dev/null || echo unknown)"
    case "${uname_m}" in
        x86_64|amd64|AMD64) PF_ARCH="x86_64" ;;
        arm64|aarch64|ARM64) PF_ARCH="arm64" ;;
        *) PF_ARCH="${uname_m}" ;;
    esac

    # 提权方式
    if [ "${PF_OS}" = "windows" ]; then
        PF_SUDO=""
    elif [ "$(id -u 2>/dev/null || echo 1000)" = "0" ]; then
        PF_SUDO=""
    elif pf_has sudo; then
        PF_SUDO="sudo"
    else
        PF_SUDO=""
    fi

    pf_detect_pkg_manager
    pf_detect_cmake_args
}

pf_detect_pkg_manager() {
    PF_PKG="none"

    case "${PF_OS}" in
        linux)
            if pf_has apt-get;        then PF_PKG="apt"
            elif pf_has dnf;          then PF_PKG="dnf"
            elif pf_has yum;          then PF_PKG="yum"
            elif pf_has pacman;       then PF_PKG="pacman"
            elif pf_has zypper;       then PF_PKG="zypper"
            elif pf_has apk;          then PF_PKG="apk"
            fi
            ;;
        macos)
            if pf_has brew;           then PF_PKG="brew"; fi
            ;;
        windows)
            if [ -n "${VCPKG_ROOT}" ] && [ -f "${VCPKG_ROOT}/scripts/buildsystems/vcpkg.cmake" ]; then
                PF_PKG="vcpkg"
            elif pf_has vcpkg;        then PF_PKG="vcpkg"
            elif pf_has winget.exe || pf_has winget; then PF_PKG="winget"
            elif pf_has choco.exe || pf_has choco;   then PF_PKG="choco"
            fi
            ;;
    esac
}

# vcpkg 环境下自动注入 toolchain（用户未显式指定时）
pf_detect_cmake_args() {
    PF_CMAKE_EXTRA_ARGS=()

    if [ -n "${CMAKE_TOOLCHAIN_FILE}" ]; then
        PF_CMAKE_EXTRA_ARGS+=("-DCMAKE_TOOLCHAIN_FILE=${CMAKE_TOOLCHAIN_FILE}")
        return 0
    fi

    if [ "${PF_OS}" = "windows" ]; then
        local root="${VCPKG_ROOT}"
        if [ -z "${root}" ] && pf_has vcpkg; then
            root="$(dirname "$(command -v vcpkg)")"
        fi
        if [ -n "${root}" ] && [ -f "${root}/scripts/buildsystems/vcpkg.cmake" ]; then
            PF_CMAKE_EXTRA_ARGS+=("-DCMAKE_TOOLCHAIN_FILE=${root}/scripts/buildsystems/vcpkg.cmake")
        elif [ "${PF_ARCH}" = "x86_64" ] && [ -z "${CMAKE_GENERATOR}" ] && \
             { pf_has cl || pf_has cl.exe || pf_has MSBuild.exe; }; then
            # 仅当可能使用 Visual Studio 生成器时才传 -A（MinGW 生成器不支持该参数）
            PF_CMAKE_EXTRA_ARGS+=("-A" "x64")
        fi
    fi
}

pf_cpu_count() {
    local n=""
    if pf_has nproc; then
        n="$(nproc 2>/dev/null)"
    elif pf_has sysctl; then
        n="$(sysctl -n hw.ncpu 2>/dev/null)"
    elif [ -n "${NUMBER_OF_PROCESSORS}" ]; then
        n="${NUMBER_OF_PROCESSORS}"
    fi
    echo "${n:-4}"
}

pf_print_info() {
    pf_title "运行环境"
    echo "  操作系统 : ${PF_OS_LABEL} (${PF_OS})"
    echo "  架构     : ${PF_ARCH}"
    echo "  环境     : ${PF_ENV}"
    echo "  包管理器 : ${PF_PKG}"
    echo "  CPU 核心 : $(pf_cpu_count)"
}

# -----------------------------------------------------------------------------
# 平台默认设备
# -----------------------------------------------------------------------------
pf_default_video_device() {
    case "${PF_OS}" in
        linux)
            if [ "${PF_ENV}" = "wsl" ]; then
                # WSL 无内核模块，v4l2loopback 不可用 -> 用 FIFO
                echo "${TMPDIR:-/tmp}/webrtc_camera.y4m"
            else
                echo "/dev/video10"
            fi
            ;;
        macos)
            echo "${TMPDIR:-/tmp}/webrtc_camera.y4m"
            ;;
        windows)
            echo '\\.\pipe\webrtc_camera.y4m'
            ;;
        *)
            echo "null"
            ;;
    esac
}

pf_default_audio_sink() {
    case "${PF_OS}" in
        linux) echo "webrtc_receiver_sink" ;;
        *)     echo "" ;;   # macOS/Windows 使用系统默认输出设备
    esac
}

# 可执行文件路径（兼容多配置生成器）
pf_binary_path() {
    local build_dir="$1"
    local c
    for c in \
        "${build_dir}/webrtc_receiver" \
        "${build_dir}/webrtc_receiver.exe" \
        "${build_dir}/Release/webrtc_receiver.exe" \
        "${build_dir}/Debug/webrtc_receiver.exe"
    do
        if [ -x "${c}" ] || [ -f "${c}" ]; then
            echo "${c}"
            return 0
        fi
    done
    return 1
}

# -----------------------------------------------------------------------------
# 依赖安装
# -----------------------------------------------------------------------------
pf_install_apt() {
    ${PF_SUDO} apt-get update
    ${PF_SUDO} apt-get install -y \
        build-essential cmake pkg-config git nlohmann-json3-dev \
        libavformat-dev libavcodec-dev libavutil-dev libswscale-dev libswresample-dev \
        libv4l-dev libpulse-dev libssl-dev

    pf_info "安装 v4l2loopback 内核模块..."
    ${PF_SUDO} apt-get install -y v4l2loopback-dkms || {
        pf_warn "v4l2loopback-dkms 安装失败，尝试 v4l2loopback-utils..."
        ${PF_SUDO} apt-get install -y v4l2loopback-utils || true
    }
}

pf_install_dnf() {
    ${PF_SUDO} dnf install -y \
        gcc-c++ cmake pkgconf-pkg-config git nlohmann-json-devel \
        ffmpeg-devel libv4l-devel pulseaudio-libs-devel openssl-devel || {
        pf_warn "部分依赖安装失败，请检查发行版仓库（ffmpeg 可能需要 RPM Fusion）"
    }
}

pf_install_yum() {
    ${PF_SUDO} yum install -y \
        gcc-c++ cmake pkgconfig git nlohmann-json-devel \
        ffmpeg-devel libv4l-devel pulseaudio-libs-devel openssl-devel || {
        pf_warn "部分依赖安装失败，请检查仓库配置"
    }
}

pf_install_pacman() {
    ${PF_SUDO} pacman -Sy --noconfirm \
        base-devel cmake pkgconf git nlohmann-json \
        ffmpeg v4l-utils libpulse openssl || {
        pf_warn "部分依赖安装失败"
    }
}

pf_install_zypper() {
    ${PF_SUDO} zypper install -y \
        gcc-c++ cmake pkg-config git nlohmann_json-devel \
        ffmpeg-devel libv4l-devel libpulse-devel libopenssl-devel || true
}

pf_install_apk() {
    ${PF_SUDO} apk add --no-cache \
        build-base cmake pkgconfig git nlohmann-json \
        ffmpeg-dev libv4l-dev pulseaudio-dev openssl-dev || true
}

pf_install_brew() {
    if ! pf_has brew; then
        pf_err "未检测到 Homebrew，请先安装: https://brew.sh (国内可用镜像脚本)"
        return 1
    fi

    pf_info "brew install 依赖（cmake / pkg-config / ffmpeg / nlohmann-json / libdatachannel）..."
    brew update || true
    brew install cmake pkg-config ffmpeg nlohmann-json || true

    # macOS 无 v4l2 / PulseAudio：使用 FIFO + CoreAudio 后端
    # 注意：Homebrew 没有 libdatachannel formula，WebRTC 库由
    #       ./install.sh libdatachannel 从源码构建（此处不尝试 brew 安装）
    pf_info "提示: Homebrew 无 libdatachannel formula，稍后由 ./install.sh libdatachannel 从源码构建"
}

pf_install_windows() {
    pf_info "Windows 依赖安装"

    if [ "${PF_PKG}" = "vcpkg" ]; then
        local root="${VCPKG_ROOT}"
        [ -z "${root}" ] && root="$(dirname "$(command -v vcpkg)")"
        local triplet="x64-windows"
        [ "${PF_ARCH}" = "arm64" ] && triplet="arm64-windows"

        pf_info "vcpkg install ffmpeg libdatachannel (${triplet}) ..."
        if [ -f "${root}/vcpkg.exe" ]; then
            "${root}/vcpkg.exe" install \
                "ffmpeg:${triplet}" "libdatachannel:${triplet}" "nlohmann-json:${triplet}"
        else
            vcpkg install \
                "ffmpeg:${triplet}" "libdatachannel:${triplet}" "nlohmann-json:${triplet}"
        fi
        return 0
    fi

    if [ "${PF_PKG}" = "winget" ]; then
        pf_info "winget 安装 FFmpeg（开发库建议改用 vcpkg）..."
        (winget.exe install --id Gyan.FFmpeg -e --accept-source-agreements --accept-package-agreements ||
         winget install --id Gyan.FFmpeg -e) || true
    elif [ "${PF_PKG}" = "choco" ]; then
        pf_info "choco 安装 FFmpeg（开发库建议改用 vcpkg）..."
        (choco.exe install -y ffmpeg || choco install -y ffmpeg) || true
    fi

    pf_warn "未检测到 vcpkg：FFmpeg/libdatachannel 的开发库需要自行准备"
    pf_warn "推荐方式："
    pf_warn "  git clone https://github.com/microsoft/vcpkg.git"
    pf_warn "  .\\vcpkg\\bootstrap-vcpkg.bat"
    pf_warn "  export VCPKG_ROOT=<vcpkg 目录>   # 之后重新运行 ./install.sh deps"
    return 0
}

pf_install_deps() {
    pf_title "安装系统依赖 (${PF_OS_LABEL} / ${PF_PKG})"

    case "${PF_OS}" in
        linux)
            case "${PF_PKG}" in
                apt)     pf_install_apt ;;
                dnf)     pf_install_dnf ;;
                yum)     pf_install_yum ;;
                pacman)  pf_install_pacman ;;
                zypper)  pf_install_zypper ;;
                apk)     pf_install_apk ;;
                *)
                    pf_warn "未识别的 Linux 包管理器，请手动安装："
                    pf_warn "  cmake pkg-config g++ git nlohmann-json ffmpeg(开发库) libv4l2 libpulse openssl"
                    ;;
            esac
            ;;
        macos)
            pf_install_brew
            ;;
        windows)
            pf_install_windows
            ;;
        *)
            pf_err "未知平台，无法自动安装依赖"
            return 1
            ;;
    esac

    pf_ok "依赖安装流程结束"
}

# -----------------------------------------------------------------------------
# libdatachannel
# -----------------------------------------------------------------------------
pf_has_libdatachannel() {
    if pf_has pkg-config && pkg-config --exists libdatachannel 2>/dev/null; then
        return 0
    fi
    if [ -f /usr/local/include/rtc/rtc.h ] || [ -f /usr/local/include/rtc/rtc.hpp ]; then
        return 0
    fi
    if [ -f /usr/include/rtc/rtc.h ] || [ -f /usr/include/rtc/rtc.hpp ]; then
        return 0
    fi
    if [ "${PF_OS}" = "macos" ] && brew list libdatachannel >/dev/null 2>&1; then
        return 0
    fi
    if [ "${PF_OS}" = "linux" ] && ldconfig -p 2>/dev/null | grep -q libdatachannel; then
        return 0
    fi
    return 1
}

pf_install_libdatachannel() {
    pf_title "安装 libdatachannel"

    if pf_has_libdatachannel; then
        pf_ok "libdatachannel 已安装，跳过"
        return 0
    fi

    if [ "${PF_OS}" = "windows" ] && [ "${PF_PKG}" = "vcpkg" ]; then
        local triplet="x64-windows"
        [ "${PF_ARCH}" = "arm64" ] && triplet="arm64-windows"
        vcpkg install "libdatachannel:${triplet}"
        return 0
    fi

    # macOS: Homebrew 无 libdatachannel formula，直接走源码构建
    # （若本机已通过其它方式安装，上面的 pf_has_libdatachannel 会提前返回）

    pf_info "从源码构建 libdatachannel..."
    local tmp_dir
    tmp_dir="$(mktemp -d)"

    if ! git clone --recursive https://github.com/paullouisageneau/libdatachannel.git "${tmp_dir}/datachannel"; then
        pf_err "git clone 失败，请手动安装 libdatachannel"
        rm -rf "${tmp_dir}"
        return 1
    fi

    ( cd "${tmp_dir}/datachannel" && \
      cmake -B build -DCMAKE_BUILD_TYPE=Release -DRTC_BUILD_EXAMPLES=OFF && \
      cmake --build build --config Release --parallel "$(pf_cpu_count)" && \
      ${PF_SUDO} cmake --install build ) || {
        pf_err "libdatachannel 构建失败"
        rm -rf "${tmp_dir}"
        return 1
    }

    if [ "${PF_OS}" = "linux" ] && pf_has ldconfig; then
        ${PF_SUDO} ldconfig || true
    fi

    rm -rf "${tmp_dir}"
    pf_ok "libdatachannel 安装完成"
}

# -----------------------------------------------------------------------------
# 构建
# -----------------------------------------------------------------------------
pf_build_project() {
    local src_dir="$1"
    local build_dir="$2"
    local jobs
    jobs="$(pf_cpu_count)"

    pf_title "编译 webrtc_receiver (${PF_OS_LABEL})"

    mkdir -p "${build_dir}"
    ( cd "${build_dir}" && cmake "${src_dir}" -DCMAKE_BUILD_TYPE=Release "${PF_CMAKE_EXTRA_ARGS[@]}" ) || {
        pf_err "cmake 配置失败"
        return 1
    }

    if [ "${PF_OS}" = "windows" ]; then
        ( cd "${build_dir}" && cmake --build . --config Release --parallel "${jobs}" ) || {
            pf_err "编译失败"
            return 1
        }
    else
        ( cd "${build_dir}" && cmake --build . --config Release --parallel "${jobs}" ) || {
            pf_warn "--parallel 不支持，回退到 make"
            ( cd "${build_dir}" && make -j"${jobs}" ) || return 1
        }
    fi

    local bin
    if bin="$(pf_binary_path "${build_dir}")"; then
        pf_ok "构建完成: ${bin}"
    else
        pf_warn "编译完成但未找到可执行文件"
    fi
}

# -----------------------------------------------------------------------------
# 虚拟摄像头 / 虚拟声卡 配置（按平台自动适配）
# -----------------------------------------------------------------------------
pf_setup_video_device() {
    local device="${1:-$(pf_default_video_device)}"

    pf_title "配置视频输出 (${device})"

    case "${PF_OS}" in
        linux)
            if [ "${PF_ENV}" = "wsl" ]; then
                pf_warn "WSL 不支持 v4l2loopback 内核模块，改用 FIFO 输出"
                pf_setup_fifo "${TMPDIR:-/tmp}/webrtc_camera.y4m"
                return 0
            fi

            pf_info "加载 v4l2loopback 内核模块..."
            ${PF_SUDO} modprobe -r v4l2loopback 2>/dev/null || true
            ${PF_SUDO} modprobe v4l2loopback \
                video_nr=10 exclusive_caps=1 card_label="WebRTC_Virtual_Camera" || {
                pf_warn "modprobe v4l2loopback 失败，尝试自动分配设备号..."
                ${PF_SUDO} modprobe v4l2loopback exclusive_caps=1 card_label="WebRTC_Virtual_Camera" || {
                    pf_err "无法加载 v4l2loopback，请确认已安装："
                    pf_err "  sudo apt-get install -y v4l2loopback-dkms"
                    return 1
                }
            }

            sleep 1
            if [ -e "/dev/video10" ]; then
                pf_ok "虚拟摄像头就绪: /dev/video10"
            else
                pf_warn "/dev/video10 未创建，可用设备："
                ls -la /dev/video* 2>/dev/null || true
            fi
            ;;

        macos)
            pf_warn "macOS 无系统级虚拟摄像头 API（需 CoreMediaIO 插件）"
            pf_setup_fifo "${device}"
            ;;

        windows)
            pf_warn "Windows 无系统级虚拟摄像头 API（需 DirectShow 插件，如 OBS Virtual Camera）"
            if [[ "${device}" == \\\\.\\pipe\\* ]]; then
                pf_ok "将使用命名管道输出原始帧: ${device}"
                pf_info "读取示例: ffplay -i '${device}'   # Y4M 自带分辨率，无需 -video_size"
            else
                pf_ok "将输出到: ${device}"
            fi
            ;;

        *)
            pf_warn "未知平台，将使用文件/null 后端"
            ;;
    esac
}

pf_setup_fifo() {
    local fifo="$1"
    if [ ! -e "${fifo}" ]; then
        mkdir -p "$(dirname "${fifo}")" 2>/dev/null || true
        mkfifo "${fifo}" && pf_ok "已创建 FIFO: ${fifo}"
    else
        pf_ok "FIFO 已存在: ${fifo}"
    fi
    pf_info "查看画面（另开终端）:"
    pf_info "  ffplay -i ${fifo}          # Y4M 自带分辨率，无需 -video_size"
    pf_info "或接入 OBS/ffmpeg: ffmpeg -i ${fifo} ..."
}

pf_setup_audio_device() {
    local sink="${1:-$(pf_default_audio_sink)}"

    pf_title "配置音频输出"

    case "${PF_OS}" in
        linux)
            if [ "${PF_ENV}" = "wsl" ]; then
                pf_warn "WSL 无 PulseAudio 服务，音频将被丢弃（可在 Windows 侧安装 PulseAudio）"
                return 0
            fi
            if ! pf_has pactl; then
                pf_warn "未找到 pactl，跳过虚拟声卡创建（可安装 pulseaudio-utils）"
                return 0
            fi
            pf_info "创建 PulseAudio 虚拟 sink: ${sink}"
            local out
            out="$(pactl load-module module-virtual-sink \
                sink_name="${sink}" \
                sink_properties=device.description="WebRTC_Receiver_Mic" 2>/dev/null)"
            if [ -n "${out}" ]; then
                pf_ok "虚拟声卡已创建 (module ${out}): ${sink} / ${sink}.monitor"
            else
                pf_warn "创建失败（PipeWire 环境可手动执行 pactl load-module module-null-sink）"
            fi
            ;;
        macos)
            pf_ok "macOS 使用 CoreAudio 默认输出设备，无需配置"
            pf_info "若需要「虚拟麦克风」给其它 App，可安装 BlackHole(2ch) 或 Rogue Amoeba Loopback"
            ;;
        windows)
            pf_ok "Windows 使用 WinMM 默认输出设备，无需配置"
            pf_info "若需要「虚拟麦克风」，可安装 VB-CABLE Virtual Cable"
            ;;
        *)
            pf_warn "未知平台，音频将被丢弃"
            ;;
    esac
}

# 运行前检查（仅提示，不阻断）
pf_check_video_device() {
    local device="${1:-$(pf_default_video_device)}"

    case "${PF_OS}" in
        linux)
            if [ "${PF_ENV}" = "wsl" ]; then
                pf_warn "WSL 环境：v4l2loopback 不可用，程序会自动使用 FIFO 后端"
                return 0
            fi
            if ! lsmod 2>/dev/null | grep -q v4l2loopback; then
                pf_warn "v4l2loopback 未加载，运行：./install.sh video"
                pf_warn "  sudo modprobe v4l2loopback video_nr=10 exclusive_caps=1"
                return 1
            fi
            if [ ! -e "${device}" ]; then
                pf_warn "视频设备不存在: ${device}"
                return 1
            fi
            pf_ok "视频设备就绪: ${device}"
            ;;
        macos|windows)
            pf_info "视频输出目标: ${device}（后端自动选择，无读取端时帧会被丢弃）"
            ;;
    esac
    return 0
}

# -----------------------------------------------------------------------------
# 自动执行检测
# -----------------------------------------------------------------------------
pf_detect
