// 摄像头发送端调试页面：
//   1) 捕获本机摄像头并通过 WebRTC 发送给对端（模拟 Android 设备端）
//   2) 接收对端下发的 RC 控制帧（rc_protocol_v2：71 字节）并展示 16 通道数据
//   3) 信令 / ICE 配置与 index.html 共用 config.html（ConfigManager + localStorage）
window.addEventListener('load', () => {
    const el = (id) => document.getElementById(id);

    // ==================== 配置（共用 config.html） ====================
    const videoConfig = ConfigManager.getVideoConfig() || {};
    const dataConfig = ConfigManager.getDataConfig() || {};

    // 本页自身的运行参数（ID / 采集参数）存 localStorage，连接参数由 config.html 提供
    const SETTINGS_KEY = 'webrtc_sender_settings';
    const defaultSettings = {
        videoLocalId: String(videoConfig.remoteId || 'cam_debug').trim() || 'cam_debug',
        ctrlLocalId: String(dataConfig.remoteId || 'data_debug').trim() || 'data_debug',
        videoTargetId: '',
        ctrlTargetId: '',
        cameraDeviceId: '',
        width: 1280,
        height: 720,
        fps: 30,
        bitrate: 4000000,
    };

    function loadSettings() {
        try {
            return Object.assign({}, defaultSettings, JSON.parse(localStorage.getItem(SETTINGS_KEY) || '{}'));
        } catch (e) {
            return Object.assign({}, defaultSettings);
        }
    }

    function saveSettings() {
        try {
            localStorage.setItem(SETTINGS_KEY, JSON.stringify(settings));
        } catch (e) {
            /* 忽略写入失败 */
        }
    }

    const settings = loadSettings();

    // ==================== 日志 ====================
    const logPanel = el('logPanel');

    function log(message, level) {
        const line = document.createElement('div');
        line.className = 'log-line' + (level ? ' log-' + level : '');
        const now = new Date();
        const time = now.toLocaleTimeString('zh-CN', {
            hour12: false
        }) + '.' + String(now.getMilliseconds()).padStart(3, '0');
        line.textContent = `[${time}] ${message}`;
        logPanel.appendChild(line);
        while (logPanel.childElementCount > 300) logPanel.removeChild(logPanel.firstChild);
        logPanel.scrollTop = logPanel.scrollHeight;
    }

    // ==================== 16 通道显示 ====================
    const channelsContainer = el('channelsContainer');
    const channelFills = [];
    const channelValues = [];
    const channelWrappers = [];

    for (let i = 1; i <= 16; i++) {
        const wrapper = document.createElement('div');
        wrapper.className = 'channel-bar-wrapper';
        wrapper.dataset.channel = String(i);
        wrapper.innerHTML =
            `<div class="channel-label">CH${i}</div>` +
            `<div class="channel-bar-bg"><div class="channel-bar-fill" id="ch${i}Fill"></div></div>` +
            `<div class="channel-value" id="ch${i}Value">1500</div>`;
        channelsContainer.appendChild(wrapper);
        channelWrappers.push(wrapper);
        channelFills.push(el(`ch${i}Fill`));
        channelValues.push(el(`ch${i}Value`));
    }

    function updateChannelDisplay(values) {
        for (let i = 0; i < 16; i++) {
            const value = values[i];
            const diff = value - 1500;
            const fill = channelFills[i];
            const valueEl = channelValues[i];
            if (!fill || !valueEl) continue;

            valueEl.textContent = Math.round(value).toString();
            channelWrappers[i].classList.toggle('active', Math.abs(diff) > 5);

            if (diff > 0.5) {
                fill.className = 'channel-bar-fill positive';
                fill.style.height = `${Math.min(diff / 500 * 50, 50)}%`;
                fill.style.bottom = '50%';
                fill.style.top = 'auto';
            } else if (diff < -0.5) {
                fill.className = 'channel-bar-fill negative';
                fill.style.height = `${Math.min(Math.abs(diff) / 500 * 50, 50)}%`;
                fill.style.top = '50%';
                fill.style.bottom = 'auto';
            } else {
                fill.className = 'channel-bar-fill';
                fill.style.height = '2px';
                fill.style.top = '50%';
                fill.style.bottom = 'auto';
            }
        }
    }

    // ==================== 控制帧解析（rc_protocol_v2） ====================
    const RC_MAGIC1 = 0xAA;
    const RC_MAGIC2 = 0x55;
    const RC_FRAME_SIZE = 71; // 2 + 1 + 4(seq) + 16 * 4

    function decodeControlFrame(buffer) {
        if (!buffer || buffer.byteLength < RC_FRAME_SIZE) return null;
        const view = new DataView(buffer);
        if (view.getUint8(0) !== RC_MAGIC1 || view.getUint8(1) !== RC_MAGIC2) return null;
        const msgType = view.getUint8(2);
        const seq = view.getUint32(3, false); // 大端
        const values = [];
        for (let i = 0; i < 16; i++) {
            values.push(view.getFloat32(7 + i * 4, false)); // 大端 float32
        }
        return {
            msgType,
            seq,
            values
        };
    }

    // 控制帧统计
    const ctrlStats = {
        total: 0,
        lastSeq: 0,
        lost: 0,
        bucket: 0,
        rate: 0,
        lastUpdate: null,
    };

    function handleControlFrame(frame) {
        if (frame.msgType !== 0x01) return; // 只统计控制帧（心跳帧不展示）

        if (ctrlStats.lastSeq !== 0 && frame.seq > ctrlStats.lastSeq) {
            ctrlStats.lost += frame.seq - ctrlStats.lastSeq - 1;
        }
        ctrlStats.lastSeq = frame.seq;
        ctrlStats.total++;
        ctrlStats.bucket++;
        ctrlStats.lastUpdate = new Date();

        updateChannelDisplay(frame.values);
        el('ctrlSeq').textContent = `SEQ ${frame.seq}`;
        el('ctrlLast').textContent = ctrlStats.lastUpdate.toLocaleTimeString('zh-CN', {
            hour12: false
        });
    }

    setInterval(() => {
        ctrlStats.rate = ctrlStats.bucket;
        ctrlStats.bucket = 0;
        el('ctrlRate').textContent = `${ctrlStats.rate} Hz`;
        const lossEl = el('ctrlLoss');
        lossEl.textContent = `LOSS ${ctrlStats.lost}`;
        lossEl.classList.toggle('warn', ctrlStats.lost > 0);
        lossEl.classList.toggle('ok', ctrlStats.lost === 0);
    }, 1000);

    // ==================== 摄像头采集 ====================
    const localVideo = el('localVideo');
    const noCamHint = el('noCamHint');
    const camState = el('camState');
    let localStream = null;

    async function refreshCameraList() {
        const select = el('camSelect');
        if (!navigator.mediaDevices || !navigator.mediaDevices.enumerateDevices) return;
        try {
            const devices = await navigator.mediaDevices.enumerateDevices();
            const cameras = devices.filter((d) => d.kind === 'videoinput');
            select.innerHTML = '';
            cameras.forEach((cam, index) => {
                const option = document.createElement('option');
                option.value = cam.deviceId;
                option.textContent = cam.label || `摄像头 ${index + 1}`;
                select.appendChild(option);
            });
            if (settings.cameraDeviceId) select.value = settings.cameraDeviceId;
        } catch (e) {
            log('枚举摄像头失败: ' + e.message, 'warn');
        }
    }

    async function startCamera() {
        if (!navigator.mediaDevices || !navigator.mediaDevices.getUserMedia) {
            log('当前环境不支持 getUserMedia（需要 https 或 localhost）', 'error');
            return null;
        }
        if (localStream) return localStream;

        const videoConstraints = {
            width: {
                ideal: settings.width
            },
            height: {
                ideal: settings.height
            },
            frameRate: {
                ideal: settings.fps,
                max: settings.fps
            },
        };
        if (settings.cameraDeviceId) {
            videoConstraints.deviceId = {
                exact: settings.cameraDeviceId
            };
        }

        let stream;
        try {
            stream = await navigator.mediaDevices.getUserMedia({
                audio: false,
                video: videoConstraints,
            });
        } catch (e) {
            log(`摄像头打开失败(${e.name}): ${e.message}`, 'error');
            return null;
        }

        localStream = stream;
        localVideo.srcObject = stream;
        noCamHint.style.display = 'none';
        camState.textContent = 'LIVE';
        camState.classList.add('ok');

        const track = stream.getVideoTracks()[0];
        const s = track ? track.getSettings() : {};
        log(`摄像头已启动: ${track ? track.label : '--'} ${s.width}x${s.height}@${Math.round(s.frameRate || 0)}fps`, 'ok');

        videoLink.attachStreamToAll();
        await refreshCameraList();
        await applyEncodingParams();
        return stream;
    }

    function stopCamera() {
        if (!localStream) return;
        videoLink.detachStream();
        localStream.getTracks().forEach((t) => t.stop());
        localStream = null;
        localVideo.srcObject = null;
        noCamHint.style.display = 'flex';
        camState.textContent = 'STOPPED';
        camState.classList.remove('ok');
        log('摄像头已停止');
    }

    async function updateCameraConstraints() {
        if (!localStream) return;
        const track = localStream.getVideoTracks()[0];
        if (!track) return;
        try {
            await track.applyConstraints({
                width: {
                    ideal: settings.width
                },
                height: {
                    ideal: settings.height
                },
                frameRate: {
                    ideal: settings.fps,
                    max: settings.fps
                },
            });
            const s = track.getSettings();
            log(`采集参数已更新: ${s.width}x${s.height}@${Math.round(s.frameRate || 0)}fps`);
        } catch (e) {
            log('applyConstraints 失败: ' + e.message, 'warn');
        }
        await applyEncodingParams();
    }

    // 应用发送端编码参数（码率 / 帧率 / 缩放）
    async function applyEncodingParams() {
        const pcs = videoLink ? videoLink.getPeerConnections() : [];
        for (const pc of pcs) {
            for (const sender of pc.getSenders()) {
                if (!sender.track || sender.track.kind !== 'video') continue;
                try {
                    const params = sender.getParameters();
                    if (!params.encodings || params.encodings.length === 0) params.encodings = [{}];
                    params.encodings[0].maxBitrate = settings.bitrate;
                    params.encodings[0].maxFramerate = settings.fps;

                    const trackSettings = sender.track.getSettings ? sender.track.getSettings() : null;
                    const scale = (trackSettings && trackSettings.width && settings.width) ?
                        Math.max(1, trackSettings.width / settings.width) : 1;
                    params.encodings[0].scaleResolutionDownBy = Math.min(8, scale);
                    if (params.degradationPreference !== undefined) {
                        params.degradationPreference = 'maintain-framerate';
                    }
                    await sender.setParameters(params);
                } catch (e) {
                    // 某些浏览器不支持 scaleResolutionDownBy，去掉后重试一次
                    try {
                        const params = sender.getParameters();
                        if (params.encodings && params.encodings[0]) {
                            delete params.encodings[0].scaleResolutionDownBy;
                            await sender.setParameters(params);
                            log('编码参数已应用（不支持分辨率缩放）');
                        }
                    } catch (e2) {
                        log('设置编码参数失败: ' + e2.message, 'warn');
                    }
                }
            }
        }
    }

    // 对端下发的 video_config（index.html 画质切换时发送）
    function applyRemoteVideoConfig(msg) {
        const resMatch = /^(\d{2,4})[xX](\d{2,4})$/.exec(String(msg.resolution || '').trim());
        if (resMatch) {
            settings.width = parseInt(resMatch[1], 10);
            settings.height = parseInt(resMatch[2], 10);
        }
        if (Number.isFinite(Number(msg.fps)) && Number(msg.fps) > 0) settings.fps = Number(msg.fps);
        if (Number.isFinite(Number(msg.bitrate)) && Number(msg.bitrate) > 0) settings.bitrate = Number(msg.bitrate);

        syncCaptureControls();
        saveSettings();
        log(`收到对端视频配置: ${msg.resolution}, ${msg.fps}fps, ${msg.bitrate}bps`, 'in');
        updateCameraConstraints();
    }

    // ==================== ICE 信息展示 ====================
    function updateIceInfoDisplay(pc, ui) {
        if (!pc) return;
        if (ui.iceStatus) ui.iceStatus.textContent = pc.iceConnectionState || '--';

        if (pc.connectionState !== 'connected' && pc.iceConnectionState !== 'connected' &&
            pc.iceConnectionState !== 'completed') return;

        pc.getStats().then((stats) => {
            stats.forEach((report) => {
                if (report.type !== 'candidate-pair') return;
                if (!report.selected && report.state !== 'succeeded') return;

                const local = report.localCandidateId ? stats.get(report.localCandidateId) : null;
                const remote = report.remoteCandidateId ? stats.get(report.remoteCandidateId) : null;
                if (!local || !remote) return;

                const rttMs = report.currentRoundTripTime ? report.currentRoundTripTime * 1000 : 0;
                const rttText = rttMs ? rttMs.toFixed(0) + 'ms' : '--';

                if (ui.connType) {
                    const isRelay = local.candidateType === 'relay';
                    ui.connType.textContent = isRelay ? 'TURN (Relay)' : 'P2P (Direct)';
                    ui.connType.style.color = isRelay ? '#FFA500' : '#32CD32';
                }
                if (ui.rtt) {
                    ui.rtt.textContent = rttText;
                    ui.rtt.style.color = rttMs > 150 ? '#FF4500' : (rttMs > 50 ? '#FFA500' : '#32CD32');
                }
                if (ui.localCandidate) {
                    const address = local.address || local.ip || local.ipAddress || '(hidden)';
                    ui.localCandidate.textContent = `${address}:${local.port || '--'} (${local.protocol || '--'})`;
                }
                if (ui.remoteCandidate) {
                    const address = remote.address || remote.ip || remote.ipAddress || '(hidden)';
                    ui.remoteCandidate.textContent = `${address}:${remote.port || '--'} (${remote.protocol || '--'})`;
                }
            });
        }).catch(() => {});
    }

    // ==================== 链路（信令 + PeerConnection） ====================
    function createLink(options) {
        const cfg = options.config || {};
        const rtcConfig = {
            iceServers: cfg.iceServers || [{
                urls: ['stun:stun.l.google.com:19302']
            }],
            bundlePolicy: cfg.bundlePolicy || 'max-bundle',
            rtcpMuxPolicy: cfg.rtcpMuxPolicy || 'require',
        };

        const pcMap = {};
        const dcMap = {};
        let ws = null;
        let wsRetryTimer = null;
        let stopped = false;

        const localId = () => settings[options.key + 'LocalId'];
        const targetId = () => settings[options.key + 'TargetId'];
        const signalingUrl = () => `${String(cfg.signalingUrl || '').replace(/\/+$/, '')}/${localId()}`;

        function setStatus(text) {
            if (options.ui.status) options.ui.status.textContent = text;
        }

        function setConn(kind, text) {
            const node = options.ui.connStatus;
            if (!node) return;
            const color = kind === 'connected' ? 'dot-green' : (kind === 'connecting' ? 'dot-yellow' : 'dot-red');
            // 文本可能包含来自信令/对端的 ID，使用 textContent 避免注入
            node.textContent = '';
            const dot = document.createElement('span');
            dot.className = 'status-dot ' + color;
            const label = document.createElement('span');
            label.className = 'mono';
            label.textContent = text;
            node.appendChild(dot);
            node.appendChild(label);
        }

        function sendSignaling(payload) {
            if (!ws || ws.readyState !== WebSocket.OPEN) return false;
            try {
                ws.send(JSON.stringify(payload));
                return true;
            } catch (e) {
                return false;
            }
        }

        function stopWsRetry() {
            if (wsRetryTimer) {
                clearInterval(wsRetryTimer);
                wsRetryTimer = null;
            }
        }

        function startWsRetry() {
            stopWsRetry();
            wsRetryTimer = setInterval(() => {
                if (stopped) {
                    stopWsRetry();
                    return;
                }
                openSignaling();
            }, 3000);
        }

        function openSignaling() {
            const url = signalingUrl();
            log(`[${options.label}] 连接信令 ${url}`);
            const socket = new WebSocket(url);
            ws = socket;

            socket.onopen = () => {
                log(`[${options.label}] 信令已连接，本端 ID=${localId()}`, 'ok');
                setStatus('SIGNALING CONNECTED');
                setConn('connecting', 'WAITING');
                const target = targetId();
                if (target) setTimeout(() => offer(target), 800);
            };
            socket.onerror = () => setStatus('SIGNALING ERROR');
            socket.onclose = () => {
                if (ws === socket) ws = null;
                setStatus('SIGNALING DISCONNECTED');
                setConn('disconnected', 'DISCONNECTED');
                if (!stopped) startWsRetry();
            };
            socket.onmessage = (e) => {
                if (typeof e.data !== 'string') return;
                let msg;
                try {
                    msg = JSON.parse(e.data);
                } catch (err) {
                    return;
                }
                handleSignalingMessage(msg);
            };
        }

        function handleSignalingMessage(msg) {
            const id = msg.id;
            const type = msg.type;

            if (type === 'peer_close') {
                log(`[${options.label}] 对端关闭连接 (${id})`, 'warn');
                closeAllPeers();
                return;
            }

            let pc = pcMap[id];
            if (!pc) {
                if (type !== 'offer') return;
                log(`[${options.label}] 收到 ${id} 的 offer，自动应答`, 'in');
                pc = createPeerConnection(id);
                attachStream(pc);
            }

            if (type === 'offer' || type === 'answer') {
                pc.setRemoteDescription({
                        sdp: msg.description,
                        type: msg.type,
                    })
                    .then(() => {
                        if (type === 'offer') sendLocalDescription(id, pc, 'answer');
                    })
                    .catch((err) => log(`[${options.label}] setRemoteDescription 失败: ${err.message}`, 'error'));
            } else if (type === 'candidate') {
                if (!msg.candidate) return;
                pc.addIceCandidate({
                        candidate: msg.candidate,
                        sdpMid: msg.mid,
                        sdpMLineIndex: msg.sdpMLineIndex,
                    })
                    .catch((err) => log(`[${options.label}] addIceCandidate 失败: ${err.message}`, 'warn'));
            }
        }

        function createPeerConnection(id) {
            const pc = new RTCPeerConnection(rtcConfig);

            pc.onicecandidate = (ev) => {
                if (!ev.candidate) return;
                sendSignaling({
                    id,
                    type: 'candidate',
                    candidate: ev.candidate.candidate,
                    mid: ev.candidate.sdpMid,
                    sdpMLineIndex: ev.candidate.sdpMLineIndex,
                });
            };

            pc.oniceconnectionstatechange = () => updateIceInfoDisplay(pc, options.ui);

            pc.onconnectionstatechange = () => {
                const state = pc.connectionState;
                updateIceInfoDisplay(pc, options.ui);
                if (state === 'connected') {
                    setStatus(`CONNECTED: ${id}`);
                    setConn('connected', 'CONNECTED');
                    log(`[${options.label}] ${id} 已连接`, 'ok');
                } else if (state === 'failed' || state === 'closed') {
                    setStatus(`DISCONNECTED (${state})`);
                    setConn('disconnected', state.toUpperCase());
                    log(`[${options.label}] ${id} ${state}`, 'warn');
                    cleanupPeer(id);
                } else if (state === 'disconnected') {
                    setStatus(`DISCONNECTED (${state})`);
                    setConn('disconnected', 'DISCONNECTED');
                }
            };

            pc.ontrack = (ev) => log(`[${options.label}] 收到远端 ${ev.track.kind} 轨道`, 'in');
            pc.ondatachannel = (ev) => setupDataChannel(ev.channel, id);

            // 摄像头在连接建立之后才启动时，需要重新协商把视频轨道带给对端
            pc.onnegotiationneeded = () => {
                setTimeout(() => {
                    if (pcMap[id] !== pc || pc.signalingState !== 'stable') return;
                    log(`[${options.label}] 轨道变化，向 ${id} 重新协商`);
                    sendLocalDescription(id, pc, 'offer');
                }, 150);
            };

            pcMap[id] = pc;
            return pc;
        }

        function cleanupPeer(id) {
            const pc = pcMap[id];
            if (pc) {
                try {
                    pc.close();
                } catch (e) { /* ignore */ }
                delete pcMap[id];
            }
            if (dcMap[id]) delete dcMap[id];
        }

        function closeAllPeers() {
            Object.keys(pcMap).forEach(cleanupPeer);
        }

        function attachStream(pc) {
            if (!options.sendVideo || !localStream) return;
            localStream.getVideoTracks().forEach((track) => {
                const existing = pc.getSenders().find((s) => s.track && s.track.kind === 'video');
                if (existing) {
                    existing.replaceTrack(track).catch(() => {});
                } else {
                    pc.addTrack(track, localStream);
                }
            });
        }

        function detachStream() {
            Object.values(pcMap).forEach((pc) => {
                pc.getSenders().forEach((sender) => {
                    if (sender.track && sender.track.kind === 'video') {
                        try {
                            pc.removeTrack(sender);
                        } catch (e) { /* ignore */ }
                    }
                });
            });
        }

        function sendLocalDescription(id, pc, type) {
            const offerOptions = type === 'offer' ? {
                offerToReceiveAudio: true,
                offerToReceiveVideo: false,
            } : undefined;

            (type === 'offer' ? pc.createOffer(offerOptions) : pc.createAnswer())
            .then((desc) => pc.setLocalDescription(desc))
            .then(() => {
                sendSignaling({
                    id,
                    type: pc.localDescription.type,
                    description: pc.localDescription.sdp,
                });
            })
            .catch((err) => log(`[${options.label}] 创建 ${type} 失败: ${err.message}`, 'error'));
        }

        function setupDataChannel(dc, id) {
            try {
                dc.binaryType = 'arraybuffer';
            } catch (e) { /* ignore */ }
            dcMap[id] = dc;

            dc.onopen = () => {
                log(`[${options.label}] DataChannel 已打开 (${dc.label || 'unnamed'})`, 'ok');
                setConn('connected', 'CONNECTED');
                if (options.onDataChannelOpen) options.onDataChannelOpen(dc, id);
            };
            dc.onclose = () => {
                log(`[${options.label}] DataChannel 关闭 (${dc.label || 'unnamed'})`, 'warn');
                if (options.onDataChannelClose) options.onDataChannelClose(dc, id);
            };
            dc.onerror = () => log(`[${options.label}] DataChannel 错误`, 'error');
            dc.onmessage = (ev) => {
                if (options.onMessage) options.onMessage(ev.data, dc, id);
            };
        }

        function offer(id) {
            if (!id) {
                log(`[${options.label}] 请先填写对端 ID`, 'warn');
                return;
            }
            stopped = false;
            log(`[${options.label}] 向 ${id} 发起连接`);
            setConn('connecting', `CONNECTING ${id}`);
            const pc = pcMap[id] || createPeerConnection(id);
            attachStream(pc);
            if (options.createDataChannel && !dcMap[id]) {
                setupDataChannel(pc.createDataChannel(options.channelLabel || 'control', {
                    ordered: true
                }), id);
            }
            sendLocalDescription(id, pc, 'offer');
        }

        return {
            key: options.key,
            start() {
                stopped = false;
                stopWsRetry();
                openSignaling();
            },
            restart() {
                closeAllPeers();
                stopWsRetry();
                if (ws) {
                    try {
                        ws.close();
                    } catch (e) { /* ignore */ }
                    ws = null;
                }
                this.start();
            },
            stop() {
                stopped = true;
                stopWsRetry();
                Object.keys(pcMap).forEach((id) => {
                    sendSignaling({
                        id,
                        type: 'peer_close'
                    });
                });
                closeAllPeers();
                if (ws) {
                    try {
                        ws.close();
                    } catch (e) { /* ignore */ }
                    ws = null;
                }
                setStatus('NOT CONNECTED');
                setConn('disconnected', 'DISCONNECTED');
                ['iceStatus', 'connType', 'rtt', 'localCandidate', 'remoteCandidate'].forEach((k) => {
                    if (options.ui[k]) options.ui[k].textContent = '--';
                });
            },
            offer,
            attachStreamToAll() {
                Object.values(pcMap).forEach(attachStream);
            },
            detachStream,
            getPeerConnections() {
                return Object.values(pcMap);
            },
            getActivePeerConnection() {
                return Object.values(pcMap).find((pc) => pc.connectionState === 'connected') || null;
            },
            send(data) {
                Object.values(dcMap).forEach((dc) => {
                    if (dc.readyState === 'open') dc.send(data);
                });
            },
            hasOpenChannel() {
                return Object.values(dcMap).some((dc) => dc.readyState === 'open');
            },
        };
    }

    // ==================== 视频链路（发送摄像头） ====================
    const videoLink = createLink({
        key: 'video',
        label: 'VIDEO',
        config: videoConfig,
        sendVideo: true,
        createDataChannel: true,
        channelLabel: 'control',
        ui: {
            status: el('videoStatus'),
            connStatus: el('videoConnBadge'),
            iceStatus: el('videoIceStatus'),
            connType: el('videoConnType'),
            rtt: el('videoRttField'),
            localCandidate: el('videoLocalCandidate'),
            remoteCandidate: el('videoRemoteCandidate'),
        },
        onMessage: (data) => {
            if (typeof data !== 'string') return;
            let msg;
            try {
                msg = JSON.parse(data);
            } catch (e) {
                log(`[VIDEO] 非 JSON 文本: ${String(data).slice(0, 60)}`);
                return;
            }
            if (msg && msg.type === 'video_config') {
                applyRemoteVideoConfig(msg);
            } else {
                log(`[VIDEO] 收到消息: ${msg && msg.type ? msg.type : JSON.stringify(msg).slice(0, 60)}`);
            }
        },
        onDataChannelOpen: () => startGpsSim(),
        onDataChannelClose: () => stopGpsSimIfIdle(),
    });

    // ==================== 控制链路（接收 RC 控制帧） ====================
    const ctrlLink = createLink({
        key: 'ctrl',
        label: 'CTRL',
        config: dataConfig,
        sendVideo: false,
        createDataChannel: true,
        channelLabel: 'control',
        ui: {
            status: el('ctrlStatus'),
            connStatus: el('ctrlConnBadge'),
            iceStatus: el('ctrlIceStatus'),
            connType: el('ctrlConnType'),
            rtt: el('ctrlRttField'),
            localCandidate: el('ctrlLocalCandidate'),
            remoteCandidate: el('ctrlRemoteCandidate'),
        },
        onMessage: async (data) => {
            if (typeof data === 'string') {
                log(`[CTRL] 文本消息: ${data.slice(0, 60)}`);
                return;
            }
            let buffer = data;
            if (typeof Blob !== 'undefined' && data instanceof Blob) {
                buffer = await data.arrayBuffer();
            }
            const frame = decodeControlFrame(buffer);
            if (!frame) {
                log(`[CTRL] 无法识别的二进制帧 (${buffer && buffer.byteLength ? buffer.byteLength : 0} 字节)`, 'warn');
                return;
            }
            if (frame.msgType === 0x02) return; // 心跳帧
            handleControlFrame(frame);
        },
        onDataChannelOpen: () => startGpsSim(),
        onDataChannelClose: () => stopGpsSimIfIdle(),
    });

    // ==================== 模拟 GPS（圆环轨迹 + 卫星数） ====================
    /*
     * 用途：联调接收端的地图面板 / 蓝色轨迹 / 顶部卫星数。
     * 字段与 Android 发送端 SignalControlManager.sendSystemStatus() 对齐，
     * 接收端 ReceiverControlManager.handleTelemetryMessage() 按 type==='system_status' 解析。
     * 注意：坐标是本页本地算出来的圆环轨迹，不是浏览器定位。
     */
    const GPS_SIM_DEG_PER_M = 1 / 111320;
    const GPS_SIM_INPUT_IDS = ['gpsCenterLat', 'gpsCenterLon', 'gpsRadiusM', 'gpsSatellites', 'gpsPeriodMs', 'gpsSpeedKmh'];

    const gpsSim = {
        timer: null,
        angle: 0,
        enabled: false,
    };

    function gpsSimReadUi() {
        const num = (id, def) => {
            const node = el(id);
            const v = parseFloat(node ? node.value : '');
            return isNaN(v) ? def : v;
        };
        return {
            centerLat: num('gpsCenterLat', 31.2304),
            centerLon: num('gpsCenterLon', 121.4737),
            radiusM: Math.max(5, num('gpsRadiusM', 90)),
            satellites: Math.max(0, Math.round(num('gpsSatellites', 12))),
            periodMs: Math.max(200, Math.round(num('gpsPeriodMs', 1000))),
            speedKmh: Math.max(0, num('gpsSpeedKmh', 36)),
        };
    }

    /** 沿圆环前进一步，返回当前模拟位置与航向 */
    function gpsSimStep(cfg) {
        // 每拍走过的距离 = 速度 × 间隔，据此反推角度增量：
        // 这样上报的 gps_speed_kmh 和轨迹实际推进速度是自洽的，改半径/速度/间隔都不会脱节
        const stepM = (cfg.speedKmh / 3.6) * (cfg.periodMs / 1000);
        const circumference = 2 * Math.PI * cfg.radiusM;
        const stepDeg = 360 * (stepM / Math.max(1, circumference));
        gpsSim.angle = (gpsSim.angle + stepDeg) % 360;
        const rad = gpsSim.angle * Math.PI / 180;
        const rDeg = cfg.radiusM * GPS_SIM_DEG_PER_M;
        /*
         * 航向必须由轨迹求导得出，不能直接用参数角：
         *   参数方程 lat = cLat + R·sin(θ), lon = cLon + R·cos(θ)
         *   对 θ 求导  →  北向 ∝ cos(θ), 东向 ∝ -sin(θ)·cos(lat)
         *   航向(正北 0，顺时针) = atan2(东向, 北向)
         * 直接用 θ 当 yaw 会让箭头方向整体差 90°/反向。
         */
        const north = Math.cos(rad);
        const east = -Math.sin(rad) * Math.cos(cfg.centerLat * Math.PI / 180);
        let yaw = Math.atan2(east, north) * 180 / Math.PI;
        if (yaw < 0) yaw += 360;
        return {
            latitude: cfg.centerLat + rDeg * Math.sin(rad),
            longitude: cfg.centerLon + rDeg * Math.cos(rad),
            yaw: yaw,
        };
    }

    function sendSimSystemStatus() {
        const cfg = gpsSimReadUi();
        const p = gpsSimStep(cfg);
        const status = {
            type: 'system_status',
            mem_total_mb: 4096,
            mem_used_mb: 2048,
            // 接收端按 cpu_usage/100 折算百分比，这里 3500 => 35%
            cpu_usage: 3500,
            rx_speed: 0,
            tx_speed: 0,
            gps_latitude: Number(p.latitude.toFixed(7)),
            gps_longitude: Number(p.longitude.toFixed(7)),
            gps_altitude: 45,
            gps_quality: 1,
            gps_satellites: cfg.satellites,
            gps_speed_kmh: cfg.speedKmh,
            attitude_roll: 0,
            attitude_pitch: 0,
            // 真实机头朝向（由圆环轨迹求导），不是参数角
            attitude_yaw: Number(p.yaw.toFixed(1)),
            battery_level: 80,
            battery_charging: '0',
        };
        const text = JSON.stringify(status);
        videoLink.send(text);
        ctrlLink.send(text);
        if (el('gpsSimBadge')) {
            el('gpsSimBadge').textContent = `${cfg.satellites} SAT`;
        }
    }

    function startGpsSim() {
        if (!gpsSim.enabled || gpsSim.timer) return;
        const cfg = gpsSimReadUi();
        gpsSim.timer = setInterval(sendSimSystemStatus, cfg.periodMs);
        sendSimSystemStatus();
        log(`[GPS SIM] 开始发送模拟定位：绕圈半径 ${cfg.radiusM}m，卫星 ${cfg.satellites}，间隔 ${cfg.periodMs}ms`, 'ok');
        if (el('gpsSimStatus')) el('gpsSimStatus').textContent = '发送中';
    }

    function stopGpsSim() {
        if (gpsSim.timer) {
            clearInterval(gpsSim.timer);
            gpsSim.timer = null;
            log('[GPS SIM] 已停止', 'warn');
        }
        if (el('gpsSimStatus')) el('gpsSimStatus').textContent = gpsSim.enabled ? '等待数据通道打开…' : '已停止';
        if (el('gpsSimBadge')) el('gpsSimBadge').textContent = 'STOPPED';
    }

    /** 总开关：关闭立即停；打开时若已有数据通道就直接发 */
    function setGpsSimEnabled(on) {
        gpsSim.enabled = !!on;
        if (!gpsSim.enabled) {
            stopGpsSim();
            return;
        }
        if (videoLink.hasOpenChannel() || ctrlLink.hasOpenChannel()) {
            startGpsSim();
        } else if (el('gpsSimStatus')) {
            el('gpsSimStatus').textContent = '等待数据通道打开…';
        }
    }

    /** 某条链路断了，但另一条还通就继续发 */
    function stopGpsSimIfIdle() {
        if (!videoLink.hasOpenChannel() && !ctrlLink.hasOpenChannel()) {
            stopGpsSim();
        }
    }

    /** 参数改动后按新间隔重启定时器 */
    function restartGpsSimIfRunning() {
        if (!gpsSim.enabled || !gpsSim.timer) return;
        clearInterval(gpsSim.timer);
        gpsSim.timer = null;
        startGpsSim();
    }

    (function bindGpsSimUi() {
        const startBtn = el('gpsSimStartBtn');
        const stopBtn = el('gpsSimStopBtn');
        if (startBtn) startBtn.addEventListener('click', () => setGpsSimEnabled(true));
        if (stopBtn) stopBtn.addEventListener('click', () => setGpsSimEnabled(false));
        GPS_SIM_INPUT_IDS.forEach((id) => {
            const node = el(id);
            if (node) node.addEventListener('change', restartGpsSimIfRunning);
        });
        // 默认开启：数据通道一打开就自动开始发
        setGpsSimEnabled(true);
    })();

    // ==================== 发送统计 ====================
    let lastBytesSent = 0;
    let lastStatsTime = Date.now();

    async function updateSendStats() {
        const pc = videoLink.getActivePeerConnection();
        if (!pc) return;

        try {
            const stats = await pc.getStats();
            let outbound = null;
            let remoteInbound = null;

            stats.forEach((report) => {
                if (report.type === 'outbound-rtp' && report.kind === 'video') outbound = report;
                if (report.type === 'remote-inbound-rtp' && report.kind === 'video') remoteInbound = report;
            });
            if (!outbound) return;

            if (el('statFps')) {
                el('statFps').textContent = (outbound.framesPerSecond || 0).toFixed(1);
            }
            if (outbound.frameWidth && outbound.frameHeight && el('statRes')) {
                el('statRes').textContent = `${outbound.frameWidth}x${outbound.frameHeight}`;
            }

            const now = Date.now();
            const bytesSent = outbound.bytesSent || 0;
            const seconds = Math.max((now - lastStatsTime) / 1000, 0.001);
            const kbps = ((bytesSent - lastBytesSent) * 8) / 1000 / seconds;
            lastBytesSent = bytesSent;
            lastStatsTime = now;

            if (el('statBitrate')) {
                el('statBitrate').textContent = kbps >= 1000 ?
                    `${(kbps / 1000).toFixed(2)} Mbps` : `${kbps.toFixed(0)} Kbps`;
            }
            if (el('statLost')) {
                const lost = remoteInbound ? (remoteInbound.packetsLost || 0) : (outbound.packetsLost || 0);
                el('statLost').textContent = String(lost);
                el('statLost').style.color = lost > 0 ? '#FFA500' : '#32CD32';
            }
            if (outbound.codecId && el('statCodec')) {
                const codec = stats.get(outbound.codecId);
                if (codec && codec.mimeType) {
                    el('statCodec').textContent = codec.mimeType.split('/')[1].toUpperCase();
                }
            }
        } catch (e) { /* 忽略统计异常 */ }
    }

    setInterval(updateSendStats, 1000);

    // ==================== UI 绑定 ====================
    function syncCaptureControls() {
        el('resSelect').value = `${settings.width}x${settings.height}`;
        el('fpsSelect').value = String(settings.fps);
        el('bitrateSelect').value = String(settings.bitrate);
    }

    el('videoLocalId').value = settings.videoLocalId;
    el('ctrlLocalId').value = settings.ctrlLocalId;
    el('videoTargetId').value = settings.videoTargetId;
    el('ctrlTargetId').value = settings.ctrlTargetId;
    syncCaptureControls();

    el('startCamBtn').addEventListener('click', () => {
        startCamera().catch((e) => log('启动摄像头异常: ' + e.message, 'error'));
    });
    el('stopCamBtn').addEventListener('click', stopCamera);
    el('reloadBtn').addEventListener('click', () => window.location.reload());
    el('configBtn').addEventListener('click', () => {
        window.open('config.html', 'config', 'width=900,height=700,scrollbars=yes,resizable=yes');
    });

    el('camSelect').addEventListener('change', async (e) => {
        settings.cameraDeviceId = e.target.value;
        saveSettings();
        log('切换摄像头设备');
        stopCamera();
        await startCamera();
    });

    el('resSelect').addEventListener('change', async (e) => {
        const parts = e.target.value.split('x');
        settings.width = parseInt(parts[0], 10);
        settings.height = parseInt(parts[1], 10);
        saveSettings();
        await updateCameraConstraints();
    });

    el('fpsSelect').addEventListener('change', async (e) => {
        settings.fps = parseInt(e.target.value, 10);
        saveSettings();
        await updateCameraConstraints();
    });

    el('bitrateSelect').addEventListener('change', async (e) => {
        settings.bitrate = parseInt(e.target.value, 10);
        saveSettings();
        log(`编码码率调整为 ${(settings.bitrate / 1000000).toFixed(1)} Mbps`);
        await applyEncodingParams();
    });

    function bindLinkInputs(key, link, localInput, targetInput, connectBtn, disconnectBtn) {
        localInput.addEventListener('change', (e) => {
            settings[key + 'LocalId'] = e.target.value.trim();
            saveSettings();
            log(`[${link.key.toUpperCase()}] 本端 ID 变更为 ${settings[key + 'LocalId']}，重连信令`);
            link.restart();
        });
        targetInput.addEventListener('change', (e) => {
            settings[key + 'TargetId'] = e.target.value.trim();
            saveSettings();
        });
        connectBtn.addEventListener('click', () => {
            settings[key + 'TargetId'] = targetInput.value.trim();
            saveSettings();
            link.offer(settings[key + 'TargetId']);
        });
        disconnectBtn.addEventListener('click', () => {
            log(`[${link.key.toUpperCase()}] 手动停止链路`);
            link.stop();
        });
    }

    bindLinkInputs('video', videoLink, el('videoLocalId'), el('videoTargetId'), el('videoConnectBtn'), el('videoDisconnectBtn'));
    bindLinkInputs('ctrl', ctrlLink, el('ctrlLocalId'), el('ctrlTargetId'), el('ctrlConnectBtn'), el('ctrlDisconnectBtn'));

    // config.html 保存配置后自动刷新（与 index.html 行为一致）
    window.addEventListener('storage', (e) => {
        if (e.key === 'webrtc_config_updated') {
            log('检测到配置更新，刷新页面');
            window.location.reload();
        }
    });

    window.addEventListener('beforeunload', () => {
        stopGpsSim();
        videoLink.stop();
        ctrlLink.stop();
    });

    // 暴露给控制台调试
    window.senderDebug = {
        settings,
        videoLink,
        ctrlLink,
        startCamera,
        stopCamera,
        decodeControlFrame,
        handleControlFrame,
        gpsSim,
        setGpsSimEnabled,
        startGpsSim,
        stopGpsSim,
        sendSimSystemStatus,
    };

    // ==================== 启动 ====================
    log('发送端调试页面已加载，连接参数来自 config.html');
    videoLink.start();
    ctrlLink.start();
    refreshCameraList();
    startCamera().catch(() => {});
});
