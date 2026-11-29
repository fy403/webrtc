/**
 * ai_tools.js — AI Agent 函数工具注册表与四个内置工具
 *
 * 纯 Classic Script，挂到 window.AITools。是「有哪些工具」的唯一事实源：
 * SDK tool() 数组、配置页开关、对话框工具卡片都从这里派生。
 *
 * 扩展新工具无需改动对话核心：
 *   AITools.register({ name, description, parameters, execute, ... })
 * 详见 AI_AGENT.md
 */
(function (global) {
    'use strict';

    const LOG = '[AIAgent][Tools]';
    const NAME_RE = /^[a-zA-Z0-9_-]{1,64}$/;
    const descriptors = new Map();
    const mediaHandlers = [];
    const sttAdapters = new Map();
    // 统一的媒体回灌队列：截图 / 音频 / 视频执行后都把界面可见的内容入队，
    // 运行时在 send() 内自动追加一次多模态追问，让模型在同一轮基于媒体结果答复。
    let pendingMedia = [];

    function clamp(value, min, max, fallback) {
        if (global.AISecurity && global.AISecurity.clampNumber) {
            return global.AISecurity.clampNumber(value, min, max, fallback);
        }
        const n = Number(value);
        if (!Number.isFinite(n)) return fallback;
        return Math.min(max, Math.max(min, n));
    }

    function getConfig() {
        try {
            const cfg = (global.ConfigManager && global.ConfigManager.getAgentConfig)
                ? global.ConfigManager.getAgentConfig() : null;
            return cfg || { tools: {}, media: {}, security: {} };
        } catch (e) {
            return { tools: {}, media: {}, security: {} };
        }
    }

    function fail(reason) {
        return {
            ok: false,
            model: { ok: false, error: String(reason || '未知错误') },
            attachment: null
        };
    }

    // 工具失败时仍返回结构化的 function_call_output 内容块，让模型能如实回应而不是中断 loop
    function toolFailure(message) {
        const model = { ok: false, error: String(message || '未知错误') };
        return {
            ok: false,
            model: model,
            attachment: null,
            parts: [{ type: 'input_text', text: JSON.stringify(model) }]
        };
    }

    // ------------------------------------------------------------ 注册与查询
    function register(desc) {
        if (!desc || typeof desc !== 'object') throw new Error('工具描述符必须是对象');
        if (!NAME_RE.test(desc.name || '')) throw new Error('工具名不合法（仅允许字母数字下划线短横线，1~64 字符）');
        if (typeof desc.description !== 'string' || !desc.description.trim()) throw new Error('工具描述不能为空');
        if (!(typeof desc.parameters === 'function' || (desc.parameters && typeof desc.parameters === 'object'))) {
            throw new Error('工具 parameters 必须是 JSON Schema 对象或 (z) => zod schema 的函数');
        }
        if (typeof desc.execute !== 'function') throw new Error('工具 execute 必须是函数');
        descriptors.set(desc.name, {
            name: desc.name,
            description: desc.description,
            parameters: desc.parameters,
            execute: desc.execute,
            requiresConfirmation: !!desc.requiresConfirmation,
            // confirmAlways：高危工具（如 Shell）不受全局确认开关影响，始终逐条确认
            confirmAlways: !!desc.confirmAlways,
            confirmTitle: desc.confirmTitle,
            confirmText: desc.confirmText,
            confirmDescription: desc.confirmDescription,
            // 确认前的前置校验：返回错误字符串即直接失败，避免为非法参数弹确认框
            preValidate: desc.preValidate,
            timeoutMs: desc.timeoutMs || 60000,
            strict: desc.strict,
            group: desc.group || 'custom'
        });
        return true;
    }

    function unregister(name) {
        return descriptors.delete(name);
    }

    function list() {
        const cfg = getConfig();
        const enabled = cfg.tools || {};
        const out = [];
        descriptors.forEach(desc => {
            out.push({
                name: desc.name,
                description: desc.description,
                group: desc.group,
                requiresConfirmation: desc.requiresConfirmation,
                enabled: enabled[desc.name] !== false,
                parameters: desc.parameters
            });
        });
        return out;
    }

    // --------------------------------------------------- 媒体结果 / 附件处理
    function registerMediaHandler(handler) {
        if (!handler || typeof handler.match !== 'function' || typeof handler.toModel !== 'function') {
            throw new Error('registerMediaHandler 需要 { match, toModel, toAttachment }');
        }
        mediaHandlers.push(handler);
        return () => {
            const idx = mediaHandlers.indexOf(handler);
            if (idx >= 0) mediaHandlers.splice(idx, 1);
        };
    }

    function findMediaHandler(raw) {
        for (let i = mediaHandlers.length - 1; i >= 0; i--) {
            const h = mediaHandlers[i];
            try {
                if (h.match(raw)) return h;
            } catch (e) { /* 忽略异常 handler */ }
        }
        return null;
    }

    function defaultToModel(raw) {
        if (raw && typeof raw === 'object' && Object.prototype.hasOwnProperty.call(raw, 'model')) return raw.model;
        return raw;
    }

    function defaultToAttachment(raw) {
        return (raw && raw.attachment) || null;
    }

    function emitAttachment(toolName, attachment) {
        try {
            global.dispatchEvent(new CustomEvent('aiagent:attachment', {
                detail: { toolName: toolName, attachment: attachment, at: Date.now() }
            }));
        } catch (e) {
            console.warn(LOG, 'attachment event failed:', e && e.message);
        }
    }

    // --------------------------------------------------------------- 媒体回灌队列
    function queueMedia(attachment) {
        if (!attachment || !attachment.url) return false;
        // 一次最多保留 4 项，避免请求体被媒体撑爆
        if (pendingMedia.length >= 4) pendingMedia.shift();
        pendingMedia.push({
            kind: String(attachment.kind || ''),
            url: String(attachment.url),
            mimeType: String(attachment.mimeType || ''),
            bytes: Number(attachment.bytes) || 0,
            at: Date.now()
        });
        return true;
    }

    function consumeMedia() {
        const list = pendingMedia.slice();
        pendingMedia = [];
        return list.filter(x => Date.now() - x.at < 5 * 60 * 1000);
    }

    // 兼容旧接口（截图专用的视觉队列）
    function queueVision(dataUrl) {
        return queueMedia({ kind: 'image', url: dataUrl, mimeType: 'image/jpeg' });
    }
    function consumeVision() {
        const list = consumeMedia();
        const image = list.find(x => x.kind === 'image' && x.url.indexOf('data:image/') === 0);
        return image ? image.url : null;
    }

    // --------------------------------------------------------------- STT 接口
    // 本轮不实现语音输入，仅预留可插拔接口，未来 UI 可直接调用已注册的适配器。
    function registerSTT(name, adapter) {
        if (!name || !adapter || typeof adapter.transcribe !== 'function') {
            throw new Error('registerSTT(name, { transcribe }) 参数不合法');
        }
        sttAdapters.set(name, adapter);
        return true;
    }

    function listSTT() {
        return Array.from(sttAdapters.keys());
    }

    function getSTT(name) {
        return sttAdapters.get(name) || null;
    }

    // -------------------------------------------------------------- 二次确认
    function safePreview(value) {
        try {
            const s = JSON.stringify(value);
            if (s === undefined) return '[无]';
            return s.length > 320 ? s.slice(0, 320) + '…' : s;
        } catch (e) {
            return '[无法序列化]';
        }
    }

    function describeControl(args) {
        const action = normalizeAction(args);
        if (action === 'json') return '向 DATA LINK 写入 JSON 命令：' + safePreview(args.command);
        if (action === 'stop') return '把 16 个通道全部回中到 1500μs（紧急停止）';
        if (action === 'heartbeat') return '发送一帧 RCProtocolV2 心跳帧';
        if (action === 'video_config') return '下发视频参数：' + safePreview({
            fps: args.fps, bitrate: args.bitrate, resolution: args.resolution
        });
        return '下发 16 通道 PWM 控制帧：' + safePreview(args.channels || args.channelArray);
    }

    async function confirmIfNeeded(desc, args, cfg) {
        if (!desc.requiresConfirmation) return true;
        // 高危工具始终要求确认；其它控制工具才受全局开关控制
        if (!desc.confirmAlways && (!cfg.security || cfg.security.requireControlConfirm === false)) return true;
        const ui = global.AIUI;
        if (!ui || typeof ui.requestConfirmation !== 'function') {
            // 安全默认：确认界面不可用时拒绝一切写控制操作
            console.warn(LOG, '高副作用命令被拒绝：确认界面未就绪');
            return false;
        }
        try {
            // 自定义确认文案本身也可能抛错，一并纳入安全默认拒绝
            const message = typeof desc.confirmDescription === 'function'
                ? desc.confirmDescription(args)
                : describeControl(args);
            return !!(await ui.requestConfirmation({
                title: desc.confirmTitle || '确认下发控制命令',
                message: message,
                confirmText: desc.confirmText || '下发',
                cancelText: '取消'
            }));
        } catch (e) {
            console.warn(LOG, '命令确认失败：', e && e.message);
            return false;
        }
    }

    // --------------------------------------------------- 生成 SDK tool() 数组
    function toSDKTools(toolFn, z) {
        if (typeof toolFn !== 'function') throw new Error('toSDKTools 需要 SDK 的 tool() 函数');
        const cfg = getConfig();
        const enabled = cfg.tools || {};
        const tools = [];

        descriptors.forEach((desc, name) => {
            if (enabled[name] === false) return;   // 配置页关闭的工具不下发给模型

            let parameters = desc.parameters;
            let strict = desc.strict !== false;
            if (typeof parameters === 'function') {
                if (!z) throw new Error('工具 ' + name + ' 使用 zod schema，但未传入 z');
                parameters = parameters(z);
            } else {
                // 原始 JSON Schema：关闭 strict，兼容更多 OpenAI 兼容服务端
                strict = false;
            }

            tools.push(toolFn({
                name: name,
                description: desc.description,
                parameters: parameters,
                strict: strict,
                timeoutMs: desc.timeoutMs,
                timeoutBehavior: 'error_as_result',
                errorFunction: (ctx, error) => JSON.stringify({
                    ok: false,
                    error: '工具执行失败：' + (error && error.message ? error.message : String(error))
                }),
                execute: async (args, sdkContext, details) => {
                    const now = () => (global.performance && performance.now) ? performance.now() : Date.now();
                    const started = now();
                    const asError = (msg) => JSON.stringify({
                        ok: false,
                        error: String(msg || '未知错误')
                    });
                    try {
                        const safeArgs = (args && typeof args === 'object') ? args : {};

                        if (typeof desc.preValidate === 'function') {
                            const invalid = desc.preValidate(safeArgs);
                            if (invalid) return asError(invalid);
                        }

                        const allowed = await confirmIfNeeded(desc, safeArgs, cfg);
                        if (!allowed) return asError('操作者取消了本次操作，未向设备写入任何数据。');

                        const raw = await desc.execute(safeArgs, {
                            sdkContext: sdkContext,
                            details: details,
                            config: cfg,
                            toolName: name
                        });

                        const handler = findMediaHandler(raw);
                        const modelResult = handler ? handler.toModel(raw) : defaultToModel(raw);
                        const attachment = handler
                            ? (handler.toAttachment ? handler.toAttachment(raw) : null)
                            : defaultToAttachment(raw);
                        if (attachment) emitAttachment(name, attachment);

                        const elapsed = Math.round(now() - started);
                        console.info(LOG, name, (raw && raw.ok === false) ? 'failed' : 'ok', elapsed + 'ms');
                        return typeof modelResult === 'string' ? modelResult : JSON.stringify(modelResult);
                    } catch (e) {
                        // 任何回调抛错都转成工具失败结果，绝不向 SDK loop 抛异常
                        console.error(LOG, name, 'failed:', e && e.message);
                        return asError('工具执行异常：' + (e && e.message ? e.message : String(e)));
                    }
                }
            }));
        });
        return tools;
    }

    // ============================================================ 内置工具
    function registerBuiltins() {
        register({
            name: 'get_audio_clip',
            group: 'media',
            description: '按指定秒数从远端音频通道录制压缩音频片段，优先 M4A（AAC 64kbps），浏览器不支持时降级 Opus 并在结果中标注实际格式。适合判断环境声响或电机异响；返回时长、码率与字节数，文件在界面预览/下载。',
            parameters: {
                type: 'object',
                properties: {
                    durationSeconds: {
                        type: 'number',
                        description: '采集时长（秒），默认 3 秒，上限由配置页「最大录制秒数」决定'
                    }
                },
                required: ['durationSeconds'],
                additionalProperties: false
            },
            timeoutMs: 45000,
            execute: async (args) => {
                if (!global.AIMedia) return fail('媒体适配器 AIMedia 未加载');
                const r = await global.AIMedia.captureAudioClip(args.durationSeconds);
                if (!r.ok) return fail(r.reason);
                return {
                    ok: true,
                    model: {
                        ok: true,
                        kind: 'audio',
                        container: r.container,
                        requestedContainer: 'm4a',
                        downgraded: r.downgraded,
                        mimeType: r.mimeType,
                        bitrate: r.bitrate,
                        durationSeconds: +(r.durationMs / 1000).toFixed(2),
                        bytes: r.bytes,
                        note: r.downgraded
                            ? '浏览器 MediaRecorder 不支持 M4A（AAC），已降级为 ' + r.container + '。完整音频已作为 input_file 附件附加到本轮结果，请直接依据附件判断声音内容。'
                            : 'M4A（AAC 64kbps）压缩音频已生成，完整音频已作为 input_file 附件附加到本轮结果，请直接依据附件判断声音内容（例如电机声、人声或静音）。'
                    },
                    attachment: {
                        kind: 'audio',
                        url: r.objectUrl,
                        mimeType: r.mimeType,
                        fileName: r.fileName,
                        bytes: r.bytes,
                        preview: true
                    }
                };
            }
        });

        register({
            name: 'get_video_screenshot',
            group: 'media',
            description: '立即从远端视频通道抓取一帧 JPEG 截图，返回宽高与大小，并在控制台界面显示缩略图。可用于判断当前画面、路况或障碍物。',
            parameters: {
                type: 'object',
                properties: {
                    maxEdge: {
                        type: 'number',
                        description: '可选：截图最长边像素，不得超过配置页上限'
                    }
                },
                additionalProperties: false
            },
            timeoutMs: 15000,
            execute: (args) => {
                if (!global.AIMedia) return fail('媒体适配器 AIMedia 未加载');
                const r = global.AIMedia.captureScreenshot({ maxEdge: args.maxEdge });
                if (!r.ok) return fail(r.reason);
                // 截图固定作为视觉输入：运行时会在本轮自动追加一次带图追问
                queueVision(r.dataUrl);
                return {
                    ok: true,
                    model: {
                        ok: true,
                        kind: 'image',
                        mimeType: r.mimeType,
                        width: r.width,
                        height: r.height,
                        bytes: r.bytes,
                        note: '截图已抓取，完整图像已作为 input_image 附件附加到本轮结果，请直接依据附件描述画面。'
                    },
                    attachment: {
                        kind: 'image',
                        url: r.dataUrl,
                        mimeType: r.mimeType,
                        fileName: r.fileName,
                        bytes: r.bytes,
                        preview: true
                    }
                };
            }
        });

        register({
            name: 'write_control_command',
            group: 'control',
            description: '向 DATA LINK 数据控制通道写入命令。支持 16 通道 RCProtocolV2 控制帧（71 字节、1000~2000μs、中位 1500）、带 type 字段的 JSON 命令、video_config 参数下发、全通道回中停止与心跳帧。会驱动真实车辆，默认需操作者在界面二次确认。',
            parameters: {
                type: 'object',
                properties: {
                    action: {
                        type: 'string',
                        enum: ['control', 'json', 'stop', 'heartbeat', 'video_config'],
                        description: 'control=控制帧；json=自定义 JSON 命令；stop=全通道回中；heartbeat=心跳；video_config=视频参数'
                    },
                    channels: {
                        type: 'object',
                        description: '16 通道 PWM 值对象，键为 ch1..ch16，取值 1000~2000，缺省回中 1500'
                    },
                    channelArray: {
                        type: 'array',
                        items: { type: 'number' },
                        description: '16 通道 PWM 值的数组形式，与 channels 二选一'
                    },
                    holdMs: {
                        type: 'number',
                        description: 'control 动作持续下发时长（毫秒），0 表示只发一帧，最大 10000'
                    },
                    command: {
                        type: 'object',
                        description: 'json 动作使用：必须包含非空 type 字段，例如 {"type":"custom_action","param1":"value"}'
                    },
                    fps: { type: 'number', description: 'video_config 动作：目标帧率 1~120' },
                    bitrate: { type: 'number', description: 'video_config 动作：目标码率 bps，如 4000000' },
                    resolution: { type: 'string', description: 'video_config 动作：分辨率，默认 "-1" 保持设备' }
                },
                additionalProperties: false
            },
            requiresConfirmation: true,
            timeoutMs: 20000,
            execute: async (args) => {
                const bridge = global.RCDataChannel;
                if (!bridge) return fail('控制通道桥接层未就绪：请确认主页 DATA LINK 模块已加载完成');

                const action = normalizeAction(args);
                let result;
                switch (action) {
                    case 'stop':
                        result = await bridge.stop();
                        break;
                    case 'heartbeat':
                        result = bridge.sendHeartbeat();
                        break;
                    case 'video_config':
                        result = bridge.sendVideoConfig(args.fps, args.bitrate, args.resolution);
                        break;
                    case 'json':
                        result = bridge.sendCommand(args.command || {});
                        break;
                    case 'control': {
                        const channels = args.channels || args.channelArray || null;
                        const holdMs = clamp(args.holdMs, 0, 10000, 0);
                        result = await bridge.sendControl(channels, holdMs);
                        break;
                    }
                    default:
                        return fail('不支持的 action：' + action);
                }
                if (!result || result.ok === false) {
                    return fail(result && result.reason ? result.reason : '数据通道未连接或发送失败');
                }
                return {
                    ok: true,
                    model: {
                        ok: true,
                        action: action,
                        protocol: (action === 'json' || action === 'video_config')
                            ? 'JSON text over DataChannel'
                            : 'RCProtocolV2 binary frame (71 bytes)',
                        sentFrames: result.sent || 1,
                        bytesPerFrame: result.bytes || null,
                        commandType: result.type || null,
                        holdMs: result.holdMs || 0,
                        channels: result.channels || null,
                        note: '已写入 DATA LINK 控制通道。注意既有 20Hz 控制循环会持续下发操纵器数值，可能随后覆盖 PWM 值。'
                    },
                    attachment: null
                };
            }
        });

        register({
            name: 'write_shell_command',
            group: 'control',
            description: '向 CMD LINK 命令通道写入一条 Shell 命令，在车端远程 Shell 终端执行（等价在终端输入并回车）。高危操作：每次执行都会弹出二次确认，操作者确认后才会发送；一次只允许一条命令。',
            parameters: {
                type: 'object',
                properties: {
                    command: {
                        type: 'string',
                        description: '要执行的单条 Shell 命令，不能包含换行，例如 "docker ps" 或 "df -h"'
                    },
                    interruptFirst: {
                        type: 'boolean',
                        description: '是否先发送 Ctrl+C 中断上一条正在运行的命令再执行，默认 false'
                    }
                },
                required: ['command'],
                additionalProperties: false
            },
            requiresConfirmation: true,
            confirmAlways: true,
            preValidate: validateShellCommand,
            confirmTitle: '确认执行 Shell 命令',
            confirmText: '执行命令',
            confirmDescription: (args) => '将在车端 CMD LINK 远程 Shell 执行以下命令：\n' +
                String((args && args.command) || ''),
            timeoutMs: 15000,
            execute: async (args) => {
                const invalid = validateShellCommand(args);
                if (invalid) return fail(invalid);
                const bridge = global.CMDChannel;
                if (!bridge) return fail('命令通道桥接层未就绪：请确认主页 CMD LINK 模块已加载完成');

                const command = String(args.command == null ? '' : args.command);
                const result = args.interruptFirst
                    ? bridge.runCommand(command)
                    : bridge.sendCommand(command);
                if (!result || result.ok === false) {
                    return fail(result && result.reason ? result.reason : 'CMD LINK 未连接或发送失败');
                }
                return {
                    ok: true,
                    model: {
                        ok: true,
                        channel: 'CMD LINK (cmd_track)',
                        commandLength: command.length,
                        bytes: result.bytes,
                        scheduled: !!result.scheduled,
                        note: result.scheduled
                            ? '已先发送 Ctrl+C 并调度执行，命令会在短暂延时后写入终端。'
                            : '命令已写入远程 Shell 终端，输出在终端面板显示；本工具不回传命令输出。'
                    },
                    attachment: null
                };
            }
        });
    }

    // Shell 命令前置校验：在二次确认之前执行，避免为非法参数弹出确认框
    function validateShellCommand(args) {
        const command = String((args && args.command) == null ? '' : args.command);
        if (!command.trim()) return '命令不能为空';
        if (command.length > 1024) return '命令超过 1024 字符，已拒绝';
        // 防止用换行一次写入多条命令绕过「逐条确认」
        if (/[\r\n\0]/.test(command)) return '命令不能包含换行或 NUL 字符（一次只允许执行一条命令）';
        return null;
    }

    function normalizeAction(args) {
        const a = (typeof args.action === 'string') ? args.action.toLowerCase() : '';
        if (['control', 'json', 'stop', 'heartbeat', 'video_config'].indexOf(a) >= 0) return a;
        if (args.command && typeof args.command === 'object') return 'json';
        return 'control';
    }

    // ------------------------------------------------------ Responses API 适配
    // 生成原生 Responses tools 定义（原始 JSON Schema，strict:false 兼容更多服务）
    function toResponsesTools() {
        const cfg = getConfig();
        const enabled = cfg.tools || {};
        const list = [];
        descriptors.forEach((desc, name) => {
            if (enabled[name] === false) return;
            if (typeof desc.parameters === 'function') return;   // zod schema 需显式转换为 JSON Schema
            list.push({
                type: 'function',
                name: name,
                description: desc.description,
                parameters: desc.parameters,
                strict: false
            });
        });
        return list;
    }

    // blob/data URL → data URL（浏览器内读取，不依赖网络）
    async function readAsDataUrl(url) {
        if (typeof url !== 'string' || !url) return '';
        if (url.indexOf('data:') === 0) return url;
        try {
            const res = await fetch(url);
            const blob = await res.blob();
            return await new Promise(resolve => {
                const fr = new FileReader();
                fr.onload = () => resolve(String(fr.result || ''));
                fr.onerror = () => resolve('');
                fr.readAsDataURL(blob);
            });
        } catch (e) {
            console.warn(LOG, '读取媒体失败:', e && e.message);
            return '';
        }
    }

    // 工具结果 → function_call_output.output 的标准内容块
    // 媒体一律内联（image_url / file_data），不走 Files API：
    // 浏览器直传 /files 会被 CORS 或代理缺失阻断，且 file:// 下 origin 为 null 更容易失败。
    async function attachmentToParts(model, attachment, ctx) {
        const parts = [{ type: 'input_text', text: JSON.stringify(model || {}) }];
        if (!attachment || !attachment.url) return parts;
        const dataUrl = await readAsDataUrl(attachment.url);
        if (!dataUrl) {
            parts.push({ type: 'input_text', text: '[媒体读取失败，模型无法读取该附件内容]' });
            return parts;
        }
        if (attachment.kind === 'image') {
            parts.push({ type: 'input_image', image_url: dataUrl, detail: 'auto' });
        } else if (attachment.kind === 'audio' || attachment.kind === 'video') {
            parts.push({
                type: 'input_file',
                filename: attachment.fileName || 'media',
                file_data: dataUrl
            });
        }
        return parts;
    }

    // 标准 loop 直接调用：执行工具并返回可直接回灌的 parts
    async function executeDirect(name, args, ctx) {
        try {
            const desc = descriptors.get(name);
            if (!desc) return toolFailure('未注册的工具：' + name);
            const cfg = getConfig();
            const safeArgs = (args && typeof args === 'object') ? args : {};
            if (typeof desc.preValidate === 'function') {
                const invalid = desc.preValidate(safeArgs);
                if (invalid) return toolFailure(invalid);
            }
            const allowed = await confirmIfNeeded(desc, safeArgs, cfg);
            if (!allowed) return toolFailure('操作者取消了本次操作');
            const raw = await desc.execute(safeArgs, { config: cfg, toolName: name });
            const model = defaultToModel(raw);
            const attachment = defaultToAttachment(raw);
            const parts = await attachmentToParts(model, attachment, ctx);
            return { ok: true, model: model, attachment: attachment, parts: parts };
        } catch (e) {
            // 任何环节抛错都不向外传播，转成结构化 tool result 回灌给模型
            console.error(LOG, 'tool failed:', name, e && e.message);
            return toolFailure('工具执行异常：' + (e && e.message ? e.message : String(e)));
        }
    }

    registerBuiltins();

    global.AITools = {
        register: register,
        unregister: unregister,
        list: list,
        toSDKTools: toSDKTools,
        registerMediaHandler: registerMediaHandler,
        toResponsesTools: toResponsesTools,
        executeDirect: executeDirect,
        queueVision: queueVision,
        consumeVision: consumeVision,
        registerSTT: registerSTT,
        listSTT: listSTT,
        getSTT: getSTT
    };
})(window);
