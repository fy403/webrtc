# AI Agent 接入说明（OpenAI 兼容协议）

在遥控车控制台右侧新增常驻 AI 入口。单击图标打开/收起半透明对话框；图标颜色表示 **AI 服务连通性**（红=断开/未配置/失败，黄=探活或生成中，绿=连接或请求成功）。

**状态同步**：首页加载时做一次探活、配置保存（`webrtc_config_updated` / `webrtc_configs` 变更）时再做一次，图标随即变色；打开对话框或请求成功也会刷新。全程事件驱动，**没有任何定时轮询**。配置页的「测试连接」只读取表单值、不写配置，成功后仍需点「保存并应用」，首页图标才会同步；探活路径留空时不发请求，配置完整即显示已连接。

对话走**原生 OpenAI Responses API**（`@openai/openai@7.65.0` 客户端），严格实现标准 function call loop：`responses.create(model, tools, input)` → 若输出含 `function_call` 则执行工具并把 `function_call_output` 追加到 input → 重复直到无工具调用 → 取 `output_text`。`stream:true` 时消费 SDK 的响应事件做逐字输出，不手写 SSE 解析。会话历史用 localStorage 持久化 Responses input 条目。

**为何不用 `@openai/agents` 的 `Runner`/`tool()`**：实测 0.22.0 的 `tool().execute` 返回值在 Chat Completions 与 Responses 两种模式下都会被 `JSON.stringify`，图像内容块会退化成字符串 `[tool output omitted]`，无法形成标准多模态 `function_call_output`。因此改用原生 Responses 客户端构造 loop，工具结果以内容块直接回灌。

**媒体回灌**：截图返回 `input_image`（data URL），音频返回 `input_file`（`filename` + `file_data` data URL），**全部内联**，不调用 Files API。浏览器直传 `/files` 在 `file://` 或跨域场景会被 CORS / 代理缺失阻断（且静默失败），内联 `file_data` 是 Responses API 官方支持的替代方式，单文件与总量上限 50MB。模型在**同一轮**里直接看到/读到媒体内容，没有补充消息或自动追问。

**打开方式**：`ai_agent.mjs` 以 classic script 引入（内部只用动态 `import()` 懒加载客户端），所以直接双击下载到本地的 `index.html`（`file://`）也能挂载运行时；客户端从 CDN 加载需要联网，且目标服务必须允许跨域。若改用本地 vendor 目录离线加载（`agent.libBaseUrl` 相对路径），浏览器在 `file://` 下会禁止本地 ESM 模块，需通过 http(s) 静态服务器打开（如 `python3 -m http.server 8000`）。

**协议要求**：必须使用支持 Responses API 的服务（OpenAI 官方，或兼容 Responses 的实现）。仅支持 Chat Completions 的服务不再可用。

## 文件清单

| 文件                                             | 作用                                                                                                                       |
| ------------------------------------------------ | -------------------------------------------------------------------------------------------------------------------------- |
| `ai_agent.css`                                 | 右侧 Dock、玻璃拟态透明对话框、消息/工具卡片/附件样式                                                                      |
| `ai_media.js`                                  | `window.AIMedia`：媒体源、16bit PCM WAV 音频采集、截图、底层视频片段扩展、ObjectURL 生命周期                              |
| `ai_tools.js`                                  | `window.AITools`：工具注册表 + 6 个内置函数工具 + 媒体结果处理 + STT 接口                                                |
| `ai_session.js`                                | `window.AIAgentSession` / `window.AIChatHistory` / `window.AIUsageStore` / `window.AIConversationStore`：SDK `Session`、UI 聊天记录、用量与多会话存储 |
| `ai_agent.mjs`                                 | `window.AIAgent`：原生 Responses 客户端、标准 function call loop、流式输出、会话与用量、探活状态机                      |
| `ai_ui.js`                                     | `window.AIUI`：图标、对话框、流式渲染、工具卡片、二次确认                                                                |
| `config.js` / `config.html` / `config.css` | 配置项、默认系统提示词、配置页表单与探活                                                                                   |
| `data_rtc.js`                                  | 仅追加 `window.RCDataChannel` 桥接层，既有控制逻辑零改动                                                                 |
| `cmd_rtc.js`                                   | 仅追加 `window.CMDChannel` 桥接层，复用 `cmdSendCommand` / `cmdRunCommand` / `cmdInterrupt`，既有 Shell 逻辑零改动 |
| `index.html`                                   | 仅追加 CSS link、5 个 script、挂载点、可见性开关                                                                           |

`video_rtc.js`、`rc_protocol_v2.js`、`style.css` 保持不变。

## 配置

打开主页 ⚙️ → **AI Agent 配置**：

- **连接与凭证**：启用开关、Base URL、模型、API Key（密码框）、同源代理地址、连接测试。
- **行为与生成**：系统提示词（默认基于本项目 README 的三条链路与 RCProtocolV2 编写，可自定义/恢复默认；**不含工具清单**，工具定义由 SDK 注入）、temperature、maxTurns、maxTokens、上下文窗口上限、流式开关、探活路径。
- **工具与媒体**：6 个工具独立开关（WAV 音频 / 服务端转写 / 视频截图 / 方向控制命令 / 视频参数与视角切换 / Shell 命令）、最大录制秒数、截图最长边、JPEG 质量、前后/左右通道索引（`1~16`，默认 `1`/`2` 对应 ch1/ch2）、最大控制持续时间（0.5~10s，默认 `1s`）。控制命令复用现有键盘控制逻辑，按方向与时长执行，超过上限的时长会被截断；视频参数与 `switchCamera` 视角切换直接执行；**只有 Shell 命令强制二次确认**，且仅仅当原厂发生故障时才需要上机器排查。音频固定 16bit PCM WAV、截图固定作为视觉输入回传模型，均不提供开关。
- **安全与运行时**：允许内网地址、Agent 库 CDN 基址；UI 显示控制区的「AI Agent 图标」开关。

配置存于 `ConfigManager` 的 `localStorage.webrtc_configs`。对话历史存于独立 key：
`webrtc_ai_session_items`（SDK 历史）、`webrtc_ai_session_id`、`webrtc_ai_chat_history`（界面重绘）。

## 历史会话

标题栏从左到右：历史会话列表图标、**分享图标**、「＋ 新建会话」、配置、关闭；**没有清空历史入口**。

- 点击历史图标展开会话列表：每条显示标题（取首条用户消息，截断 24 字）、消息数与最后更新时间，当前会话高亮；点击任意条目即可切换回去，聊天记录、SDK 会话条目与该会话的上下文用量一并恢复。
- 「＋ 新建会话」先把当前会话归档，再开启全新的空会话并把用量归零；旧会话仍保留在列表中，不会丢失。用量详情浮层里的「新建会话（释放上下文）」是同一操作。
- **分享**：标题栏的分享图标把**当前会话的全部对话记录**（默认全选，无需逐条勾选）格式化为 Markdown 文本并复制到剪贴板；包含会话标题、导出时间、每条消息的 role/时间/正文，以及工具调用的名称、参数与结果摘要。优先用 `navigator.clipboard`，被浏览器拒绝时回退 `execCommand('copy')`；空会话给出提示，不复制空文本。
- 存储：`webrtc_ai_conversations`（索引）+ `webrtc_ai_current_conversation`（当前 id）+ `webrtc_ai_conv_<id>`（items / sessionId / chat / usage 快照）。原有单会话 key 继续作为「当前工作区」，`init()` 会把旧版遗留的单会话历史自动纳入第一条会话。最多保留 20 条，超出时淘汰最旧快照。
- 历史列表顶部有「全选」复选框（默认全选）和「分享」按钮；每条会话行左侧也有复选框可单独取消勾选。点击「分享」把所有勾选会话的完整对话记录（标题、时间、用户/助手/系统消息、工具调用摘要）格式化为 Markdown 并复制到剪贴板；Clipboard API 被拒（如 `file://`）时自动用 `textarea + execCommand('copy')` 兜底，并在对话区提示复制条数或失败原因。新增会话默认勾选，删除后自动移出选择集。
- 多条 function call（含同名工具多次调用）的卡片按 Responses 的 `call_id` 一一对应，不会互相覆盖：运行时在 `aiagent:tool-call` / `aiagent:tool-output` / `aiagent:attachment` 事件中带上 `callId`，UI 用它作卡片 key，历史记录也存 `callId`。这样同一工具调用两次时，两次的卡片都能各自从「执行中」变为「完成」，附件也归属到对应卡片。
- 每条会话右侧有红色 `×` 按钮，点击即**永久删除**该会话的快照与索引条目（不可撤销，无二次确认）。删除当前会话时自动切换到最近的一条并恢复其历史与用量；若删的是最后一条，则新建空会话作为工作区。为避免误触，删除按钮与左侧的切换区域是独立按钮。
- 接口：`AIAgent.listConversations()`、`AIAgent.switchConversation(id)`、`AIAgent.deleteConversation(id)`、`AIAgent.newSession()`；运行时通过 `aiagent:conversations-changed` / `aiagent:history-cleared` 事件通知界面。

## 上下文用量管理

默认只显示**用量圆环**，位于输入框底部操作行的最左侧，与「停止生成 / 发送」同一行；不再常驻显示 `百分比 · 已用 / 上限 上下文已使用` 文字，圆环右侧也不放「＋」新建会话按钮（新建会话在标题栏）。百分比与完整用量在点击圆环后展开的详情浮层中显示（例如 `34.0% · 326.7K / 960.0K`）。

- **数据来源**：每次运行结束后读 `@openai/agents` 的 `result.state.usage`。其中 `requestUsageEntries` 最后一轮的 `inputTokens` 最接近「当前上下文已用」，累计 `totalTokens` 用于会话消耗统计。流式与非流式路径都会更新。
- **估算回退**：兼容服务未上报 usage 时，按「系统提示词 + 会话可见文本 + 工具结果」的字符数 ÷ 3 粗估，并在详情里标注来源为「本地文本估算」。
- **上限可配**：配置页 → AI Agent → 行为与生成 →「上下文窗口上限 (tokens)」，默认 `960000`。修改后圆环立即按新上限重算，无需迁移历史数据。
- **状态色**：`<50%` 青色、`50%~80%` 橙色、`≥80%` 红色并带脉冲提示；超过 100% 时圆环封顶但百分比照实显示。
- **管理动作**：点击圆环展开详情浮层（上下文占用、本轮输入/输出、会话累计消耗、请求数、统计来源、上限设置入口），浮层内「新建会话（释放上下文）」可开启新会话。用量按会话独立保存，切换历史会话时随之恢复，新建会话归零。
- **持久化**：用量存于独立 key `webrtc_ai_usage`，刷新页面后仍显示上次占用。
- **扩展接口**：`AIAgent.getUsage()` 返回 `{used, limit, inputTokens, outputTokens, cumulative, requests, source, updatedAt}`，`AIAgent.resetUsage()` 归零；运行时通过 `aiagent:usage` 自定义事件扇出，UI 侧为 `AIUI.renderUsage(view)`。

## 六个内置工具

> **工具定义由 SDK 自动注入**：`@openai/agents` 把 `AITools.toSDKTools()` 的结果写入请求的 `tools` 字段（`name` / `description` / `parameters`），模型直接可见。实测 `messages[0].content` 与 `agent.systemPrompt` 逐字相同，SDK 不会往系统提示词里追加工具说明。因此默认提示词**不再罗列工具清单**，只保留工具使用准则与行为约束，避免冗余以及新增工具后清单过期。

> **工具调用不询问**：需要现场画面、声音、遥测或设备动作时直接调用工具，不要说“要不要我做”、不要等待确认；唯一例外是 `write_shell_command` 的强制二次确认。画面太贴近物体、看不全房间时，直接 `set_video_config` 传 `switchCamera:true` 切换视角并可抓一帧截图确认；**目标人物在画面之外时，先切到下一个摄像头视角再看一帧，仍看不到就直接 `write_control_command` 尝试左右运动**（左前/右前/左后/右后这类带左右分量的短时斜向移动，工具不支持纯左/右）并抓截图确认，全程不要停下来问；操作者给出移动方向时直接调用 `write_control_command`。

| 工具                      | 参数                                                                                                      | 返回                                                                                                                                                                                   |
| ------------------------- | --------------------------------------------------------------------------------------------------------- | -------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `get_audio_clip`        | `durationSeconds`                                                                                       | 只录音：采集 16bit PCM WAV，返回 `audioId`、采样率、时长、帧数、字节数，文件在界面预览下载；`audioId` 供 `transcribe_audio` 引用                                                     |
| `transcribe_audio`      | `audioId`                                                                                               | 只转写、不录音：按 `audioId` 取已录 WAV 调 `POST {Base URL}/v1/tools/asr`，文字回传模型；无语种参数，服务自动识别                                                                    |
| `get_video_screenshot`  | `maxEdge`（可选）                                                                                       | 抓取一帧 JPEG，界面显示缩略图；开启配置后由运行时在**本轮**自动追加一次带 `input_image` 的视觉追问，模型在同一次对话里直接描述画面（兼容服务不支持多模态时降级纯文本） |
| `write_control_command` | `direction`, `durationSeconds`                  | 仅 6 个方位（前进/后退/左前/右前/左后/右后，不含纯左/右）+ 持续时间（0.5s~配置页「最大控制持续时间」，默认 1s，超出的时长截断并返回 `clipped`）；复用 `ChannelKeyBinder` 与 DATA LINK 20Hz 控制循环，松键回中；不暴露 PWM 参数 |
| `set_video_config`      | `fps`, `bitrate`, `resolution`, `switchCamera` | 下发 `video_config` 调整对端视频参数（未提供的项保持当前值，`-1` 亦表示保持）；`switchCamera=true` 复用全局 C 键的 `camera_switch` 请求对端循环切换摄像头；可组合，不驱动车辆 |
| `write_shell_command`   | `command`, `interruptFirst`                                                                           | 仅仅当原厂发生故障时，才需要使用命令行上机器排查；向 CMD LINK 写入一条 Shell 命令（复用 `cmdSendCommand` 的 `TextEncoder(command + '\n')`），可用 `interruptFirst` 先发 Ctrl+C。返回字节数，命令输出在 xterm 终端显示，不回传模型 |

控制帧格式与 `display_tools/mcp/README.md` 对齐：`0xAA 0x55` + type(0x01/0x02) + uint32 BE 序号 + 16 × float32 BE PWM（1000~2000，中位 1500）。

**可配置通道映射（写进默认提示词与工具描述）**：通道索引从 1 开始（`1~16` 对应 `ch1~ch16`），前后通道默认 `1`（ch1），左右通道默认 `2`（ch2），可在配置页修改，其余通道不参与本次动作；工具读取这两个通道的现有键位与曲线，把 6 个方位转换成对应按键（不提供纯左转/右转），**不需要也不允许去车端 Shell 查配置确认**。默认提示词与工具描述都明确：操作者要求移动时直接用 `write_control_command` 传方向与时长，`write_shell_command` 仅仅当原厂发生故障时，才需要使用命令行上机器排查。

> **音频格式**：`get_audio_clip` 统一为 16bit PCM WAV（AudioWorklet 优先、ScriptProcessor 降级，单声道），既是界面可播放的附件，也符合 DeepSeek `/v1/tools/asr` 的输入要求。视频片段工具已移除（截图工具冗余替代），底层 `AIMedia.captureVideoClip` 与 `registerEncoder` 仍保留供自定义扩展。
>
> **控制链路复用**：`data_rtc.js` 的 `startControlLoop()` 以 20Hz 持续下发 `ChannelKeyBinder` 的通道值。AI 控制命令不再直接写 PWM，而是按配置通道合成 `keydown`/`keyup`，复用键盘绑定、速度曲线和同一条 DATA LINK 控制循环；松键后由 binder 按原有衰减逻辑回中。手动按键或摇杆仍可按既有优先级覆盖 AI 动作。
>
> **媒体内容可见**：媒体工具的结果作为 `function_call_output.output` 内容块在同一轮回灌给模型——截图为 `input_image`，音频为内联 `file_data` 的 `input_file`。不需要额外一轮对话，也不清掉任何中间说明。音频为 WAV，模型能否解析取决于所用服务；若不支持，可改用 `transcribe_audio` 取转写文本。

## 扩展

### 新增工具（无需改动对话核心）

```js
window.AITools.register({
  name: 'get_device_status',
  description: '读取车端 CPU / 内存 / GPS 遥测',
  group: 'custom',
  // 原始 JSON Schema（推荐，兼容更多服务端）；也可写 (z) => z.object({...})
  parameters: {
    type: 'object',
    properties: { format: { type: 'string', enum: ['json', 'text'] } },
    additionalProperties: false
  },
  requiresConfirmation: false,
  timeoutMs: 10000,
  execute: async (args, ctx) => ({
    ok: true,
    model: { ok: true, cpu: 35, /* 仅给模型的元数据 */ },
    attachment: null
  })
});
```

- `execute` 返回 `{ ok, model, attachment }`：`model` 作为元数据序列化回传模型；`attachment` 既派发给界面（`aiagent:attachment` 事件，收进工具 chip 的折叠详情），也由 `attachmentToParts()` 转成 `input_image` / `input_file` 内容块**内联回灌给模型**。**不要把二进制/base64 塞进 `model` 字段**——`model.note` 的措辞必须与附件实际可见性一致，否则模型会照着过时的「不回传二进制」文案回答「听不到 / 看不到」。
- 高副作用工具可用 `requiresConfirmation` + `confirmAlways` + `confirmTitle` / `confirmText` / `confirmDescription` 强制逐条确认（不受全局开关影响）；`preValidate(args)` 返回错误字符串时会在确认前直接拒绝，避免为非法参数弹确认框。
- **工具永不 panic**：`executeDirect()` 对整个执行链（前置校验、确认、媒体采集、媒体内联、结果序列化）全程 try/catch；运行时在调用点还有一层兜底。任何异常都会转成 `{ok:false, error}` 的 `input_text` 内容块作为 `function_call_output` 回灌给模型，由模型决定如何答复，绝不会中断 agent loop。`toSDKTools()` 兼容路径同样全程捕获。
- 注册后工具会自动出现在 `AITools.toSDKTools()` 生成的数组里；在配置页按 `agent.tools.<name>` 开关（旧配置的缺省值为启用）。
- `AITools.unregister(name)` / `AITools.list()` 用于下线或枚举。

### 替换媒体结果处理

```js
const off = window.AITools.registerMediaHandler({
  match: (raw) => raw && raw.kind === 'audio',
  toModel: (raw) => ({ summary: '音频已采集', bytes: raw.model.bytes }),
  toAttachment: (raw) => raw.attachment
});
// off() 取消注册
```

### 替换媒体源 / 视频编码器

```js
window.AIMedia.registerMediaSource('custom', {
  getVideoElement: () => document.querySelector('#myVideo'),
  getStream: () => document.querySelector('#myVideo').srcObject,
  getAudioTracks() { return this.getStream().getAudioTracks(); },
  getVideoTracks() { return this.getStream().getVideoTracks(); },
  isVideoReady() { const v = this.getVideoElement(); return v && v.readyState >= 2; }
});
window.AIMedia.useMediaSource('custom');

window.AIMedia.registerEncoder('mp4-hardware', {
  pickMimeType: () => 'video/mp4;codecs=avc1.42E01E'
});
```

### 语音识别（服务端 ASR）

`transcribe_audio` 工具调用 `POST {Base URL}/v1/tools/asr`（DeepSeek 兼容接口），**本身不录音**：

- 只接受 `audioId`（来自 `get_audio_clip` 的返回值），从会话内 `audioStore` 取出已录制的 **16bit PCM WAV**，以 `multipart/form-data` 的 `file` 字段上传；使用配置页的 `baseURL` 与 `apiKey`（`Authorization: Bearer`）。`baseURL` 已含 `/v1` 时不会重复拼接。`audioStore` 仅存在于当前页面内存，刷新后 `audioId` 失效，需重新录制。
- **无语种参数**，由服务自动识别；响应取 `text`，并回传 `request_id` / `duration_ms` 给模型。
- 限制：文件 ≤ 8 MiB、时长 ≤ 120 秒；错误码 400/408/413/429/503/504 会转成可读原因返回模型。
- 返回给模型的是**转写文本**，音频附件仅留在界面核对（标记 `attachmentToModel:false`，不重复回灌）。
- **空文本是正常结果**：服务返回 `text:""` 表示未检测到可识别语音（静音/底噪/电机声），工具返回 `ok:true` + `hasSpeech:false` 并在 note 里说明，绝不当作请求失败。模型据此直接说明「未检测到可识别人声」，不得反复换时长重试。
- **职责单一**：`get_audio_clip` 只录音并返回 `audioId`；`transcribe_audio` 不录音，只按 `audioId` 转写。想知道「说了什么」→ 先 `get_audio_clip`、再把它返回的 `audioId` 传给 `transcribe_audio`；只判断声源性质（电机声/风噪）→ 只用 `get_audio_clip`。默认提示词与两个工具描述都写明了这点。

旧的本地 Whisper WASM 方案（`ai_stt.js`、`registerSTT` / `listSTT` / `getSTT`、配置页 STT 区块）已全部移除，旧配置里的 `agent.stt` 会自动清理。

### 切换服务提供方 / 库基址

- `agent.proxyUrl` 填写同源代理（如 `/api/ai`）后优先使用，请求变成 `/api/ai/chat/completions`。
- `agent.libBaseUrl` 默认为 `https://esm.sh`。运行时固定版本见 `ai_agent.mjs` 顶部 `PACKAGES`：`@openai/agents@0.22.0`、`openai@7.65.0`、`zod@4`。
- CDN 不可用时：先尝试 `?bundle&target=es2022`，失败自动退回标准 ESM；仍失败则图标置红并提示，不影响遥控主流程。
- **本地 vendor**：把 `libBaseUrl` 设为相对目录（如 `./vendor/esm`），并放置 `agents.mjs`、`openai.mjs`、`zod.mjs` 三个 ESM bundle；或直接修改 `PACKAGES` 里的 `spec`。
- 运行时用 `OpenAIProvider({ openAIClient, useResponses:false })` 强制 Chat Completions；若 SDK 拒绝注入 client，会依次回退到 provider 自建 client 与全局 `setDefaultOpenAIClient` / `setOpenAIAPI('chat_completions')`。

## 安全说明

- **XSS**：助手消息支持 Markdown 富文本渲染（标题 / 有序与无序列表 / 引用 / 代码块 / 粗体斜体删除线 / 行内代码 / 链接），但渲染器全程使用 DOM API + `textContent`，不使用 `innerHTML`，链接仅放行 `http(s)`；用户消息、工具参数与结果一律 `textContent`。静态骨架是纯字面量模板，附件 URL 仅允许 `blob:` 与 `data:image/`。
- **SSRF**：`baseURL` 仅允许 http(s)，默认拒绝 `9.* / 10.* / 11.* / 21.* / 30.* / 127.* / 192.168.* / 172.16-31.* / 169.254.* / localhost` 等私网地址；访问局域网自建模型服务需在配置页显式勾选「允许内网地址」。同源相对代理路径按当前页面 origin 解析并放行。
- **密钥**：按需求存于浏览器 `localStorage`，使用密码框输入、不写日志、`ConfigManager.exportConfigJson()` 复制配置时会剔除 `agent.apiKey`。公网部署仍建议改用同源代理 + 服务端环境变量保存密钥（此时浏览器可不填 API Key）。
- **物理安全**：`write_control_command` 与 `set_video_config` **不需要二次确认**，由模型直接下发——控制命令是短时方向动作且有 20Hz 控制循环约束，对端视频参数不驱动车辆。方向只映射为对应通道的键盘按下/松开，仍由 `ChannelKeyBinder` 统一钳制 1000~2000、松键回中 1500；仅 6 个方位，单次时长下限 0.5s、上限由配置页「最大控制持续时间」钳制（可设 0.5~10s，默认 1s），工具 schema 的 `maximum` 与执行时截断都取该值。旧配置项 `agent.security.requireControlConfirm` 已废弃并自动清理。
- **Shell 命令（RCE 边界）**：`write_shell_command` 复用控制台既有的远程 Shell 能力，不新增服务端执行面，但由模型触发必须更严格——`confirmAlways` 强制逐条确认（不受全局开关影响），确认框原样展示命令；拒绝空命令、>1024 字符、含 `\r`/`\n`/NUL 的命令（防一次写入多条绕过确认）；日志只记录工具名与结果码，不打印命令内容；可在配置页整项关闭。提示词与工具描述均明确其**仅仅当原厂发生故障时，才需要使用命令行上机器排查**，禁止用它探测通道映射、读取控制配置或驾驶车辆——此前模型曾因提示词写「典型映射 CH1 油门、CH2 转向」而在「前进」时改用 Shell 查配置，现已改为可配置映射并加入旧配置迁移。
- **资源**：录制时长钳制（默认 30s）、截图最长边与质量可配、采集结束释放 AudioContext / tracks / ObjectURL；页面卸载时统一 revoke 所有 ObjectURL。

## 验收清单

1. 静态服务器打开 `index.html`（`python3 -m http.server 8000`），控制台无 JS 报错，右侧出现红色 AI 图标（未配置）。
2. ⚙️ 配置页填写 Base URL / Key / Model → 测试连接返回绿色状态 → 保存并应用 → 主页刷新后图标变绿。
3. 单击图标打开透明对话框；可拖动、关闭；窄屏为底部抽屉。
4. 发送一句普通问题，回复逐字流式显示；点「停止生成」可中断。
5. 发送「抓一张截图」→ 助手消息内先出现「⚙ 工具名」的紧凑 chip（一次可并列多个 function call），随后是助手文字回复；截图缩略图**不铺在对话流里**，而是收进对应 chip 的折叠详情，点击该 chip 才展开。「录 3 秒音频」同理，播放器与下载链接也在各自 chip 内。工具参数、结果摘要与附件都放在该工具的详情里，默认收起。模型仍在**同一轮**基于 `input_image` / `input_file` 直接描述画面或声音。
6. 发送「前进 1 秒」→ 直接执行、不弹确认框；工具参数只有 `direction` / `durationSeconds`，结果包含按键与通道值；对应通道条按键盘曲线变化，松键后回中。
7. 刷新页面后历史对话仍在；历史会话列表可切换回旧会话，「＋ 新建会话」归档当前并开启新会话，每条右侧的红色 `×` 可删除对应会话（删当前会自动切换），界面无「清空历史」入口。
8. 点击标题栏分享图标，剪贴板得到当前会话全部对话的 Markdown 文本（含工具调用详情）；空会话提示无内容可分享。
8. 在 `console` 执行 `AITools.list()`、`AIMedia.getSourceStatus()`、`RCDataChannel.getState()`、`AIAgent.getRuntimeInfo()`，确认注册表、媒体源与桥接层可用。
9. 关闭 `agent.enabled` 或取消 UI 显示控制里的「AI Agent 图标」后，图标消失且原有视频/遥控/终端功能不受影响。
10. 未连接 VIDEO LINK 时调用媒体工具，应返回可读的降级提示而不是抛异常。
11. 捕获一次请求体，确认 `tools` 含 6 个工具且 `input[0].content === ConfigManager.getAgentConfig().systemPrompt`（或等价的用户指令）；调用 `write_shell_command` 应弹出含命令原文的确认框，取消不写入 CMD LINK，含换行的命令被拒绝。
12. 默认提示词与 `write_control_command` / `write_shell_command` 描述都写明可配置映射（默认 ch1 前后、ch2 左右）、方向/时长接口，且 Shell 仅仅当原厂发生故障时才需要上机器排查；发送「前进」时模型应直接调用 `write_control_command`，不会调用 Shell 查配置；目标人物在画面之外时应先切摄像头、再用带左右分量的斜向移动寻找，不停下来询问。
12. 工具列表不含 `get_video_clip`；`write_control_command` 参数只有 `direction`（6 方位，不含纯左/右）与 `durationSeconds`（0.5s~配置上限，默认 1s），不含 `action`/`channels`/`channelArray`/`holdMs`。`get_audio_clip` 返回 `container:'wav'`、`sampleRate`、`frames` 与 `audioId`，界面附件为 WAV。`transcribe_audio` 只接受 `audioId`（不录音），Mock `{baseURL}/v1/tools/asr` 返回 `{text}` 后把文字回传模型且不重复回灌附件；传无效 `audioId` 返回可读错误。
