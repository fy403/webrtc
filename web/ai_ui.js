/**
 * ai_ui.js — AI Agent 界面控制器
 *
 * 纯 Classic Script，挂到 window.AIUI。挂载点由 index.html 提供 #aiAgentRoot。
 * 所有动态文本一律 textContent，静态骨架使用不含任何外部数据的字面量模板。
 */
(function (global) {
    'use strict';

    const LOG = '[AIAgent][UI]';
    const STATE_LABEL = {
        disconnected: '断开',
        busy: '连接中',
        connected: '已连接'
    };

    let root = null;
    let dock = null;
    let panel = null;
    let messages = null;
    let input = null;
    let sendBtn = null;
    let stopBtn = null;
    let tip = null;
    let statusBar = null;
    let modelLabel = null;
    let confirmBox = null;
    let confirmTitle = null;
    let confirmMessage = null;
    let confirmYes = null;
    let confirmNo = null;
    let usageRing = null;
    let usageProgress = null;
    let usageDetail = null;
    let convList = null;
    let convSelectAll = null;

    const USAGE_CIRCUMFERENCE = 2 * Math.PI * 14;   // 圆环 r=14 的周长

    let activeBubble = null;       // 当前流式助手气泡
    let activeHistoryId = null;    // 当前助手消息在 AIChatHistory 中的 id
    let activeText = '';
    const toolCards = new Map();   // 工具名 -> 最近一张卡片 DOM
    let initialized = false;

    function formatBytes(n) {
        const v = Number(n) || 0;
        if (v < 1024) return v + ' B';
        if (v < 1024 * 1024) return (v / 1024).toFixed(1) + ' KB';
        return (v / 1024 / 1024).toFixed(2) + ' MB';
    }

    function truncate(text, max) {
        const s = String(text == null ? '' : text);
        return s.length > max ? s.slice(0, max) + '…' : s;
    }

    function safeJson(value) {
        try {
            const s = JSON.stringify(value === undefined ? null : value);
            return s === undefined ? '' : truncate(s, 400);
        } catch (e) {
            return '[无法序列化]';
        }
    }

    function cfg() {
        try {
            return global.ConfigManager.getAgentConfig();
        } catch (e) {
            return {};
        }
    }

    // ------------------------------------------------------------------ DOM
    const TEMPLATE = [
        '<div class="ai-dock" id="aiDock" data-state="disconnected">',
        '  <button class="ai-dock-btn" id="aiDockBtn" type="button" aria-label="打开 AI Agent">',
        '    <svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.8" stroke-linecap="round" stroke-linejoin="round">',
        '      <path d="M12 2.6l2.05 5.35L19.4 10l-5.35 2.05L12 17.4l-2.05-5.35L4.6 10l5.35-2.05L12 2.6z"/>',
        '      <path d="M18.6 16.4l.72 1.88 1.88.72-1.88.72-.72 1.88-.72-1.88-1.88-.72 1.88-.72.72-1.88z"/>',
        '      <circle cx="5.4" cy="18.2" r="1.1"/>',
        '    </svg>',
        '    <span class="ai-dock-halo"></span>',
        '  </button>',
        '  <div class="ai-dock-tip" id="aiDockTip"></div>',
        '</div>',
        '<div class="ai-panel" id="aiPanel" hidden>',
        '  <div class="ai-panel-glow"></div>',
        '  <div class="ai-panel-header" id="aiPanelHeader">',
        '    <div class="ai-panel-heading">',
        '      <span class="ai-status-dot"></span>',
        '      <span class="ai-panel-title">AI AGENT</span>',
        '      <span class="ai-panel-model" id="aiPanelModel">--</span>',
        '    </div>',
        '    <div class="ai-panel-actions">',
        '      <button class="ai-icon-btn ai-history-btn" type="button" data-action="history" title="历史会话列表" aria-label="历史会话列表">',
        '        <svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2" stroke-linecap="round" stroke-linejoin="round">',
        '          <path d="M3 12a9 9 0 1 0 3-6.7L3 8"/>',
        '          <path d="M3 3v5h5"/>',
        '          <path d="M12 7v5l3 2"/>',
        '        </svg>',
        '      </button>',
        '      <button class="ai-icon-btn ai-share-btn" type="button" data-action="share" title="分享当前会话（复制全部对话到剪贴板）" aria-label="分享当前会话">',
        '        <svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2" stroke-linecap="round" stroke-linejoin="round">',
        '          <circle cx="18" cy="5" r="3"/><circle cx="6" cy="12" r="3"/><circle cx="18" cy="19" r="3"/>',
        '          <path d="M8.6 10.5l6.8-4M8.6 13.5l6.8 4"/>',
        '        </svg>',
        '      </button>',
        '      <button class="ai-new-btn" type="button" data-action="new" title="新建会话">＋</button>',
        '      <button class="ai-icon-btn" type="button" data-action="config" title="打开配置">⚙</button>',
        '      <button class="ai-icon-btn" type="button" data-action="close" title="关闭">×</button>',
        '    </div>',
        '  </div>',
        '  <div class="ai-conv-list" id="aiConvList" hidden></div>',
        '  <div class="ai-panel-status" id="aiPanelStatus">初始化中…</div>',
        '  <div class="ai-messages" id="aiMessages"></div>',
        '  <div class="ai-confirm" id="aiConfirm" hidden>',
        '    <div class="ai-confirm-title" id="aiConfirmTitle"></div>',
        '    <div class="ai-confirm-message" id="aiConfirmMessage"></div>',
        '    <div class="ai-confirm-actions">',
        '      <button class="ai-btn ai-btn-ghost" type="button" id="aiConfirmNo">取消</button>',
        '      <button class="ai-btn ai-btn-warn" type="button" id="aiConfirmYes">下发</button>',
        '    </div>',
        '  </div>',
        '  <div class="ai-input-area">',
        '    <textarea class="ai-input" id="aiInput" rows="2" placeholder="描述你的需求，例如：抓一张当前画面截图…"></textarea>',
        '    <div class="ai-input-actions" id="aiInputActions">',
        '      <button class="ai-usage-ring" id="aiUsageRing" type="button" title="上下文用量详情" aria-label="上下文用量详情">',
        '        <svg viewBox="0 0 36 36" aria-hidden="true">',
        '          <circle class="ai-usage-track" cx="18" cy="18" r="14"></circle>',
        '          <circle class="ai-usage-progress" id="aiUsageProgress" cx="18" cy="18" r="14"></circle>',
        '        </svg>',
        '      </button>',
        '      <span class="ai-input-hint">Enter 发送 · Shift+Enter 换行</span>',
        '      <button class="ai-btn ai-btn-ghost" type="button" id="aiStopBtn" hidden>停止生成</button>',
        '      <button class="ai-btn ai-btn-primary" type="button" id="aiSendBtn">发送</button>',
        '      <div class="ai-usage-detail" id="aiUsageDetail" hidden></div>',
        '    </div>',
        '  </div>',
        '</div>'
    ].join('\n');

    function buildDOM() {
        root = document.getElementById('aiAgentRoot');
        if (!root) {
            root = document.createElement('div');
            root.id = 'aiAgentRoot';
            document.body.appendChild(root);
        }
        root.innerHTML = TEMPLATE;   // 纯静态字面量，不含任何动态数据

        dock = document.getElementById('aiDock');
        panel = document.getElementById('aiPanel');
        messages = document.getElementById('aiMessages');
        input = document.getElementById('aiInput');
        sendBtn = document.getElementById('aiSendBtn');
        stopBtn = document.getElementById('aiStopBtn');
        tip = document.getElementById('aiDockTip');
        statusBar = document.getElementById('aiPanelStatus');
        modelLabel = document.getElementById('aiPanelModel');
        confirmBox = document.getElementById('aiConfirm');
        confirmTitle = document.getElementById('aiConfirmTitle');
        confirmMessage = document.getElementById('aiConfirmMessage');
        confirmYes = document.getElementById('aiConfirmYes');
        confirmNo = document.getElementById('aiConfirmNo');
        usageRing = document.getElementById('aiUsageRing');
        usageProgress = document.getElementById('aiUsageProgress');
        usageDetail = document.getElementById('aiUsageDetail');
        convList = document.getElementById('aiConvList');
    }

    // ------------------------------------------------------------ 状态与可见性
    function renderStatus(s) {
        if (!dock) return;
        const state = (s && s.state) || 'disconnected';
        const reason = (s && s.reason) || '';
        dock.dataset.state = state;
        panel.dataset.state = state;
        dock.title = '[' + (STATE_LABEL[state] || state) + '] ' + reason;
        tip.textContent = '[' + (STATE_LABEL[state] || state) + '] ' + truncate(reason, 90);
        statusBar.textContent = (STATE_LABEL[state] || state) + (reason ? ' · ' + truncate(reason, 120) : '');
        renderModelLabel();
    }

    function renderModelLabel() {
        if (!modelLabel) return;
        const c = cfg();
        modelLabel.textContent = c.model || '--';
    }

    function applyVisibility() {
        if (!initialized || !root) return;
        let visible = true;
        try {
            const c = cfg();
            const vis = global.ConfigManager.getUIVisibility() || {};
            visible = c.enabled !== false && vis.aiAgent !== false;
        } catch (e) { /* 保持显示 */ }
        root.style.display = visible ? '' : 'none';
        if (!visible) closePanel();
    }

    // ------------------------------------------------------------ 上下文用量
    function formatTokens(n) {
        const v = Math.max(0, Number(n) || 0);
        if (v < 1000) return String(Math.round(v));
        if (v < 1000000) return (v / 1000).toFixed(1) + 'K';
        return (v / 1000000).toFixed(2) + 'M';
    }

    function usageSourceLabel(source) {
        if (source === 'model') return '模型上报 usage';
        if (source === 'estimate') return '本地文本估算（服务未上报 usage）';
        return '暂无用量数据';
    }

    function renderUsageDetail(u, pctText) {
        if (!usageDetail) return;
        usageDetail.textContent = '';
        const title = document.createElement('div');
        title.className = 'ai-usage-detail-title';
        title.textContent = '上下文用量管理';
        usageDetail.appendChild(title);
        const rows = [
            ['上下文占用', pctText + ' · ' + formatTokens(u.used) + ' / ' + formatTokens(u.limit)],
            ['本轮输入 / 输出', formatTokens(u.inputTokens) + ' / ' + formatTokens(u.outputTokens)],
            ['会话累计消耗', formatTokens(u.cumulative)],
            ['模型请求数', String(u.requests || 0)],
            ['统计来源', usageSourceLabel(u.source)],
            ['上限设置', '配置页 → AI Agent → 上下文窗口上限']
        ];
        rows.forEach(pair => {
            const row = document.createElement('div');
            row.className = 'ai-usage-detail-row';
            const key = document.createElement('span');
            key.className = 'ai-usage-detail-key';
            key.textContent = pair[0];
            const val = document.createElement('span');
            val.className = 'ai-usage-detail-val';
            val.textContent = pair[1];
            row.appendChild(key);
            row.appendChild(val);
            usageDetail.appendChild(row);
        });
        const btn = document.createElement('button');
        btn.className = 'ai-btn ai-btn-ghost ai-usage-detail-btn';
        btn.type = 'button';
        btn.textContent = '新建会话（释放上下文）';
        btn.addEventListener('click', () => {
            usageDetail.hidden = true;
            doNewSession();
        });
        usageDetail.appendChild(btn);
    }

    function renderUsage(u) {
        if (!usageProgress || !usageRing) return;
        const data = u || {};
        const limit = Math.max(1, Number(data.limit) || 960000);
        const used = Math.max(0, Number(data.used) || 0);
        const ratio = used / limit;
        const pctText = (ratio * 100).toFixed(1) + '%';
        const filled = Math.min(1, Math.max(0, ratio));
        usageProgress.style.strokeDasharray = USAGE_CIRCUMFERENCE.toFixed(2);
        usageProgress.style.strokeDashoffset = (USAGE_CIRCUMFERENCE * (1 - filled)).toFixed(2);
        // 默认只显示圆环，百分比与用量明细放在点击后的详情浮层里
        usageRing.dataset.level = ratio >= 0.8 ? 'high' : (ratio >= 0.5 ? 'mid' : 'low');
        usageRing.title = pctText + ' · 点击查看用量详情';
        renderUsageDetail(data, pctText);
    }

    // ------------------------------------------------------------ 历史会话列表
    // 勾选的会话 id（默认全选；新增会话自动勾选，删除后自动移除）
    const selectedConvIds = new Set();

    function formatConvTime(ts) {
        const d = new Date(Number(ts) || Date.now());
        const pad = (n) => String(n).padStart(2, '0');
        return pad(d.getMonth() + 1) + '-' + pad(d.getDate()) + ' ' +
            pad(d.getHours()) + ':' + pad(d.getMinutes());
    }

    function syncSelectAll(list) {
        if (!convSelectAll) return;
        const ids = list.map(x => x.id);
        convSelectAll.checked = ids.length > 0 && ids.every(id => selectedConvIds.has(id));
        convSelectAll.indeterminate = !convSelectAll.checked && ids.some(id => selectedConvIds.has(id));
    }

    function renderConversationList() {
        if (!convList) return;
        convList.textContent = '';
        const list = (global.AIAgent && global.AIAgent.listConversations)
            ? global.AIAgent.listConversations() : [];

        // 默认全选：首次出现或新会话自动加入，已删除的移出
        const ids = list.map(x => x.id);
        ids.forEach(id => { if (!selectedConvIds.has(id)) selectedConvIds.add(id); });
        Array.from(selectedConvIds).forEach(id => {
            if (ids.indexOf(id) < 0) selectedConvIds.delete(id);
        });

        const head = document.createElement('div');
        head.className = 'ai-conv-head';
        const label = document.createElement('label');
        label.className = 'ai-conv-select-all';
        convSelectAll = document.createElement('input');
        convSelectAll.type = 'checkbox';
        convSelectAll.checked = ids.length > 0 && ids.every(id => selectedConvIds.has(id));
        convSelectAll.addEventListener('change', () => {
            ids.forEach(id => {
                if (convSelectAll.checked) selectedConvIds.add(id);
                else selectedConvIds.delete(id);
            });
            renderConversationList();
        });
        const labelText = document.createElement('span');
        labelText.textContent = '全选';
        label.appendChild(convSelectAll);
        label.appendChild(labelText);
        head.appendChild(label);

        const shareBtn = document.createElement('button');
        shareBtn.type = 'button';
        shareBtn.className = 'ai-conv-share';
        shareBtn.textContent = '分享';
        shareBtn.addEventListener('click', (e) => {
            e.stopPropagation();
            shareConversations();
        });
        head.appendChild(shareBtn);

        const count = document.createElement('span');
        count.className = 'ai-conv-count';
        count.textContent = '历史会话 · ' + ids.length;
        head.appendChild(count);
        convList.appendChild(head);

        if (!list.length) {
            const empty = document.createElement('div');
            empty.className = 'ai-conv-empty';
            empty.textContent = '暂无历史会话';
            convList.appendChild(empty);
            return;
        }
        list.forEach(conv => {
            const title = conv.title || '新会话';
            const row = document.createElement('div');
            row.className = 'ai-conv-item' + (conv.current ? ' is-current' : '');

            const pick = document.createElement('input');
            pick.type = 'checkbox';
            pick.className = 'ai-conv-pick';
            pick.checked = selectedConvIds.has(conv.id);
            pick.setAttribute('aria-label', '选择会话：' + title);
            pick.addEventListener('change', (e) => {
                e.stopPropagation();
                if (pick.checked) selectedConvIds.add(conv.id);
                else selectedConvIds.delete(conv.id);
                syncSelectAll(list);
            });

            const open = document.createElement('button');
            open.type = 'button';
            open.className = 'ai-conv-open';
            const name = document.createElement('span');
            name.className = 'ai-conv-name';
            name.textContent = title;
            const meta = document.createElement('span');
            meta.className = 'ai-conv-meta';
            meta.textContent = (conv.messageCount || 0) + ' 条 · ' + formatConvTime(conv.updatedAt);
            open.appendChild(name);
            open.appendChild(meta);
            open.addEventListener('click', () => {
                if (global.AIAgent && global.AIAgent.switchConversation) {
                    global.AIAgent.switchConversation(conv.id);
                }
                convList.hidden = true;
            });

            const del = document.createElement('button');
            del.type = 'button';
            del.className = 'ai-conv-delete';
            del.title = '删除会话';
            del.setAttribute('aria-label', '删除会话：' + title);
            del.textContent = '×';
            del.addEventListener('click', (e) => {
                // 删除会重绘列表，旧节点会脱离 DOM；阻止冒泡以免被「点外部收起」误判
                e.stopPropagation();
                if (global.AIAgent && global.AIAgent.deleteConversation) {
                    const r = global.AIAgent.deleteConversation(conv.id);
                    if (r && r.ok) addSystem('已删除会话「' + title + '」。');
                }
                renderConversationList();
            });

            row.appendChild(pick);
            row.appendChild(open);
            row.appendChild(del);
            convList.appendChild(row);
        });
    }

    // 把勾选会话的完整对话记录复制到剪贴板（Markdown 文本）
    async function shareConversations() {
        if (!selectedConvIds.size) {
            addSystem('请先勾选要分享的会话。');
            return;
        }
        const store = global.AIConversationStore;
        if (!store) {
            addSystem('分享失败：会话存储不可用。');
            return;
        }
        const chunks = [];
        const lines = ['# AI 对话记录导出', ''];
        const list = (global.AIAgent && global.AIAgent.listConversations)
            ? global.AIAgent.listConversations() : [];
        list.forEach(conv => {
            if (!selectedConvIds.has(conv.id)) return;
            const snap = store.snapshot(conv.id);
            if (!snap) return;
            chunks.push(snap);
            const title = conv.title || snap.title || '新会话';
            lines.push('## ' + title, '');
            lines.push('> 更新：' + formatConvTime(conv.updatedAt) + ' · ' +
                ((snap.chat || []).length) + ' 条消息', '');
            (snap.chat || []).forEach(msg => {
                const role = msg.role === 'user' ? '用户' : (msg.role === 'assistant' ? '助手' : '系统');
                lines.push('**' + role + '**：' + String(msg.text == null ? '' : msg.text).trim(), '');
                (msg.tools || []).forEach(t => {
                    lines.push('- 工具调用：`' + String(t.name || 'tool') + '`' +
                        (t.result ? ' → ' + truncate(String(t.result), 200) : ''));
                });
                if ((msg.tools || []).length) lines.push('');
            });
            lines.push('---', '');
        });
        if (!chunks.length) {
            addSystem('分享失败：选中的会话没有可导出的内容。');
            return;
        }
        const text = lines.join('\n').trim() + '\n';
        let ok = false;
        try {
            if (global.navigator && navigator.clipboard && navigator.clipboard.writeText) {
                await navigator.clipboard.writeText(text);
                ok = true;
            }
        } catch (e) { /* 权限被拒时走兜底 */ }
        if (!ok) {
            // file:// 下 Clipboard API 常被拒，用隐藏 textarea + execCommand 兜底
            try {
                const ta = document.createElement('textarea');
                ta.value = text;
                ta.style.position = 'fixed';
                ta.style.opacity = '0';
                document.body.appendChild(ta);
                ta.select();
                ok = !!(document.execCommand && document.execCommand('copy'));
                document.body.removeChild(ta);
            } catch (e) { ok = false; }
        }
        if (convList) convList.hidden = true;
        addSystem(ok
            ? '已复制 ' + chunks.length + ' 个会话的对话记录到剪贴板。'
            : '复制失败：浏览器拒绝了剪贴板访问，请检查站点权限。');
    }

    function toggleConversationList() {
        if (!convList) return;
        convList.hidden = !convList.hidden;
        if (!convList.hidden) renderConversationList();
    }

    // ------------------------------------------------------------------ 面板
    function openPanel() {
        if (!panel) return;
        panel.hidden = false;
        if (root) root.classList.add('ai-agent-open');
        renderHistory();
        renderModelLabel();
        // 首次打开时懒加载 SDK 并探活；已连接且 60s 内成功过则跳过重复请求
        if (global.AIAgent && typeof global.AIAgent.init === 'function') {
            global.AIAgent.init().catch(e => {
                console.warn(LOG, 'init failed:', e && e.message);
            });
        }
        setTimeout(() => { if (input) input.focus(); }, 30);
    }

    function closePanel() {
        if (panel) panel.hidden = true;
        if (root) root.classList.remove('ai-agent-open');
    }

    function togglePanel() {
        if (!panel) return;
        if (panel.hidden) openPanel();
        else closePanel();
    }

    // ------------------------------------------------------------ Markdown 渲染
    // 全程 DOM API + textContent，不使用 innerHTML；链接只放行 http(s)。
    // 支持标题、有序/无序列表、引用、代码块、粗体/斜体/删除线、行内代码与链接。
    function appendInline(parent, text) {
        const re = /(\*\*[^*]+\*\*|~~[^~]+~~|`[^`]+`|\*[^*\n]+\*|\[[^\]]+\]\([^)]+\))/g;
        let last = 0;
        let m;
        while ((m = re.exec(text)) !== null) {
            if (m.index > last) parent.appendChild(document.createTextNode(text.slice(last, m.index)));
            const token = m[0];
            if (token.indexOf('**') === 0) {
                const el = document.createElement('strong');
                el.textContent = token.slice(2, -2);
                parent.appendChild(el);
            } else if (token.indexOf('~~') === 0) {
                const el = document.createElement('del');
                el.textContent = token.slice(2, -2);
                parent.appendChild(el);
            } else if (token.charAt(0) === '`') {
                const el = document.createElement('code');
                el.textContent = token.slice(1, -1);
                parent.appendChild(el);
            } else if (token.charAt(0) === '*') {
                const el = document.createElement('em');
                el.textContent = token.slice(1, -1);
                parent.appendChild(el);
            } else if (token.charAt(0) === '[') {
                const parts = /^\[([^\]]+)\]\(([^)]+)\)$/.exec(token);
                if (parts && /^https?:\/\//i.test(parts[2].trim())) {
                    const a = document.createElement('a');
                    a.href = parts[2].trim();
                    a.textContent = parts[1];
                    a.target = '_blank';
                    a.rel = 'noopener noreferrer';
                    parent.appendChild(a);
                } else {
                    parent.appendChild(document.createTextNode(token));
                }
            }
            last = m.index + token.length;
        }
        if (last < text.length) parent.appendChild(document.createTextNode(text.slice(last)));
    }

    function renderMarkdown(container, text) {
        container.textContent = '';
        const lines = String(text == null ? '' : text).split('\n');
        let list = null;
        const flushList = () => { list = null; };

        for (let i = 0; i < lines.length; i++) {
            const line = lines[i];
            const trimmed = line.trim();

            if (/^```/.test(trimmed)) {
                flushList();
                const pre = document.createElement('pre');
                const code = document.createElement('code');
                const buf = [];
                i++;
                while (i < lines.length && !/^```/.test(lines[i].trim())) {
                    buf.push(lines[i]);
                    i++;
                }
                code.textContent = buf.join('\n');
                pre.appendChild(code);
                container.appendChild(pre);
                continue;
            }

            const hm = /^(#{1,6})\s+(.*)$/.exec(line);
            if (hm) {
                flushList();
                const h = document.createElement('h' + Math.min(6, hm[1].length));
                appendInline(h, hm[2]);
                container.appendChild(h);
                continue;
            }

            const um = /^\s*[-*+]\s+(.*)$/.exec(line);
            if (um) {
                if (!list || list.tagName !== 'UL') {
                    list = document.createElement('ul');
                    container.appendChild(list);
                }
                const li = document.createElement('li');
                appendInline(li, um[1]);
                list.appendChild(li);
                continue;
            }

            const om = /^\s*\d+[.)]\s+(.*)$/.exec(line);
            if (om) {
                if (!list || list.tagName !== 'OL') {
                    list = document.createElement('ol');
                    container.appendChild(list);
                }
                const li = document.createElement('li');
                appendInline(li, om[1]);
                list.appendChild(li);
                continue;
            }

            const qm = /^>\s?(.*)$/.exec(line);
            if (qm) {
                flushList();
                const q = document.createElement('blockquote');
                appendInline(q, qm[1]);
                container.appendChild(q);
                continue;
            }

            if (!trimmed) { flushList(); continue; }

            flushList();
            const p = document.createElement('p');
            appendInline(p, line);
            container.appendChild(p);
        }
    }

    // ------------------------------------------------------------------ 消息
    function makeMessageEl(role, text) {
        const el = document.createElement('div');
        el.className = 'ai-msg ai-msg-' + role;
        const bubble = document.createElement('div');
        bubble.className = 'ai-bubble';
        if (role === 'assistant') renderMarkdown(bubble, text);
        else bubble.textContent = String(text == null ? '' : text);
        el.appendChild(bubble);
        return el;
    }

    function scrollToBottom() {
        if (!messages) return;
        messages.scrollTop = messages.scrollHeight;
    }

    function addSystem(text) {
        if (!messages) return;
        messages.appendChild(makeMessageEl('system', text));
        scrollToBottom();
    }

    function addEmptyState() {
        if (!messages) return;
        const empty = document.createElement('div');
        empty.className = 'ai-empty';
        const title = document.createElement('div');
        title.className = 'ai-empty-title';
        title.textContent = 'AI AGENT';
        const sub = document.createElement('div');
        sub.className = 'ai-empty-sub';
        sub.textContent = '基于 OpenAI 兼容协议的遥控车助手，可以读取音视频通道并下发控制命令。';
        const list = document.createElement('ul');
        list.className = 'ai-empty-list';
        [
            '「抓一张当前画面截图，看看前方有什么」',
            '「录 3 秒音频 / 视频片段」',
            '「把 16 通道全部回中，停车」',
            'Shell 命令会先弹出二次确认；控制帧直接下发。'
        ].forEach(t => {
            const li = document.createElement('li');
            li.textContent = t;
            list.appendChild(li);
        });
        empty.appendChild(title);
        empty.appendChild(sub);
        empty.appendChild(list);
        messages.appendChild(empty);
    }

    // 工具调用默认只显示「图标 + 简要名称 + 状态」；参数、结果与附件收进详情，点击展开
    function createToolCard(entry) {
        const name = entry.name || 'tool';
        const card = document.createElement('div');
        card.className = 'ai-tool-card';
        card.dataset.status = entry.status || 'running';

        const head = document.createElement('button');
        head.type = 'button';
        head.className = 'ai-tool-head';
        head.title = '点击查看工具详情';
        const icon = document.createElement('span');
        icon.className = 'ai-tool-icon';
        icon.textContent = '⚙';
        const label = document.createElement('span');
        label.className = 'ai-tool-name';
        label.textContent = name;
        const state = document.createElement('span');
        state.className = 'ai-tool-state';
        state.textContent = entry.status === 'done' ? '完成' : (entry.status === 'error' ? '失败' : '执行中');
        head.appendChild(icon);
        head.appendChild(label);
        head.appendChild(state);
        card.appendChild(head);

        const detail = document.createElement('div');
        detail.className = 'ai-tool-detail';
        detail.hidden = true;
        if (entry.args !== undefined && entry.args !== null) {
            const args = document.createElement('div');
            args.className = 'ai-tool-args';
            args.textContent = safeJson(entry.args);
            detail.appendChild(args);
        }
        if (entry.result) {
            const result = document.createElement('div');
            result.className = 'ai-tool-result';
            result.textContent = String(entry.result);
            detail.appendChild(result);
        }
        card.appendChild(detail);

        head.addEventListener('click', (e) => {
            e.stopPropagation();
            detail.hidden = !detail.hidden;
            card.classList.toggle('is-expanded', !detail.hidden);
        });
        return card;
    }

    function renderAttachment(container, att) {
        if (!container || !att || !att.url) return;
        const url = String(att.url);
        // 仅允许我们自产的 blob: 与 data:image/，阻断任何外部/伪协议 URL（XSS）
        const safe = url.indexOf('blob:') === 0 || url.indexOf('data:image/') === 0;
        if (!safe) {
            console.warn(LOG, '拒绝渲染不安全的附件 URL');
            return;
        }
        const wrap = document.createElement('div');
        wrap.className = 'ai-attachment';
        let media = null;
        if (att.kind === 'image') {
            media = document.createElement('img');
            media.alt = att.fileName || '视频截图';
            media.loading = 'lazy';
        } else if (att.kind === 'audio') {
            media = document.createElement('audio');
            media.controls = true;
        } else if (att.kind === 'video') {
            media = document.createElement('video');
            media.controls = true;
            media.preload = 'metadata';
        }
        if (media) {
            media.src = url;
            wrap.appendChild(media);
        }
        const link = document.createElement('a');
        link.className = 'ai-attachment-link';
        link.href = url;
        link.download = att.fileName || 'attachment';
        link.textContent = '⤓ ' + (att.fileName || '下载') + ' · ' + formatBytes(att.bytes);
        wrap.appendChild(link);
        container.appendChild(wrap);
    }

    function renderHistory() {
        if (!messages) return;
        messages.textContent = '';
        activeBubble = null;
        activeHistoryId = null;
        toolCards.clear();
        const list = global.AIChatHistory ? global.AIChatHistory.get() : [];
        if (!list.length) {
            addEmptyState();
            return;
        }
        list.forEach(entry => {
            const el = makeMessageEl(entry.role, entry.text);
            const tools = entry.tools || [];
            if (entry.role === 'assistant' && tools.length) {
                const bubble = el.querySelector('.ai-bubble');
                const toolList = document.createElement('div');
                toolList.className = 'ai-tool-list';
                tools.forEach(t => toolList.appendChild(createToolCard(t)));
                el.insertBefore(toolList, bubble);
            }
            messages.appendChild(el);
        });
        scrollToBottom();
    }

    function beginAssistant() {
        if (!messages) return null;
        const empty = messages.querySelector('.ai-empty');
        if (empty) empty.remove();
        const el = makeMessageEl('assistant', '');
        const bubble = el.querySelector('.ai-bubble');
        bubble.classList.add('ai-streaming');
        // 顺序：工具调用 chips（详情/附件在各自 chip 内） → 助手回复
        const toolList = document.createElement('div');
        toolList.className = 'ai-tool-list';
        el.insertBefore(toolList, bubble);
        messages.appendChild(el);
        activeBubble = bubble;
        activeText = '';
        const record = global.AIChatHistory
            ? global.AIChatHistory.add({ role: 'assistant', text: '', tools: [] })
            : null;
        activeHistoryId = record ? record.id : null;
        return el;
    }

    function appendDelta(delta) {
        if (!activeBubble) beginAssistant();
        activeText += String(delta || '');
        if (activeBubble) renderMarkdown(activeBubble, activeText);
        scrollToBottom();
    }

    function finishAssistant(text) {
        const finalText = typeof text === 'string' ? text : activeText;
        if (activeBubble) {
            if (finalText) renderMarkdown(activeBubble, finalText);
            else activeBubble.textContent = '(无文本回复)';
            activeBubble.classList.remove('ai-streaming');
        }
        if (activeHistoryId && global.AIChatHistory) {
            global.AIChatHistory.update(activeHistoryId, { text: finalText });
        }
        activeBubble = null;
        activeHistoryId = null;
        activeText = '';
        toolCards.clear();
        scrollToBottom();
    }

    function updateLastTool(name, patch, callId) {
        if (!activeHistoryId || !global.AIChatHistory) return;
        const list = global.AIChatHistory.get();
        const entry = list.find(x => x.id === activeHistoryId);
        if (!entry) return;
        const tools = Array.isArray(entry.tools) ? entry.tools.slice() : [];
        let idx = -1;
        if (callId) idx = tools.findIndex(t => t && t.callId === callId);
        if (idx < 0) {
            // 回退：最后一个同名且仍未完成的条目
            for (let i = tools.length - 1; i >= 0; i--) {
                if (tools[i].name === name && tools[i].status !== 'done') { idx = i; break; }
            }
        }
        if (idx >= 0) {
            tools[idx] = Object.assign({}, tools[idx], patch);
        }
        global.AIChatHistory.update(activeHistoryId, { tools: tools });
    }

    function onToolCall(detail) {
        if (!messages) return;
        if (!activeBubble) beginAssistant();
        const entry = { name: detail.name || 'tool', args: detail.args, status: 'running' };
        if (detail.callId) entry.callId = detail.callId;
        const card = createToolCard(entry);
        // 挂到助手气泡之前的工具列表，多个 function call 并列显示
        const parent = activeBubble ? activeBubble.parentElement : null;
        const list = parent ? parent.querySelector('.ai-tool-list') : null;
        if (list) list.appendChild(card);
        else if (parent) parent.insertBefore(card, activeBubble);
        else messages.appendChild(card);
        // 用 callId 作 key，避免同名工具多次调用时卡片引用互相覆盖
        const cardKey = detail.callId || ('auto:' + entry.name + ':' + Date.now());
        card.dataset.callKey = cardKey;
        toolCards.set(cardKey, card);
        if (global.AIChatHistory) {
            const record = global.AIChatHistory.appendTool(activeHistoryId, entry);
            if (!record) global.AIChatHistory.add({ role: 'system', text: '调用工具：' + entry.name });
        }
        scrollToBottom();
    }

    function onToolOutput(detail) {
        const name = detail.name || 'tool';
        const cardKey = detail.callId || ('auto:' + name);
        let card = toolCards.get(cardKey);
        if (!card && detail.callId) {
            // 兼容事件顺序异常：按 callKey 在当前消息里找
            card = messages ? messages.querySelector('.ai-tool-card[data-call-key="' + CSS.escape(detail.callId) + '"]') : null;
        }
        if (!card) {
            // 最后回退：最后一同名且仍在执行的卡片
            const all = messages ? [...messages.querySelectorAll('.ai-tool-card')].reverse() : [];
            card = all.find(c => c.dataset.status === 'running' &&
                c.querySelector('.ai-tool-name') && c.querySelector('.ai-tool-name').textContent === name) || null;
        }
        const summary = truncate(String(detail.output == null ? '' : detail.output), 500);
        if (card) {
            card.dataset.status = 'done';
            const state = card.querySelector('.ai-tool-state');
            if (state) state.textContent = '完成';
            // 结果摘要写入该工具自己的折叠详情
            const detail = card.querySelector('.ai-tool-detail');
            if (detail) {
                let result = detail.querySelector('.ai-tool-result');
                if (!result) {
                    result = document.createElement('div');
                    result.className = 'ai-tool-result';
                    detail.appendChild(result);
                }
                result.textContent = summary;
            }
        }
        updateLastTool(name, { status: 'done', result: summary }, detail.callId);
        scrollToBottom();
    }

    function onAttachment(detail) {
        const att = detail && detail.attachment;
        if (!att) return;
        // 附件只放进对应工具 chip 的折叠详情，不在对话流里单独铺开
        const name = detail.toolName;
        let card = detail.callId ? toolCards.get(detail.callId) : null;
        if (!card && detail.callId && messages) {
            card = messages.querySelector('.ai-tool-card[data-call-key="' + CSS.escape(detail.callId) + '"]');
        }
        if (!card) {
            const all = messages ? [...messages.querySelectorAll('.ai-tool-card')].reverse() : [];
            card = all.find(c => c.querySelector('.ai-tool-name') &&
                c.querySelector('.ai-tool-name').textContent === name) || (all.length ? all[0] : null);
        }
        const box = card ? card.querySelector('.ai-tool-detail') : null;
        if (box) renderAttachment(box, att);
        scrollToBottom();
    }

    // ------------------------------------------------------------ 分享会话
    function formatConversation() {
        const list = global.AIChatHistory ? global.AIChatHistory.get() : [];
        if (!list.length) return '';
        const lines = [];
        const title = (global.AIConversationStore && global.AIAgent && global.AIAgent.listConversations)
            ? (global.AIAgent.listConversations().find(x => x.current) || {}).title : null;
        lines.push('# AI Agent 会话记录');
        if (title) lines.push('', '会话：' + title);
        lines.push('导出时间：' + new Date().toLocaleString(), '');

        const roleLabel = { user: '我', assistant: 'AI', system: '系统' };
        list.forEach(entry => {
            const label = roleLabel[entry.role] || entry.role || '消息';
            const time = entry.at ? new Date(entry.at).toLocaleString() : '';
            lines.push('## ' + label + (time ? ' · ' + time : ''));
            const text = String(entry.text == null ? '' : entry.text).trim();
            if (text) lines.push(text);

            const tools = Array.isArray(entry.tools) ? entry.tools : [];
            tools.forEach(t => {
                if (!t || !t.name) return;
                const status = t.status === 'done' ? '完成' : (t.status === 'error' ? '失败' : '执行中');
                lines.push('', '- 工具：' + t.name + '（' + status + '）');
                if (t.args !== undefined && t.args !== null) {
                    lines.push('  - 参数：' + safeJson(t.args));
                }
                if (t.result) {
                    lines.push('  - 结果：' + String(t.result));
                }
            });
            lines.push('');
        });
        return lines.join('\n').replace(/\n{3,}/g, '\n\n').trim() + '\n';
    }

    async function copyText(text) {
        try {
            if (global.navigator && navigator.clipboard && navigator.clipboard.writeText) {
                await navigator.clipboard.writeText(text);
                return true;
            }
        } catch (e) { /* 走下面的回退 */ }
        try {
            const ta = document.createElement('textarea');
            ta.value = text;
            ta.setAttribute('readonly', '');
            ta.style.position = 'fixed';
            ta.style.left = '-9999px';
            document.body.appendChild(ta);
            ta.select();
            const ok = document.execCommand && document.execCommand('copy');
            document.body.removeChild(ta);
            return !!ok;
        } catch (e) {
            return false;
        }
    }

    async function shareConversation() {
        const text = formatConversation();
        if (!text) {
            addSystem('当前会话没有可分享的对话记录。');
            return;
        }
        const ok = await copyText(text);
        if (ok) addSystem('已复制当前会话的全部对话记录到剪贴板。');
        else addSystem('复制失败：浏览器不允许访问剪贴板，请检查站点权限。');
    }

    // ------------------------------------------------------------ 发送与停止
    function setBusy(busy) {
        if (sendBtn) sendBtn.disabled = !!busy;
        if (stopBtn) stopBtn.hidden = !busy;
        if (input) input.disabled = !!busy;
    }

    async function sendMessage() {
        if (!input) return;
        const text = input.value.trim();
        if (!text) return;
        if (!global.AIAgent) {
            addSystem('AI 运行时未加载：请查看控制台里 ai_agent.mjs 的加载错误；若从本地文件直接打开，建议改用 python3 -m http.server 访问。');
            return;
        }
        input.value = '';
        setBusy(true);
        try {
            await global.AIAgent.send(text);
        } catch (e) {
            addSystem('发送失败：' + (e && e.message ? e.message : String(e)));
        } finally {
            setBusy(false);
        }
    }

    // -------------------------------------------------------------- 二次确认
    function requestConfirmation(options) {
        const opts = options || {};
        return new Promise(resolve => {
            if (!confirmBox) {
                resolve(false);   // 界面不可用 → 安全默认拒绝
                return;
            }
            if (panel && panel.hidden) openPanel();
            confirmTitle.textContent = opts.title || '确认操作';
            // Shell 命令最长 1024 字符，确认框需完整展示命令原文供操作者核对
            confirmMessage.textContent = truncate(opts.message || '', 1200);
            confirmYes.textContent = opts.confirmText || '确认';
            confirmNo.textContent = opts.cancelText || '取消';
            confirmBox.hidden = false;
            const finish = (value) => {
                confirmBox.hidden = true;
                confirmYes.onclick = null;
                confirmNo.onclick = null;
                resolve(value);
            };
            confirmYes.onclick = () => finish(true);
            confirmNo.onclick = () => finish(false);
        });
    }

    // --------------------------------------------------------------- 拖动交互
    function initDrag() {
        const header = document.getElementById('aiPanelHeader');
        if (!header || !panel) return;
        let dragging = false;
        let offsetX = 0;
        let offsetY = 0;
        let dragMinY = 8;
        header.addEventListener('mousedown', (e) => {
            if (e.target.closest('button')) return;
            if (window.innerWidth <= 768) return;   // 窄屏抽屉不拖动
            dragging = true;
            // 顶部 banner 的 z-index 高于面板，留出它的高度，避免拖到最上方后标题栏被盖住、下次抓不到
            const banner = document.getElementById('githubStarBanner');
            dragMinY = banner ? (banner.offsetHeight + 8) : 8;
            const rect = panel.getBoundingClientRect();
            offsetX = e.clientX - rect.left;
            offsetY = e.clientY - rect.top;
            panel.style.left = rect.left + 'px';
            panel.style.top = rect.top + 'px';
            panel.style.right = 'auto';
            panel.style.bottom = 'auto';
            // 面板默认 top:50% + translateY(-50%)，rect 是变换后的视觉位置。
            // 若只改 top 而保留 transform，会再上移半个面板高度，表现为"一拖就弹上去"。
            panel.style.transform = 'none';
            panel.style.animation = 'none';   // 避免入场动画在拖动期间覆盖 transform
            e.preventDefault();
        });
        window.addEventListener('mousemove', (e) => {
            if (!dragging) return;
            const w = panel.offsetWidth || 400;
            const maxY = Math.max(dragMinY, window.innerHeight - 80);
            const x = Math.max(0, Math.min(window.innerWidth - w, e.clientX - offsetX));
            const y = Math.max(dragMinY, Math.min(maxY, e.clientY - offsetY));
            panel.style.left = x + 'px';
            panel.style.top = y + 'px';
        });
        window.addEventListener('mouseup', () => { dragging = false; });
    }

    // --------------------------------------------------------------- 事件绑定
    function bindEvents() {
        document.getElementById('aiDockBtn').addEventListener('click', togglePanel);

        document.querySelectorAll('#aiPanel .ai-panel-actions [data-action]').forEach(btn => {
            btn.addEventListener('click', () => {
                const action = btn.dataset.action;
                if (action === 'close') closePanel();
                else if (action === 'config') openConfig();
                else if (action === 'history') toggleConversationList();
                else if (action === 'share') shareConversation();
                else if (action === 'new') doNewSession();
            });
        });

        usageRing.addEventListener('click', () => {
            usageDetail.hidden = !usageDetail.hidden;
        });
        // 点击圆环与详情以外的任意位置自动收起用量详情
        document.addEventListener('click', (e) => {
            if (!usageDetail || usageDetail.hidden) return;
            if ((usageRing && usageRing.contains(e.target)) || usageDetail.contains(e.target)) return;
            usageDetail.hidden = true;
        });
        // 点击历史图标与会话列表以外的任意位置自动收起历史列表
        document.addEventListener('click', (e) => {
            if (!convList || convList.hidden) return;
            const historyBtn = document.querySelector('#aiPanel [data-action="history"]');
            if ((historyBtn && historyBtn.contains(e.target)) || convList.contains(e.target)) return;
            convList.hidden = true;
        });
        sendBtn.addEventListener('click', sendMessage);
        stopBtn.addEventListener('click', () => {
            if (global.AIAgent && global.AIAgent.abort()) {
                addSystem('已请求停止生成。');
            }
        });
        input.addEventListener('keydown', (e) => {
            if (e.key === 'Enter' && !e.shiftKey && !e.isComposing) {
                e.preventDefault();
                sendMessage();
            }
        });

        global.addEventListener('aiagent:status', (e) => renderStatus(e.detail));
        global.addEventListener('aiagent:usage', (e) => renderUsage(e.detail));
        global.addEventListener('aiagent:conversations-changed', () => renderConversationList());
        global.addEventListener('aiagent:run-start', (e) => {
            const empty = messages.querySelector('.ai-empty');
            if (empty) empty.remove();
            messages.appendChild(makeMessageEl('user', e.detail.text));
            if (global.AIChatHistory) {
                global.AIChatHistory.add({ role: 'user', text: e.detail.text });
            }
            beginAssistant();
            scrollToBottom();
        });
        // 自动视觉追问开始时清掉第一段的「已排队」说明，保留工具卡片，只展示最终画面描述
        global.addEventListener('aiagent:reset-assistant-text', () => {
            if (activeBubble) activeBubble.textContent = '';
            activeText = '';
        });
        global.addEventListener('aiagent:text-delta', (e) => appendDelta(e.detail.delta));
        global.addEventListener('aiagent:tool-call', (e) => onToolCall(e.detail));
        global.addEventListener('aiagent:tool-output', (e) => onToolOutput(e.detail));
        global.addEventListener('aiagent:attachment', (e) => onAttachment(e.detail));
        global.addEventListener('aiagent:done', (e) => {
            finishAssistant(e.detail.text);
        });
        global.addEventListener('aiagent:error', (e) => {
            finishAssistant(activeText);
            addSystem('错误：' + truncate(e.detail.message, 300));
        });
        global.addEventListener('aiagent:aborted', () => {
            finishAssistant(activeText || '（已停止生成）');
            addSystem('本次生成已停止。');
        });
        global.addEventListener('aiagent:history-cleared', () => {
            renderHistory();
            renderConversationList();
        });

        global.addEventListener('storage', (e) => {
            if (e && (e.key === 'webrtc_config_updated' || e.key === 'webrtc_theme_updated' || e.key === 'webrtc_configs')) {
                applyVisibility();
                renderModelLabel();
            }
        });
    }

    function openConfig() {
        window.open('config.html', 'config', 'width=900,height=700,scrollbars=yes,resizable=yes');
    }

    function doNewSession() {
        if (global.AIAgent) global.AIAgent.newSession();
        else if (global.AIChatHistory) global.AIChatHistory.clear();
        renderHistory();
        renderConversationList();
        if (convList) convList.hidden = true;
        if (global.AIAgent && global.AIAgent.getUsage) renderUsage(global.AIAgent.getUsage());
        addSystem('已新建会话，之前的对话保存在历史会话列表中。');
    }

    // ------------------------------------------------------------------- init
    function init() {
        if (initialized) return;
        buildDOM();
        bindEvents();
        initDrag();
        initialized = true;
        applyVisibility();
        renderHistory();
        renderConversationList();
        renderUsage(global.AIAgent ? global.AIAgent.getUsage() : null);
        if (global.AIAgent) renderStatus(global.AIAgent.getStatus());
        else renderStatus({ state: 'disconnected', reason: 'AI 运行时未加载' });
    }

    if (document.readyState === 'loading') {
        document.addEventListener('DOMContentLoaded', init);
    } else {
        init();
    }

    global.AIUI = {
        init: init,
        openPanel: openPanel,
        closePanel: closePanel,
        togglePanel: togglePanel,
        requestConfirmation: requestConfirmation,
        applyVisibility: applyVisibility,
        renderHistory: renderHistory,
        renderUsage: renderUsage,
        renderConversationList: renderConversationList,
        toggleConversationList: toggleConversationList,
        addSystem: addSystem
    };
})(window);
