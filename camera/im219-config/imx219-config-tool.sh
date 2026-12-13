#!/bin/bash
# =============================================================================
# IMX219 Pipeline Configuration Tool for Rockchip ISP (Radxa Zero 3 / RK3566)
# =============================================================================
# 注意：Rockchip BSP 内核 IMX219 驱动仅支持 4 种传感器模式，最大 30fps。
#       VBLANK 只读，无法通过调低消隐区来提升帧率。
#
# Usage:
#   ./imx219-config-tool.sh status         查看当前管线状态
#   ./imx219-config-tool.sh set 1080p      设置 1920x1080 @ 30fps + 条纹修复 (推荐)
#   ./imx219-config-tool.sh set medium     设置 1640x1232 @ 30fps + 条纹修复
#   ./imx219-config-tool.sh set full       设置 3280x2464 @ 21fps + 条纹修复 (拍照用)
#   ./imx219-config-tool.sh set 480p       设置 640x480   @ 30fps + 条纹修复
#   ./imx219-config-tool.sh set 1080p nofix 设置分辨率但不修复条纹
#   ./imx219-config-tool.sh test [count]   测试实际帧率 (默认60帧)
#   ./imx219-config-tool.sh init           (系统启动调用) 等待rkaiq后初始化
#   ./imx219-config-tool.sh banding fix    单独修复水平条纹
#   ./imx219-config-tool.sh banding revert 恢复原始 IQ 配置
#   ./imx219-config-tool.sh banding status 查看条纹修复状态
# =============================================================================

set -e

MEDIA_DEV="/dev/media0"
VIDEO_DEV="/dev/video0"

# Entity names
SENSOR="m00_b_imx219 2-0010"
DPHY="rockchip-csi2-dphy0"
CSI_SUBDEV="rkisp-csi-subdev"
ISP_SUBDEV="rkisp-isp-subdev"

# MBUS: SRGGB10_1X10 = 0x300f
MBUS_FMT="SRGGB10_1X10"

# IQ file paths
IQ_DIR="/etc/iqfiles"
IQ_GLOB="imx219_*.json"
IQ_FILE="$IQ_DIR/imx219_RADXA-CAMERA-8M_default.json"

# rkaiq 实际加载哪个 IQ 文件，取决于设备树里的模组名：
#   本仓库的 dtbo 是 radxa-zero3-rpi-camera-v2-imx219.dtbo → rkaiq 加载的是
#   /etc/iqfiles/imx219_rpi-camera-v2_default.json（指向 /usr/share/rockchip-iqfiles-rk356x/）。
#   只改一个写死的文件名会"改了个用不上的文件"，所以这里把所有 imx219_* 的 IQ 文件
#   解析成真实路径后一起处理。用 journalctl -u rkaiq | grep 'iq:' 可确认实际加载的文件。
iq_file_list() {
    local f real
    for f in "$IQ_DIR"/$IQ_GLOB; do
        [ -f "$f" ] || continue
        case "$f" in *.bak|*.tmp) continue ;; esac
        real="$(readlink -f "$f" 2>/dev/null)"
        [ -n "$real" ] || real="$f"
        echo "$real"
    done | sort -u
}

# =============================================================================
# 画质/噪点调优参数
# =============================================================================
# 说明：曝光时间会计入"光子进来到画面出来"的端到端延迟（大致按 E/2 计入平均场景
# 年龄，最坏 E）。30fps 下帧周期 33ms，把曝光拉满到 33ms 意味着画面内容平均比
# 10ms 曝光旧 ~11ms，并且运动拖影明显。所以默认不拉满，用档位控制：
#
#   IMX219_PROFILE=lowlatency  曝光 10ms + 模拟增益 11x  延迟最低，亮度靠增益补
#   IMX219_PROFILE=balanced    曝光 20ms + 模拟增益  8x  默认
#   IMX219_PROFILE=quality     曝光 33ms + 模拟增益  5x  最干净，拖影最重、延迟最高
#
# 数字增益(IMX219_ISP_DGAIN_MAX)默认 1 = 保持出厂锁死状态，不使用数字增益。
# 也可设 IMX219_AGAIN_MAX=max 取出厂上限(IMX219 约 11x)，不做额外限制。
#
# AE 会按"曝光 → 模拟增益 → 数字增益"的顺序用，达到目标亮度就停，所以上限给足只是
# 留余量（暗光下能拉起来），不会过曝；真正决定画面亮度的是目标亮度(EV/测光)。
# 单独指定 IMX219_MAX_EXPOSURE / IMX219_AGAIN_MAX 会覆盖档位默认值。
IMX219_PROFILE="${IMX219_PROFILE:-balanced}"
case "$IMX219_PROFILE" in
    lowlatency|ll) _EXP=0.010; _AGAIN=11; _DGAIN=1; _MINFPS=30 ;;
    quality|q)     _EXP=0.033; _AGAIN=5;  _DGAIN=1; _MINFPS=30 ;;
    *)             _EXP=0.020; _AGAIN=8;  _DGAIN=1; _MINFPS=30 ;;
esac

# 最长曝光(秒)。注意: 曝光是延迟的一部分，不是"免费"的
export IMX219_MAX_EXPOSURE="${IMX219_MAX_EXPOSURE:-$_EXP}"
# 模拟增益上限：max = 取出厂值(传感器支持的极限，IMX219 约 11x)；也可设数字(如 6)做限制
export IMX219_AGAIN_MAX="${IMX219_AGAIN_MAX:-$_AGAIN}"
# ISP 数字增益上限：1 = 不使用数字增益(保持出厂锁死)。
# 注意: 出厂 IQ 的 sensor_calib.CISIspDgainRange.Max = 1，数字增益本来就是锁死的；
# 只有把这个上限放开后 Route 里的 IspDGainDot 才会起作用。
export IMX219_ISP_DGAIN_MAX="${IMX219_ISP_DGAIN_MAX:-$_DGAIN}"
# 最低帧率：真正会翻倍延迟的是降帧。设成 30 = 锁死帧率，AE 不允许降帧换曝光；
# 调小(如 15)暗光下 AE 会掉帧 → 帧周期 66ms → 延迟翻倍，推流/FPV 不建议。
export IMX219_MIN_FPS="${IMX219_MIN_FPS:-$_MINFPS}"
# EV 补偿：0 = 不欠曝（负值会让画面变暗 → ISP 补数字增益 → 噪点暴增）
export IMX219_EVBIAS="${IMX219_EVBIAS:-0}"
# 防闪烁：灯下条纹靠曝光对齐 50/60Hz 消除，而不是靠压增益
export IMX219_ANTIFLICKER="${IMX219_ANTIFLICKER:-1}"
export IMX219_FLICKER_HZ="${IMX219_FLICKER_HZ:-50}"   # 国内 50Hz，海外可设 60
# 是否开启/加强 ISP 降噪模块并削弱锐化
export IMX219_NR_BOOST="${IMX219_NR_BOOST:-1}"

# =============================================================================
# Helpers
# =============================================================================

die()   { echo "[ERROR] $*" >&2; exit 1; }
info()  { echo "[INFO]  $*"; }
warn()  { echo "[WARN]  $*"; }

# Find sensor subdev node (try auto-detect, fallback to fixed)
SENSOR_SUBDEV=""
find_sensor_subdev() {
    [ -n "$SENSOR_SUBDEV" ] && return
    for dev in /dev/v4l-subdev*; do
        if v4l2-ctl -d "$dev" --info 2>/dev/null | grep -qi imx219; then
            SENSOR_SUBDEV="$dev"
            return
        fi
    done
    SENSOR_SUBDEV="/dev/v4l-subdev3"
}

# =============================================================================
# Sensor mode table (BSP kernel IMX219 v00.01.01 — VBLANK 只读)
#
# 请求分辨率 → 传感器实际模式 → 帧率
# 3280x2464  → 3280x2464 (全尺寸)   → 21fps
# 1920x1080  → 1920x1080 (裁剪)     → 30fps ✓ 推荐
# 1640x1232  → 1640x1232 (2x2合并)  → 30fps
# 1280x720   → 1640x1232 (就近匹配) → 30fps
# 640x480    → 640x480  (裁剪)      → 30fps
# =============================================================================

# Get the actual sensor resolution that will result from a requested size
get_actual_sensor_mode() {
    case "$1" in
        3280x2464|full|max)   echo "3280x2464 21" ;;
        1920x1080|1080p|1080) echo "1920x1080 30" ;;
        1640x1232|medium)     echo "1640x1232 30" ;;
        1280x720|720p|720)    echo "1640x1232 30" ;;  # 驱动就近匹配到 1640x1232
        640x480|480p)         echo "640x480 30" ;;
        *)                    echo "1920x1080 30" ;;   # 默认回退到 1080p
    esac
}

# Parse resolution → width/height for media-ctl
parse_resolution() {
    case "$1" in
        1080p|1920x1080|1080) echo "1920 1080" ;;
        720p|1280x720|720)    echo "1280 720" ;;
        full|3280x2464|max)   echo "3280 2464" ;;
        1640x1232|medium)     echo "1640 1232" ;;
        640x480|480p)         echo "640 480" ;;
        *) die "未知模式: $1 (支持: 1080p | medium | full | 480p | 720p)" ;;
    esac
}

# =============================================================================
# IQ 调优: 抑制水平条纹 + 降低噪点
# =============================================================================
# IMX219 在高模拟增益(>8x)时会产生行噪声水平条纹，但把增益压到 2x、曝光压到 10ms
# 会让画面严重欠曝 —— ISP 只能靠"数字增益"补亮度，噪点被整体放大，反而更脏。
#
# 正确做法：
#   1) 模拟增益放宽到 4x（模拟增益的噪声远低于数字增益），只在最暗一档才少量用数字增益；
#   2) 曝光放开到一帧时长(30fps ≈ 33ms)，让 AE 优先用"时间"换亮度，而不是增益；
#   3) EV 归零 + AE 策略 LOWLIGHT（HIGHLIGHT/-EV 会压暗画面 → 更欠曝 → 更多噪点）；
#   4) 打开防闪烁，用曝光对齐 50/60Hz 消除灯下条纹，而不是靠压增益；
#   5) 打开 ISP 降噪模块并削弱锐化（锐化会放大噪点）。

patch_iq_for_noise() {
    info "优化 IQ: 降噪 + 抑制条纹 (模拟增益 ≤ ${IMX219_AGAIN_MAX}x, 曝光 ≤ ${IMX219_MAX_EXPOSURE}s) ..."

    # 处理 rkaiq 可能加载的所有 IMX219 IQ 文件
    local files
    files="$(iq_file_list)"
    if [ -z "$files" ]; then
        warn "  ✗ 未找到 IQ 文件: $IQ_DIR/$IQ_GLOB"
        return 1
    fi
    info "  目标 IQ 文件:"
    echo "$files" | sed 's/^/    /'

    # Backup + 校验（损坏则先从备份恢复）
    local f
    while IFS= read -r f; do
        [ -n "$f" ] || continue
        if [ ! -f "$f.bak" ]; then
            cp "$f" "$f.bak"
            info "  原始 IQ 已备份: $f.bak"
        fi
        if ! python3 -c "import json; json.load(open('$f'))" 2>/dev/null; then
            warn "  $f 已损坏，从备份恢复..."
            if [ -f "$f.bak" ]; then
                cp "$f.bak" "$f"
                info "  ✓ 已从备份恢复"
            else
                warn "  ✗ 无可用备份，跳过该文件"
            fi
        fi
    done <<< "$files"

    export IMX219_IQ_FILES="$files"

    python3 << 'PYEOF'
import json, os, re

FILES = [p.strip() for p in os.environ.get('IMX219_IQ_FILES', '').split('\n') if p.strip()]
if not FILES:
    FILES = [os.environ.get('IQ_FILE', '/etc/iqfiles/imx219_RADXA-CAMERA-8M_default.json')]

def envf(name, default):
    try:
        return float(os.environ.get(name, default))
    except (TypeError, ValueError):
        return float(default)

DGAIN_MAX   = envf('IMX219_ISP_DGAIN_MAX', 1)    # ISP 数字增益上限(1 = 保持出厂锁死，不使用数字增益)
MAX_EXP     = envf('IMX219_MAX_EXPOSURE', 0.020) # 最长曝光(秒)，会计入延迟
MIN_FPS     = int(envf('IMX219_MIN_FPS', 30))    # 暗光下允许的最低帧率(30 = 锁帧，不加延迟)
EVBIAS      = int(envf('IMX219_EVBIAS', 0))      # EV 补偿 (0 = 不欠曝)
ANTIFLICKER = int(envf('IMX219_ANTIFLICKER', 1))
FLICKER_HZ  = int(envf('IMX219_FLICKER_HZ', 50))
NR_BOOST    = int(envf('IMX219_NR_BOOST', 1))

def resolve_again_max(IQ):
    """IMX219_AGAIN_MAX=max 时取出厂值(即传感器支持的极限)，不强设超出硬件能力的值"""
    raw = os.environ.get('IMX219_AGAIN_MAX', '5').strip().lower()
    if raw in ('max', 'auto', 'orig'):
        try:
            with open(IQ + '.bak') as f:
                return float(json.load(f)['sensor_calib']['CISGainSet']['CISAgainRange']['Max'])
        except Exception:
            return 11.0
    return envf('IMX219_AGAIN_MAX', 5)

NR_NAMES    = ('ynr', 'cnr', 'anr', 'bayernr', 'baynr', 'mfnr', 'tnr', 'nr')
SHARP_NAMES = ('sharp', 'sharpen')
STRENGTH_KEYS = ('SharpStrg', 'sharp_strg', 'SharpStrength', 'Strength', 'strength', 'strg')

def setv(node, key, val, label=None):
    """只修改已存在的键，避免写入 ISP 不认识的字段导致解析失败；保持原有数值类型"""
    if isinstance(node, dict) and key in node:
        old = node[key]
        if isinstance(old, int) and not isinstance(old, bool) and isinstance(val, float):
            val = int(round(val))   # IQ 里整数型参数不要写成 4.0
        if old == val:
            return False
        node[key] = val
        changes.append((label or key, old, val))
        return True
    return False

def enable_deep(node, prefix, depth=0, maxd=3):
    """降噪模块的 enable 通常在 TuningPara 下面，递归打开"""
    if depth > maxd or not isinstance(node, dict):
        return
    for k in ('enable', 'Enable'):
        v = node.get(k)
        if isinstance(v, bool) or (isinstance(v, int) and not isinstance(v, float)):
            if v != 1:
                node[k] = 1
                changes.append((prefix + '.' + k, v, 1))
            break
    for k, v in node.items():
        enable_deep(v, prefix + '.' + k, depth + 1, maxd)

def soften_sharp(node, prefix, depth=0, maxd=4):
    """锐化会放大噪点，整体削弱；只改第一个命中的强度字段，避免改坏标定表"""
    if depth > maxd or not isinstance(node, dict):
        return False
    for k in STRENGTH_KEYS:
        v = node.get(k)
        if isinstance(v, (int, float)) and not isinstance(v, bool):
            nv = round(v * 0.7, 4) if isinstance(v, float) else max(1, int(round(v * 0.7)))
            if nv != v:
                node[k] = nv
                changes.append((prefix + '.' + k, v, nv))
            return True
    for k, v in node.items():
        if soften_sharp(v, prefix + '.' + k, depth + 1, maxd):
            return True
    return False

for IQ in FILES:
    with open(IQ, 'r') as f:
        data = json.load(f)

    changes = []
    AGAIN_MAX = resolve_again_max(IQ)

    # ---------- 1. 增益上限 / 帧率下限 ----------
    sc = data.get('sensor_calib', {})
    gs = sc.get('CISGainSet', {})
    if isinstance(gs.get('CISAgainRange'), dict):
        setv(gs['CISAgainRange'], 'Max', AGAIN_MAX, '模拟增益上限')
    # 关键: 出厂 IQ 里 CISIspDgainRange.Max = 1，ISP 数字增益被锁死，
    # 这种情况下改 Route 的 IspDGainDot 完全无效(实测 3x 与 8x 亮度一模一样)。
    # 必须先把这个上限放开，数字增益才会真正参与曝光。
    if isinstance(gs.get('CISIspDgainRange'), dict):
        setv(gs['CISIspDgainRange'], 'Max', DGAIN_MAX, 'ISP数字增益上限')
    if isinstance(gs.get('CISDgainRange'), dict):
        cur = gs['CISDgainRange'].get('Max', 1)
        if DGAIN_MAX > cur:
            setv(gs['CISDgainRange'], 'Max', DGAIN_MAX, '传感器数字增益上限')
    # 注意: Gain2Reg 是驱动寄存器映射表，不要改；AE 增益上限由 CISAgainRange 控制即可
    setv(sc, 'CISMinFps', MIN_FPS, '最低帧率(锁帧，防 AE 降帧增加延迟)')

    # ---------- 2. AE 路由: 先加曝光 → 再加模拟增益 → 最后才少量数字增益 ----------
    mc = data['main_scene'][0]['sub_scene'][0]['scene_isp21']
    la = mc.get('ae_calib', {}).get('LinearAeCtrl', {})

    # 顺序必须是"先曝光、后增益"（出厂 Route 就是这个结构：前 4 档 TimeDot 递增而
    # GainDot 全是 1，最后两档才动增益）。如果让增益从第一档就开始爬，AE 会早早顶到
    # CISAgainRange 上限，此时曝光只用了一半就已经无处可加 → 画面一直偏暗。
    # 数字增益只在最后一档、模拟增益打满后才介入。
    N = 6
    times = [0.0,
             round(MAX_EXP * 0.25, 6),
             round(MAX_EXP * 0.50, 6),
             round(MAX_EXP * 0.75, 6),
             MAX_EXP,
             MAX_EXP]
    gains = [1.0, 1.0, 1.0, 1.0,
             round(max(1.0, AGAIN_MAX * 0.3), 3),
             AGAIN_MAX]
    dgains = [1.0, 1.0, 1.0, 1.0, 1.0, DGAIN_MAX]

    route = la.get('Route', {})
    route['TimeDot'] = times;       route['TimeDot_len'] = N
    route['GainDot'] = gains;       route['GainDot_len'] = N
    route['IspDGainDot'] = dgains;  route['IspDGainDot_len'] = N
    if 'PIrisDot' in route:
        route['PIrisDot'] = [512] * N
        route['PIrisDot_len'] = N
    la['Route'] = route
    changes.append(('AE 路由', '-', '曝光 0→%ss, 模拟增益 1→%sx, 数字增益 ≤%sx'
                    % (MAX_EXP, AGAIN_MAX, DGAIN_MAX)))

    # HIGHLIGHT 会优先压暗高光 → 整体欠曝 → 噪点增多，这里回到 LOWLIGHT
    if str(la.get('StrategyMode', '')).startswith('AECV2_STRATEGY_MODE'):
        setv(la, 'StrategyMode', 'AECV2_STRATEGY_MODE_LOWLIGHT', 'AE 策略')
    setv(la, 'Evbias', EVBIAS, 'EV 补偿')
    setv(la, 'ToleranceIn', 3, 'AE 容差(内)')
    setv(la, 'ToleranceOut', 8, 'AE 容差(外)')
    setv(la, 'AecMeasType', 'AECV2_MEASURETYPE_MEAN', 'AE 测光方式')

    # ---------- 3. AE 收敛速度 / 防闪烁 ----------
    cc = mc.get('ae_calib', {}).get('CommCtrl', {})
    spd = cc.get('AecSpeed', {})
    setv(spd, 'DampOver', 0.6, '过曝阻尼')
    setv(spd, 'DampUnder', 0.5, '欠曝阻尼')

    af = cc.get('AecAntiFlicker', {})
    if isinstance(af, dict):
        for k in ('enable', 'Enable'):
            if k in af:
                old = af[k]
                new = 1 if ANTIFLICKER else 0
                if old != new:
                    af[k] = new
                    changes.append(('防闪烁', old, new))
                break
        if ANTIFLICKER:
            for k in ('frequency', 'Frequency', 'FlickerFreq', 'freq'):
                if k in af:
                    old = af[k]
                    # 保留原枚举串的格式(如 AECV2_FLICKER_FREQUENCY_50HZ)，只替换 Hz 前的
                    # 那个数字（注意别把 "AECV2" 里的 2 也换掉），否则 rkaiq 解析不到枚举值
                    if isinstance(old, str):
                        m = re.search(r'(\d+)\s*HZ', old, re.I)
                        new = (old[:m.start(1)] + str(FLICKER_HZ) + old[m.end(1):]) if m else old
                    else:
                        new = FLICKER_HZ
                    if old != new:
                        af[k] = new
                        changes.append(('防闪烁频率', old, new))
                    break

    # ---------- 4. 降噪模块: 打开 + 削弱锐化 ----------
    if NR_BOOST:
        for key in mc:
            low = str(key).lower()
            if any(low.startswith(n) for n in NR_NAMES):
                enable_deep(mc[key], key)
            elif any(low.startswith(n) for n in SHARP_NAMES):
                soften_sharp(mc[key], key)

    # 先写临时文件再原子替换，避免半写损坏
    tmp = IQ + '.tmp'
    with open(tmp, 'w') as f:
        json.dump(data, f, indent='\t')

    # 写入后验证
    with open(tmp, 'r') as f:
        json.load(f)  # 解析失败会抛异常

    os.replace(tmp, IQ)  # 原子替换

    print('  [%s]' % IQ)
    print('  已应用 %d 项修改:' % len(changes))
    for label, old, new in changes:
        print('    - %s: %s → %s' % (label, old, new))
PYEOF
    info "  ✓ IQ 已更新（临时文件+原子替换+校验）"
}

# 兼容旧调用名
patch_iq_for_banding() { patch_iq_for_noise; }

restore_iq_original() {
    local found=0 f
    while IFS= read -r f; do
        [ -n "$f" ] || continue
        if [ -f "$f.bak" ]; then
            cp "$f.bak" "$f"
            info "  已恢复原始 IQ: $f"
            found=1
        fi
    done <<< "$(iq_file_list)"
    [ "$found" -eq 1 ] || warn "  未找到备份文件 (*.bak)"
}

restart_rkaiq() {
    info "重启 rkaiq_3A_server ..."
    killall rkaiq_3A_server 2>/dev/null || true
    sleep 1
    /usr/bin/rkaiq_3A_server 2>&1 | logger -t rkaiq &
    sleep 3

    if pgrep -x rkaiq_3A_server >/dev/null 2>&1; then
        info "  rkaiq ✓ 已重启"
    else
        warn "  rkaiq 启动失败！正在恢复原始配置..."
        restore_iq_original
        /usr/bin/rkaiq_3A_server 2>&1 | logger -t rkaiq &
        sleep 2
    fi
}

# =============================================================================
# Show frame interval from DPHY sink pad
# =============================================================================
show_frame_interval() {
    local interval=$(media-ctl -d "$MEDIA_DEV" --get-v4l2 "'$DPHY':0" 2>/dev/null \
        | grep -oP '@\K\d+/\d+' | head -1)
    if [ -n "$interval" ]; then
        local num="${interval%%/*}"
        local den="${interval##*/}"
        local fps=$(echo "scale=2; $den / $num" | bc 2>/dev/null || echo "?")
        echo "  Frame interval: $interval → ${fps} fps"
    else
        echo "  (无法读取帧率)"
    fi
}

# =============================================================================
# status
# =============================================================================
cmd_status() {
    find_sensor_subdev

    echo "=============================================="
    echo " IMX219 Pipeline Status"
    echo "=============================================="

    echo ""
    echo "--- Sensor (${SENSOR}) ---"
    v4l2-ctl -d "$SENSOR_SUBDEV" --get-subdev-fmt 0 2>/dev/null \
        | grep -E 'Width|Code' | sed 's/^/  /'

    echo ""
    echo "--- CSI D-PHY ---"
    media-ctl -d "$MEDIA_DEV" --get-v4l2 "'$DPHY':0" 2>/dev/null \
        | grep 'fmt:' | sed 's/^/  /'
    show_frame_interval

    echo ""
    echo "--- ISP Subdev ---"
    media-ctl -d "$MEDIA_DEV" --get-v4l2 "'$ISP_SUBDEV':0" 2>/dev/null \
        | grep -E 'fmt:|crop:' | sed 's/^/  /'
    echo "    → source:"
    media-ctl -d "$MEDIA_DEV" --get-v4l2 "'$ISP_SUBDEV':2" 2>/dev/null \
        | grep -E 'fmt:|crop:' | sed 's/^/      /'

    echo ""
    echo "--- $VIDEO_DEV ---"
    v4l2-ctl -d "$VIDEO_DEV" --get-fmt-video 2>/dev/null \
        | grep -E 'Width|Height|Pixel' | sed 's/^/  /'

    echo ""
    echo "--- rkaiq ---"
    if pgrep -x rkaiq_3A_server >/dev/null 2>&1; then
        echo "  rkaiq_3A_server: ✓ 运行中"
    else
        echo "  rkaiq_3A_server: ✗ 未运行 (ISP无法输出帧!)"
    fi
}

# =============================================================================
# set - configure full pipeline for target resolution
# =============================================================================
cmd_set() {
    local mode="$1"
    local skip_fix="${2:-fix}"  # 第二个参数: "nofix" 跳过条纹修复, 默认自动修复
    read -r WIDTH HEIGHT <<< "$(parse_resolution "$mode")"
    read -r ACTUAL_MODE EXPECTED_FPS <<< "$(get_actual_sensor_mode "$mode")"
    find_sensor_subdev

    echo "=============================================="
    echo " IMX219: 请求 ${WIDTH}x${HEIGHT}"
    if [ "${WIDTH}x${HEIGHT}" != "$ACTUAL_MODE" ]; then
        echo "         传感器实际模式: ${ACTUAL_MODE} (驱动就近匹配)"
    fi
    echo "         目标帧率: ${EXPECTED_FPS} fps"
    echo "=============================================="

    # ───────────────────────────────────────────
    # Step 0: 必须先停掉 rkaiq，否则底层改管线时 ISP 会进入错误状态 → 全黑
    # ───────────────────────────────────────────
    info "0/5 停止 rkaiq_3A_server (避免管线配置冲突)"
    killall rkaiq_3A_server 2>/dev/null || true
    sleep 1

    # -----------------------------
    # Step 1-2: Sensor → DPHY → CSI
    # The upstream chain determines actual sensor readout mode & frame rate
    # -----------------------------

    # Set format on sensor subdev (this is what triggers sensor mode switch)
    info "1/5 传感器 → ${WIDTH}x${HEIGHT}"
    v4l2-ctl -d "$SENSOR_SUBDEV" \
        --set-subdev-fmt pad=0,width="$WIDTH",height="$HEIGHT",code=0x300f \
        2>/dev/null

    # DPHY sink: format + frame interval in one call
    info "2/5 CSI D-PHY → ${WIDTH}x${HEIGHT}"
    media-ctl -d "$MEDIA_DEV" --set-v4l2 \
        "'$DPHY':0[fmt:${MBUS_FMT}/${WIDTH}x${HEIGHT}]" 2>/dev/null

    # CSI subdev: both sink(pad0) and source(pad1)
    info "3/5 CSI subdev → ${WIDTH}x${HEIGHT}"
    media-ctl -d "$MEDIA_DEV" --set-v4l2 \
        "'$CSI_SUBDEV':0[fmt:${MBUS_FMT}/${WIDTH}x${HEIGHT}]" 2>/dev/null
    media-ctl -d "$MEDIA_DEV" --set-v4l2 \
        "'$CSI_SUBDEV':1[fmt:${MBUS_FMT}/${WIDTH}x${HEIGHT}]" 2>/dev/null

    # -----------------------------
    # Step 4: ISP subdev - sink crop + source format
    # -----------------------------
    info "4/5 ISP subdev → ${WIDTH}x${HEIGHT}"
    # Sink: format + crop in one command
    media-ctl -d "$MEDIA_DEV" --set-v4l2 \
        "'$ISP_SUBDEV':0[fmt:${MBUS_FMT}/${WIDTH}x${HEIGHT} crop:(0,0)/${WIDTH}x${HEIGHT}]" \
        2>/dev/null
    # Source: YUYV8_2X8 at target resolution
    media-ctl -d "$MEDIA_DEV" --set-v4l2 \
        "'$ISP_SUBDEV':2[fmt:YUYV8_2X8/${WIDTH}x${HEIGHT}]" \
        2>/dev/null

    # -----------------------------
    # Step 5: Video device (rkaiq 已停，设置应该成功)
    # -----------------------------
    info "5/5 ${VIDEO_DEV} → NV12 ${WIDTH}x${HEIGHT}"
    v4l2-ctl -d "$VIDEO_DEV" \
        --set-fmt-video=width="$WIDTH",height="$HEIGHT",pixelformat=NV12 \
        2>/dev/null || true

    echo ""
    info "管线配置完成！ ${WIDTH}x${HEIGHT}"
    echo -n "  传感器帧率: "
    show_frame_interval

    # Step 6: IQ 调优 (optional)
    if [ "$skip_fix" != "nofix" ]; then
        echo ""
        info "6/6 IQ 调优 (降噪 + 抑制条纹) ..."
        patch_iq_for_noise
    fi

    # ───────────────────────────────────────────────
    # Step 7: 重新启动 rkaiq (不论是否 fix 都必须重启，否则 ISP 不处理帧 → 全黑)
    # ───────────────────────────────────────────────
    echo ""
    info "7/6 启动 rkaiq_3A_server ..."
    /usr/bin/rkaiq_3A_server 2>&1 | logger -t rkaiq &
    sleep 3

    if pgrep -x rkaiq_3A_server >/dev/null 2>&1; then
        info "  rkaiq ✓ 已重启"
    else
        warn "  rkaiq 启动失败！"
        if [ "$skip_fix" != "nofix" ]; then
            warn "  正在恢复原始 IQ 配置并重试..."
            restore_iq_original
            /usr/bin/rkaiq_3A_server 2>&1 | logger -t rkaiq &
            sleep 2
        fi
    fi

    if [ "$skip_fix" != "nofix" ]; then
        echo ""
        info "全部完成！ ${WIDTH}x${HEIGHT} — 管线已配置 + IQ 已调优"
        echo ""
        echo "  修改内容 (降噪优先，档位: ${IMX219_PROFILE}):"
        echo "    ✓ 模拟增益上限: 11x → ${IMX219_AGAIN_MAX}x (够亮又不触发行噪声条纹)"
        echo "    ✓ 最大曝光: 10ms → ${IMX219_MAX_EXPOSURE}s (曝光计入延迟，默认不拉满)"
        echo "    ✓ 最低帧率: ${IMX219_MIN_FPS} (锁死帧率，避免暗光掉帧导致延迟翻倍)"
        echo "    ✓ 数字增益: 仅最暗一档启用，≤ ${IMX219_ISP_DGAIN_MAX}x (数字增益=噪点主因)"
        echo "    ✓ AE 策略: HIGHLIGHT → LOWLIGHT (不再刻意压暗)"
        echo "    ✓ EV 补偿: -0.50 → ${IMX219_EVBIAS} (消除欠曝)"
        echo "    ✓ 防闪烁: 开启 ${IMX219_FLICKER_HZ}Hz (灯下条纹靠曝光对齐消除)"
        echo "    ✓ 降噪模块开启 + 锐化 -30%"
        echo ""
        echo "  ⚠ 请重启编码应用以使用新参数。"
        echo "  如需跳过调优: ./imx219-config-tool.sh set 1080p nofix"
        echo "  如需恢复原始: ./imx219-config-tool.sh banding revert"
        echo "  现场微调示例: IMX219_AGAIN_MAX=6 IMX219_MIN_FPS=15 ./imx219-config-tool.sh set 1080p"
    else
        echo ""
        info "全部完成！ ${WIDTH}x${HEIGHT} — 管线已配置 (未调优 IQ)"
    fi
}

# =============================================================================
# test - measure actual FPS
# =============================================================================
cmd_test() {
    local count="${1:-60}"
    find_sensor_subdev

    # Show current mode
    local sensor_fmt=$(v4l2-ctl -d "$SENSOR_SUBDEV" --get-subdev-fmt 0 2>/dev/null \
        | grep Width | xargs)
    info "当前传感器: $sensor_fmt"
    info "采集 ${count} 帧..."

    local result
    result=$(v4l2-ctl -d "$VIDEO_DEV" \
        --stream-mmap=3 \
        --stream-count="$count" \
        --stream-to=/dev/null 2>&1)

    # Extract FPS from v4l2-ctl output (most accurate)
    local v4l2_fps=$(echo "$result" | grep -oP '[\d.]+(?= fps)')
    local elapsed=$(echo "$result" | grep -oP '(?<=, )\d+\.\d+(?= s)' || true)

    echo ""
    echo "=============================================="
    echo " 采集 ${count} 帧"
    if [ -n "$v4l2_fps" ]; then
        echo " v4l2-ctl 报告帧率: ${v4l2_fps} fps"
    fi
    if [ -n "$elapsed" ]; then
        echo " 耗时: ${elapsed}s"
    fi
    echo "=============================================="
}

# =============================================================================
# init - startup mode
# =============================================================================
cmd_init() {
    info "IMX219 初始化脚本"

    # Wait for devices
    for i in $(seq 1 20); do
        [ -e "$MEDIA_DEV" ] && [ -e "$VIDEO_DEV" ] && break
        sleep 0.5
    done
    [ -e "$MEDIA_DEV" ] || die "$MEDIA_DEV 不存在，检查 overlay 是否加载"

    # Wait for rkaiq
    info "等待 rkaiq_3A_server..."
    for i in $(seq 1 30); do
        if pgrep -x rkaiq_3A_server >/dev/null 2>&1; then
            sleep 2
            info "rkaiq 已就绪"
            break
        fi
        [ "$i" -eq 30 ] && warn "rkaiq 超时未启动"
        sleep 1
    done

    cmd_set "1080p"
    echo ""
    info "初始化完成 — 摄像头就绪 (1920x1080 @ 30fps)"
}

# =============================================================================
# Main
# =============================================================================
CMD="${1:-status}"
shift 2>/dev/null || true

case "$CMD" in
    status|show|info)
        cmd_status ;;
    set|config|configure)
        cmd_set "${1:-1080p}" "${2:-fix}" ;;
    test|bench|benchmark)
        cmd_test "${1:-60}" ;;
    init|startup)
        cmd_init ;;
    banding|band|noise|nr|iq|fix)
        case "${1:-fix}" in
            fix|apply|on)
                echo "=============================================="
                echo " IMX219 IQ 调优 (降噪 + 抑制水平条纹)"
                echo "=============================================="
                patch_iq_for_noise
                restart_rkaiq
                echo ""
                info "调优完成！请重启编码应用。"
                ;;
            revert|undo|off)
                echo "=============================================="
                echo " 恢复原始 IQ 配置"
                echo "=============================================="
                restore_iq_original
                restart_rkaiq
                info "已恢复！请重启编码应用。"
                ;;
            status|check)
                echo "=============================================="
                echo " IMX219 IQ 调优状态"
                echo "=============================================="
                echo ""
                echo "  rkaiq 实际加载的文件:"
                _iq_loaded="$(journalctl -u imx219-config -u rkaiq -u rkaiq_3A --no-pager -n 300 2>/dev/null \
                    | grep -oP 'iq:\K\S+' | tail -1)"
                echo "    ${_iq_loaded:-(未知，用 journalctl | grep 'iq:' 确认)}"
                echo ""
                export IMX219_IQ_FILES="$(iq_file_list)"
                python3 -c "
import json, os
files = [p.strip() for p in os.environ.get('IMX219_IQ_FILES','').split('\n') if p.strip()]
for IQ in files:
    print('  [%s]' % IQ)
    if os.path.exists(IQ + '.bak'):
        print('    原始备份: ✓ ' + IQ + '.bak')
    else:
        print('    原始备份: ✗ 无')
    try:
        with open(IQ) as f:
            d = json.load(f)
        sc = d['sensor_calib']
        ac = sc['CISGainSet']['CISAgainRange']
        mc = d['main_scene'][0]['sub_scene'][0]['scene_isp21']
        la = mc['ae_calib']['LinearAeCtrl']
        af = mc['ae_calib']['CommCtrl']['AecAntiFlicker']
        rt = la.get('Route', {})
        print(f'    模拟增益上限: {ac[\"Max\"]} (调优后应为 $IMX219_AGAIN_MAX)')
        print(f'    最长曝光: {max(rt.get(\"TimeDot\", [0]))} s')
        print(f'    数字增益上限: {max(rt.get(\"IspDGainDot\", [1]))}')
        print(f'    AE 策略: {la[\"StrategyMode\"]}')
        print(f'    EV 补偿: {la[\"Evbias\"]}')
        print(f'    防闪烁: {\"开\" if af.get(\"enable\") else \"关\"} {af.get(\"frequency\",\"\")}')
        _a = os.environ.get('IMX219_AGAIN_MAX', '$IMX219_AGAIN_MAX').strip().lower()
        _limit = 12.0 if _a in ('max', 'auto', 'orig') else float(_a or 5)
        ok = (ac['Max'] <= _limit + 0.01
              and max(rt.get('TimeDot', [0])) >= 0.02
              and la['Evbias'] >= 0)
        print('    ✓ 调优已应用' if ok else '    ✗ 调优未应用 (增益/曝光/EV 与档位不符)')
    except Exception as e:
        print('    ✗ 无法读取:', e)
    print()
" 2>/dev/null || echo "  ✗ Python 读取失败"
                ;;
            *)
                echo "用法: $0 banding {fix|revert|status}" ;;
        esac ;;
    help|-h|--help)
        cat << 'EOF'
IMX219 Pipeline Configuration Tool (Rockchip BSP Kernel)
─────────────────────────────────────────────────────────
用法: imx219-config-tool.sh <command> [args]

命令:
  status              查看当前管线状态
  set    <mode>       设置分辨率 + 自动修复水平条纹
  set    <mode> nofix 设置分辨率但不修复条纹
  test   [count]      测试实际帧率（默认 60 帧）
  init                系统启动初始化（等待 rkaiq → 配置 1080p@30fps + 修复）
  banding fix         单独修复水平条纹
  banding revert      恢复原始 IQ 配置
  banding status      查看条纹修复状态

示例:
  ./imx219-config-tool.sh status
  ./imx219-config-tool.sh set 1080p          # 1080p@30 + 自动修复
  ./imx219-config-tool.sh set full nofix     # 全尺寸不修复条纹
  ./imx219-config-tool.sh test 60
  ./imx219-config-tool.sh init
  ./imx219-config-tool.sh banding fix        # 单独修复
  ./imx219-config-tool.sh banding revert     # 恢复原始

  ⚠ BSP 内核限制：VBLANK 只读，所有模式最大 30fps，不支持 60/90fps

  请求模式    → 传感器实际模式     帧率  说明
  ─────────────────────────────────────────────────
  1080p       → 1920x1080 (裁剪)   30fps  推荐，视频推流最佳
  medium      → 1640x1232 (2x2合并) 30fps  中等分辨率
  720p        → 1640x1232 (就近匹配) 30fps  驱动自动就近匹配
  full        → 3280x2464 (全尺寸)  21fps  全分辨率拍照
  480p        → 640x480   (裁剪)   30fps  低分辨率

  IQ 调优 (set/init 默认自动，降噪优先)：
    模拟增益上限 11x → 4~6x    （够亮又不触发行噪声条纹，按档位）
    最大曝光 10ms → 10~33ms    （按档位，曝光计入延迟，默认不拉满）
    数字增益 ≤ 2x，仅最暗一档   （数字增益是噪点主因）
    AE 策略 HIGHLIGHT → LOWLIGHT
    EV 补偿 -0.50 → 0         （欠曝会被数字增益放大成噪点）
    防闪烁开启 50Hz，锐化 -30%，降噪模块开启

  档位 (IMX219_PROFILE)：
    lowlatency  曝光 10ms + 增益 11x  延迟与原脚本一致，但亮度提升 3 倍(20ms当量→60ms当量)
    balanced    曝光 20ms + 增益 8x  默认，平均多 ~5ms 场景延迟
    quality     曝光 33ms + 增益 5x  最干净，拖影最重、延迟最高

  延迟构成 (30fps 端到端大致预算，供定位瓶颈)：
    曝光 E          平均计入 E/2，最坏 E（10→33ms 差 ~11ms）
    滚动快门读出     ~1 帧周期的一部分，与曝光串行
    ISP + rkaiq     ~几 ms（3A 统计要滞后 1~2 帧，只影响增益收敛速度）
    V4L2 缓冲队列   最容易踩坑：排队 3~4 个 buffer 且顺序取帧 = 多 2~3 帧(66~100ms)
    编码器          硬件 H264 无 B 帧 ≈ 1 帧；开 B 帧/长 GOP 会翻倍
    网络 + jitter   WebRTC 自适应抖动缓冲，通常是总延迟里最大的一项(几十~上百 ms)
    → 曝光只占其中一小项；要压延迟优先查 V4L2 buffer 数量、编码器 B 帧、jitter 缓冲

  可用环境变量覆盖: IMX219_PROFILE / IMX219_AGAIN_MAX / IMX219_MAX_EXPOSURE /
                    IMX219_MIN_FPS / IMX219_ISP_DGAIN_MAX / IMX219_EVBIAS /
                    IMX219_ANTIFLICKER / IMX219_FLICKER_HZ / IMX219_NR_BOOST
EOF
        ;;
esac
