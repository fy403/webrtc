# BLE CRSF 控制链路协议

本文是该链路的**唯一规范来源**：角色、广播、GATT 服务、CRSF 帧格式、CRC、位打包、通道值语义、状态回传、时序与参数默认值全部内联，实现方不需要阅读任何其它文档或源码。

本文只描述**空中接口与载荷语义**，不绑定任何具体实现。链路由两端组成：提供服务的**设备端 / BLE Peripheral / GATT Server**，以及发起控制的**控制端 / BLE Central / GATT Client**（Android、iOS、PC、Web Bluetooth 等任何 BLE 主机均可）。文中数值为协议默认参数，实现方调整后以第 10 节参数表的变化项为准。第 10.1 节额外记录本固件的可选本地 UART 周期输出实现，它不属于空中接口规范。

## 1. 链路总览

链路基于 BLE GATT，用 Nordic UART Service（NUS）风格的两个特征承载双向数据流：上行是二进制控制帧，下行是 ASCII 状态文本。

```mermaid
flowchart LR
    subgraph CLIENT["控制端 / BLE Central / GATT Client"]
        APP["控制应用"]
    end
    subgraph SERVER["设备端 / BLE Peripheral / GATT Server"]
        RX["RX 特征 6E400002<br/>Write Without Response"]
        PARSE["CRSF 字节流解析器<br/>同步 / 长度 / 类型 / 载荷 / CRC8"]
        SINK["16 通道值消费者"]
        TX["TX 特征 6E400003<br/>Notify"]
        WD["帧超时监督"]
        UART["本地 UART TX 输出<br/>固定 50Hz（可选实现）"]
    end
    APP -->|"26 字节 CRSF 帧"| RX
    RX --> PARSE
    PARSE -->|"CRC 正确的 0x16 帧"| SINK
    PARSE -->|"完整有效帧（可选）"| UART
    PARSE -->|"刷新帧时间戳"| WD
    WD -.->|"超时切入安全状态"| SINK
    PARSE -->|"按状态行周期生成一行"| TX
    TX -.->|"STS 文本行"| APP
```

| 项 | 说明 |
| --- | --- |
| 传输 | BLE 4.x / 5.x GATT，单连接（同时最多 1 个 Central） |
| 认证 | 无配对、无绑定、无加密、无应用层鉴权；连上即可写控制帧 |
| 方向 | RX 只写、TX 只通知；**没有**命令 / 配置通道，也**没有**写入 ACK |
| 载荷 | 上行二进制 CRSF 帧，下行 ASCII 文本行，二者不复用同一格式 |
| 字节流 | 按字节流解析，不按 BLE 写包边界解帧；帧可跨包、可一包多帧 |
| 本地 UART 输出（可选实现） | 设备端以固定频率向本地 UART TX 写完整 CRSF 帧：有有效帧时发最近一帧，无帧/失败保护时发居中安全帧；不是空中接口的一部分 |
| 层次 | 本文只规定传输与载荷；设备端如何把通道值作用到被控对象不在本规范范围内 |

## 2. 广播与发现

| 项 | 值 |
| --- | --- |
| 广播模式 | 可连接非定向 + 通用发现 |
| Flags | `0x06`（LE General Discoverable + BR/EDR Not Supported） |
| 广播数据 | 完整的 128-bit 服务 UUID 列表（AD type `0x07`），只含 NUS 服务 UUID |
| 扫描响应 | 完整设备名（AD type `0x09`），避免广播包超 31 字节 |
| 设备名 | `XRTC-CRSF` |
| 广播间隔 | 100ms |
| 设备地址类型 | 不作规定，控制端不应依赖固定地址 |
| 基础服务 | GAP `0x1800`（设备名 `0x2A00`）、GATT `0x1801` |

发现规则：**优先按广播中的 NUS 服务 UUID 过滤**，设备名只作辅助。控制端可以额外要求设备名包含某个自选字符串以避免误连，但那只是本地过滤策略——链路本身不校验名称，也不存在授权码或身份凭证。

连接断开后设备端应立即自动恢复广播，并自行保证广播处于激活状态；设备端不做绑定记忆、不主动重连。

## 3. GATT 服务定义

NUS 的 128-bit UUID 基址为 `XXXXXXXX-B5A3-F393-E0A9-E50E24DCCA9E`：

| 角色 | UUID | 属性 | 方向 / 载荷 |
| --- | --- | --- | --- |
| Service | `6E400001-B5A3-F393-E0A9-E50E24DCCA9E` | Primary | — |
| RX | `6E400002-B5A3-F393-E0A9-E50E24DCCA9E` | Write, Write Without Response | 控制端 → 设备端，CRSF 字节流 |
| TX | `6E400003-B5A3-F393-E0A9-E50E24DCCA9E` | Notify | 设备端 → 控制端，ASCII 状态行 |
| CCCD | `00002902-0000-1000-8000-00805f9b34fb` | Read / Write | TX 特征的标准客户端配置描述符 |

补充说明：

- RX 没有 Read / Notify，TX 没有 Read / Write / Indicate。
- **属性句柄不是协议常量**，客户端必须通过 UUID 做服务发现，不得硬编码 handle。
- 使能通知：向 TX 的 CCCD 写 `01 00`；订阅生效前设备端不发送 notify。
- 写入方式：控制端应使用 **Write Without Response（Write Command）**，且不得依赖写完成回调驱动下一包（该写入类型通常无回调）。RX 虽同时声明 Write 属性，但 Write Request 不保证被接受。

## 4. 建链与数据交换流程

```mermaid
sequenceDiagram
    autonumber
    participant C as 控制端 Central
    participant D as 设备端 Peripheral
    D->>C: 广播 NUS UUID + 扫描响应名称 XRTC-CRSF，周期 100ms
    C->>D: 建立 GATT 连接
    D-->>C: 连接成功
    C->>D: MTU Request 256
    D-->>C: 协商 MTU 256，单包有效载荷 253 字节
    C->>D: 发现服务 6E400001 及 RX / TX 特征
    C->>D: 写 TX 的 CCCD 为 01 00
    D-->>C: 订阅生效
    loop 建议每不超过 200ms 一帧
        C->>D: Write Without Response 写 RX，26 字节 CRSF 帧
        D->>D: CRC8 校验，解包 16 通道，交付通道值
    end
    D-->>C: Notify TX，ASCII 状态行，每 1000ms
    Note over C,D: 断连后设备端恢复广播，控制端自行退避重连
```

关键约束：

1. **MTU 交换必须由 Central 发起**，请求 256。设备端只声明 preferred MTU=256，自己不发起交换；不请求就维持默认 23。
2. 发现服务后按 UUID 取 RX / TX，向 TX 的 CCCD 写 `01 00`；只有订阅生效后才有下行状态行。
3. 有效帧是链路健康状况的唯一判据：可通过状态行的 `f`（累计有效帧数）和 `fs`（安全状态）观测，不需要任何带外信号。
4. 断连后设备端立即恢复广播；控制端自行退避重连，参考策略 1s → 2s → 4s → 8s → 15s 封顶并持续重试。

### MTU 与分片

- **CRSF 帧长恒为 26 字节**，字段布局与 CRC 覆盖范围都不随 MTU 变化。`MTU - 3` 不是帧大小，只是一次 ATT Write 能携带的数据上限：ATT PDU 有 1 字节 opcode + 2 字节 attribute handle 的头部，故有效载荷 = `MTU - 3`。
- MTU=256 时单包 253 字节，一帧一包发完；MTU=23 时单包 20 字节，同一帧拆成 20 + 6 两个写包。分片只是把**同一串 26 字节**切成几段承载，接收端按字节流拼回原帧再解析，帧结构本身不变；MTU ≥ 29 即可保证一帧一包。
- 分片规则：**同一帧的所有分片必须按序、连续写完，再写下一帧**，中间不能插入其它帧或无关字节。设备端只是把收到的字节追加进流缓冲，交错会破坏帧同步。
- 反过来，帧可以跨写包边界，一个写包里也可以放多帧，设备端都能解析。
- 接收字节流缓冲默认 4096 字节；溢出时新到的字节被直接丢弃，会造成帧 CRC 失败。应控制写入速率、避免并发写。
- 状态行是单条 notify（长度约 100 字节），MTU 太小可能被 ATT 层截断，因此 MTU 请求不要省略。

## 5. 控制通道（RX）：CRSF 通道帧

本协议的上行帧只有一种：**CRSF `RC_CHANNELS_PACKED`（type `0x16`）**，与 TBS / ExpressLRS 的通道帧格式一致。

### 5.1 帧结构（共 26 字节）

| 偏移 | 长度 | 值 | 说明 |
| :--: | :--: | --- | --- |
| 0 | 1 | `0xC8` | 同步字 |
| 1 | 1 | `0x18` (24) | 长度字段：**type(1) + payload(22) + crc(1)**，不含同步字和自身 |
| 2 | 1 | `0x16` | 帧类型 `RC_CHANNELS_PACKED` |
| 3~24 | 22 | — | 16 个通道 × 11 bit，LSB-first 紧密排列，共 176 bit |
| 25 | 1 | — | CRC8，覆盖偏移 2~24（共 23 字节） |

`len = 24` 是长度字段的值，整帧是 **26 字节**，不要混淆。

### 5.2 CRC8

多项式 `0xD5`，初值 `0`，逐字节 MSB-first 移位，无最终异或、无输入反射；计算范围仅 `frame[2..24]`（type + 22 字节 payload），**不含** `0xC8`、`len` 和 CRC 自身。

```python
def crc8(data: bytes) -> int:
    crc = 0
    for b in data:
        crc ^= b
        for _ in range(8):
            crc = ((crc << 1) ^ 0xD5) & 0xFF if crc & 0x80 else (crc << 1) & 0xFF
    return crc
```

### 5.3 16 通道 11-bit 打包

第 `i` 个通道（0-based，即 CH`i+1`）占 payload 的 bit `[i*11, i*11+10]`，低位在前、跨字节连续、无对齐填充。解包时按同样的 LSB-first 位序取出，得到 `0..2047` 的原始通道值。

```python
def pack_channels(channels):          # len(channels) == 16, 每个值 0..2047
    bits = sum((v & 0x7FF) << (11 * i) for i, v in enumerate(channels))
    return bits.to_bytes(22, 'little')

def unpack_channels(payload):         # 22 字节
    n = int.from_bytes(payload, 'little')
    return [(n >> (11 * i)) & 0x7FF for i in range(16)]
```

### 5.4 示例帧（16 通道全 992 = 中立）

```text
c8 18 16 e0 03 1f f8 c0 07 3e f0 81 0f 7c e0 03 1f f8 c0 07 3e f0 81 0f 7c ad
```

末字节 `0xAD` 即 `crc8(frame[2:25])`。该帧可直接用于连通性自检：单发一帧后观察状态行的 `f` 是否递增、`fs` 是否变为 `0`。

### 5.5 解析状态机与容错

```mermaid
stateDiagram-v2
    [*] --> SYNC
    SYNC --> SYNC: 非 C8，丢弃该字节
    SYNC --> LEN: 收到 C8
    LEN --> SYNC: 长度非法且该字节不是 C8
    LEN --> LEN: 长度非法且该字节是 C8，重新起帧
    LEN --> PAYLOAD: 长度 3 到 62，记录长度
    PAYLOAD --> PAYLOAD: 继续收集 type 与 payload 与 crc
    PAYLOAD --> VERIFY: 收满长度字节
    VERIFY --> APPLY: CRC 正确，type 为 16，长度为 24
    VERIFY --> SYNC: CRC 错误或类型或长度不符，整帧丢弃
    APPLY --> SYNC: 交付 16 个通道值，帧计数加一
```

- 长度字段只接受 `3..62`；长度非法时丢弃该字节，若该字节恰好是 `0xC8` 则当作新的同步字重新起帧。
- CRC 错误的帧整帧丢弃，不影响已交付的通道值；下一个 `0xC8` 自动重新同步。
- CRC 正确但 type / 长度不匹配的帧被忽略，不交付通道值、也不改变安全状态。
- 只有**完整且 CRC 正确**的 `0x16` 帧才被接受，并使累计有效帧数递增。

## 6. 通道值语义（载荷解释）

16 个通道值都是 `0..2047` 的无符号整数，按以下约定解释。这是**数据语义**，不规定设备端如何把值作用到具体被控对象。

| 分组 | 语义 | 默认约定 |
| --- | --- | --- |
| CH1~CH8 | 连续量，按脉宽（us）解释 | `172 ↔ 1000us`、`1811 ↔ 2000us`，中间线性插值（整数除法）；`992 ↔ 1500us` 为中立 |
| CH9~CH16 | 连续量 | 与 CH1~CH8 同样的线性映射，由 MCPWM 输出 1000~2000us 脉宽 |

控制端与设备端的互逆换算：

```text
raw     = 172 + round((pwm_us - 1000) / 1000 * 1639)     pwm_us ∈ [1000, 2000]
pwm_us  = 1000 + (raw - 172) * 1000 / 1639                raw    ∈ [172, 1811]
```

注意点：

- `992` 是中立脉宽 1500us 对应的**原始值**，不是微秒数。
- 16 通道统一为连续量，不再有开关量/阈值语义；「16 通道全填 992」即 16 路全部居中（1500us）。
- 通道序号按 CRSF 惯例从 **CH1** 起算，即 payload 中第一个 11-bit 字段。

## 7. 状态通道（TX）：ASCII 状态行

设备端周期性通过 TX 特征 notify 一行 ASCII 文本（仅当已连接且 CCCD 已订阅）：

```text
STS fs=<0|1> f=<累计有效帧数> PWM <CH1..CH16 脉宽us ×16>\n
```

示例（刚收到一帧全 992 的通道帧后）：

```text
STS fs=0 f=42 PWM 1500 1500 1500 1500 1500 1500 1500 1500 1500 1500 1500 1500 1500 1500 1500 1500\n
```

| 字段 | 含义 |
| --- | --- |
| `fs` | `1` = 设备端处于安全状态（所有通道按约定安全值解释），`0` = 正常跟踪 |
| `f` | 累计有效帧数（uint32，自设备端启动计数，不做溢出处理） |
| `PWM` | 8 个数字：CH1~CH8 最后一次有效帧换算出的脉宽（us） |
| `PWM` | 16 个数字：CH1~CH16 最后一次有效帧换算出的脉宽（us）；状态行不再有 `GPIO` 段 |

`PWM` / `GPIO` 是历史遗留的分组名，只表示两组数值的分界，不规定设备端的输出实现方式。

约定与陷阱：

- 单行、以 `\n`（LF）结尾，一条 notify 正好一行；内容只有 ASCII 数字、字母、空格。
- 两组数值取自「最后一次收到的帧」，**进入安全状态时不会清零**。判断真实状态必须结合 `fs`：例如断链后仍可能看到 `fs=1` 但后 8 个数字仍是 `992`。
- 默认间隔 1000ms，参数设为 `0` 可关闭状态回传。
- 这是**只读遥测，不是写入确认**：设备端不解析除 CRSF 帧以外的任何上行数据，控制端也不应向 TX 写入数据。

## 8. 时序、保活与安全状态

```mermaid
stateDiagram-v2
    [*] --> SAFE: 初始化
    SAFE --> TRACKING: 收到一帧有效 CRSF 帧
    TRACKING --> TRACKING: 有效帧刷新通道值，帧计数加一
    TRACKING --> SAFE: 1000ms 内无有效帧，或本地强制
```

`SAFE` 状态下所有通道按约定安全值解释（前 8 路中立 1500us、后 8 路关）；`TRACKING` 状态下按最近一帧解释。

**协议唯一的硬性时序约束是帧超时 1000ms**：相邻两帧有效帧的间隔小于 1000ms 即可。文中反复出现的 200ms 是推荐的保活重发间隔（约 5 倍余量），既不是协议强制值，也不是每个写包 / 分片的时间要求。

| 约束 | 值 / 建议 |
| --- | --- |
| 帧超时（硬性） | 1000ms 内没有**有效**帧 → 进入安全状态 |
| 保活间隔（建议） | 静止时每 ≤200ms 重发一帧，等价于至少 5Hz |
| 典型速率（可选） | 20~50Hz 周期发送，或事件驱动（通道变化立即发 + 200ms 保活重发） |
| 写入间隔（建议） | ≥10ms，并采用「最新帧覆盖旧帧」，避免接收缓冲溢出 |
| 恢复 | 超时后只要收到一帧有效 CRSF 帧即自动退出安全状态，无需特殊命令 |

推荐发送策略：通道变化时立即下发，静止时每 ≤200ms 重发一次；也可固定 20ms 周期（50Hz）发送或纯事件驱动。控制端按自己的控制源决定速率，只要保证相邻有效帧间隔小于 1000ms。分片之间不要求固定间隔，只有「同一帧连续发完」的顺序要求。

注意两个同为 1000ms 的参数含义不同：下行状态行默认周期 1000ms 是遥测频率，上行帧超时 1000ms 是进入安全状态的阈值，二者互不相关。

## 9. 最小实现参考

客户端主循环：

```mermaid
flowchart TD
    A["扫描：过滤 NUS 服务 UUID / 名称 XRTC-CRSF"] --> B["建立 GATT 连接"]
    B --> C["请求 MTU 256"]
    C --> D["按 UUID 发现 RX 与 TX 特征"]
    D --> E["写 TX 的 CCCD 为 01 00"]
    E --> F{"通道变化 或 保活 200ms 到期（建议）"}
    F -->|"否"| F
    F -->|"是"| G["构造 26 字节 CRSF 帧"]
    G --> H["按 max(20, MTU-3) 分片，连续写 RX"]
    H --> I["可选：读取 TX 通知的状态行"]
    I --> F
    F -.->|"断连"| J["退避重连：1 2 4 8 15 秒封顶"]
    J --> B
```

帧构造与发送（以下为完整实现，可直接复制运行，不依赖任何其它代码）：

```python
NUS_SERVICE = "6E400001-B5A3-F393-E0A9-E50E24DCCA9E"
NUS_RX      = "6E400002-B5A3-F393-E0A9-E50E24DCCA9E"
NUS_TX      = "6E400003-B5A3-F393-E0A9-E50E24DCCA9E"
CCCD        = "00002902-0000-1000-8000-00805f9b34fb"

def crc8(data: bytes) -> int:
    crc = 0
    for b in data:
        crc ^= b
        for _ in range(8):
            crc = ((crc << 1) ^ 0xD5) & 0xFF if crc & 0x80 else (crc << 1) & 0xFF
    return crc

def build_frame(channels) -> bytes:        # 16 个 0..2047 的原始通道值
    bits = sum((v & 0x7FF) << (11 * i) for i, v in enumerate(channels))
    payload = bits.to_bytes(22, "little")  # 16 × 11bit，LSB-first
    body = b"\x16" + payload               # type + payload，共 23 字节
    return b"\xc8\x18" + body + bytes([crc8(body)])   # 共 26 字节

# connect → request_mtu(256) → discover → write CCCD 01 00
# mtu = 协商结果；chunk = max(20, mtu - 3)
# 每 ≤200ms：frame = build_frame(channels)
#             for off in range(0, 26, chunk):
#                 write_without_response(NUS_RX, frame[off:off + chunk])
```

自检帧（16 通道全中立，等于 `build_frame([992] * 16)`）：

```text
c8 18 16 e0 03 1f f8 c0 07 3e f0 81 0f 7c e0 03 1f f8 c0 07 3e f0 81 0f 7c ad
```

验证顺序：确认能扫到广播名 `XRTC-CRSF` → 建立连接并确认 MTU 协商结果与通知订阅生效 → 单发一帧自检帧，确认状态行 `f` 递增 → 按 ≤200ms 连续发帧，确认 `fs=0` 且 `f` 持续递增。全程只使用链路自身的可观测信号。

## 10. 协议参数与默认值

下表是本规范的全部参数清单，无需查阅任何其它文件。实现方可调整，但调整后控制端与设备端必须保持一致。

| 参数 | 默认值 | 说明 |
| --- | --- | --- |
| 广播设备名 | `XRTC-CRSF` | 扫描响应中的完整名称 |
| 广播间隔 | 100ms | 可连接非定向广播 |
| preferred / 请求 MTU | 256 | MTU 交换仍由 Central 发起 |
| 状态行周期 | 1000ms | `0` = 关闭下行状态回传 |
| 接收字节流缓冲 | 4096 字节 | 溢出时丢弃新到字节 |
| 通道值映射端点 | 172 / 1811 ↔ 1000 / 2000us | 前 8 路线性换算 |
| 中立原始值 | 992（1500us） | 前 8 路默认中立 |
| 帧超时 | 1000ms | 无有效帧则进入安全状态 |
| 最大连接数 | 1 | 同时只允许一个 Central |
| 状态行编码 | ASCII，LF 结尾 | 单条 notify 一行 |

### 10.1 设备端本地 UART 周期输出（可选实现，非空中接口）

本固件在本地 UART TX 上以固定频率输出 CRSF 帧，默认 **50Hz（20ms 一帧）**，由**同一个失败保护看门狗任务** `pwm_out_monitor_task` 驱动，不再单独开 UART 定时任务。它不是 BLE 空中协议的一部分，不改变 GATT、状态行或 `f` / `fs`。

UART 侧只维护一个 `last_frame`，每周期原样输出它：

- 完整有效的 `0x16` 帧到达时，只把 26 字节写入 `last_frame`，不额外立即写 UART，因此不会因 BLE 帧率变化而重复发送。
- **看门狗超时 / BLE 断连**：先调用 `pwm_out_failsafe()`（立即刷新一次 UART），随后把 `last_frame` 覆盖为居中安全帧，**16 通道全部**使用 `XRTC_PWM_NEUTRAL_US` 对应的原始值（默认 `992` → `1500us`），并在整个失败保护期间每周期持续输出该帧，不会残留失控前的最后一帧。UART 镜像输出是 TX only、16 通道按连续量居中的帧，不使用 0/1 开关状态帧，与控制端「16 通道全 1500」的正常帧一致，因此有无有效帧时下游 CH9~CH16 都不会跳位置；板载 16 路 PWM 由 `pwm_out_failsafe()` 统一回中立脉宽，与该帧内容解耦。该帧在启动时由 `crsf_build_channels_frame()` 构建一次并缓存，正常打包并计算 CRC8；超时时只复制缓存，不重复计算。
- 启动后还没收到第一帧时，`last_frame` 初值就是该居中安全帧。之后收到有效帧会重新覆盖，超时又回到居中帧。

UART 帧边界与 BLE 写包边界无关；BLE MTU=23 时一帧拆成 `20 + 6` 两个写包，UART 侧仍是一整帧 26 字节。输出是 **TX only**：默认保留 RX 引脚但不解析 UART 输入，也不把 UART 收到的数据回传到 BLE。

本固件的默认实现参数（均可通过 `idf.py menuconfig → XRTC CRSF BLE → CRSF UART mirror` 修改）：

| 参数 | 默认值 | 说明 |
| --- | --- | --- |
| 输出开关 | 开启 | `XRTC_UART_CRSF_MIRROR` |
| UART 外设 | UART1 | 经 GPIO 矩阵映射；当前 console 走原生 USB，UART0 可留给可选的 UART console |
| TX 引脚 | GPIO43（J3-02） | 板上标注 U0TXD，接 USB-to-UART 桥 |
| RX 引脚 | GPIO44（J3-03） | 板上标注 U0RXD，当前仅配置、不使用 |
| 波特率 / 格式 | 420000 / 8N1 | CRSF 常用串口参数 |
| 输出频率 | 50Hz | 复用 `XRTC_WATCHDOG_CHECK_MS=20ms` 看门狗周期，不随 BLE 帧率变化 |
| TX 反相 | 关闭 | 下游设备要求反相时打开 `XRTC_UART_CRSF_INVERT_TX` |

注意：默认 console 走 ESP32-S3 原生 USB（USB-Serial-JTAG）。若把 console 改到板载 USB-to-UART 桥（GPIO43/GPIO44），UART 输出会和 console 抢同一对引脚；此时应关闭输出或把 `XRTC_UART_CRSF_TX_GPIO` / `XRTC_UART_CRSF_RX_GPIO` 改到别的空闲脚。

## 11. 安全提示

链路没有配对、绑定、加密或应用层鉴权，任何能扫到设备的 Central 都可以连接并写入控制帧，从而改变被控对象的状态。请只在可信环境中使用：把设备端放在物理可控范围内、上层业务自行做设备身份确认（例如校验设备名或 MAC）、不要用于安全关键场景。设备名过滤只能避免误连，不是访问控制。控制端也不应把状态行当作可信的完整性校验——它只是遥测文本。
