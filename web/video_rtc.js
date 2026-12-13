window.addEventListener('load', () => {

    // 从配置管理器加载视频配置
    const videoConfig = ConfigManager.getVideoConfig();

    // 获取视频参数配置
    const videoParams = ConfigManager.getVideoParams();

    const localId = randomId(4);
    const url = `${videoConfig.signalingUrl}/${localId}`;

    // ========== 优化配置：低延迟 WebRTC ==========
    const config = {
        iceServers: videoConfig.iceServers || [{
                urls: ['stun:stun.l.google.com:19302']
            },
            {
                urls: ['turn:tx.fy403.cn:3478?transport=udp'],
                username: 'fy403',
                credential: 'qwertyuiop'
            },
        ],
        // 低延迟优化配置
        bundlePolicy: videoConfig.bundlePolicy || 'max-bundle',
        rtcpMuxPolicy: videoConfig.rtcpMuxPolicy || 'require',
        // 启用低延迟模式（实验性API，如果支持）
        encodedInsertableStreams: videoConfig.encodedInsertableStreams || false, // 某些浏览器可能不支持
    };

    // Add localStream variable to store the audio stream
    let localStream;
    const peerConnectionMap = {};
    const dataChannelMap = {};
    let reconnectInterval = null; // PeerConnection 自动重连定时器
    let wsReconnectInterval = null; // WebSocket 重连定时器
    let isReconnecting = false; // 全局标记：是否正在重连中（用于避免并发连接）
    let manuallyDisconnected = false; // 手动断开标记：为 true 时禁止任何自动重连

    // ICE 信息存储
    const iceInfoMap = {};

    // 音频控制状态（持久化：刷新/重开页面沿用上次选择）
    const MIC_MUTED_KEY = 'webrtc_mic_muted';
    const SPEAKER_MUTED_KEY = 'webrtc_speaker_muted';
    let isMicMuted = localStorage.getItem(MIC_MUTED_KEY) === 'true';
    let isSpeakerMuted = localStorage.getItem(SPEAKER_MUTED_KEY) === 'true';

    // 更新 ICE 信息展示
    function updateIceInfoDisplay(id, type) {
        const pc = peerConnectionMap[id];
        if (!pc) return;

        // 更新 ICE 状态
        const iceStatusEl = type === 'video' ? document.getElementById('iceStatus') : document.getElementById('dataIceStatus');
        if (iceStatusEl) {
            iceStatusEl.textContent = pc.iceConnectionState || '--';
        }

        // 获取并展示选中的 ICE 候选对
        if (pc.connectionState === 'connected' || pc.iceConnectionState === 'connected' || pc.iceConnectionState === 'completed') {
            pc.getStats().then(stats => {
                let foundPair = false;
                stats.forEach((report) => {
                    // 查找选中的候选对（selected 或 state 为 succeeded）
                    if (report.type === 'candidate-pair' && (report.selected || report.state === 'succeeded')) {
                        foundPair = true;
                        const localCandidateId = report.localCandidateId;
                        const remoteCandidateId = report.remoteCandidateId;

                        if (localCandidateId && remoteCandidateId) {
                            const localCandidate = stats.get(localCandidateId);
                            const remoteCandidate = stats.get(remoteCandidateId);

                            if (localCandidate && remoteCandidate) {
                                // 计算RTT（在更大的作用域内定义，方便后面使用）
                                const rttText = report.currentRoundTripTime ? (report.currentRoundTripTime * 1000).toFixed(0) + 'ms' : '--';
                                const rttMs = report.currentRoundTripTime ? report.currentRoundTripTime * 1000 : 0;

                                // 同步到 E2E 优化器
                                if (typeof PerformanceOptimizer !== 'undefined') {
                                    PerformanceOptimizer.metrics.rtt = rttMs;
                                }

                                // 更新连接类型
                                const connectionTypeEl = type === 'video' ?
                                    document.getElementById('connectionType') :
                                    document.getElementById('dataConnectionType');
                                if (connectionTypeEl) {
                                    const localType = localCandidate.candidateType || 'unknown';
                                    const isRelay = localType === 'relay';
                                    connectionTypeEl.textContent = isRelay ? 'TURN (Relay)' : 'P2P (Direct)';
                                    connectionTypeEl.style.color = isRelay ? '#FFA500' : '#32CD32';
                                }

                                // 更新本地候选（尝试多种可能的字段名）
                                const localCandidateEl = type === 'video' ?
                                    document.getElementById('localCandidate') :
                                    document.getElementById('dataLocalCandidate');
                                if (localCandidateEl) {
                                    // 尝试多种可能的地址字段名
                                    const address = localCandidate.address ||
                                        localCandidate.ip ||
                                        localCandidate.ipAddress ||
                                        '(hidden)';
                                    const port = localCandidate.port || '--';
                                    const protocol = localCandidate.protocol || '--';
                                    const candidateType = localCandidate.candidateType || 'unknown';
                                    localCandidateEl.textContent = `${formatIceAddress(address)}:${port} (${protocol})`;
                                    localCandidateEl.title = `Address: ${address}:${port}\nType: ${candidateType}\nPriority: ${localCandidate.priority || '--'}\nFoundation: ${localCandidate.foundation || '--'}\nRTT: ${rttText}`;
                                }

                                // 更新RTT显示
                                const rttEl = type === 'video' ?
                                    document.getElementById('videoRtt') :
                                    document.getElementById('dataRtt');
                                if (rttEl) {
                                    rttEl.textContent = rttText;
                                    if (rttMs > 150) {
                                        rttEl.style.color = '#FF4500'; // 高延迟：红色
                                    } else if (rttMs > 50) {
                                        rttEl.style.color = '#FFA500'; // 中等延迟：橙色
                                    } else {
                                        rttEl.style.color = '#32CD32'; // 低延迟：绿色
                                    }
                                }

                                // 更新远程候选（尝试多种可能的字段名）
                                const remoteCandidateEl = type === 'video' ?
                                    document.getElementById('remoteCandidate') :
                                    document.getElementById('dataRemoteCandidate');
                                if (remoteCandidateEl) {
                                    const address = remoteCandidate.address ||
                                        remoteCandidate.ip ||
                                        remoteCandidate.ipAddress ||
                                        '(hidden)';
                                    const port = remoteCandidate.port || '--';
                                    const protocol = remoteCandidate.protocol || '--';
                                    const candidateType = remoteCandidate.candidateType || 'unknown';
                                    remoteCandidateEl.textContent = `${formatIceAddress(address)}:${port} (${protocol})`;
                                    remoteCandidateEl.title = `Address: ${address}:${port}\nType: ${candidateType}\nPriority: ${remoteCandidate.priority || '--'}\nFoundation: ${remoteCandidate.foundation || '--'}`;
                                }
                            }
                        }
                    }
                });
                if (!foundPair) {
                    console.warn('No selected ICE candidate pair found');
                }
            }).catch(err => {
                console.warn('Failed to get ICE stats:', err);
            });
        }
    }

    // 解析 ICE 候选字符串
    function parseIceCandidate(candidateStr) {
        if (!candidateStr || candidateStr === '') return null;

        const parts = candidateStr.split(' ');
        if (parts.length < 8) return null;

        return {
            foundation: parts[0],
            componentId: parts[1],
            transport: parts[2],
            priority: parts[3],
            address: parts[4],
            port: parts[5],
            type: parts[7], // 'host', 'srflx', 'relay', etc.
            protocol: parts[2] // 'UDP' or 'TCP'
        };
    }

    const offerId = document.getElementById('offerId');
    const offerBtn = document.getElementById('offerBtn');
    const disconnectBtn = document.getElementById('disconnectBtn');
    const _localId = document.getElementById('localId');
    const remoteVideo = document.getElementById('remoteVideo');
    const statusDiv = document.getElementById('status');
    const muteMicBtn = document.getElementById('muteMicBtn');
    const muteSpeakerBtn = document.getElementById('muteSpeakerBtn');
    _localId.textContent = localId;

    // 从配置加载远程ID
    if (offerId && videoConfig.remoteId) {
        offerId.value = videoConfig.remoteId;
    }

    // 视频配置元素
    const fpsSelect = document.getElementById('fpsSelect');
    const bitrateSelect = document.getElementById('bitrateSelect');
    const fpsCustomInput = document.getElementById('fpsCustomInput');
    const bitrateCustomInput = document.getElementById('bitrateCustomInput');
    const resolutionSelect = document.getElementById('resolutionSelect');
    const resolutionCustomInput = document.getElementById('resolutionCustomInput');

    // 获取当前FPS值（预设或自定义）
    function getCurrentFps() {
        if (fpsSelect && fpsSelect.value == '__custom__') {
            const val = fpsCustomInput ? parseInt(fpsCustomInput.value) : 0;
            return (val > 0 && val <= 120) ? val : 30;
        }
        return fpsSelect ? parseInt(fpsSelect.value) : 30;
    }

    // 获取当前码率值（bps）（预设或自定义）
    function getCurrentBitrate() {
        if (bitrateSelect && bitrateSelect.value == '__custom__') {
            const val = bitrateCustomInput ? parseFloat(bitrateCustomInput.value) : 0;
            return (val > 0 && val <= 100) ? Math.round(val * 1000000) : 8000000;
        }
        return bitrateSelect ? parseInt(bitrateSelect.value) : 8000000;
    }

    // 分辨率下发开关（config.html 可配）：
    //   'auto' 等设备的 video_caps 协商（旧固件不会发 → 保持 -1，最安全）
    //   'on'   强制下发，不等协商（设备已升级但未发 caps 时用）
    //   'off'  始终 -1
    const resolutionSwitchMode = (videoParams && videoParams.resolutionSwitch) || 'auto';

    // 设备端是否支持下发具体分辨率
    let deviceSupportsResolutionSwitch = (resolutionSwitchMode === 'on');

    // 获取当前分辨率（'1920x1080' 或 '-1' 表示保持设备当前值）
    function getCurrentResolution() {
        if (!resolutionSelect || !deviceSupportsResolutionSwitch) return KEEP_RESOLUTION;
        const raw = (resolutionSelect.value == '__custom__') ?
            (resolutionCustomInput ? resolutionCustomInput.value : '') :
            resolutionSelect.value;
        return normalizeResolution(raw);
    }

    // 自定义输入框显隐切换
    function toggleCustomInputs() {
        if (fpsCustomInput) {
            fpsCustomInput.style.display = (fpsSelect && fpsSelect.value == '__custom__') ? 'block' : 'none';
        }
        if (bitrateCustomInput) {
            bitrateCustomInput.style.display = (bitrateSelect && bitrateSelect.value == '__custom__') ? 'block' : 'none';
        }
        if (resolutionCustomInput) {
            resolutionCustomInput.style.display = (resolutionSelect && resolutionSelect.value == '__custom__') ? 'block' : 'none';
        }
    }

    if (fpsSelect) fpsSelect.addEventListener('change', toggleCustomInputs);
    if (bitrateSelect) bitrateSelect.addEventListener('change', toggleCustomInputs);
    if (resolutionSelect) resolutionSelect.addEventListener('change', toggleCustomInputs);

    // ==================== 画质挡位 (V键切换) ====================
    const PRESETS_KEY = 'webrtc_quality_presets';
    // 分辨率格式：宽x高（大小写 x 均可）。'-1' 表示保持设备当前分辨率不变。
    const RESOLUTION_RE = /^(\d{2,4})[xX](\d{2,4})$/;
    const KEEP_RESOLUTION = '-1';
    // 下拉里预置的分辨率选项（不在此列则落到自定义输入）
    const PRESET_RESOLUTIONS = ['640x480', '1280x720', '1920x1080'];

    // 归一化分辨率字符串：非法返回 '-1'（保持），避免把脏数据发给设备
    function normalizeResolution(raw) {
        const m = RESOLUTION_RE.exec(String(raw == null ? '' : raw).trim());
        if (!m) return KEEP_RESOLUTION;
        let w = parseInt(m[1], 10);
        let h = parseInt(m[2], 10);
        if (w < h) {
            const t = w;
            w = h;
            h = t;
        }
        w = Math.floor(w / 2) * 2; // 编码器要求偶数
        h = Math.floor(h / 2) * 2;
        if (w < 160 || w > 4096 || h < 120 || h > 4096) return KEEP_RESOLUTION;
        return `${w}x${h}`;
    }

    // 把分辨率写入下拉控件（不在预置列表则切到自定义）
    function setResolutionControl(value) {
        if (!resolutionSelect) return;
        const res = normalizeResolution(value);
        if (res === KEEP_RESOLUTION) {
            resolutionSelect.value = KEEP_RESOLUTION;
        } else if (PRESET_RESOLUTIONS.includes(res)) {
            resolutionSelect.value = res;
        } else {
            resolutionSelect.value = '__custom__';
            if (resolutionCustomInput) resolutionCustomInput.value = res;
        }
    }

    const defaultPresets = {
        low: {
            fps: 15,
            bitrate: 1000000,
            resolution: '640x480',
            label: '低画质'
        },
        medium: {
            fps: 30,
            bitrate: 4000000,
            resolution: '1280x720',
            label: '中画质'
        },
        high: {
            fps: 60,
            bitrate: 8000000,
            resolution: '1920x1080',
            label: '高画质'
        }
    };

    // 兼容老版本 localStorage 数据：老数据没有 resolution 字段，
    // 按档位补默认值；已有但非法的分辨率回落默认值。
    function migratePresets(saved) {
        const out = JSON.parse(JSON.stringify(defaultPresets));
        if (!saved || typeof saved !== 'object') return out;
        Object.keys(out).forEach(key => {
            const src = saved[key];
            if (!src || typeof src !== 'object') return;
            if (Number.isFinite(Number(src.fps))) out[key].fps = Number(src.fps);
            if (Number.isFinite(Number(src.bitrate))) out[key].bitrate = Number(src.bitrate);
            if (typeof src.resolution === 'string') {
                const res = normalizeResolution(src.resolution);
                out[key].resolution = (res === KEEP_RESOLUTION) ? defaultPresets[key].resolution : res;
            }
            if (typeof src.label === 'string' && src.label) out[key].label = src.label;
        });
        return out;
    }

    // 从 localStorage 同步 config 中用户保存的 preset 值
    let qualityPresets;
    try {
        const savedRaw = localStorage.getItem(PRESETS_KEY);
        qualityPresets = migratePresets(savedRaw ? JSON.parse(savedRaw) : null);
    } catch (e) {
        qualityPresets = JSON.parse(JSON.stringify(defaultPresets));
    }
    const presetOrder = ['medium', 'low', 'high'];

    // 同步 preset 值到按钮 data 属性和文字
    function syncPresetButtons() {
        presetOrder.forEach(key => {
            const btn = document.querySelector(`.quality-preset-btn[data-preset="${key}"]`);
            if (btn && qualityPresets[key]) {
                btn.dataset.fps = qualityPresets[key].fps;
                btn.dataset.bitrate = qualityPresets[key].bitrate;
                btn.dataset.resolution = qualityPresets[key].resolution;
                btn.textContent = qualityPresets[key].label;
            }
        });
    }
    syncPresetButtons();

    function applyQualityPreset(presetKey) {
        const preset = qualityPresets[presetKey];
        if (!preset) return;
        // 更新 FPS
        const presetFpsVals = [10, 15, 30, 60];
        if (presetFpsVals.includes(preset.fps)) {
            fpsSelect.value = preset.fps.toString();
        } else {
            fpsSelect.value = '__custom__';
            if (fpsCustomInput) fpsCustomInput.value = preset.fps;
        }
        // 更新码率
        const presetBrVals = [1000000, 2000000, 5000000, 8000000];
        if (presetBrVals.includes(preset.bitrate)) {
            bitrateSelect.value = preset.bitrate.toString();
        } else {
            bitrateSelect.value = '__custom__';
            if (bitrateCustomInput) bitrateCustomInput.value = (preset.bitrate / 1000000).toFixed(1);
        }
        // 更新分辨率（缺省/非法时保持设备当前分辨率，即 '-1'）
        setResolutionControl(preset.resolution || KEEP_RESOLUTION);
        toggleCustomInputs();
        highlightQualityPreset(presetKey);
        showQualityToast(preset);

        // 自动发送视频配置到设备
        autoSendVideoConfig();
    }

    function autoSendVideoConfig() {
        const activeIds = Object.keys(dataChannelMap);
        if (activeIds.length === 0) return;
        const dc = dataChannelMap[activeIds[0]];
        if (!dc || dc.readyState !== 'open') return;
        sendVideoParams(dc);
    }

    // 请求对端循环切换下一个摄像头（与设备 HUD 上的摄像头图标行为一致）
    function sendCameraSwitchCommand() {
        const activeIds = Object.keys(dataChannelMap);
        if (activeIds.length === 0) {
            updateStatus('No data channel connected');
            return false;
        }
        const dc = dataChannelMap[activeIds[0]];
        if (!dc || dc.readyState !== 'open') {
            updateStatus('Data channel not ready');
            return false;
        }
        try {
            dc.send(JSON.stringify({ type: 'camera_switch' }));
            console.log('Sent camera switch command');
            updateStatus('Camera switch requested');
            return true;
        } catch (e) {
            console.error('Error sending camera switch command:', e);
            updateStatus('Failed to request camera switch: ' + e.message);
            return false;
        }
    }

    // 供 AI 工具复用：与全局 C 键、设备 HUD 摄像头图标完全相同的循环切换入口
    window.VideoRTC = Object.assign(window.VideoRTC || {}, {
        requestCameraSwitch: sendCameraSwitchCommand
    });

    function highlightQualityPreset(presetKey) {
        document.querySelectorAll('.quality-preset-btn').forEach(btn => {
            const isActive = btn.dataset.preset === presetKey;
            btn.classList.toggle('active', isActive);
            btn.tabIndex = isActive ? 0 : -1;
        });
    }

    function getActivePreset() {
        const btn = document.querySelector('.quality-preset-btn.active');
        return btn ? btn.dataset.preset : null;
    }

    // 点击切换
    document.querySelectorAll('.quality-preset-btn').forEach(btn => {
        btn.addEventListener('click', () => applyQualityPreset(btn.dataset.preset));
    });

    // 全局 V 键循环切换
    let qualityToastTimer = null;
    let lastQualitySwitchTime = 0;
    const MIN_SWITCH_INTERVAL = 3000; // 最小切换间隔 3 秒

    function showQualityToast(preset, isWarning) {
        const toast = document.getElementById('qualityToast');
        if (!toast) return;
        if (isWarning) {
            toast.innerHTML = `<span class="toast-label">⚠ 切换过于频繁</span><span class="toast-info">请间隔${Math.ceil(MIN_SWITCH_INTERVAL / 1000)}秒后再切换</span>`;
            toast.classList.add('warning');
        } else {
            const mbps = (preset.bitrate / 1000000).toFixed(1);
            const res = normalizeResolution(preset.resolution);
            // 设备不支持分辨率切换时（旧固件）实际保持原分辨率
            const resText = (res === KEEP_RESOLUTION || !deviceSupportsResolutionSwitch) ? '分辨率保持' : res;
            toast.innerHTML = `<span class="toast-label">${preset.label}</span><span class="toast-info">${resText} · ${preset.fps}fps · ${mbps}Mbps</span>`;
            toast.classList.remove('warning');
        }
        toast.classList.add('show');
        if (qualityToastTimer) clearTimeout(qualityToastTimer);
        qualityToastTimer = setTimeout(() => {
            toast.classList.remove('show');
            toast.classList.remove('warning');
        }, 2000);
    }

    // 显示当前画质挡位，持续显示直到下次切换
    function showQualityDisplay(presetKey) {
        const preset = qualityPresets[presetKey];
        if (!preset) return;
        const qualityItem = document.getElementById('videoQualityStatItem');
        const qualityLabel = document.getElementById('videoQualityPreset');
        if (!qualityItem || !qualityLabel) return;
        qualityLabel.textContent = preset.label;
        qualityItem.style.display = '';
        // 不再自动隐藏，保持持续显示
    }

    document.addEventListener('keydown', (e) => {
        if (e.code !== 'KeyV') return;
        const el = document.activeElement;
        if (el && (el.tagName === 'INPUT' || el.tagName === 'TEXTAREA' || el.tagName === 'SELECT' || el.isContentEditable)) return;
        e.preventDefault();

        // 仅在全屏模式下限制切换频率
        if (document.fullscreenElement) {
            const now = Date.now();
            if (now - lastQualitySwitchTime < MIN_SWITCH_INTERVAL) {
                const defaultPreset = qualityPresets[getActivePreset() || 'medium'];
                showQualityToast(defaultPreset, true);
                return;
            }
            lastQualitySwitchTime = now;
        }

        const curKey = getActivePreset() || 'medium';
        const curIdx = presetOrder.indexOf(curKey);
        const nextIdx = (curIdx + 1) % presetOrder.length;
        applyQualityPreset(presetOrder[nextIdx]);
        showQualityDisplay(presetOrder[nextIdx]);
    });

    // 全局 C 键：请求对端摄像头循环切换到下一个
    document.addEventListener('keydown', (e) => {
        if (e.code !== 'KeyC' || e.repeat) return;
        const el = document.activeElement;
        if (el && (el.tagName === 'INPUT' || el.tagName === 'TEXTAREA' || el.tagName === 'SELECT' || el.isContentEditable)) return;
        e.preventDefault();
        sendCameraSwitchCommand();
    });

    // 根据当前 fps/bitrate/resolution 匹配画质挡位
    // resolution 为 undefined 时（老配置）只按 fps+bitrate 匹配，保证向后兼容
    function matchQualityPreset(fps, bitrate, resolution) {
        const res = (resolution === undefined || resolution === null) ? null : normalizeResolution(resolution);
        for (const [key, preset] of Object.entries(qualityPresets)) {
            if (preset.fps !== fps || preset.bitrate !== bitrate) continue;
            if (res !== null && res !== normalizeResolution(preset.resolution)) continue;
            return key;
        }
        return null;
    }
    // ==================== 画质挡位 END ====================

    // 从配置加载视频参数默认值
    function loadVideoParamsFromConfig() {
        if (!videoParams) return;

        // 设置帧率
        if (fpsSelect && videoParams.fps) {
            const fpsOptions = Array.from(fpsSelect.options);
            const matchingOption = fpsOptions.find(option => parseInt(option.value) === videoParams.fps);
            if (matchingOption) {
                fpsSelect.value = videoParams.fps.toString();
            } else {
                // 不在预设中，切到自定义
                fpsSelect.value = '__custom__';
                if (fpsCustomInput) fpsCustomInput.value = videoParams.fps;
            }
        }

        // 设置码率
        if (bitrateSelect && videoParams.bitrate) {
            const bitrateOptions = Array.from(bitrateSelect.options);
            const matchingOption = bitrateOptions.find(option => parseInt(option.value) === videoParams.bitrate);
            if (matchingOption) {
                bitrateSelect.value = videoParams.bitrate.toString();
            } else {
                // 不在预设中，切到自定义（显示Mbps）
                bitrateSelect.value = '__custom__';
                if (bitrateCustomInput) bitrateCustomInput.value = (videoParams.bitrate / 1000000).toFixed(1);
            }
        }

        // 设置分辨率（'-1'/空/缺省 表示保持设备当前分辨率）
        if (resolutionSelect) {
            const savedRes = videoParams.resolution;
            if (savedRes === undefined || savedRes === null || savedRes === '' || savedRes === KEEP_RESOLUTION) {
                resolutionSelect.value = KEEP_RESOLUTION;
            } else {
                setResolutionControl(savedRes);
            }
        }

        toggleCustomInputs();

        // 匹配画质挡位（老配置无 resolution 字段时按 fps+bitrate 匹配）
        let mp = matchQualityPreset(videoParams.fps || 30, videoParams.bitrate || 8000000, videoParams.resolution);
        if (!mp) {
            mp = matchQualityPreset(videoParams.fps || 30, videoParams.bitrate || 8000000);
        }
        highlightQualityPreset(mp); // 无匹配不高亮假 preset
    }

    // 页面加载时从配置加载默认值
    loadVideoParamsFromConfig();

    // 发送视频参数到设备
    function sendVideoParams(dataChannel, paramsToSend = null) {
        // 如果传入了参数则使用传入的参数，否则从界面获取当前值
        // resolution 传 '-1' 表示保持设备当前值不变（兼容旧设备端逻辑），
        // 传 '1920x1080' 这类具体值时设备端会缩放编码分辨率。
        // format 固定传 '-1'（暂不支持动态切换采集格式）
        const videoParamsToSend = paramsToSend || {
            fps: getCurrentFps(),
            bitrate: getCurrentBitrate()
        };
        // 未显式传入 resolution 时取界面当前值
        const resolutionToSend = (paramsToSend && paramsToSend.resolution !== undefined) ?
            normalizeResolution(paramsToSend.resolution) : getCurrentResolution();

        const configMsg = {
            type: 'video_config',
            resolution: resolutionToSend,
            fps: videoParamsToSend.fps || 30,
            bitrate: videoParamsToSend.bitrate || 8000000,
            format: '-1'
        };

        try {
            dataChannel.send(JSON.stringify(configMsg));
            console.log('Sent video params:', configMsg);
            updateStatus(`Video config sent: ${configMsg.resolution}, ${configMsg.fps}fps, ${configMsg.bitrate}bps`);
            return true;
        } catch (e) {
            console.error('Error sending video params:', e);
            updateStatus('Failed to send video config: ' + e.message);
            return false;
        }
    }

    // 手动应用视频配置按钮
    const applyVideoConfigBtn = document.getElementById('applyVideoConfigBtn');
    if (applyVideoConfigBtn) {
        applyVideoConfigBtn.addEventListener('click', () => {
            // 获取当前活跃的 DataChannel
            const activeIds = Object.keys(dataChannelMap);
            if (activeIds.length === 0) {
                updateStatus('No data channel connected');
                return;
            }

            const dc = dataChannelMap[activeIds[0]];
            if (!dc || dc.readyState !== 'open') {
                updateStatus('Data channel not ready');
                return;
            }

            // 从界面获取当前配置值并发送
            const currentParams = {
                fps: getCurrentFps(),
                bitrate: getCurrentBitrate(),
                resolution: getCurrentResolution()
            };

            // 发送配置到设备（index.html 不持久化，配置由 config.html 管理）
            sendVideoParams(dc, currentParams);
        });
    }




    // Track status elements
    const videoTrackStatus = document.getElementById('videoTrackStatus');
    const audioTrackStatus = document.getElementById('audioTrackStatus');

    // Function to update track status indicators
    function updateTrackStatus() {
        if (!remoteVideo.srcObject) {
            // No stream - both tracks disabled
            updateStatusIcon(videoTrackStatus, false);
            updateStatusIcon(audioTrackStatus, false);
            return;
        }

        const tracks = remoteVideo.srcObject.getTracks();
        const videoTracks = tracks.filter(t => t.kind === 'video');
        const audioTracks = tracks.filter(t => t.kind === 'audio');

        // Update video track status
        const videoEnabled = videoTracks.length > 0 && videoTracks[0].enabled;
        updateStatusIcon(videoTrackStatus, videoEnabled);

        // Update audio track status
        const audioEnabled = audioTracks.length > 0 && audioTracks[0].enabled;
        updateStatusIcon(audioTrackStatus, audioEnabled);
    }

    // Function to update a single status icon
    function updateStatusIcon(element, enabled) {
        if (!element) return;
        if (enabled) {
            element.classList.add('active');
            element.classList.remove('inactive');
        } else {
            element.classList.remove('active');
            element.classList.add('inactive');
        }
    }

    // Initialize track status
    updateTrackStatus();

    // ========== 视频统计更新模块 ==========
    const videoStatsElements = {
        fps: document.getElementById('videoFps'),
        bitrate: document.getElementById('videoBitrate'),
        delay: document.getElementById('videoDelay'),
        jitter: document.getElementById('videoJitter'),
        decode: document.getElementById('videoDecode'),
        codec: document.getElementById('videoCodec'),
        resolution: document.getElementById('videoResolution')
    };

    let lastBytesReceived = 0;
    let lastTimestamp = Date.now();

    // ========== 关键帧请求控制 ==========
    let lastFirCount = 0;
    let lastPliCount = 0;
    let firRequestTimes = []; // 记录FIR请求时间
    let pliRequestTimes = []; // 记录PLI请求时间
    const FIR_REQUEST_INTERVAL = 2000; // FIR请求最小间隔2秒
    const PLI_REQUEST_INTERVAL = 1000; // PLI请求最小间隔1秒

    // 更新视频统计信息
    async function updateVideoStats() {
        if (!remoteVideo.srcObject) {
            return;
        }

        const activeConnections = Object.values(peerConnectionMap).filter(
            pc => pc && pc.connectionState === 'connected'
        );

        if (activeConnections.length === 0) return;

        const pc = activeConnections[0];

        try {
            const stats = await pc.getStats();
            let videoStats = null;
            let inboundAudioStats = null;

            // 查找入站视频和音频统计
            for (const [, report] of stats.entries()) {
                if (report.type === 'inbound-rtp' && report.kind === 'video') {
                    videoStats = report;
                }
                if (report.type === 'inbound-rtp' && report.kind === 'audio') {
                    inboundAudioStats = report;
                }
            }

            if (!videoStats) return;

            // 更新 FPS
            const fps = videoStats.framesPerSecond || 0;
            if (videoStatsElements.fps) {
                videoStatsElements.fps.textContent = fps.toFixed(1);
            }

            // 更新码率
            const bytesReceived = videoStats.bytesReceived || 0;
            const now = Date.now();
            const timeDiff = (now - lastTimestamp) / 1000; // 秒
            const bytesDiff = bytesReceived - lastBytesReceived;
            const bitrate = timeDiff > 0 ? (bytesDiff * 8 / 1000) : 0; // Kbps

            if (videoStatsElements.bitrate) {
                if (bitrate >= 1000) {
                    videoStatsElements.bitrate.textContent = (bitrate / 1000).toFixed(2) + ' Mbps';
                } else {
                    videoStatsElements.bitrate.textContent = bitrate.toFixed(0) + ' Kbps';
                }
            }

            lastBytesReceived = bytesReceived;
            lastTimestamp = now;

            // 更新延时指标：先用最近 1 秒的 stats 差分刷新指标，再显示。
            // 不能直接用 jitterBufferDelay / jitterBufferEmittedCount：那是连接建立以来的
            // 会话平均，会越跑越高、刷新页面才归零。
            if (typeof PerformanceOptimizer !== 'undefined' &&
                typeof PerformanceOptimizer.updateMetricsFromReport === 'function') {
                PerformanceOptimizer.updateMetricsFromReport(videoStats);
                const metrics = PerformanceOptimizer.metrics;

                if (videoStatsElements.delay) {
                    const delayVal = metrics.totalPlaybackDelay || 0;
                    videoStatsElements.delay.textContent = delayVal.toFixed(0) + ' ms';
                    if (delayVal > 200) {
                        videoStatsElements.delay.style.color = '#FF4500';
                    } else if (delayVal > 100) {
                        videoStatsElements.delay.style.color = '#FFA500';
                    } else {
                        videoStatsElements.delay.style.color = '#32CD32';
                    }
                }

                if (videoStatsElements.jitter) {
                    const jitterVal = metrics.avgJitterBufferDelay || 0;
                    videoStatsElements.jitter.textContent = jitterVal.toFixed(0) + ' ms';
                    videoStatsElements.jitter.style.color = jitterVal > 50 ? '#FFA500' : '#32CD32';
                }

                if (videoStatsElements.decode) {
                    const decodeVal = metrics.avgDecodeTime || 0;
                    videoStatsElements.decode.textContent = decodeVal.toFixed(0) + ' ms';
                    videoStatsElements.decode.style.color = decodeVal > 20 ? '#FFA500' : '#32CD32';
                }
            }

            // 更新编解码器信息
            if (videoStats.codecId) {
                const codecReport = stats.get(videoStats.codecId);
                if (codecReport && codecReport.mimeType) {
                    const codecName = codecReport.mimeType.split('/')[1].toUpperCase();
                    if (videoStatsElements.codec) {
                        videoStatsElements.codec.textContent = codecName;
                    }
                }
            }

            // ========== 帧间延迟监控 ==========
            const interFrameDelayStDev = videoStats.totalSquaredInterFrameDelay / (videoStats.framesDecoded || 1);

            // 如果帧间延迟标准差过大，警告
            if (interFrameDelayStDev > 0.0001) { // 阈值：0.0001秒 = 0.1ms
                // console.warn('⚠️ High inter-frame delay variation:', {
                //     '标准差': (interFrameDelayStDev * 1000).toFixed(2) + 'ms',
                //     '平均帧间隔': ((videoStats.totalInterFrameDelay / videoStats.framesDecoded) * 1000).toFixed(2) + 'ms',
                //     '预期帧间隔': (1000 / (videoStats.framesPerSecond || 30)).toFixed(2) + 'ms'
                // });
            }

            // 更新分辨率信息
            if (videoStats.frameWidth && videoStats.frameHeight && videoStatsElements.resolution) {
                videoStatsElements.resolution.textContent = `${videoStats.frameWidth}x${videoStats.frameHeight}`;
            }

            // ========== 关键帧请求监控 ==========
            const firCount = videoStats.firCount || 0;
            const pliCount = videoStats.pliCount || 0;

            // 检测FIR请求
            if (firCount > lastFirCount) {
                const now = Date.now();
                firRequestTimes.push(now);

                // 清理10秒前的记录
                firRequestTimes = firRequestTimes.filter(t => now - t < 10000);

                // 如果10秒内FIR请求超过3次，警告
                if (firRequestTimes.length > 3) {
                    console.warn('⚠️ FIR request too frequent:', firRequestTimes.length, 'times in 10s');
                }

                lastFirCount = firCount;
            }

            // 检测PLI请求
            if (pliCount > lastPliCount) {
                const now = Date.now();
                pliRequestTimes.push(now);

                // 清理10秒前的记录
                pliRequestTimes = pliRequestTimes.filter(t => now - t < 10000);

                // 如果10秒内PLI请求超过5次，警告
                if (pliRequestTimes.length > 5) {
                    console.warn('⚠️ PLI request too frequent:', pliRequestTimes.length, 'times in 10s');
                }

                lastPliCount = pliCount;
            }

            // 更新音频波纹效果 - 检测是否在接收音频
            if (inboundAudioStats) {
                const audioLevel = inboundAudioStats.audioLevel || 0;
                const speakerIndicator = document.getElementById('speakerIndicator');

                if (speakerIndicator) {
                    if (audioLevel > 0.01) {
                        speakerIndicator.classList.add('active');
                    } else {
                        speakerIndicator.classList.remove('active');
                    }
                }
            }

        } catch (err) {
            console.warn('Failed to update video stats:', err);
        }
    }

    // 每秒更新视频统计
    setInterval(updateVideoStats, 1000);

    // ========== 音频控制模块 ==========
    /** 把当前静音状态同步到按钮外观和视频元素（页面启动时也要调用，恢复持久化状态）。 */
    function applyMuteButtons() {
        if (muteMicBtn) {
            muteMicBtn.classList.toggle('btn-muted', isMicMuted);
            muteMicBtn.textContent = isMicMuted ? '🎤 (MUTED)' : '🎤';
        }
        if (muteSpeakerBtn) {
            muteSpeakerBtn.classList.toggle('btn-muted', isSpeakerMuted);
            muteSpeakerBtn.textContent = isSpeakerMuted ? '🔊 (MUTED)' : '🔊';
        }
        if (remoteVideo) remoteVideo.muted = isSpeakerMuted;
    }

    // 初始化音频控制按钮
    function initAudioControls() {
        applyMuteButtons();
        // 麦克风静音按钮
        if (muteMicBtn) {
            muteMicBtn.addEventListener('click', () => {
                if (!localStream) {
                    updateStatus('No audio stream available');
                    return;
                }

                const audioTracks = localStream.getAudioTracks();
                if (audioTracks.length === 0) {
                    updateStatus('No microphone track found');
                    return;
                }

                isMicMuted = !isMicMuted;
                localStorage.setItem(MIC_MUTED_KEY, isMicMuted.toString());
                audioTracks.forEach(track => {
                    track.enabled = !isMicMuted;
                });

                applyMuteButtons();
                updateStatus(isMicMuted ? 'Microphone muted' : 'Microphone unmuted');

                // 如果麦克风静音,立即停止啸叫
                if (isMicMuted && isSpeakerMuted === false) {
                    updateStatus('Microphone muted - echo feedback suppressed');
                }
            });
        }

        // 扬声器静音按钮
        if (muteSpeakerBtn) {
            muteSpeakerBtn.addEventListener('click', () => {
                isSpeakerMuted = !isSpeakerMuted;
                localStorage.setItem(SPEAKER_MUTED_KEY, isSpeakerMuted.toString());
                applyMuteButtons();
                updateStatus(isSpeakerMuted ? 'Speaker muted' : 'Speaker unmuted');

                // 如果扬声器静音,立即停止啸叫
                if (isSpeakerMuted && isMicMuted === false) {
                    updateStatus('Speaker muted - echo feedback suppressed');
                }
            });
        }
    }

    // 初始化音频控制
    initAudioControls();

    // ========== 音频发送检测模块 ==========
    let audioContext = null;
    let analyser = null;

    // 初始化音频分析
    async function setupAudioAnalysis() {
        if (!localStream) return;

        try {
            // 创建音频上下文
            audioContext = new(window.AudioContext || window['webkitAudioContext'])();

            // 创建分析器
            analyser = audioContext.createAnalyser();
            analyser.fftSize = 256;
            analyser.smoothingTimeConstant = 0.8;

            // 连接音频源
            const audioTracks = localStream.getAudioTracks();
            if (audioTracks.length > 0) {
                const source = audioContext.createMediaStreamSource(localStream);
                source.connect(analyser);

                // 开始检测音频
                detectAudioActivity();
            }
        } catch (err) {
            console.warn('Failed to setup audio analysis:', err);
        }
    }

    // 检测麦克风活动
    function detectAudioActivity() {
        if (!analyser) return;

        const dataArray = new Uint8Array(analyser.frequencyBinCount);
        const micIndicator = document.getElementById('micIndicator');

        function checkAudioLevel() {
            analyser.getByteFrequencyData(dataArray);

            // 计算平均音量
            let sum = 0;
            let peak = 0;
            for (let i = 0; i < dataArray.length; i++) {
                sum += dataArray[i];
                if (dataArray[i] > peak) peak = dataArray[i];
            }
            const average = sum / dataArray.length;

            // 更新麦克风指示器
            if (micIndicator) {
                if (average > 30) {
                    micIndicator.classList.add('active');
                } else {
                    micIndicator.classList.remove('active');
                }
            }

            // 诊断: 每60帧(~1秒)输出一次麦克风音量
            checkAudioLevel._frameCount = (checkAudioLevel._frameCount || 0) + 1;
            if (checkAudioLevel._frameCount % 60 === 0) {
                console.log(`🎤 Mic Level: avg=${average.toFixed(1)}, peak=${peak}, threshold=30`);
            }

            requestAnimationFrame(checkAudioLevel);
        }

        checkAudioLevel();
    }

    // 在获取本地流后初始化音频分析
    const originalGetLocalStream = getLocalStream;
    getLocalStream = async function () {
        await originalGetLocalStream();
        if (localStream) {
            setupAudioAnalysis();
        }
    };

    // ========== 性能优化模块 ==========
    const PerformanceOptimizer = new WebRTCOptimizer(remoteVideo);

    // 初始化性能优化器
    PerformanceOptimizer.init();

    // 启动端到端延时统计报告（每2秒通过 DataChannel 推送前端指标到服务端）
    PerformanceOptimizer.startE2EReporting();

    // Fullscreen functionality - handle F key press
    function toggleFullscreen() {
        // Use video-with-overlay to include all status overlays in fullscreen
        const videoWithOverlay = document.querySelector('.video-with-overlay');
        if (!videoWithOverlay) {
            console.warn('Video with overlay container not found');
            return;
        }

        // Check if already in fullscreen (handle different browser prefixes)
        const isFullscreen = document.fullscreenElement ||
            document.webkitFullscreenElement ||
            document.mozFullScreenElement ||
            document.msFullscreenElement;

        if (isFullscreen) {
            // Exit fullscreen
            if (document.exitFullscreen) {
                document.exitFullscreen().catch(err => console.warn('Exit fullscreen:', err.message));
            } else if (document.webkitExitFullscreen) {
                document.webkitExitFullscreen();
            } else if (document.mozCancelFullScreen) {
                document.mozCancelFullScreen();
            } else if (document.msExitFullscreen) {
                document.msExitFullscreen();
            }
            console.log('Exited fullscreen');
            updateStatus('Exited fullscreen');
        } else {
            // Enter fullscreen
            if (videoWithOverlay.requestFullscreen) {
                videoWithOverlay.requestFullscreen().catch(err => console.warn('Fullscreen not available:', err.message));
            } else if (videoWithOverlay.webkitRequestFullscreen) {
                videoWithOverlay.webkitRequestFullscreen();
            } else if (videoWithOverlay.mozRequestFullScreen) {
                videoWithOverlay.mozRequestFullScreen();
            } else if (videoWithOverlay.msRequestFullscreen) {
                videoWithOverlay.msRequestFullscreen();
            }
            console.log('Entered fullscreen');
            updateStatus('Entered fullscreen');
        }
    }

    // Add keyboard event listener for F key
    window.addEventListener('keydown', (e) => {
        // Check if F key is pressed (keyCode 70 or key 'f' or 'F')
        if (e.key === 'f' || e.key === 'F' || e.keyCode === 70) {
            // Don't trigger if user is typing in an input field
            if (e.target.tagName === 'INPUT' || e.target.tagName === 'TEXTAREA' || e.target.isContentEditable) {
                return;
            }
            e.preventDefault();
            toggleFullscreen();
        }
    });

    // Fullscreen button click handler
    const fullscreenBtn = document.getElementById('fullscreenBtn');
    if (fullscreenBtn) {
        fullscreenBtn.addEventListener('click', () => {
            toggleFullscreen();
        });
    }

    // Get local audio stream with echo cancellation enabled
    async function getLocalStream() {
        try {
            const audioConstraints = {
                echoCancellation: true,
                noiseSuppression: true,
                autoGainControl: true,
                sampleRate: 48000,
                channelCount: 1,
            };

            // 如果选择了特定麦克风, 锁定设备
            if (micSelector && micSelector.value) {
                audioConstraints.deviceId = {
                    exact: micSelector.value
                };
            }

            localStream = await navigator.mediaDevices.getUserMedia({
                audio: audioConstraints,
                video: false,
            });
            console.log('获取本地音频流成功');
        } catch (error) {
            console.error('获取本地音频流失败:', error);
            // 如果带约束的失败,尝试回退到基础设置
            try {
                localStream = await navigator.mediaDevices.getUserMedia({
                    audio: true,
                    video: false,
                });
                console.log('获取本地音频流成功(使用基础设置)');
            } catch (fallbackError) {
                console.error('获取本地音频流失败(回退):', fallbackError);
            }
        }

        // 诊断: 打印音频轨实际状态
        if (localStream) {
            // 重启后 getUserMedia 返回的是全新轨道，必须重新应用持久化的静音状态
            localStream.getAudioTracks().forEach(track => { track.enabled = !isMicMuted; });
            const audioTracks = localStream.getAudioTracks();
            console.log(`共 ${audioTracks.length} 个音频轨`);
            audioTracks.forEach((track, i) => {
                console.log(`音频轨[${i}]: label="${track.label}", enabled=${track.enabled}, muted=${track.muted}, readyState=${track.readyState}`, track.getSettings());
            });

            // 诊断: 列出所有音频设备
            try {
                const devices = await navigator.mediaDevices.enumerateDevices();
                const mics = devices.filter(d => d.kind === 'audioinput');
                console.log(`检测到 ${mics.length} 个麦克风:`, mics.map(d => `"${d.label}" (${d.deviceId.substring(0,8)}...)`));
            } catch (e) {}
        }
    }

    console.log('Connecting to signaling...');
    openSignaling(url)
        .then(async (ws) => {
            console.log('WebSocket connected, signaling ready');
            updateStatus('Signaling connected');
            stopWsReconnect(); // WebSocket 连接成功，停止重连

            // Get local audio stream before enabling connections
            await getLocalStream();

            // 获得媒体权限后，重新枚举设备以获取设备标签
            if (localStream) {
                populateDeviceSelectors();
            }

            offerId.disabled = false;
            offerBtn.disabled = false;
            offerBtn.onclick = () => offerPeerConnection(ws, offerId.value);
            if (offerId.value) {
                offerBtn.click();
            }
        })
        .catch((err) => {
            console.error(err);
            updateStatus('Signaling connection failed: ' + err.message);
            // 连接失败时也启动重连
            startWsReconnect(url);
        });

    function updateStatus(message) {
        statusDiv.textContent = 'Status: ' + message;
        console.log('Status: ' + message);
    }

    // Helper function to show/hide the "No Signal" overlay
    function toggleNoSignalOverlay(show) {
        const overlay = document.getElementById('noSignalOverlay');
        if (overlay) {
            overlay.style.display = show ? 'flex' : 'none';
        }
    }

    // Helper function to show play button when autoplay fails
    function showPlayButton() {
        // Check if play button already exists
        let playButton = document.getElementById('playButton');
        if (playButton) {
            playButton.style.display = 'block';
            return;
        }

        // Create play button
        playButton = document.createElement('button');
        playButton.id = 'playButton';
        playButton.textContent = '点击播放';
        playButton.style.position = 'absolute';
        playButton.style.top = '50%';
        playButton.style.left = '50%';
        playButton.style.transform = 'translate(-50%, -50%)';
        playButton.style.zIndex = '20';
        playButton.style.padding = '12px 24px';
        playButton.style.backgroundColor = '#4f46e5';
        playButton.style.color = 'white';
        playButton.style.border = 'none';
        playButton.style.borderRadius = '8px';
        playButton.style.fontSize = '16px';
        playButton.style.cursor = 'pointer';
        playButton.style.boxShadow = '0 4px 6px rgba(0, 0, 0, 0.1)';

        playButton.onclick = function () {
            const video = document.getElementById('remoteVideo');
            if (video && video.srcObject) {
                video.play().then(() => {
                    console.log('Media playback started by user interaction');
                    updateStatus('Media playing');
                    playButton.style.display = 'none';
                    toggleNoSignalOverlay(false);
                }).catch(err => {
                    console.error('Error playing media:', err);
                    updateStatus('Media play failed: ' + err.message);
                });
            }
        };

        // Add button to video container
        const videoContainer = document.querySelector('.video-container');
        if (videoContainer) {
            videoContainer.appendChild(playButton);
        }
    }

    function openSignaling(url) {
        return new Promise((resolve, reject) => {
            const ws = new WebSocket(url);
            ws.onopen = () => {
                console.log('Signaling WebSocket connected');
                resolve(ws);
            };
            ws.onerror = () => reject(new Error('WebSocket error'));
            ws.onclose = () => {
                console.error('Signaling WebSocket disconnected');
                updateStatus('Signaling disconnected');
                // 启动 WebSocket 自动重连
                startWsReconnect(url);
            };
            ws.onmessage = (e) => {
                if (typeof (e.data) != 'string')
                    return;
                const message = JSON.parse(e.data);
                console.log('Received signaling message:', message);
                const {
                    id,
                    type
                } = message;

                let pc = peerConnectionMap[id];
                if (!pc) {
                    if (type != 'offer')
                        return;

                    // Create PeerConnection for answer
                    console.log(`Answering to ${id}`);
                    updateStatus(`Incoming call from ${id}`);
                    pc = createPeerConnection(ws, id);

                    // 添加本地音频轨道到应答连接(修复: 应答方未发送音频的bug)
                    if (localStream) {
                        localStream.getAudioTracks().forEach(track => pc.addTrack(track, localStream));
                        console.log('Added local audio tracks to PeerConnection (answer)');
                    }
                }

                switch (type) {
                    case 'offer':
                    case 'answer':
                        console.log(`Setting remote ${type} from ${id}`);
                        pc.setRemoteDescription(new RTCSessionDescription({
                            sdp: message.description,
                            type: message.type,
                        })).then(() => {
                            console.log(`Set remote ${type} successfully, connectionState: ${pc.connectionState}, iceState: ${pc.iceConnectionState}`);
                            // 收到 answer 后，重置重连状态
                            if (type == 'answer') {
                                isReconnecting = false;
                            }
                            if (type == 'offer') {
                                // Send answer
                                updateStatus(`Creating answer for ${id}`);
                                sendLocalDescription(ws, id, pc, 'answer');
                            }
                        }).catch(err => {
                            console.error(`Error setting remote ${type}:`, err);
                            updateStatus(`Error setting remote ${type}: ${err.message}`);
                        });
                        break;

                    case 'candidate':
                        console.log(`Adding ICE candidate from ${id}`);
                        pc.addIceCandidate(new RTCIceCandidate({
                            candidate: message.candidate,
                            sdpMid: message.mid,
                            sdpMLineIndex: message.sdpMLineIndex
                        })).then(() => {
                            console.log(`Added ICE candidate successfully, iceState: ${pc.iceConnectionState}`);
                        }).catch(err => {
                            console.error('Error adding ICE candidate:', err);
                        });
                        break;
                }
            }
        });
    }

    function offerPeerConnection(ws, id) {
        if (!id) {
            alert('Please enter a remote ID');
            return;
        }

        // 手动发起连接，解除手动断开标记，允许后续自动重连
        manuallyDisconnected = false;

        // Create PeerConnection
        console.log(`Offering to ${id}`);
        updateStatus(`Offering to ${id}`);
        const pc = createPeerConnection(ws, id);

        // Add only audio tracks to PeerConnection
        if (localStream) {
            localStream.getAudioTracks().forEach(track => pc.addTrack(track, localStream));
            console.log('Added local audio tracks to PeerConnection');
        }

        // Create DataChannel
        const label = "test";
        console.log(`Creating DataChannel with label "${label}"`);
        const dc = pc.createDataChannel(label);
        // 保存 ws 引用到 data channel，用于错误处理时的重连
        dc._ws = ws;
        setupDataChannel(dc, id);

        // 添加超时检测：如果5秒内没有收到任何 ICE 候选或 answer，认为对端可能不在线
        pc._connectionTimeout = setTimeout(() => {
            const currentPc = peerConnectionMap[id];
            if (currentPc === pc) {
                const state = pc.connectionState;
                const iceState = pc.iceConnectionState;

                // 如果还在 new 状态，说明对端没有响应，强制关闭并允许重连
                if (state === 'new') {
                    console.warn(`Connection timeout for ${id}, state: ${state}/${iceState}, forcing close`);
                    updateStatus(`Connection timeout to ${id} (no response)`);
                    try {
                        pc.close();
                    } catch (e) {
                        console.warn('Error closing timed-out peer connection:', e);
                    }
                    if (peerConnectionMap[id] === pc) {
                        delete peerConnectionMap[id];
                    }
                    if (dataChannelMap[id]) {
                        delete dataChannelMap[id];
                    }
                    isReconnecting = false; // 重置状态，允许重连
                }
            }
        }, 5000); // 5秒超时

        // Send offer
        updateStatus(`Creating offer for ${id}`);
        sendLocalDescription(ws, id, pc, 'offer');
    }

    // Create and setup a PeerConnection
    function createPeerConnection(ws, id) {
        const pc = new RTCPeerConnection(config);

        // ========== 低延迟优化：配置接收端参数 ==========
        // 在轨道接收后配置低延迟参数
        const configureLowLatency = (transceiver) => {
            if (!transceiver || !transceiver.receiver) return;

            try {
                const receiver = transceiver.receiver;

                // ========== 固定 jitter buffer 目标 ==========
                // Chrome 新旧版本分别暴露 jitterBufferTarget / playoutDelayHint，
                // 单位都是秒、语义相同；两个都设(值一致)，避免只有一个生效时
                // 浏览器自适应把 jitter buffer 逐步抬到 100ms+（刷新才复位）。
                // 50ms 略高于实测网络抖动(~36ms)，既不浪费延迟也能吸收抖动。
                ['jitterBufferTarget', 'playoutDelayHint'].forEach(key => {
                    if (key in receiver) {
                        try {
                            receiver[key] = 0.05; // 50ms
                            console.log(key + ' set to 50ms');
                        } catch (e) {
                            console.warn('Failed to set ' + key + ':', e);
                        }
                    }
                });

                // 检查 getParameters 方法是否存在
                if (typeof receiver.getParameters !== 'function') {
                    // 静默返回，依赖 SDP 优化
                    return;
                }

                const parameters = receiver.getParameters();

                console.log('=======parameters:', parameters);

                if (!parameters) {
                    // 静默返回，依赖 SDP 优化
                    return;
                }

                // 检查 setParameters 方法是否存在
                if (typeof receiver.setParameters !== 'function') {
                    // 如果 setParameters 不可用，我们依赖 SDP 优化（这是主要优化方式）
                    // 静默处理，因为 SDP 优化已经足够
                    return;
                }

                // 设置降级偏好为保持帧率（优先降低分辨率而非帧率）
                if (parameters.degradationPreference !== undefined) {
                    parameters.degradationPreference = 'maintain-framerate';
                }

                // 配置编码参数（如果是发送端）
                if (parameters.encodings) {
                    parameters.encodings.forEach(encoding => {
                        // 设置最大比特率（可根据网络状况调整）
                        // if (encoding.maxBitrate === undefined) {
                        //     encoding.maxBitrate = 2000000; // 2 Mbps
                        // }
                    });
                }

                // ========== 关键优化：降低抖动缓冲区延迟 ==========
                // 必须与 SDP 注入的 x-google-max-playout-delay-ms 保持一致。
                // 实测网络抖动 ~36ms，故 max 设为 50ms（略高于抖动，留余量）。
                // 设太小(20ms)会导致抖包时频繁重排/丢帧，延迟不降反升。
                let hasDelayParams = false;
                if (parameters.minPlayoutDelay !== undefined) {
                    parameters.minPlayoutDelay = 0.0; // 0ms（秒为单位）
                    hasDelayParams = true;
                    console.log('Setting minPlayoutDelay to 0ms');
                }

                // 设置最大播放延迟：50ms，略高于实测抖动(~36ms)
                if (parameters.maxPlayoutDelay !== undefined) {
                    parameters.maxPlayoutDelay = 0.05; // 50ms（秒为单位）
                    hasDelayParams = true;
                    console.log('Setting maxPlayoutDelay to 50ms');
                }

                // 只有在有可修改的参数时才调用 setParameters
                const hasModifications = parameters.degradationPreference !== undefined ||
                    hasDelayParams ||
                    (parameters.encodings && parameters.encodings.length > 0);

                if (hasModifications) {
                    receiver.setParameters(parameters).then(() => {
                        // 只在成功时输出日志（可选，用于调试）
                        console.log('Low latency parameters configured for receiver', {
                            minPlayoutDelay: parameters.minPlayoutDelay,
                            maxPlayoutDelay: parameters.maxPlayoutDelay,
                            degradationPreference: parameters.degradationPreference
                        });
                    }).catch(err => {
                        // 静默处理错误，SDP 优化仍然有效
                        console.warn('Failed to set receiver parameters:', err);
                    });
                }
                // 如果没有可修改的参数，静默返回（SDP 优化仍然有效）
            } catch (e) {
                // 静默处理错误，避免过多日志
                if (e.name !== 'TypeError' || !e.message.includes('setParameters')) {
                    console.warn('Failed to configure low latency:', e);
                }
            }
        };

        pc.oniceconnectionstatechange = () => {
            console.log(`ICE Connection state: ${pc.iceConnectionState}`);
            updateStatus(`ICE: ${pc.iceConnectionState}`);

            // 更新 ICE 信息展示
            updateIceInfoDisplay(id, 'video');

            if (pc.iceConnectionState === 'connected' || pc.iceConnectionState === 'completed') {
                console.log(`ICE connection established with ${id}`);
                isReconnecting = false; // ICE 连接成功，重置状态
                // 延迟再次更新 ICE 信息，确保获取到选中的候选对
                setTimeout(() => updateIceInfoDisplay(id, 'video'), 1000);
                setTimeout(() => updateIceInfoDisplay(id, 'video'), 3000);
            } else if (pc.iceConnectionState === 'failed') {
                console.error(`ICE connection failed with ${id}, immediate reconnection`);
                updateStatus(`ICE failed, reconnecting...`);
                isReconnecting = false; // 重置连接状态，允许重连
                toggleNoSignalOverlay(true);
                // ICE 连接失败时立即重连
                if (!reconnectInterval) {
                    startAutoReconnect(ws, id);
                }
            } else if (pc.iceConnectionState === 'disconnected') {
                console.warn(`ICE connection disconnected with ${id}`);
                // ICE disconnected 快速检查（1秒后）
                setTimeout(() => {
                    if (pc.iceConnectionState === 'disconnected' && !reconnectInterval) {
                        console.log(`ICE still disconnected after 1s, reconnecting`);
                        isReconnecting = false; // 重置连接状态，允许重连
                        startAutoReconnect(ws, id);
                    }
                }, 1000);
            }
        };

        pc.onconnectionstatechange = () => {
            console.log(`Connection state: ${pc.connectionState}`);
            updateStatus(`Connection: ${pc.connectionState}`);

            // 清理超时定时器
            if (pc._connectionTimeout) {
                clearTimeout(pc._connectionTimeout);
                pc._connectionTimeout = null;
            }

            // 更新 ICE 信息展示
            updateIceInfoDisplay(id, 'video');

            if (pc.connectionState === 'connected') {
                updateStatus(`Connected to ${id}`);
                isReconnecting = false; // 重置连接状态
                stopAutoReconnect(); // 连接成功，停止自动重连
                // 延迟再次更新 ICE 信息，确保获取到选中的候选对
                setTimeout(() => updateIceInfoDisplay(id, 'video'), 1000);
                setTimeout(() => updateIceInfoDisplay(id, 'video'), 3000);
            } else if (pc.connectionState === 'failed') {
                console.error(`Connection failed with ${id}, immediate reconnection`);
                updateStatus(`Connection failed with ${id}`);
                isReconnecting = false; // 重置连接状态，允许重连
                toggleNoSignalOverlay(true);
                // 立即重连，不延迟
                startAutoReconnect(ws, id);
            } else if (pc.connectionState === 'disconnected') {
                console.warn(`Connection disconnected with ${id}`);
                updateStatus(`Connection disconnected with ${id}`);
                // disconnected 状态快速检查（1秒后）
                setTimeout(() => {
                    if (pc.connectionState === 'disconnected' && !reconnectInterval) {
                        console.log(`Still disconnected after 1s, reconnecting`);
                        isReconnecting = false; // 重置连接状态，允许重连
                        startAutoReconnect(ws, id);
                    }
                }, 1000);
            } else if (pc.connectionState === 'closed') {
                console.log(`Connection closed with ${id}`);
                updateStatus(`Connection closed with ${id}`);
                isReconnecting = false; // 重置连接状态，允许重连
                // Clean up the peer connection
                if (peerConnectionMap[id] === pc) {
                    delete peerConnectionMap[id];
                }
                if (dataChannelMap[id]) {
                    delete dataChannelMap[id];
                }
                // 连接关闭时立即重连
                if (!reconnectInterval) {
                    startAutoReconnect(ws, id);
                }
            }
        };

        pc.onicecandidate = (e) => {
            if (e.candidate) {
                console.log('Generated ICE candidate:', e.candidate);
                // Send candidate
                sendLocalCandidate(ws, id, e.candidate);
            } else {
                console.log('ICE candidate gathering complete');
            }
        };

        pc.ontrack = (e) => {
            console.log('Received remote track:', e.track.kind, e.track.id, e.track.readyState);

            // ========== 硬件解码优化：检测并配置 ==========
            if (e.track.kind === 'video') {
                // 配置接收端低延迟参数（立即执行）
                if (e.transceiver) {
                    // 立即配置
                    configureLowLatency(e.transceiver);

                    // 延迟再次配置（确保参数已完全初始化）
                    setTimeout(() => {
                        configureLowLatency(e.transceiver);
                    }, 500);

                    // 再次延迟配置（某些浏览器需要多次尝试）
                    setTimeout(() => {
                        configureLowLatency(e.transceiver);
                    }, 2000);
                }

                // 检测视频轨道的编解码器
                if (e.transceiver && e.transceiver.receiver) {
                    try {
                        const receiver = e.transceiver.receiver;
                        const params = receiver.getParameters();
                        if (params && params.codecs) {
                            console.log('Available codecs:', params.codecs.map(c => c.mimeType));

                            // 如果支持硬件解码，优先选择硬件编解码器
                            if (PerformanceOptimizer.preferredCodec) {
                                const preferredCodec = params.codecs.find(c =>
                                    c.mimeType.includes(PerformanceOptimizer.preferredCodec) ||
                                    PerformanceOptimizer.preferredCodec.includes(c.mimeType)
                                );
                                if (preferredCodec) {
                                    console.log('Using preferred codec:', preferredCodec.mimeType);
                                }
                            }
                        }

                        // 尝试直接设置播放延迟（如果 API 支持）
                        if (params) {
                            // 某些浏览器可能支持直接设置
                            if ('minPlayoutDelay' in params || 'playoutDelayHint' in params) {
                                console.log('Attempting to set playout delay directly');
                            }
                        }
                    } catch (err) {
                        console.warn('Failed to inspect codec:', err);
                    }
                }
            }

            // Handle both audio and video tracks from remote peer
            // 检查是否已经设置了媒体源
            const hadExistingStream = !!remoteVideo.srcObject;
            if (hadExistingStream) {
                console.log('Media source already set, adding track:', e.track.kind);

                const stream = remoteVideo.srcObject;

                // 移除同类型的现有轨道（避免重复）
                const existingTracks = stream.getTracks().filter(track => track.kind === e.track.kind);
                existingTracks.forEach(track => {
                    stream.removeTrack(track);
                    track.stop(); // 停止旧的轨道
                });

                // 添加新的轨道
                stream.addTrack(e.track);
                console.log(`Added ${e.track.kind} track to existing stream`);

                // 重连场景：收到新轨道立即隐藏 NO SIGNAL（避免竞态）
                toggleNoSignalOverlay(false);

                // Update track status when tracks are replaced
                setTimeout(updateTrackStatus, 100);
            } else {
                // 创建新的媒体流，包含这个轨道
                console.log(`Creating new stream with ${e.track.kind} track`);
                const stream = new MediaStream([e.track]);
                remoteVideo.srcObject = stream;
                toggleNoSignalOverlay(false); // 当有媒体流时隐藏"无信号"覆盖层

                // Update track status when new stream is created
                setTimeout(updateTrackStatus, 100);
            }

            // 设置轨道属性
            e.track.enabled = true;
            console.log(`${e.track.kind} track enabled:`, e.track.enabled, 'muted:', e.track.muted);

            // 设置视频元素属性
            // 远端轨道到达/重连时沿用持久化的扬声器状态，不能无条件取消静音
            remoteVideo.muted = isSpeakerMuted;
            remoteVideo.volume = 1.0; // 设置音频音量（如果有音频轨道）

            // ========== 视频轨道特殊优化 ==========
            if (e.track.kind === 'video') {
                // 设置 peer connection 到优化器
                PerformanceOptimizer.setPeerConnection(pc);

                // 应用缓冲区最小化
                PerformanceOptimizer.adaptBufferSize();

                // 限制PLI/FIR请求频率（避免频繁请求关键帧）
                setTimeout(() => {
                    PerformanceOptimizer.limitPLIRequests(2000); // 最小间隔2秒
                }, 1000);
            }

            // 添加媒体事件监听
            remoteVideo.onloadedmetadata = () => {
                console.log('Media metadata loaded');
                if (e.track.kind === 'video') {
                    console.log('Video dimensions:', remoteVideo.videoWidth, 'x', remoteVideo.videoHeight);
                }
                updateVideoInfo(remoteVideo.srcObject);
            };

            remoteVideo.onloadeddata = () => {
                console.log('Media data loaded');
                playMedia();
            };

            remoteVideo.onpause = () => {
                console.log('Media paused');
                // 只有在确实没有媒体流时才显示无信号
                if (!remoteVideo.srcObject || remoteVideo.srcObject.getTracks().length === 0) {
                    toggleNoSignalOverlay(true);
                }
            };

            remoteVideo.onended = () => {
                console.log('Media ended');
                toggleNoSignalOverlay(true);
            };

            // 播放媒体
            const playMedia = () => {
                console.log('Attempting to play media...');
                remoteVideo.play().then(() => {
                    console.log('Media playback started successfully');
                    updateStatus(`${e.track.kind} playing`);
                    toggleNoSignalOverlay(false); // 当媒体播放时隐藏"无信号"覆盖层

                    // 再次检查轨道状态
                    setTimeout(() => {
                        const tracks = remoteVideo.srcObject.getTracks();
                        tracks.forEach((track, index) => {
                            console.log(`Track ${index}: kind=${track.kind}, enabled=${track.enabled}, muted=${track.muted}, readyState=${track.readyState}`);
                        });
                    }, 1000);

                }).catch(err => {
                    console.error('Error playing media:', err);
                    updateStatus('Media play failed: ' + err.message);
                    // 如果自动播放失败，显示播放按钮
                    if (err.name === 'NotAllowedError') {
                        showPlayButton();
                    }
                    // 如果自动播放失败，我们可能仍然有媒体流但无法播放
                    if (!remoteVideo.srcObject) {
                        toggleNoSignalOverlay(true);
                    }
                });
            };

            // 立即尝试播放
            setTimeout(playMedia, 100);
        };

        pc.ondatachannel = (e) => {
            const dc = e.channel;
            console.log(`DataChannel from ${id} received with label "${dc.label}"`);
            setupDataChannel(dc, id);

            dc.send(`Hello from ${localId}`);

        };

        peerConnectionMap[id] = pc;
        return pc;
    }

    // Setup a DataChannel
    function setupDataChannel(dc, id) {
        dc.onopen = () => {
            console.log(`DataChannel from ${id} open`);
            updateStatus(`Data channel open with ${id}`);
            stopAutoReconnect(); // 数据通道打开，停止自动重连

            // 将 DataChannel 注册到 E2E 优化器（用于回传前端指标）
            PerformanceOptimizer.setDataChannel(dc);
        };
        dc.onclose = () => {
            console.log(`DataChannel from ${id} closed`);
            updateStatus(`Data channel closed with ${id}`);
            // 数据通道关闭不立即重连，等待连接状态变化处理
            PerformanceOptimizer._e2eDataChannelReady = false;
        };
        dc.onerror = (err) => {
            console.error(`DataChannel error with ${id}:`, err);
            updateStatus(`Data channel error with ${id}`);
            // 数据通道错误时可能需要重连
            if (!reconnectInterval) {
                // 延迟检查是否需要重连
                setTimeout(() => {
                    const pc = peerConnectionMap[id];
                    if (!pc || pc.connectionState !== 'connected') {
                        startAutoReconnect(dc._ws, id);
                    }
                }, 2000);
            }
        };
        dc.onmessage = (e) => {
            if (typeof (e.data) != 'string') return;

            try {
                const msg = JSON.parse(e.data);

                // 处理服务端推送的 E2E 延时数据
                if (msg.type === 'e2e_backend' || msg.type === 'latency_report') {
                    PerformanceOptimizer.onBackendLatency(msg);
                } else if (msg.type === 'video_caps') {
                    // 设备端能力协商：只有明确声明支持时才下发具体分辨率。
                    // 注意：av_track 必须重新构建镜像才会发这条消息；Android 端需升级 App。
                    // 两者都还没升级时会一直保持 '-1'（此时可在 config.html 里把开关设成 on 强制下发）。
                    if (resolutionSwitchMode === 'auto') {
                        deviceSupportsResolutionSwitch = msg.resolution_switch === true;
                    }
                    console.log(`Device video caps: resolution_switch=${msg.resolution_switch === true}, mode=${resolutionSwitchMode}, active=${deviceSupportsResolutionSwitch}`);
                } else {
                    console.log(`Message from ${id}:`, msg.type || e.data.substring(0, 50));
                }
            } catch (err) {
                console.log(`Message from ${id} received: ${e.data}`);
            }
        };

        dataChannelMap[id] = dc;
        return dc;
    }

    // 自动重连功能：快速重连尝试
    function startAutoReconnect(ws, id) {
        // 手动断开后禁止自动重连
        if (manuallyDisconnected) {
            console.log('Video auto-reconnect blocked (manually disconnected)');
            return;
        }
        // 如果已经在重连，先停止
        stopAutoReconnect();

        updateStatus(`Auto-reconnecting to ${id}...`);
        console.log(`Starting auto-reconnect to ${id}`);

        let reconnectAttempts = 0;
        let reconnectDelay = 500; // 初始重连延迟500ms（不要太快，避免ICE冲突）
        const maxReconnectDelay = 3000; // 最大重连延迟

        const tryReconnect = () => {
            reconnectAttempts++;

            // 检查 signaling 连接是否正常
            if (!ws || ws.readyState !== WebSocket.OPEN) {
                console.log('Signaling connection lost, cannot reconnect');
                return;
            }

            // 检查是否已经有成功的连接
            const existingPc = peerConnectionMap[id];
            if (existingPc) {
                const connectionState = existingPc.connectionState;
                const iceState = existingPc.iceConnectionState;

                // 只有真正连接成功了才停止重连
                if (connectionState === 'connected' && (iceState === 'connected' || iceState === 'completed')) {
                    console.log(`Successfully connected to ${id}, stopping reconnection`);
                    stopAutoReconnect();
                    return;
                }

                // 如果正在连接中（checking 或 connecting），不要创建新连接
                if (connectionState === 'connecting' || connectionState === 'new' ||
                    iceState === 'checking' || iceState === 'new') {
                    console.log(`Connection to ${id} in progress (${connectionState}/${iceState}), waiting...`);
                    isReconnecting = true;

                    // 设置超时：如果 10s 后还在连接，强制重置（TURN 中继场景下 ICE 可能需要较长时间）
                    setTimeout(() => {
                        if (peerConnectionMap[id] === existingPc) {
                            const currentState = existingPc.connectionState;
                            const currentIceState = existingPc.iceConnectionState;
                            if (currentState === 'connecting' || currentState === 'new' ||
                                currentIceState === 'checking' || currentIceState === 'new') {
                                console.log(`Connection stuck for ${id}, forcing close`);
                                try {
                                    existingPc.close();
                                } catch (e) {
                                    console.warn('Error closing stuck peer connection:', e);
                                }
                                delete peerConnectionMap[id];
                                if (dataChannelMap[id]) {
                                    delete dataChannelMap[id];
                                }
                                isReconnecting = false; // 重置状态，允许重连
                            }
                        }
                    }, 10000);

                    return;
                }

                // 如果是 failed 或 disconnected 状态，清理旧连接
                if (connectionState === 'failed' || connectionState === 'disconnected' ||
                    connectionState === 'closed') {
                    console.log(`Cleaning up old connection in ${connectionState} state`);
                    try {
                        existingPc.close();
                    } catch (e) {
                        console.warn('Error closing old peer connection:', e);
                    }
                    delete peerConnectionMap[id];
                    if (dataChannelMap[id]) {
                        delete dataChannelMap[id];
                    }
                }
            }

            console.log(`Reconnection attempt ${reconnectAttempts} to ${id} (delay: ${reconnectDelay}ms)`);

            // 标记正在连接
            isReconnecting = true;

            // 创建新的 PeerConnection 并发送 offer
            try {
                offerPeerConnection(ws, id);
            } catch (e) {
                console.error('Error during reconnection:', e);
                isReconnecting = false;
            }

            // 调整重连延迟（线性增加，避免指数退避太快）
            if (reconnectDelay < maxReconnectDelay) {
                reconnectDelay = Math.min(maxReconnectDelay, reconnectDelay + 100);
            }
        };

        // 立即尝试第一次连接
        tryReconnect();

        // 设置定时器继续重连
        reconnectInterval = setInterval(tryReconnect, reconnectDelay);
    }

    function stopAutoReconnect() {
        if (reconnectInterval) {
            clearInterval(reconnectInterval);
            reconnectInterval = null;
            console.log('Video auto-reconnect stopped');
        }
        // 重置连接状态
        isReconnecting = false;
    }

    // 单独断开该通道（停止自动重连并关闭所有 PeerConnection）
    function disconnect() {
        // 设置手动断开标记，禁止后续任何自动重连
        manuallyDisconnected = true;
        // 停止自动重连，避免立即触发重连
        stopAutoReconnect();
        isReconnecting = false;

        // 通知信令服务器关闭对端连接
        const peerIds = Object.keys(peerConnectionMap);
        peerIds.forEach((id) => {
            const pc = peerConnectionMap[id];
            if (pc) {
                try {
                    pc.close();
                } catch (e) {
                    console.warn('Error closing peer connection:', e);
                }
            }
            delete peerConnectionMap[id];
            if (dataChannelMap[id]) delete dataChannelMap[id];
        });

        // 重置 UI 状态
        statusDiv.textContent = 'NOT CONNECTED';
        const iceStatusEl = document.getElementById('iceStatus');
        const connectionTypeEl = document.getElementById('connectionType');
        const rttEl = document.getElementById('videoRtt');
        const localCandidateEl = document.getElementById('localCandidate');
        const remoteCandidateEl = document.getElementById('remoteCandidate');
        if (iceStatusEl) iceStatusEl.textContent = '--';
        if (connectionTypeEl) connectionTypeEl.textContent = '--';
        if (rttEl) rttEl.textContent = '--';
        if (localCandidateEl) localCandidateEl.textContent = '--';
        if (remoteCandidateEl) remoteCandidateEl.textContent = '--';
        toggleNoSignalOverlay(true);

        console.log('Video channel disconnected');
    }

    if (disconnectBtn) {
        disconnectBtn.addEventListener('click', disconnect);
    }

    // WebSocket 自动重连功能
    function startWsReconnect(url) {
        // 手动断开后禁止自动重连
        if (manuallyDisconnected) {
            console.log('Video WS auto-reconnect blocked (manually disconnected)');
            return;
        }
        // 如果已经在重连，先停止
        stopWsReconnect();

        updateStatus('Reconnecting to signaling server...');
        console.log('Starting WebSocket reconnection to:', url);

        wsReconnectInterval = setInterval(() => {
            console.log('Attempting to reconnect to signaling server...');
            openSignaling(url)
                .then(async (ws) => {
                    console.log('Signaling server reconnected');
                    stopWsReconnect();
                    // 关键：WS 重连成功，必须停止之前基于旧 WS 的 PeerConnection 自动重连。
                    // 否则旧自动重连定时器会每 500ms 检查新 PC 状态，并在 3s 超时后
                    // 将新 PC 强制 kill，导致"连上瞬间又断开"的死循环。
                    stopAutoReconnect();
                    updateStatus('Signaling connected');
                    offerId.disabled = false;
                    offerBtn.disabled = false;
                    offerBtn.onclick = () => offerPeerConnection(ws, offerId.value);
                    // 如果有远程 ID，自动尝试连接
                    if (offerId.value) {
                        setTimeout(() => {
                            offerPeerConnection(ws, offerId.value);
                        }, 1000);
                    }
                })
                .catch((err) => {
                    console.error('Signaling reconnection failed:', err.message);
                });
        }, 3000); // 每 3 秒重试一次
    }

    function stopWsReconnect() {
        if (wsReconnectInterval) {
            clearInterval(wsReconnectInterval);
            wsReconnectInterval = null;
            console.log('WebSocket auto-reconnect stopped');
        }
    }

    function sendLocalDescription(ws, id, pc, type) {
        const options = type === 'offer' ? {
            offerToReceiveAudio: true,
            offerToReceiveVideo: true
        } : {};

        (type == 'offer' ? pc.createOffer(options) : pc.createAnswer())
        .then((desc) => {
                // console.log(`Created ${type}:`, desc.sdp);

                // ========== SDP 优化：低延迟配置 ==========
                // 修改 SDP 以优化延迟
                if (desc.sdp) {
                    let sdp = desc.sdp;

                    // ========== 关键优化：降低抖动缓冲区延迟 ==========
                    // 添加 Google 特定的播放延迟控制（Chrome/Edge 支持）
                    // 目标：将 jitter buffer 延迟从 226ms 降低到 30-50ms

                    // 查找视频媒体行（m=video）
                    const videoMediaMatch = sdp.match(/m=video\s+\d+\s+[^\r\n]+/);
                    if (videoMediaMatch) {
                        const videoMediaLine = videoMediaMatch[0];
                        const videoMediaIndex = sdp.indexOf(videoMediaLine);

                        // 在视频媒体行后查找第一个属性行
                        let insertPosition = sdp.indexOf('\r\n', videoMediaIndex) + 2;

                        // 检查是否已存在播放延迟设置
                        if (!sdp.includes('x-google-min-playout-delay-ms') &&
                            !sdp.includes('x-google-max-playout-delay-ms')) {

                            // 插入最小播放延迟（0ms）
                            const minDelayLine = 'a=x-google-min-playout-delay-ms:0\r\n';
                            // 插入最大播放延迟（50ms，略高于实测抖动~36ms）
                            const maxDelayLine = 'a=x-google-max-playout-delay-ms:50\r\n';

                            // 在视频媒体行后插入延迟设置
                            sdp = sdp.slice(0, insertPosition) +
                                minDelayLine +
                                maxDelayLine +
                                sdp.slice(insertPosition);

                            console.log('Added jitter buffer delay control to SDP (0-50ms)');
                        }
                    }

                    // 优先使用硬件编解码器
                    if (PerformanceOptimizer.preferredCodec) {
                        // 重新排序编解码器，将首选编解码器放在前面
                        const codecPattern = PerformanceOptimizer.preferredCodec.includes('h264') ?
                            /(a=rtpmap:\d+ (h264|H264)[^\r\n]*)/g :
                            /(a=rtpmap:\d+ (vp8|VP8)[^\r\n]*)/g;

                        // 这里可以添加 SDP 修改逻辑（如果需要）
                        console.log('Applying preferred codec optimization');
                    }

                    // 添加低延迟标志（某些浏览器支持）
                    // 对于视频会议场景，可以添加 conference 标志
                    if (type === 'offer' && !sdp.includes('x-google-flag:conference')) {
                        // 在视频媒体描述中添加低延迟标志
                        sdp = sdp.replace(/(m=video[^\r\n]+\r\n)/,
                            '$1a=x-google-flag:conference\r\n');
                    }

                    desc.sdp = sdp;
                }

                return pc.setLocalDescription(desc);
            })
            .then(() => {
                const {
                    sdp,
                    type
                } = pc.localDescription;
                console.log(`Sending ${type} to ${id}`);
                ws.send(JSON.stringify({
                    id,
                    type,
                    description: sdp,
                }));
            })
            .catch(err => {
                console.error(`Error creating ${type}:`, err);
                updateStatus(`Error creating ${type}: ${err.message}`);
            });
    }

    function sendLocalCandidate(ws, id, cand) {
        const {
            candidate,
            sdpMid,
            sdpMLineIndex
        } = cand;
        console.log('Sending ICE candidate to', id);
        ws.send(JSON.stringify({
            id,
            type: 'candidate',
            candidate,
            mid: sdpMid,
            sdpMLineIndex: sdpMLineIndex
        }));
    }

    function updateVideoInfo(stream) {
        const videoInfo = document.getElementById('videoInfo');
        if (!videoInfo) return;

        const tracks = stream.getTracks();
        const videoTracks = stream.getVideoTracks();
        const audioTracks = stream.getAudioTracks();

        let info = `
        <p><strong>Total Tracks:</strong> ${tracks.length}</p>
        <p><strong>Video Tracks:</strong> ${videoTracks.length}</p>
        <p><strong>Audio Tracks:</strong> ${audioTracks.length}</p>
        <p><strong>Media Ready State:</strong> ${remoteVideo.readyState}</p>
        <p><strong>Video Dimensions:</strong> ${remoteVideo.videoWidth} x ${remoteVideo.videoHeight}</p>
        <p><strong>Media Muted:</strong> ${remoteVideo.muted}</p>
        <p><strong>Volume:</strong> ${remoteVideo.volume}</p>
        <p><strong>Current Time:</strong> ${remoteVideo.currentTime}</p>
        <p><strong>Network State:</strong> ${remoteVideo.networkState}</p>
    `;

        videoTracks.forEach((track, index) => {
            info += `
            <p><strong>Video Track ${index}:</strong> 
                id=${track.id}, 
                enabled=${track.enabled}, 
                readyState=${track.readyState},
                muted=${track.muted}
            </p>
        `;
        });

        audioTracks.forEach((track, index) => {
            info += `
            <p><strong>Audio Track ${index}:</strong> 
                id=${track.id}, 
                enabled=${track.enabled}, 
                readyState=${track.readyState},
                muted=${track.muted}
            </p>
        `;
        });

        videoInfo.innerHTML = info;
    }


    // // 定期更新视频信息
    // setInterval(() => {
    //     if (remoteVideo.srcObject) {
    //         updateVideoInfo(remoteVideo.srcObject);

    //         // ========== 性能监控输出 ==========
    //         const metrics = PerformanceOptimizer.getMetrics();
    //         if (metrics.totalLatency > 0) {
    //             console.log('Performance Metrics:', {
    //                 decodeLatency: metrics.decodeLatency.toFixed(2) + 'ms',
    //                 bufferDelay: metrics.bufferDelay.toFixed(2) + 'ms',
    //                 renderLatency: metrics.renderLatency.toFixed(2) + 'ms',
    //                 totalLatency: metrics.totalLatency.toFixed(2) + 'ms',
    //             });
    //         }
    //     }
    // }, 2000);

    // ========== 自适应优化：根据性能调整 ==========
    let adaptiveOptimizationInterval = null;

    function startAdaptiveOptimization() {
        // 如果已经在运行，先停止
        if (adaptiveOptimizationInterval) {
            clearInterval(adaptiveOptimizationInterval);
        }

        adaptiveOptimizationInterval = setInterval(async () => {
            if (!remoteVideo || !remoteVideo.srcObject) return;

            // 获取所有活跃的 peer connections
            const activeConnections = Object.values(peerConnectionMap).filter(
                pc => pc && pc.connectionState === 'connected'
            );

            if (activeConnections.length === 0) return;

            // 使用第一个活跃连接
            const pc = activeConnections[0];

            // 设置 peer connection 到优化器
            PerformanceOptimizer.setPeerConnection(pc);

            // 只读缓存指标：采样由 updateVideoStats() 每秒完成（含差分窗口计算）
            const metrics = await PerformanceOptimizer.getMetrics();

            // ========== 监控告警 ==========
            // 低延迟目标由 SDP(x-google-max-playout-delay-ms=50) 与
            // receiver.jitterBufferTarget=0.05 固定。这里不再按瞬时抖动/丢包调大缓冲：
            // 旧逻辑只升不降（回落条件依赖会话累计值 < 30ms，几乎永远达不到），
            // 会把缓冲目标单向推高，只能靠刷新页面复位。
            if (metrics.totalPlaybackDelay > 150) {
                console.warn('⚠️ 高延迟检测:', {
                    '总延迟': metrics.totalPlaybackDelay.toFixed(2) + 'ms',
                    '抖动缓冲': metrics.avgJitterBufferDelay.toFixed(2) + 'ms',
                    '视频缓冲': metrics.videoBufferDelay.toFixed(2) + 'ms',
                    '解码延迟': metrics.avgDecodeTime.toFixed(2) + 'ms'
                });
                if (metrics.videoBufferDelay > 200) {
                    console.log('📉 视频元素缓冲过大，TODO：尝试优化');
                }
            }

            // 丢帧率用窗口值（累计丢帧率一旦超标就永远超标）
            if (metrics.frameDropRate > 0.05) {
                console.warn('⚠️ 高丢帧率:', (metrics.frameDropRate * 100).toFixed(2) + '%');
            }

            if (metrics.framesPerSecond > 0 && metrics.framesPerSecond < 25) {
                console.warn('⚠️ 帧率下降:', metrics.framesPerSecond.toFixed(2) + 'fps');
            }

            if (metrics.packetLossRate > 0.02) { // 最近窗口丢包率 > 2%
                console.warn('⚠️ 高丢包率:', (metrics.packetLossRate * 100).toFixed(2) + '%');
            }

        }, 5000); // 每 5 秒检查一次
    }

    // 启动自适应优化
    startAdaptiveOptimization();

    // ========== 麦克风选择器 ==========
    const micSelector = document.getElementById('micSelector');
    const speakerSelector = document.getElementById('speakerSelector');

    async function populateDeviceSelectors() {
        try {
            const devices = await navigator.mediaDevices.enumerateDevices();
            const mics = devices.filter(d => d.kind === 'audioinput');
            const speakers = devices.filter(d => d.kind === 'audiooutput');

            // 填充麦克风选择器
            if (micSelector) {
                const currentMic = micSelector.value;
                micSelector.innerHTML = '<option value="">默认麦克风</option>';
                mics.forEach(mic => {
                    const opt = document.createElement('option');
                    opt.value = mic.deviceId;
                    opt.textContent = mic.label || `麦克风 ${mic.deviceId.substring(0, 8)}`;
                    micSelector.appendChild(opt);
                });
                // 优先匹配上次保存的设备
                const savedMic = localStorage.getItem('preferred_mic');
                if (savedMic && mics.some(m => m.deviceId === savedMic)) {
                    micSelector.value = savedMic;
                } else if (currentMic) {
                    micSelector.value = currentMic;
                }
            }

            // 填充扬声器选择器
            if (speakerSelector) {
                const currentSpk = speakerSelector.value;
                speakerSelector.innerHTML = '<option value="">默认扬声器</option>';
                speakers.forEach(spk => {
                    const opt = document.createElement('option');
                    opt.value = spk.deviceId;
                    opt.textContent = spk.label || `扬声器 ${spk.deviceId.substring(0, 8)}`;
                    speakerSelector.appendChild(opt);
                });
                // 优先匹配上次保存的设备
                const savedSpk = localStorage.getItem('preferred_speaker');
                if (savedSpk && speakers.some(s => s.deviceId === savedSpk)) {
                    speakerSelector.value = savedSpk;
                } else if (currentSpk) {
                    speakerSelector.value = currentSpk;
                }
                // 自动应用已保存的扬声器
                const initialSpk = savedSpk && speakers.some(s => s.deviceId === savedSpk) ? savedSpk : '';
                if (initialSpk && remoteVideo && typeof remoteVideo.setSinkId === 'function') {
                    remoteVideo.setSinkId(initialSpk)
                        .then(() => console.log(`扬声器已应用: ${speakerSelector.options[speakerSelector.selectedIndex].text}`))
                        .catch(err => console.warn('扬声器应用失败:', err));
                }
            }

            console.log(`已加载 ${mics.length} 个麦克风, ${speakers.length} 个扬声器`);
        } catch (e) {
            console.warn('无法枚举设备:', e);
        }
    }

    populateDeviceSelectors();
    navigator.mediaDevices.addEventListener('devicechange', populateDeviceSelectors);

    // 麦克风选择: 保存到localStorage以便下次自动应用
    if (micSelector) {
        micSelector.addEventListener('change', () => {
            localStorage.setItem('preferred_mic', micSelector.value);
            console.log(`麦克风已选择: ${micSelector.options[micSelector.selectedIndex].text}`);
        });
    }

    // 扬声器选择: 保存到localStorage并立即应用到remoteVideo
    if (speakerSelector) {
        speakerSelector.addEventListener('change', () => {
            if (!remoteVideo || typeof remoteVideo.setSinkId !== 'function') {
                console.warn('setSinkId 不可用');
                return;
            }
            const deviceId = speakerSelector.value || '';
            localStorage.setItem('preferred_speaker', deviceId);
            remoteVideo.setSinkId(deviceId)
                .then(() => console.log(`扬声器已切换到: ${speakerSelector.options[speakerSelector.selectedIndex].text}`))
                .catch(err => console.warn('切换扬声器失败:', err));
        });
    }

    // 页面卸载时停止自动重连
    window.addEventListener('beforeunload', () => {
        stopAutoReconnect();
        stopWsReconnect(); // 页面卸载时停止 WebSocket 重连
    });

    // Helper function to generate a random ID
    function randomId(length) {
        const characters = '0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz';
        const pickRandom = () => characters.charAt(Math.floor(Math.random() * characters.length));
        return [...Array(length)].map(pickRandom).join('');
    }
});