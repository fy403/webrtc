/**
 * ai_session.js — AI Agent 持久化会话与 UI 聊天记录
 *
 * LocalStorageSession 实现 @openai/agents 的 Session 接口五个方法：
 *   getSessionId / getItems / addItems / popItem / clearSession
 * 内置的 MemorySession 刷新即丢，无法满足「保留历史对话」需求。
 *
 * 另存一份轻量聊天记录 AIChatHistory 供界面重绘；clearSession 会同步清空二者。
 */
(function (global) {
    'use strict';

    const LOG = '[AIAgent][Session]';
    const ITEMS_KEY = 'webrtc_ai_session_items';
    const ID_KEY = 'webrtc_ai_session_id';
    const CHAT_KEY = 'webrtc_ai_chat_history';
    const MAX_ITEMS = 80;   // SDK 历史条目上限，避免上下文无限增长
    const MAX_CHAT = 100;   // UI 气泡上限

    function read(key, fallback) {
        try {
            const raw = localStorage.getItem(key);
            if (!raw) return fallback;
            return JSON.parse(raw);
        } catch (e) {
            console.warn(LOG, '读取存储失败，按空数据处理:', e && e.message);
            return fallback;
        }
    }

    function write(key, value) {
        try {
            localStorage.setItem(key, JSON.stringify(value));
            return true;
        } catch (e) {
            // 超出配额或隐私模式：仅告警，不影响本次对话
            console.warn(LOG, '持久化失败:', e && e.message);
            return false;
        }
    }

    function clone(value) {
        try {
            return JSON.parse(JSON.stringify(value));
        } catch (e) {
            return value;
        }
    }

    function newId() {
        const rand = Math.random().toString(36).slice(2, 10);
        return 'ai_' + Date.now().toString(36) + '_' + rand;
    }

    // ------------------------------------------------------------- UI 聊天记录
    const AIChatHistory = {
        get() {
            const stored = read(CHAT_KEY, null);
            return Array.isArray(stored) ? stored.filter(x => x && typeof x === 'object') : [];
        },
        add(entry) {
            const list = this.get();
            const item = Object.assign({
                id: newId(),
                at: Date.now(),
                role: 'assistant',
                text: '',
                tools: []
            }, entry || {});
            list.push(item);
            const trimmed = list.slice(-MAX_CHAT);
            write(CHAT_KEY, trimmed);
            return item;
        },
        update(id, patch) {
            const list = this.get();
            const idx = list.findIndex(x => x.id === id);
            if (idx < 0) return null;
            list[idx] = Object.assign({}, list[idx], patch || {});
            write(CHAT_KEY, list);
            return list[idx];
        },
        appendTool(id, toolEntry) {
            const list = this.get();
            const idx = list.findIndex(x => x.id === id);
            if (idx < 0) return null;
            const tools = Array.isArray(list[idx].tools) ? list[idx].tools.slice() : [];
            tools.push(toolEntry);
            list[idx].tools = tools.slice(-20);
            write(CHAT_KEY, list);
            return list[idx];
        },
        clear() {
            write(CHAT_KEY, []);
        }
    };

    // --------------------------------------------------------------- Session
    class LocalStorageSession {
        constructor(options) {
            const storedId = read(ID_KEY, '');
            this._id = (options && options.sessionId) || (typeof storedId === 'string' && storedId) || newId();
            write(ID_KEY, this._id);
            const storedItems = read(ITEMS_KEY, null);
            // 异常数据（非数组、脏字段）按空会话恢复
            this._items = Array.isArray(storedItems)
                ? storedItems.filter(x => x && typeof x === 'object')
                : [];
        }

        async getSessionId() {
            return this._id;
        }

        async getItems(limit) {
            const items = clone(this._items);
            if (limit === undefined) return items;
            if (!Number.isFinite(limit) || limit <= 0) return [];
            return items.slice(-Math.floor(limit));
        }

        async addItems(items) {
            if (!Array.isArray(items) || items.length === 0) return;
            this._items = this._items.concat(clone(items));
            if (this._items.length > MAX_ITEMS) {
                this._items = this._items.slice(-MAX_ITEMS);
            }
            write(ITEMS_KEY, this._items);
        }

        async popItem() {
            if (!this._items.length) return undefined;
            const item = clone(this._items[this._items.length - 1]);
            this._items = this._items.slice(0, -1);
            write(ITEMS_KEY, this._items);
            return item;
        }

        async clearSession() {
            this._items = [];
            write(ITEMS_KEY, []);
            this._id = newId();
            write(ID_KEY, this._id);
            // 与界面聊天记录同步清空
            AIChatHistory.clear();
            try {
                global.dispatchEvent(new CustomEvent('aiagent:history-cleared'));
            } catch (e) { /* noop */ }
        }
    }

    function create() {
        return new LocalStorageSession();
    }

    function reset() {
        try { localStorage.removeItem(ITEMS_KEY); } catch (e) { /* noop */ }
        try { localStorage.removeItem(ID_KEY); } catch (e) { /* noop */ }
        AIChatHistory.clear();
        return create();
    }

    // --------------------------------------------------------------- 用量存储
    // 上下文用量圆圈的数据源：优先用模型上报的 usage，缺失时按会话文本估算
    const USAGE_KEY = 'webrtc_ai_usage';
    const DEFAULT_USAGE = {
        used: 0,            // 当前上下文占用（tokens）
        inputTokens: 0,     // 最近一次运行累计输入
        outputTokens: 0,    // 最近一次运行累计输出
        cumulative: 0,      // 本次会话累计消耗
        requests: 0,        // 本次会话模型请求数
        source: 'none',     // model | estimate | none
        updatedAt: 0
    };

    function jsonLength(value) {
        try {
            const s = JSON.stringify(value === undefined ? null : value);
            return s ? s.length : 0;
        } catch (e) {
            return 0;
        }
    }

    const AIUsageStore = {
        get() {
            const stored = read(USAGE_KEY, null);
            const out = Object.assign({}, DEFAULT_USAGE, (stored && typeof stored === 'object') ? stored : {});
            // 兼容脏数据：类型不符的字段回落到默认值
            Object.keys(DEFAULT_USAGE).forEach(key => {
                if (typeof out[key] !== typeof DEFAULT_USAGE[key]) out[key] = DEFAULT_USAGE[key];
            });
            return out;
        },
        set(patch) {
            const next = Object.assign(this.get(), patch || {}, { updatedAt: Date.now() });
            write(USAGE_KEY, next);
            return next;
        },
        reset() {
            const next = Object.assign({}, DEFAULT_USAGE, { updatedAt: Date.now() });
            write(USAGE_KEY, next);
            return next;
        },
        // 粗估：系统提示词 + 界面可见的会话文本与工具结果，混合中英文按 3 字符≈1 token
        estimateCharacters(systemPrompt) {
            let chars = String(systemPrompt || '').length;
            AIChatHistory.get().forEach(entry => {
                chars += String(entry.text || '').length;
                (entry.tools || []).forEach(t => {
                    chars += String(t.name || '').length + jsonLength(t.args) + String(t.result || '').length;
                });
            });
            return chars;
        }
    };

    // ------------------------------------------------------------- 多会话管理
    // 单会话时代的三组 key 继续作为「当前会话」的工作区；每个历史会话另存一份快照，
    // 切换时先归档当前、再恢复目标，因此旧的 LocalStorageSession / AIChatHistory
    // / AIUsageStore 完全不用改，且旧版本遗留的单会话历史会自动纳入第一条会话。
    const CONV_INDEX_KEY = 'webrtc_ai_conversations';
    const CONV_CURRENT_KEY = 'webrtc_ai_current_conversation';
    const CONV_PREFIX = 'webrtc_ai_conv_';
    const MAX_CONVERSATIONS = 20;

    function convId() {
        return 'conv_' + Date.now().toString(36) + '_' + Math.random().toString(36).slice(2, 8);
    }

    function readIndex() {
        const raw = read(CONV_INDEX_KEY, null);
        return Array.isArray(raw)
            ? raw.filter(x => x && typeof x === 'object' && typeof x.id === 'string')
            : [];
    }

    function writeIndex(list) {
        write(CONV_INDEX_KEY, list);
    }

    function readCurrentState() {
        return {
            items: read(ITEMS_KEY, []),
            sessionId: read(ID_KEY, ''),
            chat: AIChatHistory.get(),
            usage: AIUsageStore.get()
        };
    }

    function writeCurrentState(data) {
        const d = data || {};
        write(ITEMS_KEY, Array.isArray(d.items) ? d.items : []);
        write(ID_KEY, (typeof d.sessionId === 'string' && d.sessionId) ? d.sessionId : newId());
        write(CHAT_KEY, Array.isArray(d.chat) ? d.chat : []);
        write(USAGE_KEY, (d.usage && typeof d.usage === 'object')
            ? Object.assign({}, DEFAULT_USAGE, d.usage)
            : Object.assign({}, DEFAULT_USAGE));
    }

    function readConvSnapshot(id) {
        const s = read(CONV_PREFIX + id, null);
        return (s && typeof s === 'object') ? s : null;
    }

    function writeConvSnapshot(id, data) {
        write(CONV_PREFIX + id, data || readCurrentState());
    }

    function removeConvSnapshot(id) {
        try { localStorage.removeItem(CONV_PREFIX + id); } catch (e) { /* noop */ }
    }

    function deriveTitle(chat) {
        const first = (chat || []).find(x => x && x.role === 'user' && x.text);
        const text = first ? String(first.text).replace(/\s+/g, ' ').trim() : '';
        if (!text) return '新会话';
        return text.length > 24 ? text.slice(0, 24) + '…' : text;
    }

    const AIConversationStore = {
        init() {
            let id = read(CONV_CURRENT_KEY, '');
            const index = readIndex();
            if (typeof id === 'string' && id && index.some(x => x.id === id)) return id;
            // 首次使用或索引异常：把现有单会话数据纳入第一个历史会话，不丢旧历史
            id = convId();
            const state = readCurrentState();
            const meta = {
                id: id,
                title: deriveTitle(state.chat),
                createdAt: Date.now(),
                updatedAt: Date.now(),
                messageCount: state.chat.length
            };
            writeConvSnapshot(id, state);
            writeIndex([meta].concat(index).slice(0, MAX_CONVERSATIONS));
            write(CONV_CURRENT_KEY, id);
            return id;
        },
        currentId() {
            return this.init();
        },
        list() {
            const cur = this.currentId();
            return readIndex()
                .map(x => Object.assign({}, x, { current: x.id === cur }))
                .sort((a, b) => (Number(b.updatedAt) || 0) - (Number(a.updatedAt) || 0));
        },
        // 归档当前工作区为当前会话快照，并刷新列表元数据（标题取首条用户消息）
        commit() {
            const id = this.currentId();
            const state = readCurrentState();
            writeConvSnapshot(id, state);
            const index = readIndex();
            const idx = index.findIndex(x => x.id === id);
            const prev = idx >= 0 ? index[idx] : {};
            const autoTitle = deriveTitle(state.chat);
            const meta = {
                id: id,
                title: (autoTitle === '新会话' && prev.title) ? prev.title : autoTitle,
                createdAt: Number(prev.createdAt) || Date.now(),
                updatedAt: Date.now(),
                messageCount: state.chat.length
            };
            if (idx >= 0) index[idx] = meta;
            else index.unshift(meta);
            writeIndex(index.slice(0, MAX_CONVERSATIONS));
            return meta;
        },
        create() {
            this.commit();   // 先归档当前会话
            const id = convId();
            writeCurrentState({
                items: [],
                sessionId: newId(),
                chat: [],
                usage: Object.assign({}, DEFAULT_USAGE, { updatedAt: Date.now() })
            });
            const index = readIndex();
            index.unshift({
                id: id,
                title: '新会话',
                createdAt: Date.now(),
                updatedAt: Date.now(),
                messageCount: 0
            });
            const kept = index.slice(0, MAX_CONVERSATIONS);
            index.slice(MAX_CONVERSATIONS).forEach(x => removeConvSnapshot(x.id));
            writeIndex(kept);
            write(CONV_CURRENT_KEY, id);
            writeConvSnapshot(id, readCurrentState());
            return id;
        },
        switchTo(id) {
            if (typeof id !== 'string' || !id) return false;
            const index = readIndex();
            if (!index.some(x => x.id === id)) return false;
            const cur = this.currentId();
            if (id === cur) return true;
            this.commit();
            const snapshot = readConvSnapshot(id);
            if (!snapshot) return false;
            writeCurrentState(snapshot);
            write(CONV_CURRENT_KEY, id);
            return true;
        },
        // 读取指定会话的完整快照（当前会话先归档，保证拿到最新对话）
        snapshot(id) {
            if (typeof id !== 'string' || !id) return null;
            if (id === this.currentId()) this.commit();
            const s = readConvSnapshot(id);
            if (!s) return null;
            const meta = readIndex().find(x => x.id === id) || {};
            return Object.assign({}, s, {
                title: meta.title || '新会话',
                updatedAt: meta.updatedAt || 0,
                messageCount: meta.messageCount || ((s.chat || []).length)
            });
        },
        // 永久删除会话（快照 + 索引）。删除当前会话时自动切到最近的一条；
        // 若删的是最后一条则新建空会话，始终保留一个可用工作区。
        remove(id) {
            if (typeof id !== 'string' || !id) return false;
            const cur = this.currentId();
            const index = readIndex();
            if (!index.some(x => x.id === id)) return false;

            const wasCurrent = id === cur;
            const rest = index.filter(x => x.id !== id);
            removeConvSnapshot(id);
            writeIndex(rest);

            if (wasCurrent) {
                // 当前会话已删，绝不能再 commit（否则会把删除的数据写回）
                const next = rest.slice()
                    .sort((a, b) => (Number(b.updatedAt) || 0) - (Number(a.updatedAt) || 0))[0];
                if (next) {
                    const snapshot = readConvSnapshot(next.id);
                    if (snapshot) {
                        writeCurrentState(snapshot);
                        write(CONV_CURRENT_KEY, next.id);
                        return true;
                    }
                }
                const freshId = convId();
                writeCurrentState({
                    items: [],
                    sessionId: newId(),
                    chat: [],
                    usage: Object.assign({}, DEFAULT_USAGE, { updatedAt: Date.now() })
                });
                writeIndex([{
                    id: freshId,
                    title: '新会话',
                    createdAt: Date.now(),
                    updatedAt: Date.now(),
                    messageCount: 0
                }]);
                write(CONV_CURRENT_KEY, freshId);
                writeConvSnapshot(freshId, readCurrentState());
            }
            return true;
        }
    };

    global.AIAgentSession = {
        create: create,
        reset: reset,
        LocalStorageSession: LocalStorageSession,
        keys: {
            items: ITEMS_KEY, id: ID_KEY, chat: CHAT_KEY, usage: USAGE_KEY,
            conversations: CONV_INDEX_KEY, currentConversation: CONV_CURRENT_KEY
        }
    };
    global.AIChatHistory = AIChatHistory;
    global.AIUsageStore = AIUsageStore;
    global.AIConversationStore = AIConversationStore;
})(window);
