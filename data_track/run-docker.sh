#!/bin/bash
# Run script for data_track container - reads configuration from config.txt

set -e

IMAGE_NAME="${IMAGE_NAME:-webrtc/data-track:latest}"
CONTAINER_NAME="webrtc_data_track"
NETWORK_MODE="host"

# Check argument
if [ $# -ne 1 ]; then
    echo "Usage: $0 config.txt"
    echo "Example: $0 /path/to/config.txt"
    exit 1
fi
CONFIG_FILE="$1"

# Check if configuration file exists
if [ ! -f "$CONFIG_FILE" ]; then
    echo "Error: Configuration file not found: $CONFIG_FILE"
    exit 1
fi

echo "Using configuration file: $CONFIG_FILE"

# Parse devices from config file (strip inline comments and whitespace)
parse_config() {
    local key="$1"
    local file="$2"
    grep "^${key}=" "$file" 2>/dev/null | tail -n 1 | cut -d'=' -f2- | cut -d'#' -f1 | xargs
}

USB_DEVICE=$(parse_config "usbDevice" "$CONFIG_FILE")
GSM_PORT=$(parse_config "gsmPort" "$CONFIG_FILE")
GPS_PORT=$(parse_config "gpsPort" "$CONFIG_FILE")

# Build device mappings
DEVICE_ARGS=""
echo "Checking devices from config file..."

if [ -n "$USB_DEVICE" ]; then
    if [[ "$USB_DEVICE" == ble || "$USB_DEVICE" == ble:* ]]; then
        echo "BLE motor controller: $USB_DEVICE (no tty device mapping needed)"
    elif [ -e "$USB_DEVICE" ]; then
        DEVICE_ARGS="$DEVICE_ARGS --device=$USB_DEVICE"
        echo "Found motor controller: $USB_DEVICE"
    else
        echo "Warning: Motor controller not found: $USB_DEVICE"
    fi
fi

if [ -n "$GSM_PORT" ]; then
    if [ -e "$GSM_PORT" ]; then
        DEVICE_ARGS="$DEVICE_ARGS --device=$GSM_PORT"
        echo "Found GSM module: $GSM_PORT"
    else
        echo "Warning: GSM module not found: $GSM_PORT"
    fi
fi

if [ -n "$GPS_PORT" ]; then
    if [ -e "$GPS_PORT" ]; then
        DEVICE_ARGS="$DEVICE_ARGS --device=$GPS_PORT"
        echo "Found GPS module: $GPS_PORT"
    else
        echo "Warning: GPS module not found: $GPS_PORT"
    fi
fi

# Get absolute path of config file
CONFIG_ABS_PATH=$(realpath "$CONFIG_FILE")
CONFIG_DIR=$(dirname "$CONFIG_ABS_PATH")
CONFIG_FILENAME=$(basename "$CONFIG_ABS_PATH")

# BLE 串口通过宿主机 bluetoothd 的系统总线使用 BlueZ GATT
DBUS_ARGS=()
if [[ "$USB_DEVICE" == ble || "$USB_DEVICE" == ble:* ]]; then
    if [ -S /run/dbus/system_bus_socket ]; then
        DBUS_ARGS=(-v /run/dbus:/run/dbus -e DBUS_SYSTEM_BUS_ADDRESS=unix:path=/run/dbus/system_bus_socket)
        echo "Mounted host D-Bus socket for BlueZ GATT"
    else
        echo "Warning: /run/dbus/system_bus_socket not found, BLE serial cannot reach bluetoothd"
    fi

    # BLE 低延迟：Android 端连接后请求 CONNECTION_PRIORITY_HIGH(7.5~11.25ms)，
    # Linux 内核默认 30~50ms，会让每个 ATT 写多等一个 connection event（平均 +15~25ms）。
    # 该参数只影响之后新建的 LE 连接；无 debugfs 权限时仅警告，不阻断启动。
    for hci in /sys/kernel/debug/bluetooth/hci[0-9]*; do
        [ -d "$hci" ] || continue
        if echo 6 > "$hci/conn_min_interval" 2>/dev/null &&
           echo 9 > "$hci/conn_max_interval" 2>/dev/null; then
            echo "BLE conn interval set to 7.5-11.25ms on $(basename "$hci")"
        else
            echo "Warning: cannot set BLE conn interval on $(basename "$hci") (needs root + debugfs)"
        fi
    done
fi

# Stop existing container（容器本就不存在时 rm -f 会返回非零，set -e 下不能让它中断启动）
docker rm -f $CONTAINER_NAME >/dev/null 2>&1 || true

# Run container
docker run -d \
  --name $CONTAINER_NAME \
  --restart unless-stopped \
  $DEVICE_ARGS \
  "${DBUS_ARGS[@]}" \
  -v "$CONFIG_DIR:/app/config" \
  --network $NETWORK_MODE \
  $IMAGE_NAME \
  "/app/config/$CONFIG_FILENAME"

# Show running containers
echo ""
echo "Container $CONTAINER_NAME started"
echo "View logs: docker logs -f $CONTAINER_NAME"
# 非交互环境（如 sync.sh --run 经 ssh 远程调用）不跟随日志，否则 ssh 会一直挂住
if [ -t 1 ]; then
    docker logs -f $CONTAINER_NAME
fi