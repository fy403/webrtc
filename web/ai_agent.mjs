/**
 * ai_agent.mjs — AI Agent 运行时（原生 Responses API 标准 function call loop）
 *
 * 采用 @openai/openai 客户端直接调用 Responses API，严格遵循标准 agent loop：
 *   1. 把用户输入写入会话 input
 *   2. responses.create(model, tools, input)
 *   3. 若输出含 function_call：执行工具 → 把内容块作为 function_call_output 追加到 input → 回到 2
 *   4. 无 function_call 时取 output_text 作为最终回复
 *
 * 媒体工具返回的内容块（input_image / input_file）会原样进入 function_call_output.output，
 * 模型在同一轮里直接看到画面 / 读到文件，无需补充消息或自动追问。
 *
 * 对外 API 与事件与旧版一致，UI 不需要改动。
 */

const LOG = '[AIAgent]';
const PACKAGE = { spec: 'openai@7.65.0', local: 'openai.mjs' };

let client = null;
let session = null;
let currentRun = null;
let lastSuccessAt = 0;
let status = { state: 'disconnected', reason: '尚未初始化', at: Date.now() };
let inputItems = [];   // 当前会话的 Responses input 条目（含 function_call_output）

function emit(type, detail) {
    try {
        window.dispatchEvent(new CustomEvent(type, { detail: detail || {} }));
    } catch (e) {
        console.warn(LOG, 'event dispatch failed:', e && e.message);
    }
}

function setStatus(state, reason) {
    status = { state, reason: String(reason || ''), at: Date.now() };
    if (state === 'connected') lastSuccessAt = Date.now();
    emit('aiagent:status', Object.assign({}, status));
}

function getDefaultPrompt() {
    try {
        return window.ConfigManager.defaultConfigTemplate.agent.systemPrompt;
    } catch (e) {
        return '你是远程遥控车控制台的 AI 助手，请用简洁中文回答。';
    }
}

function safeJson(value) {
    try {
        const s = JSON.stringify(value);
        return s === undefined ? 'null' : s;
    } catch (e) {
        return JSON.stringify({ ok: false, error: '结果序列化失败：' + normalizeError(e) });
    }
}

function normalizeError(e) {
    if (!e) return '未知错误';
    let msg = e.message || String(e);
    msg = msg.replace(/sk-[A-Za-z0-9_-]{6,}/g, 'sk-***');
    msg = msg.replace(/Bearer\s+\S+/gi, 'Bearer ***');
    return msg.length > 300 ? msg.slice(0, 300) + '…' : msg;
}

function getConfig() {
    try {
        if (window.ConfigManager && window.ConfigManager.getAgentConfig) {
            return window.ConfigManager.getAgentConfig();
        }
    } catch (e) {
        console.warn(LOG, '读取配置失败:', e && e.message);
    }
    return {
        enabled: true, baseURL: '', apiKey: '', model: '', libBaseUrl: 'https://esm.sh',
        tools: {}, media: {}, security: {}, systemPrompt: ''
    };
}

function resolveBaseUrl(cfg) {
    const raw = String((cfg && (cfg.proxyUrl || cfg.baseURL)) || '').trim().replace(/\/+$/, '');
    if (!raw) return raw;
    try {
        return new URL(raw, window.location.href).href.replace(/\/+$/, '');
    } catch (e) {
        return raw;
    }
}

function validateConfig(cfg) {
    if (!cfg || cfg.enabled === false) return { ok: false, reason: 'AI Agent 已在配置页关闭' };
    const endpoint = String(cfg.proxyUrl || cfg.baseURL || '').trim();
    if (!endpoint) return { ok: false, reason: '未配置服务地址，请打开配置页填写' };
    if (window.AISecurity) {
        const checked = window.AISecurity.validateEndpoint(endpoint, !!(cfg.security && cfg.security.allowPrivateNetwork));
        if (!checked.ok) return { ok: false, reason: checked.reason };
    }
    if (!cfg.model) return { ok: false, reason: '未配置模型名称' };
    if (!cfg.proxyUrl && !cfg.apiKey) return { ok: false, reason: '未配置 API Key（或改用同源代理）' };
    return { ok: true };
}

// ------------------------------------------------------------------ 运行时
function libUrl() {
    const base = String(getConfig().libBaseUrl || 'https://esm.sh').trim().replace(/\/+$/, '');
    return /^https?:\/\//i.test(base)
        ? base + '/' + PACKAGE.spec + '?bundle&target=es2022'
        : base + '/' + PACKAGE.local;
}

async function ensureRuntime() {
    if (client) return client;
    const cfg = getConfig();
    let mod;
    try {
        mod = await import(libUrl());
    } catch (e) {
        if (/^https?:\/\//i.test(String(getConfig().libBaseUrl || 'https://esm.sh'))) {
            const base = String(getConfig().libBaseUrl || 'https://esm.sh').trim().replace(/\/+$/, '');
            mod = await import(base + '/' + PACKAGE.spec);
        } else {
            throw e;
        }
    }
    const OpenAI = mod.default || mod.OpenAI;
    if (!OpenAI) throw new Error('OpenAI 客户端模块未导出默认构造器');
    client = new OpenAI({
        apiKey: cfg.apiKey || 'EMPTY',
        baseURL: resolveBaseUrl(cfg),
        dangerouslyAllowBrowser: true,
        maxRetries: 0
    });
    return client;
}

// ------------------------------------------------------------------ 工具定义
function responsesTools() {
    if (!window.AITools || !window.AITools.toResponsesTools) return [];
    return window.AITools.toResponsesTools();
}

function toolCallName(item) {
    return item && item.name ? String(item.name) : '';
}

// Responses 流式事件：文本增量 / 工具调用
function handleResponseEvent(ev, collected, holder) {
    if (!ev) return;
    if (ev.type === 'response.output_text.delta' && typeof ev.delta === 'string') {
        emit('aiagent:text-delta', { delta: ev.delta });
    } else if (ev.type === 'response.output_item.done' && ev.item && ev.item.type === 'function_call') {
        collected.push(ev.item);
    } else if (ev.type === 'response.completed' && ev.response) {
        holder.response = ev.response;
    }
}

// 非流式响应里抽取 function_call
function collectFunctionCalls(response) {
    const out = (response && response.output) || [];
    return out.filter(x => x && x.type === 'function_call');
}

function responseText(response) {
    if (!response) return '';
    if (typeof response.output_text === 'string') return response.output_text;
    const chunks = [];
    ((response.output) || []).forEach(item => {
        if (item && item.type === 'message' && Array.isArray(item.content)) {
            item.content.forEach(c => {
                if (c && c.type === 'output_text' && typeof c.text === 'string') chunks.push(c.text);
            });
        }
    });
    return chunks.join('');
}

// --------------------------------------------------------------- 用量统计
function currentLimit() {
    const cfg = getConfig() || {};
    if (window.AISecurity) return window.AISecurity.clampNumber(cfg.contextWindow, 1000, 10000000, 960000);
    const n = Number(cfg.contextWindow);
    return Number.isFinite(n) ? Math.min(10000000, Math.max(1000, n)) : 960000;
}

function usageView() {
    const store = window.AIUsageStore ? window.AIUsageStore.get() : {
        used: 0, inputTokens: 0, outputTokens: 0, cumulative: 0,
        requests: 0, source: 'none', updatedAt: 0
    };
    return Object.assign({}, store, { limit: currentLimit() });
}

function emitUsage() {
    const view = usageView();
    emit('aiagent:usage', view);
    return view;
}

function updateUsage(response) {
    const store = window.AIUsageStore;
    if (!store || !response || !response.usage) return;
    const u = response.usage;
    const input = Number(u.input_tokens) || 0;
    const output = Number(u.output_tokens) || 0;
    const total = Number(u.total_tokens) || (input + output);
    if (!input && !output) return;
    const prev = store.get();
    store.set({
        used: input,
        inputTokens: input,
        outputTokens: output,
        requests: prev.requests + 1,
        cumulative: prev.cumulative + total,
        source: 'model'
    });
    emitUsage();
}

function resetUsage() {
    if (window.AIUsageStore) window.AIUsageStore.reset();
    return emitUsage();
}

// ------------------------------------------------------------------- 会话
function getSession() {
    if (!session) session = window.AIAgentSession.create();
    return session;
}

async function loadInputItems() {
    const stored = await getSession().getItems();
    inputItems = Array.isArray(stored) ? stored.slice() : [];
}

async function saveInputItems() {
    // 控制上下文增长：保留最近 120 条 input 条目（约 60 轮工具循环）。
    // 直接写 items key，不走 Session.clearSession()——那会连带清空 UI 聊天记录并广播 history-cleared。
    inputItems = inputItems.slice(-120);
    try {
        localStorage.setItem(window.AIAgentSession.keys.items, JSON.stringify(inputItems));
    } catch (e) {
        console.warn(LOG, '会话持久化失败:', e && e.message);
    }
}

// --------------------------------------------------------------- 连接探活
async function testConnection(force) {
    const cfg = getConfig();
    const check = validateConfig(cfg);
    if (!check.ok) {
        setStatus('disconnected', check.reason);
        return { ok: false, reason: check.reason };
    }
    if (!force && status.state === 'connected' && Date.now() - lastSuccessAt < 60000) {
        return { ok: true, cached: true };
    }
    const base = resolveBaseUrl(cfg);
    const probe = cfg.probePath
        ? (String(cfg.probePath).startsWith('/') ? String(cfg.probePath) : '/' + String(cfg.probePath))
        : '';
    if (!probe) {
        setStatus('connected', '已配置（未启用探活）');
        return { ok: true, skipped: true };
    }
    setStatus('busy', '正在探活 AI 服务…');
    const controller = new AbortController();
    const timer = setTimeout(() => controller.abort(), 8000);
    try {
        const headers = {};
        if (cfg.apiKey) headers['Authorization'] = 'Bearer ' + cfg.apiKey;
        const res = await fetch(base + probe, { method: 'GET', headers, signal: controller.signal });
        if (res.ok) {
            setStatus('connected', '服务连通（HTTP ' + res.status + '）');
            return { ok: true, status: res.status };
        }
        const reason = (res.status === 401 || res.status === 403)
            ? '鉴权失败（HTTP ' + res.status + '）'
            : '探活返回 HTTP ' + res.status;
        setStatus('disconnected', reason);
        return { ok: false, reason };
    } catch (e) {
        const reason = (e && e.name === 'AbortError') ? '探活超时（8s）' : '探活失败（网络不通或 CORS 未放行）';
        setStatus('disconnected', reason);
        return { ok: false, reason };
    } finally {
        clearTimeout(timer);
    }
}

// ------------------------------------------------------------------- 主流程
async function init(options) {
    const check = validateConfig(getConfig());
    if (!check.ok) {
        setStatus('disconnected', check.reason);
        return { ok: false, reason: check.reason };
    }
    if (!client) {
        setStatus('busy', '正在加载 Agent 客户端…');
        try {
            await ensureRuntime();
        } catch (e) {
            const reason = 'Agent 客户端加载失败：' + normalizeError(e);
            setStatus('disconnected', reason);
            return { ok: false, reason };
        }
    }
    await loadInputItems();
    emitUsage();
    if (!options || options.probe !== false) return await testConnection();
    return { ok: true, ready: true };
}

async function send(text) {
    const message = String(text == null ? '' : text).trim();
    if (!message) return { ok: false, reason: '消息为空' };
    if (currentRun) return { ok: false, reason: '已有正在进行的对话，请先停止或等待完成' };

    const cfg = getConfig();
    const check = validateConfig(cfg);
    if (!check.ok) {
        setStatus('disconnected', check.reason);
        return { ok: false, reason: check.reason };
    }

    const controller = new AbortController();
    currentRun = { controller, started: Date.now() };
    emit('aiagent:run-start', { text: message });

    let fullText = '';
    const onDelta = (e) => { fullText += e.detail.delta; };
    window.addEventListener('aiagent:text-delta', onDelta);

    try {
        if (!client) {
            setStatus('busy', '正在加载 Agent 客户端…');
            await ensureRuntime();
        }
        await loadInputItems();

        setStatus('busy', '正在生成回复…');
        inputItems.push({ role: 'user', content: [{ type: 'input_text', text: message }] });

        const maxTurns = Math.min(30, Math.max(1, Number(cfg.maxTurns) || 10));
        let finalResponse = null;

        for (let turn = 0; turn < maxTurns; turn++) {
            if (controller.signal.aborted) throw new DOMException('Aborted', 'AbortError');

            const params = {
                model: cfg.model,
                input: inputItems.slice(),
                tools: responsesTools(),
                max_output_tokens: Number(cfg.maxTokens) || 2048,
                stream: cfg.stream !== false
            };
            if (Number.isFinite(Number(cfg.temperature))) params.temperature = Number(cfg.temperature);

            const result = await client.responses.create(params, { signal: controller.signal });
            let calls = [];

            if (cfg.stream !== false && result && typeof result[Symbol.asyncIterator] === 'function') {
                const holder = {};
                for await (const ev of result) handleResponseEvent(ev, calls, holder);
                finalResponse = (typeof result.finalResponse === 'function')
                    ? await result.finalResponse()
                    : holder.response || null;
            } else {
                finalResponse = result;
                calls = collectFunctionCalls(result);
            }

            if (!finalResponse && !calls.length) continue;
            updateUsage(finalResponse);

            if (!calls.length) break;

            // 把本轮模型输出写回 input，再逐条追加 function_call_output（标准 loop）
            const output = (finalResponse && finalResponse.output) || [];
            output.forEach(item => inputItems.push(item));

            for (const call of calls) {
                const name = toolCallName(call);
                let args = {};
                try {
                    args = call.arguments ? JSON.parse(call.arguments) : {};
                } catch (e) {
                    args = {};
                }
                // callId 用于区分同名工具的多次调用（UI 卡片 key 与附件归属）
                const callId = call && call.call_id ? call.call_id : null;
                emit('aiagent:tool-call', { name, args, callId });
                let executed;
                try {
                    executed = await window.AITools.executeDirect(name, args, {
                        apiKey: cfg.apiKey,
                        baseURL: resolveBaseUrl(cfg),
                        signal: controller.signal
                    });
                } catch (e) {
                    // 最后一道兜底：工具层若意外抛出，也只回灌一条错误结果，绝不中断 agent loop
                    console.error(LOG, 'tool dispatch failed:', name, e && e.message);
                    const model = { ok: false, error: '工具执行异常：' + (e && e.message ? e.message : String(e)) };
                    executed = {
                        ok: false,
                        model: model,
                        attachment: null,
                        parts: [{ type: 'input_text', text: JSON.stringify(model) }]
                    };
                }
                emit('aiagent:tool-output', {
                    name,
                    callId,
                    output: executed.model && executed.model.ok !== false
                        ? 'ok' : (executed.model && executed.model.error) || 'failed'
                });
                if (executed.attachment) {
                    emit('aiagent:attachment', {
                        toolName: name, callId: callId, attachment: executed.attachment, at: Date.now()
                    });
                }
                inputItems.push({
                    type: 'function_call_output',
                    call_id: call.call_id,
                    output: executed.parts && executed.parts.length
                        ? executed.parts
                        : [{ type: 'input_text', text: safeJson(executed.model) }]
                });
            }
        }

        await saveInputItems();
        const answer = responseText(finalResponse) || fullText || '(无文本回复)';
        const elapsed = Date.now() - currentRun.started;
        if (window.AIConversationStore) {
            window.AIConversationStore.commit();
            emit('aiagent:conversations-changed', {});
        }
        setStatus('connected', '请求成功');
        emit('aiagent:done', { elapsedMs: elapsed, text: answer });
        return { ok: true, text: answer, elapsedMs: elapsed };
    } catch (e) {
        const aborted = !!(e && (e.name === 'AbortError' || (currentRun && currentRun.controller.signal.aborted)));
        if (aborted) {
            emit('aiagent:aborted', {});
            setStatus(status.state === 'connected' ? 'connected' : 'disconnected', '已停止生成');
            return { ok: false, aborted: true };
        }
        const reason = normalizeError(e);
        console.error(LOG, 'run failed:', reason);
        setStatus('disconnected', '请求失败：' + reason);
        emit('aiagent:error', { message: reason });
        return { ok: false, reason };
    } finally {
        window.removeEventListener('aiagent:text-delta', onDelta);
        currentRun = null;
    }
}

function abort() {
    if (currentRun && currentRun.controller) {
        currentRun.controller.abort();
        return true;
    }
    return false;
}

function newSession() {
    if (window.AIConversationStore) window.AIConversationStore.create();
    else window.AIAgentSession.reset();
    session = null;
    inputItems = [];
    resetUsage();
    emit('aiagent:history-cleared', {});
    emit('aiagent:conversations-changed', {});
    return { ok: true };
}

function listConversations() {
    return window.AIConversationStore ? window.AIConversationStore.list() : [];
}

function switchConversation(id) {
    if (!window.AIConversationStore || !window.AIConversationStore.switchTo(id)) {
        return { ok: false, reason: '会话不存在或数据已损坏' };
    }
    session = null;
    inputItems = [];
    emitUsage();
    emit('aiagent:history-cleared', {});
    emit('aiagent:conversations-changed', {});
    return { ok: true };
}

function deleteConversation(id) {
    if (!window.AIConversationStore || !window.AIConversationStore.remove(id)) {
        return { ok: false, reason: '会话不存在或删除失败' };
    }
    session = null;
    inputItems = [];
    emitUsage();
    emit('aiagent:history-cleared', {});
    emit('aiagent:conversations-changed', {});
    return { ok: true };
}

function getRuntimeInfo() {
    return {
        ready: !!client,
        protocol: 'responses',
        tools: window.AITools ? window.AITools.list().map(t => t.name) : [],
        mediaSources: window.AIMedia ? window.AIMedia.listMediaSources() : [],
        spec: PACKAGE,
        sessionId: null
    };
}

window.addEventListener('storage', (e) => {
    if (!e || (e.key !== 'webrtc_config_updated' && e.key !== 'webrtc_configs')) return;
    client = null;
    lastSuccessAt = 0;
    emitUsage();
    const check = validateConfig(getConfig());
    if (!check.ok) setStatus('disconnected', check.reason);
    else testConnection(true).catch(err => setStatus('disconnected', '探活失败：' + normalizeError(err)));
});

(function initialStatus() {
    if (window.AIConversationStore) window.AIConversationStore.init();
    const check = validateConfig(getConfig());
    if (!check.ok) {
        setStatus('disconnected', check.reason);
        return;
    }
    testConnection().catch(e => setStatus('disconnected', '探活失败：' + normalizeError(e)));
})();

window.AIAgent = {
    init: init,
    send: send,
    abort: abort,
    testConnection: testConnection,
    getStatus: () => Object.assign({}, status),
    getConfig: getConfig,
    getUsage: usageView,
    resetUsage: resetUsage,
    newSession: newSession,
    listConversations: listConversations,
    switchConversation: switchConversation,
    deleteConversation: deleteConversation,
    getRuntimeInfo: getRuntimeInfo,
    isRunning: () => !!currentRun
};
