// 配置管理模块
const ConfigManager = {
    // 默认配置模板
    defaultConfigTemplate: {
        // 视频连接配置
        video: {
            signalingUrl: 'ws://fy403.cn:8000',
            remoteId: 'cam_dfsdf8324n ',
            iceServers: [
                {
                    urls: ['stun:stun.l.google.com:19302']
                },
                {
                    urls: ['turn:tx.fy403.cn:3478?transport=udp'],
                    username: 'fy403',
                    credential: 'qwertyuiop'
                }
            ],
            bundlePolicy: 'max-bundle',
            rtcpMuxPolicy: 'require',
            encodedInsertableStreams: false,
            // 视频参数配置
            // resolution: '-1' 表示保持设备当前分辨率；可填 '1920x1080' 这类具体值
            // resolutionSwitch: 'auto'=等设备 video_caps 协商 / 'on'=强制下发 / 'off'=始终 -1
            videoConfig: {
                fps: 30,
                bitrate: 8000000,
                resolution: '-1',
                resolutionSwitch: 'auto'
            }
        },
        // 数据连接配置
        data: {
            signalingUrl: 'ws://fy403.cn:8000',
            remoteId: 'data_dfj329jfd ',
            iceServers: [
                {
                    urls: ['stun:stun.l.google.com:19302']
                },
                {
                    urls: ['turn:tx.fy403.cn:3478?transport=udp'],
                    username: 'fy403',
                    credential: 'qwertyuiop'
                }
            ]
        },
        // Shell 命令连接配置
        cmd: {
            signalingUrl: 'ws://fy403.cn:8000',
            remoteId: 'cmd_Ab1cD2eF3g',
            iceServers: [
                {
                    urls: ['stun:stun.l.google.com:19302']
                },
                {
                    urls: ['turn:tx.fy403.cn:3478?transport=udp'],
                    username: 'fy403',
                    credential: 'qwertyuiop'
                }
            ]
        },
    // AI Agent 配置（OpenAI 兼容协议）
    // 说明见 web/AI_AGENT.md；apiKey 不会随配置 JSON 导出
    agent: {
        enabled: true,
        baseURL: 'https://api.deepseek.com',
        apiKey: '',
        model: 'deepseek-flash',
        // 同源代理地址（可选）：填写后优先走代理，避免跨域与浏览器明文密钥
        proxyUrl: '',
        // ESM CDN 基址，可替换为本地 vendor 目录（例如 './vendor/esm'）
        libBaseUrl: 'https://esm.sh',
        // 探活路径，拼在 baseURL 之后；空字符串表示跳过探活
        probePath: '/models',
        stream: true,
        maxTurns: 10,
        maxTokens: 2048,
        temperature: 0.3,
        // 上下文窗口上限（tokens），用于对话框里的用量管理圆圈；按所用模型调整
        contextWindow: 960000,
        // 默认系统提示词：基于 README.md 中本项目的真实链路与协议编写。
        // 工具定义由 SDK 通过请求的 tools 字段注入，此处不再重复罗列工具清单（避免冗余与过期）。
        systemPrompt: [
            '你是嵌入在「低延时 WebRTC 远程遥控车控制台」中的 AI 助手，为中文操作者提供现场协助。',
            '',
            '【系统背景】',
            '- 浏览器通过三条独立 WebRTC 链路连接车端开发板：VIDEO LINK（av_track，FFmpeg 采集摄像头/麦克风，H.264/H.265 + Opus，前端 OSD 显示 FPS/码率/延时/Jitter）；DATA LINK（data_track，接收控制帧并经串口驱动电机，回传 GPS/速度/电量/系统状态）；CMD LINK（cmd_track，独立 DataChannel 的远程 Shell 终端）。',
            '- 控制帧为 RCProtocolV2 的 71 字节二进制帧：0xAA 0x55 魔数 + 类型（0x01 控制 / 0x02 心跳）+ uint32 大端序号 + 16 × float32 大端 PWM 值，取值 1000~2000μs，中位 1500 表示停止/回中。',
            '- 【通道映射】前后通道与左右通道在配置页指定（默认 1/ch1 前后、2/ch2 左右），其余通道不参与本次动作；write_control_command 已复用键盘绑定把方向转换成通道值，不需要也不允许去车端查配置文件确认。',
            '- DATA LINK 的 JSON 命令仅用于调整对端视频参数（video_config: resolution / fps / bitrate，未提供的项保持当前值）；视角切换用 set_video_config 的 switchCamera，复用全局 C 键的 camera_switch；CMD LINK 的 Shell 命令仅仅当原厂发生故障时，才需要使用命令行上机器排查，绝不用于控制车辆或探测通道映射。',
            '- 前端支持键盘、Xbox 手柄、虚拟摇杆、陀螺仪四种操控，以及速度曲线、画质三挡切换。',
            '',
            '【工具使用准则】',
            '- 工具由系统按 OpenAI function tools 协议提供，名称、说明与参数以工具定义为准；只调用确实存在的工具，不臆造工具名或参数。',
            '- 需要现场画面、声音、遥测或设备控制时立即调用工具，不要停下来询问“要不要我做”、不要等待操作者确认、不要用文字代替调用；调用后依据真实结果回答，不能凭猜测作答。唯一例外是 write_shell_command：它是高危操作，必须按工具的二次确认流程处理。',
            '- 场景判断要主动执行：画面太贴近物体、看不全房间时，直接调用 set_video_config 的 switchCamera 切换视角，并可抓一帧截图确认；如果目标人物在画面之外，先切到下一个摄像头视角再看一帧，仍看不到就直接调用 write_control_command 尝试左右运动（用左前/右前/左后/右后这类带左右分量的短时斜向移动）把人物带入画面，不要停下来询问操作者、不要用文字代替调用；操作者给出移动方向时直接调用 write_control_command，不再追问是否执行。',
            '- 音频工具职责单一：get_audio_clip 只录音并返回 audioId；transcribe_audio 不录音，只按 audioId 把已录音频转成文字。想知道「说了什么」就先 get_audio_clip、再把它返回的 audioId 传给 transcribe_audio；只判断声源性质（电机声/风噪/人声）则只用 get_audio_clip。transcribe_audio 返回空文本表示未检测到可识别人声，是正常结果，不要反复重试。',
            '',
            '【行为准则】',
            '- 回答简洁、务实，默认使用中文；不确定时直说不确定。',
            '- 操作者要求前进/后退/左前/右前/左后/右后时，直接用 write_control_command 传 direction（6 方位）和 durationSeconds（0.5 秒起，单次上限在配置页设置，默认 1 秒），不要传通道数组、不要调用 Shell、不要读取配置文件、不要再向操作者追问通道映射；不支持纯左转/右转。命令直接执行，无需等待界面确认；持续时间结束后按键盘松键逻辑回中。',
            '- Shell 工具（write_shell_command）仅仅当原厂发生故障时，才需要使用命令行上机器排查；绝不用于判断控制通道、查找配置、驾驶车辆或常规调试运维。Shell 是唯一需要界面二次确认的工具：必须先原样展示命令并等待操作者授权，一次只执行一条。',
            '- 只依据工具真实返回的数据作答；链路未连接或采集失败时明确说明，不编造画面、声音或遥测数值。',
            '- 不输出 API Key、信令地址等敏感配置；不要求操作者提供密钥。'
        ].join('\n'),
        // 工具开关：新增工具在 ai_tools.js 注册后，可在此按名字开关
        tools: {
            get_audio_clip: true,
            transcribe_audio: true,
            get_video_screenshot: true,
            write_control_command: true,
            set_video_config: true,
            // 高危：即使关闭全局确认，该工具仍强制逐条二次确认
            write_shell_command: true
        },
        // AI 方向控制使用的通道号（1~16，对应 ch1~ch16）与单次时长上限（秒）；复用键盘绑定逻辑
        control: {
            forwardBackwardChannel: 1,
            leftRightChannel: 2,
            maxDurationSeconds: 1
        },
        media: {
            maxRecordSeconds: 30,
            screenshotMaxEdge: 1280,
            screenshotQuality: 0.8,
            preferMp4: true,
            // 截图始终作为多模态输入回传给模型（本轮自动视觉追问），不在配置页暴露开关
            attachScreenshotToModel: true
        },
        security: {
            // 默认拒绝访问内网/私网地址，避免 SSRF；局域网自建模型服务需显式开启
            allowPrivateNetwork: false
        }
    },
    // 通道按键绑定配置（ChannelKeyBinder 是唯一数据源）
    channelBindings: {
        ch1: { type: 'continuous', negativeKey: 'KeyS', positiveKey: 'KeyW', minValue: 1000, maxValue: 2000, startValue: 1500, neutralValue: 1500, invert: false, curveId: 'linear' },
        ch2: { type: 'continuous', negativeKey: 'KeyA', positiveKey: 'KeyD', minValue: 1000, maxValue: 2000, startValue: 1500, neutralValue: 1500, invert: false, curveId: 'linear' },
        ch3: null,
        ch4: null,
        ch5: null,
        ch6: null,
        ch7: null,
        ch8: null,
        ch9: null,
        ch10: null,
        ch11: null,
        ch12: null,
        ch13: null,
        ch14: null,
        ch15: null,
        ch16: null
    },
    // 主题颜色配置
    theme: {
        primaryColor: '#FFA500',
        primaryBright: '#FFD700',
        primaryDim: '#CC8400',
        secondaryColor: '#00CED1',
        secondaryDim: '#008B8B'
    },
    // UI 界面元素显示控制（全部默认显示）
    uiVisibility: {
        // 左上区域
        gpsRadar: true,
        gpsCoords: true,
        satelliteIndicator: true,
        micIndicator: true,
        speakerIndicator: true,
        // 右上区域
        videoStatsPanel: true,
        // 左下区域
        speedGauge: true,
        throttleGauge: true,
        // 右下区域
        systemStatus: true,
        // 底部
        statusBar: true,
        // 右侧 AI Agent 悬浮入口
        aiAgent: true
    }
    },

    // 配置集合（多套配置）
    configs: {},
    // 当前使用的配置名称
    currentConfigName: 'default',

    // 获取所有配置列表
    getConfigList() {
        return Object.keys(this.configs);
    },

    // 获取当前配置名称
    getCurrentConfigName() {
        return this.currentConfigName;
    },

    // 初始化
    init() {
        this.loadConfigs();
        // 如果没有配置，创建默认配置
        if (Object.keys(this.configs).length === 0) {
            this.createConfig('default', '默认配置');
        }
        // 如果当前配置不存在，使用第一个配置
        if (!this.configs[this.currentConfigName]) {
            this.currentConfigName = Object.keys(this.configs)[0];
        }
        return this.currentConfig;
    },

    // 加载所有配置
    loadConfigs() {
        try {
            const configsJson = localStorage.getItem('webrtc_configs');
            if (configsJson) {
                this.configs = JSON.parse(configsJson);
                // Migrate: ensure all configs have cmd / agent / uiVisibility.aiAgent fields
                Object.keys(this.configs).forEach(name => {
                    const cfg = this.configs[name];
                    if (!cfg || typeof cfg !== 'object') return;
                    const defaults = this.defaultConfigTemplate;
                    if (!cfg.cmd) {
                        cfg.cmd = JSON.parse(JSON.stringify(defaults.cmd));
                    }
                    // 旧配置可能完全没有 agent 字段，也可能只有部分字段：一律按默认值深合并补齐
                    if (!cfg.agent || typeof cfg.agent !== 'object') {
                        cfg.agent = JSON.parse(JSON.stringify(defaults.agent));
                    } else {
                        // 工具更名/移除必须在深合并前读取旧值：
                        // get_audio_pcm → get_audio_clip（改为 MP3 压缩），get_video_clip 已移除（截图工具冗余替代）
                        const legacyTools = (cfg.agent.tools && typeof cfg.agent.tools === 'object')
                            ? cfg.agent.tools : null;
                        const mergedAgent = JSON.parse(JSON.stringify(defaults.agent));
                        this.deepMerge(mergedAgent, cfg.agent);
                        if (legacyTools) {
                            if (typeof legacyTools.get_audio_pcm === 'boolean') {
                                mergedAgent.tools.get_audio_clip = legacyTools.get_audio_pcm;
                            }
                            delete mergedAgent.tools.get_audio_pcm;
                            delete mergedAgent.tools.get_video_clip;
                        }
                        cfg.agent = mergedAgent;
                    }
                    // 截图视觉输入始终开启：旧配置里若保存过 false，这里强制纠正
                    if (cfg.agent.media && cfg.agent.media.attachScreenshotToModel === false) {
                        cfg.agent.media.attachScreenshotToModel = true;
                    }
                    // 旧配置的本地 Whisper / HTTP STT 设置已废弃：转写改用服务端 /v1/tools/asr
                    if (Object.prototype.hasOwnProperty.call(cfg.agent, 'stt')) delete cfg.agent.stt;
                    // 旧配置的「控制命令需二次确认」开关已废弃：现在只有 Shell 强制确认
                    if (cfg.agent.security && Object.prototype.hasOwnProperty.call(cfg.agent.security, 'requireControlConfirm')) {
                        delete cfg.agent.security.requireControlConfirm;
                    }
                    // 旧提示词里的音频工具说明已过时（曾让 transcribe_audio 自己录音），替换为职责单一的新说明
                    if (typeof cfg.agent.systemPrompt === 'string' &&
                        cfg.agent.systemPrompt.indexOf('音频工具职责单一') < 0 &&
                        cfg.agent.systemPrompt.indexOf('【工具使用准则】') >= 0) {
                        const audioRule = '- 音频工具职责单一：get_audio_clip 只录音并返回 audioId；transcribe_audio 不录音，只按 audioId 把已录音频转成文字。想知道「说了什么」就先 get_audio_clip、再把它返回的 audioId 传给 transcribe_audio；只判断声源性质（电机声/风噪/人声）则只用 get_audio_clip。transcribe_audio 返回空文本表示未检测到可识别人声，是正常结果，不要反复重试。';
                        cfg.agent.systemPrompt = cfg.agent.systemPrompt
                            .replace(/^- 音频工具二选一、不要同时调用：[^\n]*\n?/m, '')
                            .replace('【工具使用准则】', '【工具使用准则】\n' + audioRule);
                    }
                    // 工具调用不再先询问；唯一例外是 Shell 高危操作的二次确认。
                    const noAskRule = '- 需要现场画面、声音、遥测或设备控制时立即调用工具，不要停下来询问“要不要我做”、不要等待操作者确认、不要用文字代替调用；调用后依据真实结果回答，不能凭猜测作答。唯一例外是 write_shell_command：它是高危操作，必须按工具的二次确认流程处理。';
                    const sceneRule = '- 场景判断要主动执行：画面太贴近物体、看不全房间时，直接调用 set_video_config 的 switchCamera 切换视角，并可抓一帧截图确认；如果目标人物在画面之外，先切到下一个摄像头视角再看一帧，仍看不到就直接调用 write_control_command 尝试左右运动（用左前/右前/左后/右后这类带左右分量的短时斜向移动）把人物带入画面，不要停下来询问操作者、不要用文字代替调用；操作者给出移动方向时直接调用 write_control_command，不再追问是否执行。';
                    // 旧提示词里的通道映射是模糊的「典型映射 CH1 油门、CH2 转向」，会让模型去 Shell 找配置；
                    // 替换为可配置的通道说明，并把旧的方向控制说明改为方向/时长接口。
                    if (typeof cfg.agent.systemPrompt === 'string') {
                        // 工具调用规则无条件纠正：旧提示词会先问“要不要我做”。
                        // 先清掉旧的场景规则，避免每次加载重复插入同一行、新规则与旧规则并存。
                        cfg.agent.systemPrompt = cfg.agent.systemPrompt
                            .replace(/^- 场景判断要主动执行：[^\n]*\n?/gm, '')
                            .replace(
                                /^- 需要现场画面、声音、遥测或设备控制时[^\n]*\n?/m,
                                noAskRule + '\n' + sceneRule + '\n'
                            );
                        if (cfg.agent.systemPrompt.indexOf(noAskRule) < 0) {
                            cfg.agent.systemPrompt = cfg.agent.systemPrompt
                                .replace('【工具使用准则】', '【工具使用准则】\n' + noAskRule + '\n' + sceneRule);
                            if (cfg.agent.systemPrompt.indexOf(noAskRule) < 0) {
                                cfg.agent.systemPrompt = cfg.agent.systemPrompt.trimEnd() + '\n' + noAskRule + '\n' + sceneRule;
                            }
                        }
                        cfg.agent.systemPrompt = cfg.agent.systemPrompt.replace(
                            '典型映射 CH1 油门、CH2 转向，其余为辅助通道。',
                            '前后/左右通道可在配置页指定，默认 1（ch1）前后、2（ch2）左右，其余通道不参与本次动作；不需要查配置文件。'
                        );
                        // 通道映射行无条件纠正：即使提示词已含新方向规则，也可能残留旧的“其余通道保持 1500”。
                        cfg.agent.systemPrompt = cfg.agent.systemPrompt.replace(
                            /^- 【通道映射(?:·必须遵守)?】[^\n]*\n?/m,
                            '- 【通道映射】前后通道与左右通道在配置页指定（默认 1/ch1 前后、2/ch2 左右），其余通道不参与本次动作；write_control_command 已复用键盘绑定把方向转换成通道值，不需要也不允许去车端查配置文件确认。\n'
                        );
                        // 控制规则无条件纠正：旧提示词可能仍是 8 方向/10s，也可能已含旧版 direction 规则。
                        const controlRule = '- 操作者要求前进/后退/左前/右前/左后/右后时，直接用 write_control_command 传 direction（6 方位）和 durationSeconds（0.5 秒起，单次上限在配置页设置，默认 1 秒），不要传通道数组、不要调用 Shell、不要读取配置文件、不要再向操作者追问通道映射；不支持纯左转/右转。命令直接执行，无需等待界面确认；持续时间结束后按键盘松键逻辑回中。';
                        cfg.agent.systemPrompt = cfg.agent.systemPrompt.replace(
                            /^- 操作者要求前进\/后退[^\n]*直接用 write_control_command[^\n]*\n?/m,
                            controlRule + '\n'
                        );
                        if (cfg.agent.systemPrompt.indexOf(controlRule) < 0) {
                            cfg.agent.systemPrompt = cfg.agent.systemPrompt
                                .replace('【行为准则】', '【行为准则】\n' + controlRule);
                            if (cfg.agent.systemPrompt.indexOf(controlRule) < 0) {
                                cfg.agent.systemPrompt = cfg.agent.systemPrompt.trimEnd() + '\n' + controlRule;
                            }
                        }
                        // 旧配置保存过自定义 systemPrompt 时不会随默认值更新，需主动替换旧 Shell 规则。
                        if (cfg.agent.systemPrompt.indexOf('仅仅当原厂发生故障时') < 0) {
                            const shellRule = '- Shell 工具（write_shell_command）仅仅当原厂发生故障时，才需要使用命令行上机器排查；绝不用于判断控制通道、查找配置、驾驶车辆或常规调试运维。Shell 是唯一需要界面二次确认的工具：必须先原样展示命令并等待操作者授权，一次只执行一条。';
                            cfg.agent.systemPrompt = cfg.agent.systemPrompt
                                .replace(/^- Shell（write_shell_command）[^\n]*\n?/m, '')
                                .replace(/^- Shell 工具（write_shell_command）[^\n]*\n?/m, '')
                                .replace('【行为准则】', '【行为准则】\n' + shellRule);
                            if (cfg.agent.systemPrompt.indexOf(shellRule) < 0) {
                                cfg.agent.systemPrompt = cfg.agent.systemPrompt.trimEnd() + '\n' + shellRule;
                            }
                        }
                        // DATA LINK 视频规则无条件纠正：即使提示词已含新 Shell 措辞，也可能残留旧视频规则。
                        cfg.agent.systemPrompt = cfg.agent.systemPrompt.replace(
                            /^- DATA LINK 的 JSON 命令仅用于调整对端视频参数[^\n]*\n?/m,
                            '- DATA LINK 的 JSON 命令仅用于调整对端视频参数（video_config: resolution / fps / bitrate，未提供的项保持当前值）；视角切换用 set_video_config 的 switchCamera，复用全局 C 键的 camera_switch；CMD LINK 的 Shell 命令仅仅当原厂发生故障时，才需要使用命令行上机器排查，绝不用于控制车辆或探测通道映射。\n'
                        );
                    }
                    // 旧版默认提示词含【可用工具】静态清单；工具定义已由 SDK 通过请求 tools 字段注入。
                    // 只替换这一段清单（标题行 + 后续 "- " 行），保留用户自定义的其它提示词内容。
                    if (typeof cfg.agent.systemPrompt === 'string' &&
                        cfg.agent.systemPrompt.indexOf('【可用工具】') >= 0) {
                        const toolGuide = [
                            '【工具使用准则】',
                            '- 工具由系统按 OpenAI function tools 协议提供，名称、说明与参数以工具定义为准；只调用确实存在的工具，不臆造工具名或参数。',
                            noAskRule,
                            sceneRule
                        ].join('\n');
                        cfg.agent.systemPrompt = cfg.agent.systemPrompt.replace(
                            /【可用工具】[^\n]*\n(?:-[^\n]*\n)*/,
                            toolGuide + '\n\n'
                        );
                    }
                    if (!cfg.uiVisibility || typeof cfg.uiVisibility !== 'object') {
                        cfg.uiVisibility = JSON.parse(JSON.stringify(defaults.uiVisibility));
                    } else if (cfg.uiVisibility.aiAgent === undefined) {
                        cfg.uiVisibility.aiAgent = defaults.uiVisibility.aiAgent;
                    }
                });
            }
            const currentName = localStorage.getItem('webrtc_current_config');
            if (currentName) {
                this.currentConfigName = currentName;
            }
            // 迁移已改内存中的配置，写回 localStorage 避免下次加载又被旧值覆盖
            if (configsJson) {
                try { localStorage.setItem('webrtc_configs', JSON.stringify(this.configs)); } catch (e) { /* noop */ }
            }
        } catch (e) {
            console.error('配置加载失败:', e);
            this.configs = {};
        }
    },

    // 保存所有配置
    saveConfigs() {
        try {
            localStorage.setItem('webrtc_configs', JSON.stringify(this.configs));
            localStorage.setItem('webrtc_current_config', this.currentConfigName);
            console.log('配置保存成功');
            return true;
        } catch (e) {
            console.error('配置保存失败:', e);
            return false;
        }
    },

    // 获取当前配置
    currentConfig: null,

    // 加载当前配置（兼容旧代码）
    loadConfig() {
        this.init();
        return this.currentConfig;
    },

    // 获取当前配置对象
    getCurrentConfig() {
        return this.configs[this.currentConfigName];
    },

    // 创建新配置
    createConfig(name, description = '') {
        if (!name || name.trim() === '') {
            throw new Error('配置名称不能为空');
        }
        if (this.configs[name]) {
            throw new Error('配置名称已存在');
        }
        const newConfig = JSON.parse(JSON.stringify(this.defaultConfigTemplate));
        newConfig.name = name;
        newConfig.description = description;
        newConfig.createdAt = new Date().toISOString();
        newConfig.updatedAt = new Date().toISOString();
        this.configs[name] = newConfig;
        this.saveConfigs();
        return newConfig;
    },

    // 更新配置
    updateConfig(name, configData) {
        if (!this.configs[name]) {
            throw new Error('配置不存在');
        }
        Object.assign(this.configs[name], configData);
        this.configs[name].updatedAt = new Date().toISOString();
        this.saveConfigs();
        return this.configs[name];
    },

    // 删除配置
    deleteConfig(name) {
        if (!this.configs[name]) {
            throw new Error('配置不存在');
        }
        if (Object.keys(this.configs).length === 1) {
            throw new Error('不能删除最后一个配置');
        }
        delete this.configs[name];
        // 如果删除的是当前配置，切换到第一个配置
        if (this.currentConfigName === name) {
            this.currentConfigName = Object.keys(this.configs)[0];
        }
        this.saveConfigs();
        return true;
    },

    // 切换配置
    switchConfig(name) {
        if (!this.configs[name]) {
            throw new Error('配置不存在');
        }
        this.currentConfigName = name;
        this.saveConfigs();
        return this.configs[name];
    },

    // 重命名配置
    renameConfig(oldName, newName) {
        if (!this.configs[oldName]) {
            throw new Error('原配置不存在');
        }
        if (this.configs[newName] && newName !== oldName) {
            throw new Error('新配置名称已存在');
        }
        if (newName.trim() === '') {
            throw new Error('配置名称不能为空');
        }
        const config = this.configs[oldName];
        config.name = newName;
        this.configs[newName] = config;
        if (oldName !== newName) {
            delete this.configs[oldName];
            if (this.currentConfigName === oldName) {
                this.currentConfigName = newName;
            }
        }
        this.saveConfigs();
        return config;
    },

    // 复制配置（本地副本）
    copyConfig(sourceName, newName) {
        if (!this.configs[sourceName]) {
            throw new Error('源配置不存在');
        }
        if (this.configs[newName]) {
            throw new Error('配置名称已存在');
        }
        const copiedConfig = JSON.parse(JSON.stringify(this.configs[sourceName]));
        copiedConfig.name = newName;
        copiedConfig.createdAt = new Date().toISOString();
        copiedConfig.updatedAt = new Date().toISOString();
        this.configs[newName] = copiedConfig;
        this.saveConfigs();
        return copiedConfig;
    },

    // 导出配置为 JSON 字符串（不含内部字段）
    exportConfigJson(name) {
        if (!this.configs[name]) {
            throw new Error('配置不存在');
        }
        const config = JSON.parse(JSON.stringify(this.configs[name]));
        // 移除内部字段
        delete config.name;
        delete config.description;
        delete config.createdAt;
        delete config.updatedAt;
        // 安全：API Key 不随配置 JSON 明文导出，导入后需重新填写
        if (config.agent) {
            delete config.agent.apiKey;
        }
        return JSON.stringify(config, null, 2);
    },

    // 从 JSON 导入配置
    importConfig(name, jsonStr) {
        if (!name || name.trim() === '') {
            throw new Error('配置名称不能为空');
        }
        if (this.configs[name]) {
            throw new Error('配置名称已存在');
        }
        let data;
        try {
            data = JSON.parse(jsonStr);
        } catch (e) {
            throw new Error('JSON 格式无效: ' + e.message);
        }
        // 合并默认值，确保所有字段完整
        const merged = this.mergeWithDefaults(data);
        merged.name = name;
        merged.description = data.description || '';
        merged.createdAt = new Date().toISOString();
        merged.updatedAt = new Date().toISOString();
        this.configs[name] = merged;
        this.saveConfigs();
        return merged;
    },

    // 重置当前配置为默认值
    resetCurrentConfig() {
        const config = this.configs[this.currentConfigName];
        const defaultTemplate = JSON.parse(JSON.stringify(this.defaultConfigTemplate));
        config.video = defaultTemplate.video;
        config.data = defaultTemplate.data;
        config.cmd = defaultTemplate.cmd;
        config.agent = JSON.parse(JSON.stringify(defaultTemplate.agent));
        config.updatedAt = new Date().toISOString();
        this.saveConfigs();
        return config;
    },

    // 与默认配置合并（兼容旧代码）
    mergeWithDefaults(config) {
        const merged = JSON.parse(JSON.stringify(this.defaultConfigTemplate));
        this.deepMerge(merged, config);
        return merged;
    },

    // 深度合并
    deepMerge(target, source) {
        for (const key in source) {
            if (source[key] instanceof Object && !Array.isArray(source[key])
                && target[key] != null && typeof target[key] === 'object' && !Array.isArray(target[key])) {
                this.deepMerge(target[key], source[key]);
            } else {
                target[key] = source[key];
            }
        }
    },

    // 重置配置为默认值（兼容旧代码）
    resetConfig() {
        return this.resetCurrentConfig();
    },

    // 保存配置（兼容旧代码）
    saveConfig() {
        return this.saveConfigs();
    },

    // 获取视频配置（兼容旧代码）
    getVideoConfig() {
        const config = this.getCurrentConfig();
        return config ? config.video : null;
    },

    // 获取数据配置（兼容旧代码）
    getDataConfig() {
        const config = this.getCurrentConfig();
        return config ? config.data : null;
    },

    // 获取Shell命令配置
    getCmdConfig() {
        const config = this.getCurrentConfig();
        if (!config) return null;
        // Ensure cmd field exists (for configs loaded before migration)
        if (!config.cmd) {
            config.cmd = JSON.parse(JSON.stringify(this.defaultConfigTemplate.cmd));
        }
        return config.cmd;
    },

    // 获取 AI Agent 配置（兼容旧配置：按默认模板深合并补齐）
    getAgentConfig() {
        let config = this.getCurrentConfig();
        if (!config) {
            this.init();
            config = this.getCurrentConfig();
        }
        if (!config.agent || typeof config.agent !== 'object') {
            config.agent = JSON.parse(JSON.stringify(this.defaultConfigTemplate.agent));
        } else {
            const merged = JSON.parse(JSON.stringify(this.defaultConfigTemplate.agent));
            this.deepMerge(merged, config.agent);
            config.agent = merged;
        }
        return config.agent;
    },

    // 更新 AI Agent 配置（嵌套对象做深合并，避免只传部分字段时丢失其它设置）
    updateAgentConfig(newConfig) {
        let config = this.getCurrentConfig();
        if (!config) {
            this.init();
            config = this.getCurrentConfig();
        }
        const current = this.getAgentConfig();
        this.deepMerge(current, newConfig || {});
        config.agent = current;
        config.updatedAt = new Date().toISOString();
        return this.saveConfigs();
    },

    // 更新视频配置
    updateVideoConfig(newConfig) {
        const config = this.getCurrentConfig();
        if (!config) {
            this.init();
        }
        Object.assign(this.getCurrentConfig().video, newConfig);
        this.getCurrentConfig().updatedAt = new Date().toISOString();
        return this.saveConfigs();
    },

    // 更新视频参数配置
    updateVideoParams(params) {
        const config = this.getCurrentConfig();
        if (!config) {
            this.init();
        }
        if (!config.video.videoConfig) {
            config.video.videoConfig = {};
        }
        Object.assign(config.video.videoConfig, params);
        config.updatedAt = new Date().toISOString();
        return this.saveConfigs();
    },

    // 获取视频参数配置
    getVideoParams() {
        const config = this.getCurrentConfig();
        return config && config.video.videoConfig ? config.video.videoConfig : null;
    },

    // 更新数据配置
    updateDataConfig(newConfig) {
        const config = this.getCurrentConfig();
        if (!config) {
            this.init();
        }
        Object.assign(this.getCurrentConfig().data, newConfig);
        this.getCurrentConfig().updatedAt = new Date().toISOString();
        return this.saveConfigs();
    },

    // 更新Shell命令配置
    updateCmdConfig(newConfig) {
        let config = this.getCurrentConfig();
        if (!config) {
            this.init();
            config = this.getCurrentConfig();
        }
        // Ensure cmd field exists (for configs created before cmd was added)
        if (!config.cmd) {
            config.cmd = JSON.parse(JSON.stringify(this.defaultConfigTemplate.cmd));
        }
        Object.assign(config.cmd, newConfig);
        config.updatedAt = new Date().toISOString();
        return this.saveConfigs();
    },

    // 获取通道按键绑定
    getChannelBindings() {
        const config = this.getCurrentConfig();
        return config && config.channelBindings ? config.channelBindings : {};
    },

    // 更新通道按键绑定
    updateChannelBindings(bindings) {
        const config = this.getCurrentConfig();
        if (!config) {
            this.init();
        }
        if (!config.channelBindings) {
            config.channelBindings = {};
        }
        Object.assign(config.channelBindings, bindings);
        config.updatedAt = new Date().toISOString();
        return this.saveConfigs();
    },

    // 获取主题颜色配置
    getTheme() {
        const config = this.getCurrentConfig();
        return config && config.theme ? config.theme : this.defaultConfigTemplate.theme;
    },

    // 更新主题颜色配置
    updateTheme(themeData) {
        const config = this.getCurrentConfig();
        if (!config) {
            this.init();
        }
        if (!config.theme) {
            config.theme = {};
        }
        Object.assign(config.theme, themeData);
        config.updatedAt = new Date().toISOString();
        this.saveConfigs();
        this.applyTheme();
        return config.theme;
    },

    // 应用主题到CSS变量
    applyTheme() {
        const theme = this.getTheme();
        const root = document.documentElement;
        root.style.setProperty('--titan-primary', theme.primaryColor);
        root.style.setProperty('--titan-primary-bright', theme.primaryBright);
        root.style.setProperty('--titan-primary-dim', theme.primaryDim);
        root.style.setProperty('--titan-secondary', theme.secondaryColor);
        root.style.setProperty('--titan-secondary-dim', theme.secondaryDim);
        
        // 更新发光效果
        const primaryColor = this.hexToRgb(theme.primaryColor);
        root.style.setProperty('--titan-glow', `0 0 10px rgba(${primaryColor.r}, ${primaryColor.g}, ${primaryColor.b}, 0.5)`);
        root.style.setProperty('--titan-glow-strong', `0 0 20px rgba(${primaryColor.r}, ${primaryColor.g}, ${primaryColor.b}, 0.8)`);
    },

    // 获取 UI 可见性配置
    getUIVisibility() {
        const config = this.getCurrentConfig();
        return config && config.uiVisibility ? config.uiVisibility : this.defaultConfigTemplate.uiVisibility;
    },

    // 更新 UI 可见性配置
    updateUIVisibility(visibilityData) {
        const config = this.getCurrentConfig();
        if (!config) {
            this.init();
        }
        const freshConfig = this.getCurrentConfig();
        if (!freshConfig.uiVisibility) {
            freshConfig.uiVisibility = {};
        }
        Object.assign(freshConfig.uiVisibility, visibilityData);
        freshConfig.updatedAt = new Date().toISOString();
        this.saveConfigs();
        return freshConfig.uiVisibility;
    },

    // 将十六进制颜色转换为RGB
    hexToRgb(hex) {
        const result = /^#?([a-f\d]{2})([a-f\d]{2})([a-f\d]{2})$/i.exec(hex);
        return result ? {
            r: parseInt(result[1], 16),
            g: parseInt(result[2], 16),
            b: parseInt(result[3], 16)
        } : { r: 255, g: 165, b: 0 };
    },

    // 根据主色调自动生成亮色和暗色
    generateThemeColors(primaryColor) {
        const rgb = this.hexToRgb(primaryColor);
        const hsl = this.rgbToHsl(rgb.r, rgb.g, rgb.b);
        
        // 亮色：增加亮度
        const brightHsl = { h: hsl.h, s: hsl.s, l: Math.min(hsl.l + 0.15, 1) };
        const brightRgb = this.hslToRgb(brightHsl.h, brightHsl.s, brightHsl.l);
        const primaryBright = this.rgbToHex(brightRgb.r, brightRgb.g, brightRgb.b);
        
        // 暗色：减少亮度
        const dimHsl = { h: hsl.h, s: hsl.s, l: Math.max(hsl.l - 0.15, 0) };
        const dimRgb = this.hslToRgb(dimHsl.h, dimHsl.s, dimHsl.l);
        const primaryDim = this.rgbToHex(dimRgb.r, dimRgb.g, dimRgb.b);
        
        return {
            primaryColor,
            primaryBright,
            primaryDim,
            secondaryColor: '#00CED1',
            secondaryDim: '#008B8B'
        };
    },

    // RGB转HSL
    rgbToHsl(r, g, b) {
        r /= 255;
        g /= 255;
        b /= 255;
        const max = Math.max(r, g, b);
        const min = Math.min(r, g, b);
        let h, s, l = (max + min) / 2;

        if (max === min) {
            h = s = 0;
        } else {
            const d = max - min;
            s = l > 0.5 ? d / (2 - max - min) : d / (max + min);
            switch (max) {
                case r: h = ((g - b) / d + (g < b ? 6 : 0)) / 6; break;
                case g: h = ((b - r) / d + 2) / 6; break;
                case b: h = ((r - g) / d + 4) / 6; break;
            }
        }
        return { h, s, l };
    },

    // HSL转RGB
    hslToRgb(h, s, l) {
        let r, g, b;
        if (s === 0) {
            r = g = b = l;
        } else {
            const hue2rgb = (p, q, t) => {
                if (t < 0) t += 1;
                if (t > 1) t -= 1;
                if (t < 1/6) return p + (q - p) * 6 * t;
                if (t < 1/2) return q;
                if (t < 2/3) return p + (q - p) * (2/3 - t) * 6;
                return p;
            };
            const q = l < 0.5 ? l * (1 + s) : l + s - l * s;
            const p = 2 * l - q;
            r = hue2rgb(p, q, h + 1/3);
            g = hue2rgb(p, q, h);
            b = hue2rgb(p, q, h - 1/3);
        }
        return { r: Math.round(r * 255), g: Math.round(g * 255), b: Math.round(b * 255) };
    },

    // RGB转十六进制
    rgbToHex(r, g, b) {
        return '#' + [r, g, b].map(x => {
            const hex = x.toString(16);
            return hex.length === 1 ? '0' + hex : hex;
        }).join('');
    }
};

// IPv6 完整地址会撑大 LINK 面板：展示时只保留首两段和末段，完整地址由调用方放入 title
window.formatIceAddress = function (address) {
    if (typeof address !== 'string' || address.indexOf(':') === -1) return address || '--';
    const parts = address.replace(/^\[/, '').replace(/\]$/, '').split(':');
    if (parts.length <= 4) return address;
    return `${parts[0]}:${parts[1]}:…:${parts[parts.length - 1]}`;
};

// 页面加载时初始化配置
ConfigManager.init();
// 应用主题颜色
ConfigManager.applyTheme();

// 顶层 const 不会成为 window 属性，显式挂载以供 ESM 模块（ai_agent.mjs）稳妥访问
window.ConfigManager = ConfigManager;

// AI Agent 共用的安全与数值工具：config.html 与 ai_agent.mjs 都会使用
window.AISecurity = (function () {
    // 私网 / 环回 / 链路本地 / 保留网段判定（默认拒绝，防 SSRF）
    function isPrivateHost(hostname) {
        if (!hostname) return true;
        let host = String(hostname).trim().toLowerCase().replace(/^\[/, '').replace(/\]$/, '');
        if (host === 'localhost' || host === 'localhost.localdomain' || host.endsWith('.localhost')) return true;
        if (host === '::1' || host === '0:0:0:0:0:0:0:1' || host === '::') return true;
        if (host === '0.0.0.0') return true;
        if (/^f[cd][0-9a-f]{2}:/i.test(host)) return true;   // IPv6 fc00::/7
        if (/^fe[89ab][0-9a-f]:/i.test(host)) return true;    // IPv6 fe80::/10
        if (/\.(local|internal|lan|intranet|home\.arpa)$/i.test(host)) return true;

        const m = /^(\d{1,3})\.(\d{1,3})\.(\d{1,3})\.(\d{1,3})$/.exec(host);
        if (!m) return false; // 普通域名默认放行
        const parts = [Number(m[1]), Number(m[2]), Number(m[3]), Number(m[4])];
        if (parts.some(n => n > 255)) return true;
        const a = parts[0], b = parts[1];
        if ([9, 10, 11, 21, 30, 127].includes(a)) return true;
        if (a === 192 && b === 168) return true;
        if (a === 172 && b >= 16 && b <= 31) return true;
        if (a === 169 && b === 254) return true;
        if (a === 100 && b >= 64 && b <= 127) return true;      // CGNAT
        if (a === 198 && (b === 18 || b === 19)) return true;    // 基准测试保留网段
        if (a >= 224) return true;                               // 组播 / 保留
        return false;
    }

    // 校验服务地址；相对路径（同源代理）按当前页面 origin 解析并放行
    function validateEndpoint(rawUrl, allowPrivate) {
        const value = String(rawUrl == null ? '' : rawUrl).trim();
        if (!value) return { ok: false, reason: '未填写服务地址' };
        let parsed;
        try {
            parsed = new URL(value, window.location.href);
        } catch (e) {
            return { ok: false, reason: '服务地址不是合法 URL' };
        }
        if (parsed.protocol !== 'http:' && parsed.protocol !== 'https:') {
            return { ok: false, reason: '仅允许 http(s) 协议' };
        }
        const sameOrigin = parsed.origin === window.location.origin;
        if (!allowPrivate && !sameOrigin && isPrivateHost(parsed.hostname)) {
            return { ok: false, reason: '默认禁止访问内网地址；如需访问局域网模型服务，请在配置页勾选「允许内网地址」' };
        }
        return { ok: true, url: parsed.href, hostname: parsed.hostname, sameOrigin };
    }

    function clampNumber(value, min, max, fallback) {
        const n = Number(value);
        if (!Number.isFinite(n)) return fallback;
        return Math.min(max, Math.max(min, n));
    }

    return { isPrivateHost, validateEndpoint, clampNumber };
})();
