/**
 * ai_media.js — AI Agent 媒体源与采集适配器
 *
 * 纯 Classic Script，按项目约定挂到 window.AIMedia。
 * 音视频统一从 #remoteVideo.srcObject 读取（video_rtc.js 零改动）。
 *
 * 扩展点：
 *   AIMedia.registerMediaSource(name, source)  替换/新增媒体源
 *   AIMedia.registerEncoder(name, encoder)    替换 MediaRecorder 的 MIME 选择策略
 *   详见 AI_AGENT.md
 */
(function (global) {
    'use strict';

    const LOG = '[AIAgent][Media]';
    const DEFAULT_MEDIA = {
        maxRecordSeconds: 30,
        screenshotMaxEdge: 1280,
        screenshotQuality: 0.8,
        // 压缩音频码率：64kbps 足以辨认环境声与电机异响，同时显著小于 PCM WAV
        audioBitrate: 64000,
        // 保留给底层 captureVideoClip 扩展使用（视频片段工具已从工具层移除）
        preferMp4: true,
        attachScreenshotToModel: true
    };

    const sources = new Map();
    const encoders = new Map();
    const objectUrls = new Set();
    let activeSourceName = 'remoteVideo';

    function config() {
        try {
            const cfg = (global.ConfigManager && global.ConfigManager.getAgentConfig)
                ? global.ConfigManager.getAgentConfig() : null;
            return Object.assign({}, DEFAULT_MEDIA, (cfg && cfg.media) || {});
        } catch (e) {
            return Object.assign({}, DEFAULT_MEDIA);
        }
    }

    function clamp(value, min, max, fallback) {
        const n = Number(value);
        if (!Number.isFinite(n)) return fallback;
        return Math.min(max, Math.max(min, n));
    }

    function stamp() {
        return new Date().toISOString().replace(/[-:T]/g, '').slice(0, 14);
    }

    function videoElement() {
        return document.getElementById('remoteVideo');
    }

    // ---------------------------------------------------------------- 媒体源
    const defaultSource = {
        name: 'remoteVideo',
        getVideoElement: videoElement,
        getStream() {
            const v = videoElement();
            return (v && v.srcObject) ? v.srcObject : null;
        },
        getAudioTracks() {
            const s = this.getStream();
            if (!s || typeof s.getAudioTracks !== 'function') return [];
            return s.getAudioTracks().filter(t => t && t.readyState === 'live');
        },
        getVideoTracks() {
            const s = this.getStream();
            if (!s || typeof s.getVideoTracks !== 'function') return [];
            return s.getVideoTracks().filter(t => t && t.readyState === 'live');
        },
        isVideoReady() {
            const v = videoElement();
            return !!(v && v.readyState >= 2 && v.videoWidth > 0 && v.videoHeight > 0);
        }
    };
    sources.set('remoteVideo', defaultSource);

    function activeSource() {
        return sources.get(activeSourceName) || defaultSource;
    }

    function registerMediaSource(name, source) {
        if (!name || typeof name !== 'string' || !source || typeof source !== 'object') {
            throw new Error('registerMediaSource(name, source) 参数不合法');
        }
        sources.set(name, source);
        return true;
    }

    function useMediaSource(name) {
        if (!sources.has(name)) return false;
        activeSourceName = name;
        return true;
    }

    function listMediaSources() {
        return Array.from(sources.keys());
    }

    // ------------------------------------------------------------ ObjectURL 管理
    function makeObjectUrl(blob) {
        const url = URL.createObjectURL(blob);
        objectUrls.add(url);
        return url;
    }

    function revokeObjectUrl(url) {
        if (!url || !objectUrls.has(url)) return;
        try { URL.revokeObjectURL(url); } catch (e) { /* noop */ }
        objectUrls.delete(url);
    }

    function revokeAll() {
        objectUrls.forEach(url => {
            try { URL.revokeObjectURL(url); } catch (e) { /* noop */ }
        });
        objectUrls.clear();
    }
    global.addEventListener('beforeunload', revokeAll);

    // -------------------------------------------------------------- 几何与旋转
    // index.html 的「旋转视频」按钮把 transform 写在 video.style 上，
    // 截图/录制需同步该角度，否则与操作者看到的画面方向不一致。
    function getRotation(video) {
        const t = (video && video.style && video.style.transform) || '';
        const m = /rotate\(\s*(-?\d+(?:\.\d+)?)deg\s*\)/.exec(t);
        if (!m) return 0;
        const deg = ((Number(m[1]) % 360) + 360) % 360;
        return [0, 90, 180, 270].includes(deg) ? deg : 0;
    }

    function computeGeometry(video, maxEdge) {
        const deg = getRotation(video);
        const vw = video.videoWidth || 1280;
        const vh = video.videoHeight || 720;
        const limit = clamp(maxEdge, 320, 4096, 1280);
        const scale = Math.min(1, limit / Math.max(vw, vh));
        const w = Math.max(2, Math.round(vw * scale / 2) * 2);
        const h = Math.max(2, Math.round(vh * scale / 2) * 2);
        const swapped = (deg === 90 || deg === 270);
        return { deg: deg, outW: swapped ? h : w, outH: swapped ? w : h };
    }

    function drawFrame(ctx, video, deg) {
        const cw = ctx.canvas.width;
        const ch = ctx.canvas.height;
        ctx.save();
        ctx.clearRect(0, 0, cw, ch);
        if (deg === 90) {
            ctx.translate(cw, 0);
            ctx.rotate(Math.PI / 2);
        } else if (deg === 270) {
            ctx.translate(0, ch);
            ctx.rotate(-Math.PI / 2);
        } else if (deg === 180) {
            ctx.translate(cw, ch);
            ctx.rotate(Math.PI);
        }
        const drawW = (deg === 90 || deg === 270) ? ch : cw;
        const drawH = (deg === 90 || deg === 270) ? cw : ch;
        try {
            ctx.drawImage(video, 0, 0, drawW, drawH);
        } catch (e) {
            // 视频尚未出帧时忽略，下一帧重试
        }
        ctx.restore();
    }

    // ------------------------------------------------------------- PCM / WAV
    // AudioWorklet 每 128 帧回传一次单声道数据；主线程负责累积，避免依赖 stop 消息。
    const PCM_WORKLET_SOURCE = [
        'class AIPcmCapture extends AudioWorkletProcessor {',
        '  process(inputs) {',
        '    const input = inputs[0];',
        '    if (!input || !input.length || !input[0]) return true;',
        '    const frames = input[0].length;',
        '    const mono = new Float32Array(frames);',
        '    for (let i = 0; i < frames; i++) {',
        '      let sum = 0;',
        '      for (let ch = 0; ch < input.length; ch++) sum += input[ch][i] || 0;',
        '      mono[i] = sum / input.length;',
        '    }',
        '    this.port.postMessage(mono.buffer, [mono.buffer]);',
        '    return true;',
        '  }',
        '}',
        'registerProcessor("ai-pcm-capture", AIPcmCapture);'
    ].join('\n');

    function mergeToMono(chunks) {
        let total = 0;
        for (const c of chunks) {
            total += Array.isArray(c) ? (c[0] ? c[0].length : 0) : c.length;
        }
        const mono = new Float32Array(total);
        let offset = 0;
        for (const c of chunks) {
            if (Array.isArray(c)) {
                if (!c.length || !c[0]) continue;
                const frames = c[0].length;
                for (let i = 0; i < frames; i++) {
                    let sum = 0;
                    for (let ch = 0; ch < c.length; ch++) sum += c[ch][i] || 0;
                    mono[offset + i] = sum / c.length;
                }
                offset += frames;
            } else {
                mono.set(c, offset);
                offset += c.length;
            }
        }
        return mono.subarray(0, offset);
    }

    async function createWorkletCapture(ctx, sourceNode) {
        const blob = new Blob([PCM_WORKLET_SOURCE], { type: 'application/javascript' });
        const moduleUrl = URL.createObjectURL(blob);
        try {
            await ctx.audioWorklet.addModule(moduleUrl);
            const node = new AudioWorkletNode(ctx, 'ai-pcm-capture', {
                numberOfInputs: 1,
                numberOfOutputs: 1,
                outputChannelCount: [1]
            });
            const chunks = [];
            node.port.onmessage = (e) => {
                const d = e.data;
                if (d instanceof ArrayBuffer) chunks.push(new Float32Array(d));
                else if (d && d.buffer instanceof ArrayBuffer) chunks.push(new Float32Array(d.buffer));
            };
            sourceNode.connect(node);
            // worklet 不写 outputs，连到 destination 会被静音播放，不会产生回声
            node.connect(ctx.destination);
            return {
                getSamples: () => mergeToMono(chunks),
                stop() {
                    try { node.port.onmessage = null; } catch (e) { /* noop */ }
                },
                cleanup() {
                    try { sourceNode.disconnect(); } catch (e) { /* noop */ }
                    try { node.disconnect(); } catch (e) { /* noop */ }
                    URL.revokeObjectURL(moduleUrl);
                }
            };
        } catch (e) {
            URL.revokeObjectURL(moduleUrl);
            throw e;
        }
    }

    // 兼容降级：ScriptProcessorNode（已废弃但覆盖旧浏览器 / 非安全上下文）
    function createLegacyCapture(ctx, sourceNode) {
        const processor = ctx.createScriptProcessor(4096, 1, 1);
        const chunks = [];
        processor.onaudioprocess = (e) => {
            try {
                chunks.push(new Float32Array(e.inputBuffer.getChannelData(0)));
            } catch (err) { /* noop */ }
        };
        const mute = ctx.createGain();
        mute.gain.value = 0;
        sourceNode.connect(processor);
        processor.connect(mute);
        mute.connect(ctx.destination);
        return {
            getSamples: () => mergeToMono(chunks),
            stop() { processor.onaudioprocess = null; },
            cleanup() {
                try { sourceNode.disconnect(); } catch (e) { /* noop */ }
                try { processor.disconnect(); } catch (e) { /* noop */ }
                try { mute.disconnect(); } catch (e) { /* noop */ }
            }
        };
    }

    function encodeWav(samples, sampleRate) {
        const dataBytes = samples.length * 2;
        const buffer = new ArrayBuffer(44 + dataBytes);
        const view = new DataView(buffer);
        const writeStr = (offset, str) => {
            for (let i = 0; i < str.length; i++) view.setUint8(offset + i, str.charCodeAt(i));
        };
        writeStr(0, 'RIFF');
        view.setUint32(4, 36 + dataBytes, true);
        writeStr(8, 'WAVE');
        writeStr(12, 'fmt ');
        view.setUint32(16, 16, true);
        view.setUint16(20, 1, true);                 // PCM
        view.setUint16(22, 1, true);                 // mono
        view.setUint32(24, sampleRate, true);
        view.setUint32(28, sampleRate * 2, true);   // byte rate
        view.setUint16(32, 2, true);                 // block align
        view.setUint16(34, 16, true);                // bits per sample
        writeStr(36, 'data');
        view.setUint32(40, dataBytes, true);
        let offset = 44;
        for (let i = 0; i < samples.length; i++) {
            const s = Math.max(-1, Math.min(1, samples[i]));
            view.setInt16(offset, s < 0 ? s * 0x8000 : s * 0x7FFF, true);
            offset += 2;
        }
        return new Blob([buffer], { type: 'audio/wav' });
    }

    async function captureAudioPcm(durationSeconds) {
        const cfg = config();
        const seconds = clamp(durationSeconds, 0.1, cfg.maxRecordSeconds, 3);
        const src = activeSource();
        const tracks = typeof src.getAudioTracks === 'function' ? src.getAudioTracks() : [];
        if (!tracks.length) {
            return { ok: false, reason: '远端音频轨道不可用：VIDEO LINK 未连接或车端未推送 Opus 音轨' };
        }

        let ctx = null;
        let capture = null;
        try {
            const AudioCtx = global.AudioContext || global.webkitAudioContext;
            if (!AudioCtx) return { ok: false, reason: '当前浏览器不支持 Web Audio' };
            const stream = new MediaStream();
            stream.addTrack(tracks[0]);   // 仅引用远端 track，绝不 stop 它
            ctx = new AudioCtx();
            const sourceNode = ctx.createMediaStreamSource(stream);

            try {
                if (ctx.audioWorklet && typeof AudioWorkletNode !== 'undefined') {
                    capture = await createWorkletCapture(ctx, sourceNode);
                }
            } catch (e) {
                console.warn(LOG, 'AudioWorklet 不可用，降级 ScriptProcessor:', e && e.message);
                capture = null;
            }
            if (!capture) capture = createLegacyCapture(ctx, sourceNode);

            if (typeof ctx.resume === 'function') {
                try { await ctx.resume(); } catch (e) { /* noop */ }
            }
            await new Promise(resolve => setTimeout(resolve, seconds * 1000));
            capture.stop();
            const samples = capture.getSamples();
            const sampleRate = ctx.sampleRate;

            capture.cleanup();
            capture = null;
            try { await ctx.close(); } catch (e) { /* noop */ }
            ctx = null;

            if (!samples || samples.length === 0) {
                return { ok: false, reason: '采集到的音频为空，请确认远端音轨正在推送且浏览器未被静音策略挂起' };
            }
            const blob = encodeWav(samples, sampleRate);
            return {
                ok: true,
                kind: 'audio',
                mimeType: 'audio/wav',
                encoding: 'pcm_s16le',
                sampleRate: sampleRate,
                channels: 1,
                frames: samples.length,
                durationMs: Math.round(samples.length / sampleRate * 1000),
                bytes: blob.size,
                objectUrl: makeObjectUrl(blob),
                fileName: 'ai_audio_' + stamp() + '.wav'
            };
        } catch (e) {
            console.error(LOG, 'captureAudioPcm failed:', e && e.message);
            return { ok: false, reason: '音频采集失败：' + (e && e.message ? e.message : String(e)) };
        } finally {
            if (capture && capture.cleanup) {
                try { capture.cleanup(); } catch (e) { /* noop */ }
            }
            if (ctx) {
                try { ctx.close(); } catch (e) { /* noop */ }
            }
        }
    }

    // ------------------------------------------------------- 压缩音频片段（M4A 优先）
    // MediaRecorder 直接录远端音轨，优先 AAC-in-MP4（m4a）；不支持时降级 Opus 并如实标注。
    // 浏览器原生没有 MP3 编码器（能播放但不能录），所以不再探测 audio/mpeg。
    // audioBitsPerSecond 做有损压缩，默认 64kbps。
    function pickAudioMimeType() {
        if (typeof MediaRecorder === 'undefined' || !MediaRecorder.isTypeSupported) return '';
        const candidates = [
            'audio/mp4;codecs=mp4a.40.2',
            'audio/mp4',
            'audio/webm;codecs=opus',
            'audio/ogg;codecs=opus',
            'audio/webm'
        ];
        for (const type of candidates) {
            if (MediaRecorder.isTypeSupported(type)) return type;
        }
        return '';
    }

    async function captureAudioClip(durationSeconds) {
        const cfg = config();
        const seconds = clamp(durationSeconds, 0.1, cfg.maxRecordSeconds, 3);
        const src = activeSource();
        const tracks = typeof src.getAudioTracks === 'function' ? src.getAudioTracks() : [];
        if (!tracks.length) {
            return { ok: false, reason: '远端音频轨道不可用：VIDEO LINK 未连接或车端未推送 Opus 音轨' };
        }
        if (typeof MediaRecorder === 'undefined') {
            return { ok: false, reason: '当前浏览器不支持 MediaRecorder，无法录制压缩音频' };
        }

        // 仅借用远端 track，结束时只 removeTrack、绝不 stop
        const stream = new MediaStream();
        stream.addTrack(tracks[0]);
        const mimeType = pickAudioMimeType();
        const bitrate = clamp(cfg.audioBitrate, 16000, 320000, 64000);

        let recorder;
        try {
            recorder = mimeType
                ? new MediaRecorder(stream, { mimeType: mimeType, audioBitsPerSecond: bitrate })
                : new MediaRecorder(stream, { audioBitsPerSecond: bitrate });
        } catch (e) {
            return { ok: false, reason: '音频录制器创建失败：' + (e && e.message ? e.message : String(e)) };
        }

        const chunks = [];
        return new Promise(resolve => {
            let settled = false;
            const finish = (result) => {
                if (settled) return;
                settled = true;
                stream.getTracks().forEach(t => {
                    try { stream.removeTrack(t); } catch (e) { /* noop */ }
                });
                resolve(result);
            };

            recorder.ondataavailable = (e) => {
                if (e.data && e.data.size > 0) chunks.push(e.data);
            };
            recorder.onerror = () => finish({ ok: false, reason: '音频录制过程中发生错误' });
            recorder.onstop = () => {
                if (!chunks.length) {
                    finish({ ok: false, reason: '未采集到音频数据，请确认远端音轨正在推送' });
                    return;
                }
                const actualMime = chunks[0].type || mimeType || 'audio/mp4';
                const isM4a = /mp4|m4a/i.test(actualMime);
                const container = isM4a ? 'm4a'
                    : (/ogg/i.test(actualMime) ? 'ogg'
                    : (/mpeg|mp3/i.test(actualMime) ? 'mp3' : 'webm'));
                const blob = new Blob(chunks, { type: actualMime });
                finish({
                    ok: true,
                    kind: 'audio',
                    mimeType: actualMime,
                    container: container,
                    requestedContainer: 'm4a',
                    downgraded: !isM4a,
                    bitrate: bitrate,
                    durationMs: Math.round(seconds * 1000),
                    bytes: blob.size,
                    objectUrl: makeObjectUrl(blob),
                    fileName: 'ai_audio_' + stamp() + '.' + container
                });
            };

            try {
                recorder.start(200);
            } catch (e) {
                finish({ ok: false, reason: '音频录制启动失败：' + (e && e.message ? e.message : String(e)) });
                return;
            }
            setTimeout(() => {
                if (recorder.state !== 'inactive') {
                    try { recorder.stop(); } catch (e) { /* onstop 兜底 */ }
                }
            }, seconds * 1000);
        });
    }

    // ------------------------------------------------------- 视频片段 / 截图
    function defaultPickMimeType(preferMp4) {
        if (typeof MediaRecorder === 'undefined' || !MediaRecorder.isTypeSupported) return '';
        const mp4 = ['video/mp4;codecs=avc1.42E01E', 'video/mp4;codecs=avc1', 'video/mp4'];
        const webm = ['video/webm;codecs=vp9', 'video/webm;codecs=vp8', 'video/webm'];
        const candidates = preferMp4 ? mp4.concat(webm) : webm.concat(mp4);
        for (const type of candidates) {
            if (MediaRecorder.isTypeSupported(type)) return type;
        }
        return '';
    }

    function pickMimeType(preferMp4) {
        for (const enc of encoders.values()) {
            if (enc && typeof enc.pickMimeType === 'function') {
                const type = enc.pickMimeType(preferMp4);
                if (type) return type;
            }
        }
        return defaultPickMimeType(preferMp4);
    }

    function registerEncoder(name, encoder) {
        if (!name || typeof name !== 'string' || !encoder || typeof encoder !== 'object') {
            throw new Error('registerEncoder(name, encoder) 参数不合法');
        }
        encoders.set(name, encoder);
        return true;
    }

    function captureVideoClip(durationSeconds, options) {
        const cfg = config();
        const seconds = clamp(durationSeconds, 0.1, cfg.maxRecordSeconds, 3);
        const src = activeSource();
        const video = typeof src.getVideoElement === 'function' ? src.getVideoElement() : videoElement();
        if (!video || (typeof src.isVideoReady === 'function' && !src.isVideoReady())) {
            return { ok: false, reason: '远端视频未就绪：VIDEO LINK 未连接或视频尚未出帧' };
        }
        if (typeof MediaRecorder === 'undefined' || !HTMLCanvasElement.prototype.captureStream) {
            return { ok: false, reason: '当前浏览器不支持 MediaRecorder / canvas.captureStream' };
        }

        const geom = computeGeometry(video, cfg.screenshotMaxEdge);
        const canvas = document.createElement('canvas');
        canvas.width = geom.outW;
        canvas.height = geom.outH;
        const ctx2d = canvas.getContext('2d');
        if (!ctx2d) return { ok: false, reason: '无法创建 2D 画布上下文' };

        let rafId = 0;
        const draw = () => {
            drawFrame(ctx2d, video, geom.deg);
            rafId = requestAnimationFrame(draw);
        };
        drawFrame(ctx2d, video, geom.deg);   // 先铺一帧，保证 captureStream 立即有内容
        rafId = requestAnimationFrame(draw);

        const stream = canvas.captureStream(30);
        if (options && options.includeAudio) {
            const audioTracks = typeof src.getAudioTracks === 'function' ? src.getAudioTracks() : [];
            if (audioTracks.length) {
                // 远端音轨仅借用，结束时只 removeTrack，绝不 stop
                try { stream.addTrack(audioTracks[0]); } catch (e) { /* noop */ }
            }
        }

        const mimeType = pickMimeType(cfg.preferMp4);
        let recorder;
        try {
            recorder = mimeType
                ? new MediaRecorder(stream, { mimeType: mimeType })
                : new MediaRecorder(stream);
        } catch (e) {
            cancelAnimationFrame(rafId);
            stream.getVideoTracks().forEach(t => { try { t.stop(); } catch (err) { /* noop */ } });
            return { ok: false, reason: 'MediaRecorder 创建失败：' + (e && e.message ? e.message : String(e)) };
        }

        const chunks = [];
        return new Promise(resolve => {
            let settled = false;
            const finish = (result) => {
                if (settled) return;
                settled = true;
                cancelAnimationFrame(rafId);
                stream.getAudioTracks().forEach(t => {
                    try { stream.removeTrack(t); } catch (e) { /* noop */ }
                });
                stream.getVideoTracks().forEach(t => {
                    try { t.stop(); } catch (e) { /* noop */ }
                });
                resolve(result);
            };

            recorder.ondataavailable = (e) => {
                if (e.data && e.data.size > 0) chunks.push(e.data);
            };
            recorder.onerror = () => finish({ ok: false, reason: '视频录制过程中发生错误' });
            recorder.onstop = () => {
                if (!chunks.length) {
                    finish({ ok: false, reason: '未采集到视频帧数据' });
                    return;
                }
                const actualMime = chunks[0].type || mimeType || 'video/webm';
                const isMp4 = actualMime.indexOf('mp4') >= 0;
                const blob = new Blob(chunks, { type: actualMime });
                finish({
                    ok: true,
                    kind: 'video',
                    mimeType: actualMime,
                    container: isMp4 ? 'mp4' : 'webm',
                    requestedContainer: cfg.preferMp4 ? 'mp4' : 'webm',
                    // 浏览器 MediaRecorder 对 MP4 支持有限，降级必须如实告知模型
                    downgraded: !!cfg.preferMp4 && !isMp4,
                    width: canvas.width,
                    height: canvas.height,
                    durationMs: Math.round(seconds * 1000),
                    bytes: blob.size,
                    objectUrl: makeObjectUrl(blob),
                    fileName: 'ai_clip_' + stamp() + (isMp4 ? '.mp4' : '.webm')
                });
            };

            try {
                recorder.start(200);
            } catch (e) {
                finish({ ok: false, reason: 'MediaRecorder 启动失败：' + (e && e.message ? e.message : String(e)) });
                return;
            }
            setTimeout(() => {
                if (recorder.state !== 'inactive') {
                    try { recorder.stop(); } catch (e) { /* onstop 会兜底 */ }
                }
            }, seconds * 1000);
        });
    }

    function captureScreenshot(options) {
        const cfg = config();
        const src = activeSource();
        const video = typeof src.getVideoElement === 'function' ? src.getVideoElement() : videoElement();
        if (!video || (typeof src.isVideoReady === 'function' && !src.isVideoReady())) {
            return { ok: false, reason: '远端视频未就绪：VIDEO LINK 未连接或视频尚未出帧' };
        }
        const maxEdge = clamp(options && options.maxEdge, 320, cfg.screenshotMaxEdge, cfg.screenshotMaxEdge);
        const geom = computeGeometry(video, maxEdge);
        const canvas = document.createElement('canvas');
        canvas.width = geom.outW;
        canvas.height = geom.outH;
        const ctx2d = canvas.getContext('2d');
        if (!ctx2d) return { ok: false, reason: '无法创建 2D 画布上下文' };
        drawFrame(ctx2d, video, geom.deg);

        const quality = clamp(cfg.screenshotQuality, 0.1, 1, 0.8);
        let dataUrl;
        try {
            dataUrl = canvas.toDataURL('image/jpeg', quality);
        } catch (e) {
            return { ok: false, reason: '截图被浏览器拒绝（画布可能被跨域媒体污染）' };
        }
        const payloadStart = dataUrl.indexOf(',') + 1;
        const bytes = Math.max(0, Math.round((dataUrl.length - payloadStart) * 3 / 4));
        return {
            ok: true,
            kind: 'image',
            mimeType: 'image/jpeg',
            width: canvas.width,
            height: canvas.height,
            bytes: bytes,
            dataUrl: dataUrl,
            fileName: 'ai_screenshot_' + stamp() + '.jpg'
        };
    }

    global.AIMedia = {
        registerMediaSource: registerMediaSource,
        useMediaSource: useMediaSource,
        listMediaSources: listMediaSources,
        registerEncoder: registerEncoder,
        captureAudioPcm: captureAudioPcm,
        captureAudioClip: captureAudioClip,
        captureVideoClip: captureVideoClip,
        captureScreenshot: captureScreenshot,
        makeObjectUrl: makeObjectUrl,
        revokeObjectUrl: revokeObjectUrl,
        revokeAll: revokeAll,
        getConfig: config,
        getSourceStatus() {
            const src = activeSource();
            return {
                name: activeSourceName,
                videoReady: typeof src.isVideoReady === 'function' ? !!src.isVideoReady() : false,
                audioTracks: typeof src.getAudioTracks === 'function' ? src.getAudioTracks().length : 0,
                videoTracks: typeof src.getVideoTracks === 'function' ? src.getVideoTracks().length : 0
            };
        }
    };
})(window);
