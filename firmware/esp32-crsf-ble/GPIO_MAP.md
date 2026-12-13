# ESP32-S3-DevKitC-1 GPIO ↔ CRSF 通道映射

对应固件：`esp32-crsf-ble`。通道号按 CRSF 惯例从 **CH1** 起算。
排针编号依据 [ESP32-S3-DevKitC-1 v1.1 User Guide](https://docs.espressif.com/projects/esp-dev-kits/en/latest/esp32s3/esp32-s3-devkitc-1/user_guide_v1.1.html)。

## 彩色图例

| 字符 | 含义                                         |
| :---: | -------------------------------------------- |
| 🟥 红 | **电源** — 3V3 / 5V0                  |
| ⬛ 黑 | **地** — GND                          |
| 🟦 蓝 | **CRSF CH1~CH8** — LEDC 硬件 PWM 输出 |
| 🟩 绿 | **CRSF CH9~CH16** — MCPWM 硬件 PWM 输出 |

其余引脚不标色，用文字注明（UART / USB / JTAG / PSRAM / STRAP / BOOT / LED / 空闲）。

## 一、引脚排列图（J1 左排 / J3 右排）

按实物方向画：**左列 = J1（22 针，上→下），右列 = J3（22 针，上→下）**，
中间是模块，和开发板拿在手里正对时的方向一致。

```
                    ESP32-S3-DevKitC-1  引脚排列
            ┌───────────────────────────────────┐
            │         ESP32-S3-WROOM-1          │
            │                                   │
            │            [RGB LED]              │
            │  [BOOT]                 [RESET]   │
            └──┬─────────────────────────────┬──┘
               │                             │
     J1 左排    │                             │     J3 右排
    （上→下）    │                             │    （上→下）

   NN  SIGNAL      USE          | USE          SIGNAL      NN
   01  3V3         🟥PWR        | ⬛GND        GND         01
   02  3V3         🟥PWR        | UART         U0TXD(43)   02
   03  RST         -            | UART         U0RXD(44)   03
   04  GPIO4       🟦CH1        | -            GPIO1       04
   05  GPIO5       🟦CH2        | -            GPIO2       05
   06  GPIO6       🟦CH3        | JTAG         GPIO42      06
   07  GPIO7       🟦CH4        | JTAG         GPIO41      07
   08  GPIO15      🟦CH5        | JTAG         GPIO40      08
   09  GPIO16      🟦CH6        | JTAG         GPIO39      09
   10  GPIO17      🟦CH7        | LEDv1.1      GPIO38      10
   11  GPIO18      🟦CH8        | PSRAM        GPIO37      11
   12  GPIO8       🟩CH9        | PSRAM        GPIO36      12
   13  GPIO3       STRAP        | PSRAM        GPIO35      13
   14  GPIO46      STRAP        | BOOT         GPIO0       14
   15  GPIO9       🟩CH10       | STRAP        GPIO45      15
   16  GPIO10      🟩CH11       | LED          GPIO48      16
   17  GPIO11      🟩CH12       | -            GPIO47      17
   18  GPIO12      🟩CH13       | 🟩CH16       GPIO21      18
   19  GPIO13      🟩CH14       | USB          GPIO20      19
   20  GPIO14      🟩CH15       | USB          GPIO19      20
   21  5V0         🟥PWR        | ⬛GND        GND         21
   22  GND         ⬛GND        | ⬛GND        GND         22
```

未标色的缩写：

| 缩写        | 含义                                                  |
| ----------- | ----------------------------------------------------- |
| `UART`    | U0TXD/U0RXD，接板载 USB-to-UART 桥，烧录+日志，别占   |
| `USB`     | USB-JTAG 的 USB_D±，别占                             |
| `JTAG`    | JTAG 调试口（MTMS/MTDI/MTDO/MTCK）                    |
| `PSRAM`   | N8R8 / WROOM-2 变体上被八线 PSRAM 占用                |
| `STRAP`   | strapping 脚，上电电平影响启动模式                    |
| `BOOT`    | GPIO0，BOOT 按键 + strapping                          |
| `LED`     | **本板状态灯 WS2812**（GPIO48 / J3-16）         |
| `LEDv1.1` | GPIO38 —— v1.1 板的板载灯接这里，**本板空着** |
| `-`       | 空闲，可用（RST 也归在这里，它是输入脚）              |

## 二、默认输出映射

下表是 `main/Kconfig.projbuild` 的默认值（= 当前 `sdkconfig` 的值）。
均可经 `idf.py menuconfig → XRTC CRSF BLE` 修改，设为 `-1` 可单独禁用某一路。

### 🟦 CH1~CH8：PWM 模式

LEDC 硬件 PWM，默认 50Hz，脉宽 1000~2000us，中立 1500us，13bit 分辨率。

| CRSF 通道 |  模式  |  GPIO  | 排针 | Kconfig 配置项        | 说明                          |
| :-------: | :----: | :----: | :---: | --------------------- | :---------------------------- |
|    CH1    | 🟦 PWM | GPIO4 | J1-4 | `XRTC_PWM_CH1_GPIO` | 舵机 / 电调油门               |
|    CH2    | 🟦 PWM | GPIO5 | J1-5 | `XRTC_PWM_CH2_GPIO` |                               |
|    CH3    | 🟦 PWM | GPIO6 | J1-6 | `XRTC_PWM_CH3_GPIO` |                               |
|    CH4    | 🟦 PWM | GPIO7 | J1-7 | `XRTC_PWM_CH4_GPIO` |                               |
|    CH5    | 🟦 PWM | GPIO15 | J1-8 | `XRTC_PWM_CH5_GPIO` | 带 U0RTS 复用，未用串口时可用 |
|    CH6    | 🟦 PWM | GPIO16 | J1-9 | `XRTC_PWM_CH6_GPIO` | 带 U0CTS 复用                 |
|    CH7    | 🟦 PWM | GPIO17 | J1-10 | `XRTC_PWM_CH7_GPIO` | 带 U1TXD 复用                 |
|    CH8    | 🟦 PWM | GPIO18 | J1-11 | `XRTC_PWM_CH8_GPIO` | 带 U1RXD 复用                 |

### 🟩 CH9~CH16：MCPWM PWM 模式

ESP32-S3 的 LEDC 只有 8 个通道（已给 CH1~CH8），所以 CH9~CH16 用 MCPWM 的 8 个 generator 输出，
与 LEDC 同为 50Hz、脉宽 1000~2000us（中立 1500us），按 `pwm_out_channel_to_us()` 线性映射。
配置项沿用历史名 `XRTC_GPIO_OUT1..8_GPIO`，不再有电平/阈值/开关状态。

| CRSF 通道 |     模式     |  GPIO  | 排针 | Kconfig 配置项          | 说明         |
| :-------: | :----------: | :----: | :---: | ----------------------- | :----------- |
|    CH9    | 🟩 PWM | GPIO8 | J1-12 | `XRTC_GPIO_OUT1_GPIO` |              |
|   CH10   | 🟩 PWM | GPIO9 | J1-15 | `XRTC_GPIO_OUT2_GPIO` | 复用 FSPIHD  |
|   CH11   | 🟩 PWM | GPIO10 | J1-16 | `XRTC_GPIO_OUT3_GPIO` | 复用 FSPICS0 |
|   CH12   | 🟩 PWM | GPIO11 | J1-17 | `XRTC_GPIO_OUT4_GPIO` | 复用 FSPID   |
|   CH13   | 🟩 PWM | GPIO12 | J1-18 | `XRTC_GPIO_OUT5_GPIO` | 复用 FSPICLK |
|   CH14   | 🟩 PWM | GPIO13 | J1-19 | `XRTC_GPIO_OUT6_GPIO` | 复用 FSPIQ   |
|   CH15   | 🟩 PWM | GPIO14 | J1-20 | `XRTC_GPIO_OUT7_GPIO` | 复用 FSPIWP  |
|   CH16   | 🟩 PWM | GPIO21 | J3-18 | `XRTC_GPIO_OUT8_GPIO` |              |

> CH10~CH15 都带 FSPI 复用名，但本固件未启用外部 SPI flash，用作普通 GPIO 无冲突。

### 状态指示灯（非 CRSF 通道）

| 用途   |        模式        |  GPIO  | 排针 | Kconfig 配置项           | 说明                                 |
| :----- | :----------------: | :----: | :---: | ------------------------ | :----------------------------------- |
| 状态灯 | WS2812（RMT 单线） | GPIO48 | J3-16 | `XRTC_STATUS_LED_GPIO` | 收到有效 CRSF 帧闪绿一次，限频 200ms |

### UART CRSF 周期输出（非 CRSF 通道）

UART1 TX 以固定 **50Hz（20ms 一帧）** 输出完整 26 字节 CRSF 帧，**复用 `pwm_out_monitor_task` 同一个看门狗**，没有独立的 UART 定时任务：

- 有效帧到达时只更新 UART 的 `last_frame`，**不会额外立即写 UART**，所以不会倍发。
- 每个看门狗周期原样输出 `last_frame`。
- **看门狗超时 / BLE 断连**：`pwm_out_failsafe()` 立即把 UART 的 `last_frame` 居中——16 通道全部为 `XRTC_PWM_NEUTRAL_US` 对应原始值（默认 `992` → `1500us`），并在整个失败保护期间**每周期持续输出该居中帧**，绝不残留失控前的最后一帧。UART 镜像的 16 通道都是连续量、不区分 0/1 开关状态，与 App 全 1500 的正常帧一致；板载 16 路 PWM 由 `pwm_out_failsafe()` 统一回中立。居中帧启动时构建一次并缓存。
- 启动时 `last_frame` 初值就是居中帧；收到有效帧后覆盖，超时后再次回到居中帧。

BLE 分片不影响 UART 帧结构：MTU=23 拆成 `20 + 6` 两个 BLE 写包时，UART 侧仍是一整帧 26 字节。

| 用途       | 模式             |  GPIO  | 排针 | Kconfig 配置项             | 说明                                      |
| :--------- | :--------------- | :----: | :--: | -------------------------- | ----------------------------------------- |
| CRSF TX    | UART1，420000 8N1 | GPIO43 | J3-02 | `XRTC_UART_CRSF_TX_GPIO` | 板载标注 U0TXD，固定 50Hz 输出 CRSF 帧   |
| CRSF RX    | UART1，预留      | GPIO44 | J3-03 | `XRTC_UART_CRSF_RX_GPIO` | 板载标注 U0RXD，当前只配置、不解析输入   |

默认开启（`XRTC_UART_CRSF_MIRROR=y`），频率由 `XRTC_WATCHDOG_CHECK_MS=20`（50Hz）决定，TX 反相默认关闭。
`idf.py menuconfig → XRTC CRSF BLE → CRSF UART mirror (local output)` 可改引脚、波特率和反相；改看门狗周期会同时改 UART 频率。

> **console 冲突**：当前 console 走 ESP32-S3 原生 USB，所以 GPIO43/44 可独立用于 UART 输出。
> 若改成 `CONFIG_ESP_CONSOLE_UART_DEFAULT=y` 从 micro-USB 看日志，就要关闭输出或换脚，否则日志和 CRSF 二进制帧会混在同一对引脚上。

## 三、状态灯 GPIO：本板用 48

**当前配置 `XRTC_STATUS_LED_GPIO = 48`（J3-16）。**

官方 v1.1 文档写的是 GPIO38，但本板实测板载 WS2812 接在 **GPIO48**：

> RGB LED — Addressable RGB LED, driven by **GPIO38**.
> The main difference lies in the GPIO assignment for the RGB LED:
> the initial version uses **GPIO48**, whereas **v1.1 uses GPIO38**.

| 板子版本                                        |  WS2812 数据脚  | 排针 |
| :---------------------------------------------- | :--------------: | :---: |
| ESP32-S3-DevKitC-1 **v1.0**（初版，本板） | **GPIO48** | J3-16 |
| ESP32-S3-DevKitC-1 **v1.1**               |      GPIO38      | J3-10 |

两个脚在排针上都有引出，接错不会报错，只是灯不亮。
换板时若灯不亮，把配置改成另一个值试一下即可。

## 四、板上已占用 / 不建议用作输出的 GPIO

| GPIO                           | 占用情况                                        | 能否用作输出                              |
| :----------------------------- | :---------------------------------------------- | :---------------------------------------- |
| GPIO26~32                      | 模块内部 flash/PSRAM 的 SPI 总线，未引到排针    | ❌ 不可用                                 |
| GPIO35 / 36 / 37               | N8R8、WROOM-2 等 Octal PSRAM/flash 变体上被占用 | ❌ 不可用（N8 等无八线 PSRAM 的变体可用） |
| GPIO19 / 20                    | USB-JTAG 的 USB_D- / USB_D+                     | ⚠️ 避开                                 |
| GPIO43 / 44                    | U0TXD / U0RXD，接板载 USB-to-UART 桥；本固件默认给 UART1 做 CRSF 输出 | ⚠️ 与 UART console 二选一（会干扰日志/下载） |
| GPIO38（v1.1）/ GPIO48（v1.0） | 板载 WS2812 RGB LED                             | ⚠️ 避开（除非就是拿来点灯）             |
| GPIO0                          | BOOT 按键 + strapping                           | ⚠️ 上电时会影响启动模式                 |
| GPIO3 / 45 / 46                | strapping 脚                                    | ⚠️ 用作输出需注意上电电平               |
| GPIO39~42                      | JTAG（MTMS/MTDI/MTDO/MTCK）                     | ⚠️ 需 JTAG 调试时避开                   |

当前默认配置（4/5/6/7/15/16/17/18 + 8/9/10/11/12/13/14/21）**全部落在安全区域**，
与上述占用脚无冲突。另有 UART CRSF 输出占用 **GPIO43/44**：当前 console 走原生 USB 时没有冲突，
若把 console 切到 USB-to-UART 桥，两者会共用同一对引脚，需二选一。

## 五、失败保护行为

超过 `XRTC_CRSF_FRAME_TIMEOUT_MS`（默认 1000ms）没收到有效帧时：

- 🟦/🟩 CH1~CH16（16 路 PWM）全部回到中立脉宽 `XRTC_PWM_NEUTRAL_US`（默认 1500us）

期间日志会打印 `pwm_out: FAILSAFE(...)`。

## 六、编译 / 烧录 / 配对

### 6.1 编译

环境：**ESP-IDF v5.4.1**，目标芯片 `esp32s3`。

```bash
cd firmware/esp32-crsf-ble

# 新开终端必须先引入 IDF 环境
. ~/esp/esp-idf/export.sh            # macOS / Linux
# Windows：%IDF_PATH%\export.bat

idf.py set-target esp32s3            # 仅第一次或换过芯片时执行
idf.py build
```

产物 `build/xrtc-crsf-ble.bin`。改配置用 `idf.py menuconfig`（`XRTC CRSF BLE` 菜单）。

### 6.2 烧录

板子有两个 USB 口，都能供电和烧录：

| USB 口                            | 说明                                         | 串口设备名                                                              |
| --------------------------------- | -------------------------------------------- | ----------------------------------------------------------------------- |
| `USB Port`（ESP32-S3 原生）     | **当前配置走这个**，console 也在它上面 | macOS `/dev/cu.usbmodem*`，Linux `/dev/ttyACM*`，Windows `COMx`   |
| `USB-to-UART Port`（micro-USB） | 经板载 USB-to-UART 桥                        | macOS `/dev/cu.usbserial-*`，Linux `/dev/ttyUSB*`，Windows `COMx` |

```bash
ls /dev/cu.*                                   # 查端口

idf.py -p /dev/cu.usbmodem1301 flash           # 只烧录
idf.py -p /dev/cu.usbmodem1301 flash monitor   # 烧录 + 开日志（最常用）
```

退出 monitor：`Ctrl + ]`

常见坑：

- **端口被占** → `[Errno 35] Could not exclusively lock port`：关掉其它串口监视器，`pkill -f idf_monitor.py`
- **想改用 micro-USB 口烧录/看日志**：把 `sdkconfig.defaults` 里的 `CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG=y` 换成 `CONFIG_ESP_CONSOLE_UART_DEFAULT=y`，重新 `idf.py build`；同时把 `CONFIG_XRTC_UART_CRSF_MIRROR=n`，或把 CRSF 输出 TX/RX 改到别的空闲脚，避免和 console 抢 GPIO43/44
- **不自动进下载模式**：按住 **BOOT** 再点一下 **RESET**，然后烧录

正常启动日志：

```
I (194) pwm_out: PWM: 50Hz, 1000~2000us, neutral=1500us, duty res=13bit, timer=0
I (204) status_led: status LED (WS2812) ready on GPIO48 (pulse=50ms, min interval=200ms)
I (214) xrtc_main: CRSF UART ready: UART1 TX=GPIO43 RX=GPIO44 420000 baud 8N1 50Hz
I (254) ble_uart: advertising as "XRTC-CRSF" (100ms)
I (764) xrtc_main: init done
```

串口还有个命令行，`help` 看全部，常用：`status` / `ch`（16 通道值）/ `pins`（含 UART 输出引脚）/ `cfg`（含 UART 输出配置）/ `testcrsf`（注入一帧，随后 UART 会按 50Hz 连续发该帧，直到失败保护）/ `led`。

### 6.3 与手机配对

板子上电后**自动 BLE 广播**，板子侧不需要任何配对操作。

| 项         | 值                                                 |
| ---------- | -------------------------------------------------- |
| 广播设备名 | `XRTC-CRSF`（`CONFIG_XRTC_BLE_DEVICE_NAME`）   |
| 广播间隔   | 100ms（`CONFIG_XRTC_BLE_ADV_INTERVAL_MS`）       |
| 服务       | NUS `6E400001-B5A3-F393-E0A9-E50E24DCCA9E`       |
| MTU        | 请求 256 → 每包 253 字节，26 字节 CRSF 帧一包发完 |

手机端：

1. 打开蓝牙
2. 主界面 → 串口下拉列表，App 自动扫描并列出 `[BLE] XRTC-CRSF [MAC]`
3. 选中即自动连接：建 GATT → 请求 MTU 256 → 订阅 notify

**授权码（可选）**：设置里配了 BLE 授权码后，只有**设备名包含该授权码**的 NUS 设备才会被列出，避免连到别人的板子。没配时按 NUS UUID 或名称含 `xrtc` / `crsf` 宽松匹配。

连上后的日志：

| 侧   | 日志                                                                                      |
| ---- | ----------------------------------------------------------------------------------------- |
| 固件 | `connected, handle=1` → `mtu=256` → `subscribe: notify=1`                         |
| App  | `[CONN] NUS ready, mtu=256, chunk=253`                                                  |
| App  | `[TX] ... CH1=1500 ...`（手机→板子）、`[RX] ... STS fs=0 PWM 1500 ...`（板子→手机） |

**最直观的判据**：板载灯（GPIO48 / J3-16）每收到有效 CRSF 帧闪一次绿，限频 200ms——不看日志也能判断链路通不通。

扫不到时先确认串口日志里有 `advertising as "XRTC-CRSF"`；没有说明板子没上电，或广播卡住了（见 `ble_uart.c` 的广播看门狗）。手机端断连后会自动退避重连：1s → 2s → 4s → 8s → **15s 封顶，一直重试到连上**。
