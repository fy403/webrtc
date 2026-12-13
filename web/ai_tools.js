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
    // 会话内音频注册表：get_audio_clip 录制后存 blob，transcribe_audio 按 id 取来转写。
    // 只存在于当前页面内存，刷新即失效（blob URL 也无法跨页面）。
    const audioStore = new Map();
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
            return cfg || { tools: {}, media: {}, security: {}, control: {} };
        } catch (e) {
            return { tools: {}, media: {}, security: {}, control: {} };
        }
    }

    // write_control_command 单次时长上限：配置页可设 0.5~10s，默认 1s
    function controlMaxDuration(cfg) {
        return clamp(cfg && cfg.control && cfg.control.maxDurationSeconds, 0.5, 10, 1);
    }

    // 工具 schema 允许随配置变化（目前只有 write_control_command 的时长上限）
    function parametersFor(desc, cfg) {
        if (typeof desc.parameters === 'function') return desc.parameters;
        return typeof desc.parametersFromConfig === 'function'
            ? desc.parametersFromConfig(desc.parameters, cfg)
            : desc.parameters;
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
            parametersFromConfig: desc.parametersFromConfig,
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
                parameters: parametersFor(desc, cfg)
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

    async function confirmIfNeeded(desc, args, cfg) {
        if (!desc.requiresConfirmation) return true;
        // 只有标记 confirmAlways 的高危工具（Shell）会弹确认，且不受全局开关影响
        if (!desc.confirmAlways) return true;
        const ui = global.AIUI;
        if (!ui || typeof ui.requestConfirmation !== 'function') {
            // 安全默认：确认界面不可用时拒绝高危命令
            console.warn(LOG, '高危命令被拒绝：确认界面未就绪');
            return false;
        }
        try {
            // 自定义确认文案本身也可能抛错，一并纳入安全默认拒绝
            const message = typeof desc.confirmDescription === 'function'
                ? desc.confirmDescription(args)
                : safePreview(args);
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

            let parameters = parametersFor(desc, cfg);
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
            description: '只录制音频、不做识别：按指定秒数从远端音频通道采集 16bit PCM WAV，返回 audioId、采样率、时长、帧数与字节数，文件在界面预览/下载。模型可直接依据附件判断声源性质（电机声/风噪/人声）；若想知道音频里说了什么，把返回的 audioId 传给 transcribe_audio，由它调用识别服务转写。',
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

                // 注册音频供 transcribe_audio 按 id 取用（仅当前页面有效）
                const audioId = 'aud_' + Date.now().toString(36) + '_' + Math.random().toString(36).slice(2, 8);
                audioStore.set(audioId, { url: r.objectUrl, fileName: r.fileName, mimeType: r.mimeType, bytes: r.bytes, at: Date.now() });

                return {
                    ok: true,
                    model: {
                        ok: true,
                        kind: 'audio',
                        audioId: audioId,
                        container: 'wav',
                        encoding: r.encoding || 'pcm_s16le',
                        mimeType: r.mimeType,
                        sampleRate: r.sampleRate,
                        channels: r.channels,
                        frames: r.frames,
                        durationSeconds: +(r.durationMs / 1000).toFixed(2),
                        bytes: r.bytes,
                        note: '16bit PCM WAV 已录制，完整音频已作为 input_file 附件附加到本轮结果，可直接判断声源；若想知道音频里说了什么，把 audioId 传给 transcribe_audio 转写。'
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
            name: 'transcribe_audio',
            group: 'media',
            description: '把已有音频文件转写为文字，不录音：传入 get_audio_clip 返回的 audioId，调用 POST {Base URL}/v1/tools/asr 识别并返回文字；语种由服务自动识别。若返回空文本，表示未检测到可识别人声（静音/底噪/电机声），这是正常结果，不要反复重试；判断非语音声源请用 get_audio_clip。',
            parameters: {
                type: 'object',
                properties: {
                    audioId: {
                        type: 'string',
                        description: '由 get_audio_clip 返回的 audioId，指向当前页面已录制的音频文件（刷新后失效）'
                    }
                },
                required: ['audioId'],
                additionalProperties: false
            },
            timeoutMs: 180000,
            execute: async (args, context) => {
                const cfg = getConfig();
                const base = String(cfg.baseURL || '').trim().replace(/\/+$/, '');
                if (!base) return fail('未配置 Base URL，无法调用 /v1/tools/asr');
                if (!cfg.apiKey) return fail('未配置 API Key，无法调用语音识别接口');

                const audioId = String(args.audioId || '').trim();
                if (!audioId) return fail('缺少 audioId：请先调用 get_audio_clip 录制音频');
                const item = audioStore.get(audioId);
                if (!item) return fail('audioId 无效或已过期（音频仅在当前页面有效），请重新调用 get_audio_clip');

                const res = await fetch(item.url);
                const blob = await res.blob();
                if (blob.size > 8 * 1024 * 1024) return fail('音频超过 8 MiB（服务上限），请录制更短片段');

                // 兼容 baseURL 已带 /v1 的情况，避免拼成 /v1/v1/tools/asr
                const endpoint = /\/v1$/i.test(base) ? base + '/tools/asr' : base + '/v1/tools/asr';
                const form = new FormData();
                form.append('file', blob, item.fileName || 'audio.wav');

                let asr;
                try {
                    const resp = await fetch(endpoint, {
                        method: 'POST',
                        headers: { Authorization: 'Bearer ' + cfg.apiKey },
                        body: form,
                        signal: context && context.config && context.config.signal
                    });
                    if (!resp.ok) {
                        const reasons = {
                            400: '音频格式不被接受（仅支持 16bit PCM WAV 或 Ogg Opus）',
                            408: '上传超时',
                            413: '文件超过 8 MiB',
                            429: '并发请求超过上限，请稍后重试',
                            503: '服务繁忙，请稍后重试',
                            504: '识别超时，请稍后重试'
                        };
                        return fail('语音识别失败：HTTP ' + resp.status + ' · ' + (reasons[resp.status] || '服务返回错误'));
                    }
                    asr = await resp.json();
                } catch (e) {
                    return fail('语音识别请求失败：' + (e && e.message ? e.message : String(e)));
                }
                // 空文本是识别服务的正常结果（静音 / 无可识别语音 / 纯噪声），不是请求失败。
                const transcript = asr && typeof asr.text === 'string' ? asr.text.trim() : '';

                return {
                    ok: true,
                    model: {
                        ok: true,
                        kind: 'transcription',
                        transcript: transcript,
                        hasSpeech: !!transcript,
                        engine: 'asr-api',
                        endpoint: '/v1/tools/asr',
                        requestId: asr.request_id || null,
                        durationMs: asr.duration_ms || null,
                        audioId: audioId,
                        note: transcript
                            ? '识别到文字（见 transcript），请据此回答；音频附件仅作界面核对。'
                            : '识别请求成功但未识别到语音文字。这不代表请求失败：该段音频可能是静音、环境底噪或非语音声音（如电机声）。请直接据此说明「未检测到可识别人声」，不要反复重试本工具；如需进一步判断声源，请改用 get_audio_clip 获取音频附件。'
                    },
                    attachment: {
                        kind: 'audio',
                        url: item.url,
                        mimeType: item.mimeType,
                        fileName: item.fileName,
                        bytes: item.bytes,
                        preview: true,
                        attachmentToModel: false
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
            description: '按方向驾驶车辆：只需传 direction（6 个方位：前进/后退/左前/右前/左后/右后，或对应英文别名）和 durationSeconds（≥0.5s，单次上限由配置页「最大控制持续时间」决定，默认 1s）。不支持纯左转/右转。前后/左右通道在配置页指定（默认 1/ch1 前后、2/ch2 左右）；工具复用键盘按键绑定与 ChannelKeyBinder 曲线，把方向转换成对应 keydown/keyup，由现有 DATA LINK 20Hz 控制循环发送，松键后按键盘逻辑回中。不要传 PWM 通道数组，不要查配置或用 Shell。直接执行、不需要二次确认（只有 Shell 工具需要授权）。',
            parameters: {
                type: 'object',
                properties: {
                    direction: {
                        type: 'string',
                        enum: [
                            'forward', 'backward',
                            'forward_left', 'forward_right', 'backward_left', 'backward_right',
                            '前进', '后退', '左前', '右前', '左后', '右后'
                        ],
                        description: '移动方位。仅 6 个：前进/后退/左前/右前/左后/右后；英文可用 forward/backward/forward_left/forward_right/backward_left/backward_right。不支持纯左转/右转'
                    },
                    durationSeconds: {
                        type: 'number',
                        minimum: 0.5,
                        maximum: 1,
                        description: '持续时间（秒），最小 0.5s、单次最大 1s；到时自动松开按键并回中'
                    }
                },
                required: ['direction', 'durationSeconds'],
                additionalProperties: false
            },
            parametersFromConfig: (schema, cfg) => {
                const max = controlMaxDuration(cfg);
                return {
                    ...schema,
                    properties: {
                        ...schema.properties,
                        durationSeconds: {
                            ...schema.properties.durationSeconds,
                            maximum: max,
                            description: `持续时间（秒），最小 0.5s、单次最大 ${max}s（配置页「最大控制持续时间」，默认 1s）；到时自动松开按键并回中`
                        }
                    }
                };
            },
            timeoutMs: 20000,
            execute: async (args) => {
                const bridge = global.RCDataChannel;
                if (!bridge || !bridge.isConnected || !bridge.isConnected()) {
                    return fail('DATA LINK 未连接（数据通道未打开），无法下发控制');
                }
                const binder = global.channelKeyBinder;
                if (!binder || typeof binder.getBinding !== 'function' || typeof binder.getAllChannelValues !== 'function') {
                    return fail('通道按键绑定器未就绪：请确认主页已加载 ChannelKeyBinder');
                }

                const direction = normalizeControlDirection(args && args.direction);
                if (!direction) return fail('direction 必须是 6 个方位之一：前进/后退/左前/右前/左后/右后（不支持纯左转/右转）');
                const requested = Number(args && args.durationSeconds);
                if (!Number.isFinite(requested) || requested < 0.5) return fail('durationSeconds 至少为 0.5 秒');

                const cfg = getConfig();
                const control = (cfg && cfg.control) || {};
                const maxDuration = controlMaxDuration(cfg);
                const duration = Math.min(requested, maxDuration);
                const fbChannel = Math.round(clamp(control.forwardBackwardChannel, 1, 16, 1));
                const lrChannel = Math.round(clamp(control.leftRightChannel, 1, 16, 2));
                if (fbChannel === lrChannel) {
                    return fail('配置错误：前后通道与左右通道不能相同，请在 AI Agent 配置中修正');
                }

                const keys = resolveControlKeys(binder, fbChannel, lrChannel, direction);
                if (keys.error) return fail(keys.error);

                // 输入框有焦点时 ChannelKeyBinder 会忽略键盘事件；临时移开焦点，结束后恢复。
                const previousFocus = global.document ? global.document.activeElement : null;
                let channelValues = null;
                try {
                    if (previousFocus && typeof previousFocus.blur === 'function') previousFocus.blur();
                    keys.codes.forEach(code => dispatchControlKey(code, 'keydown'));
                    await new Promise(resolve => setTimeout(resolve, Math.round(duration * 1000)));
                    channelValues = binder.getAllChannelValues();
                } finally {
                    keys.codes.forEach(code => dispatchControlKey(code, 'keyup'));
                    if (previousFocus && previousFocus.isConnected && typeof previousFocus.focus === 'function') {
                        previousFocus.focus();
                    }
                }

                return {
                    ok: true,
                    model: {
                        ok: true,
                        direction: direction,
                        directionLabel: CONTROL_DIRECTIONS[direction].label,
                        durationSeconds: duration,
                        maxDurationSeconds: maxDuration,
                        clipped: duration < requested,
                        forwardBackwardChannel: fbChannel,
                        leftRightChannel: lrChannel,
                        keys: keys.codes,
                        channelValues: channelValues,
                        protocol: 'RCProtocolV2 binary frame (71 bytes)',
                        note: '已复用键盘控制逻辑：按通道绑定注入 keydown/keyup，ChannelKeyBinder 计算通道值，由现有 DATA LINK 20Hz 控制循环发送；松键后按同一套逻辑回中。'
                    },
                    attachment: null
                };
            }
        });

        register({
            name: 'set_video_config',
            group: 'control',
            description: '调整对端（车端）视频参数并/或切换视角：下发 video_config JSON 设置分辨率/码率/帧率；switchCamera=true 时复用全局 C 键的 camera_switch 请求对端摄像头循环切换到下一个。不驱动车辆，但会改变你看到的画面；直接下发、不需要二次确认（只有 Shell 工具需要授权）。',
            parameters: {
                type: 'object',
                properties: {
                    fps: { type: 'number', description: '对端视频目标帧率（fps），1~120；不填表示本次不改帧率' },
                    bitrate: { type: 'number', description: '对端视频目标码率（bps），例如 4000000；不填表示本次不改码率' },
                    resolution: { type: 'string', description: '对端视频分辨率，例如 "1280x720"；"-1" 或不填表示本次不改分辨率' },
                    switchCamera: { type: 'boolean', description: 'true 时请求对端循环切换到下一个摄像头，与全局 C 键行为一致；可与视频参数同时传。四项至少提供一项' }
                },
                additionalProperties: false
            },
            timeoutMs: 20000,
            execute: async (args) => {
                args = args || {};
                const hasVideoParams = args.fps != null || args.bitrate != null || args.resolution != null;
                const wantsCameraSwitch = args.switchCamera === true;
                if (!hasVideoParams && !wantsCameraSwitch) {
                    return fail('请至少提供 fps、bitrate、resolution 或 switchCamera 中的一项');
                }

                if (hasVideoParams) {
                    const bridge = global.RCDataChannel;
                    if (!bridge) return fail('控制通道桥接层未就绪：请确认主页 DATA LINK 模块已加载完成');
                    if (typeof bridge.sendVideoConfig !== 'function') return fail('桥接层未提供 sendVideoConfig');
                    const result = bridge.sendVideoConfig(args.fps, args.bitrate, args.resolution);
                    if (!result || result.ok === false) {
                        return fail(result && result.reason ? result.reason : '数据通道未连接或发送失败');
                    }
                }

                let cameraSwitchRequested = false;
                if (wantsCameraSwitch) {
                    const videoBridge = global.VideoRTC;
                    if (!videoBridge || typeof videoBridge.requestCameraSwitch !== 'function') {
                        return fail('视频链路桥接层未提供摄像头切换入口：请确认主页 video_rtc.js 已加载完成');
                    }
                    cameraSwitchRequested = !!videoBridge.requestCameraSwitch();
                    if (!cameraSwitchRequested) {
                        return fail('摄像头切换请求发送失败：视频数据通道未连接或未就绪');
                    }
                }

                const notes = [];
                if (hasVideoParams) {
                    notes.push('已向对端下发视频参数（video_config），将调整分辨率/码率/帧率；实际生效值由对端决定');
                }
                if (cameraSwitchRequested) {
                    notes.push('已请求对端循环切换到下一个摄像头（camera_switch），与全局 C 键行为一致');
                }
                notes.push('可抓一帧截图确认画面变化。');

                return {
                    ok: true,
                    model: {
                        ok: true,
                        protocol: hasVideoParams && cameraSwitchRequested
                            ? 'JSON text over DataChannel (video_config + camera_switch)'
                            : (cameraSwitchRequested ? 'JSON text over DataChannel (camera_switch)' : 'JSON text over DataChannel (video_config)'),
                        fps: args.fps == null ? null : args.fps,
                        bitrate: args.bitrate == null ? null : args.bitrate,
                        resolution: args.resolution == null ? null : args.resolution,
                        switchCamera: wantsCameraSwitch,
                        cameraSwitchRequested: cameraSwitchRequested,
                        note: notes.join('；')
                    },
                    attachment: null
                };
            }
        });

        register({
            name: 'write_shell_command',
            group: 'control',
            description: '向 CMD LINK 命令通道写入一条 Shell 命令，在车端远程 Shell 执行：仅仅当原厂发生故障时，才需要使用命令行上机器排查。禁止用于控制车辆、探测控制通道或读取控制配置——通道映射是固定的（ch1 前后、ch2 左右），驾驶请用 write_control_command。高危操作：每次都弹出二次确认，一次只允许一条命令。',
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

    // ---------------------------------------------------------- 方向控制适配
    // 只保留 6 个方位：前后直行 + 四个斜向；不提供纯左转/右转。
    const CONTROL_DIRECTIONS = {
        forward: { label: '前进', forward: 1, turn: 0 },
        backward: { label: '后退', forward: -1, turn: 0 },
        forward_left: { label: '左前', forward: 1, turn: -1 },
        forward_right: { label: '右前', forward: 1, turn: 1 },
        backward_left: { label: '左后', forward: -1, turn: -1 },
        backward_right: { label: '右后', forward: -1, turn: 1 }
    };

    const DIRECTION_ALIASES = {
        forward: 'forward', '前进': 'forward', '前': 'forward',
        backward: 'backward', back: 'backward', '后退': 'backward', '后': 'backward',
        forward_left: 'forward_left', forwardleft: 'forward_left', front_left: 'forward_left', '左前': 'forward_left', '前左': 'forward_left',
        forward_right: 'forward_right', forwardright: 'forward_right', front_right: 'forward_right', '右前': 'forward_right', '前右': 'forward_right',
        backward_left: 'backward_left', backwardleft: 'backward_left', back_left: 'backward_left', '左后': 'backward_left', '后左': 'backward_left',
        backward_right: 'backward_right', backwardright: 'backward_right', back_right: 'backward_right', '右后': 'backward_right', '后右': 'backward_right'
    };

    function normalizeControlDirection(value) {
        const raw = typeof value === 'string'
            ? value.trim().toLowerCase().replace(/[-\s]+/g, '_')
            : '';
        const canonical = DIRECTION_ALIASES[raw];
        return canonical && CONTROL_DIRECTIONS[canonical] ? canonical : null;
    }

    function keyCodeToKey(code) {
        return (typeof code === 'string' && code.indexOf('Key') === 0)
            ? code.slice(3).toLowerCase()
            : code;
    }

    function dispatchControlKey(code, type) {
        if (!code) return;
        try {
            const ev = new KeyboardEvent(type, {
                code: code,
                key: keyCodeToKey(code),
                bubbles: true,
                cancelable: true
            });
            global.dispatchEvent(ev);
        } catch (e) {
            console.warn(LOG, 'synthetic key event failed:', e && e.message);
        }
    }

    function resolveControlKeys(binder, fbChannel, lrChannel, direction) {
        const axis = CONTROL_DIRECTIONS[direction];
        const fbBinding = binder.getBinding(fbChannel);
        const lrBinding = binder.getBinding(lrChannel);
        const keyFor = (binding, channel, sign) => {
            if (!binding) return { error: `通道 ${channel}（ch${channel}）未绑定按键，请先在主页配置为连续按键模式` };
            if (binding.type !== 'continuous') return { error: `通道 ${channel}（ch${channel}）不是连续按键模式，无法按方向控制` };
            if (!binding.positiveKey || !binding.negativeKey) return { error: `通道 ${channel}（ch${channel}）缺少正向/反向按键绑定` };
            // invert 会由 ChannelKeyBinder 翻转实际 PWM，这里按键盘操作后的物理方向选键。
            const usePositive = binding.invert ? sign < 0 : sign > 0;
            return { code: usePositive ? binding.positiveKey : binding.negativeKey };
        };
        const codes = [];
        if (axis.forward) {
            const r = keyFor(fbBinding, fbChannel, axis.forward);
            if (r.error) return r;
            codes.push(r.code);
        }
        if (axis.turn) {
            const r = keyFor(lrBinding, lrChannel, axis.turn);
            if (r.error) return r;
            codes.push(r.code);
        }
        return { codes: codes.filter((code, i) => codes.indexOf(code) === i) };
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
                parameters: parametersFor(desc, cfg),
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
        if (!attachment || !attachment.url || attachment.attachmentToModel === false) return parts;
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
        consumeVision: consumeVision
    };
})(window);
