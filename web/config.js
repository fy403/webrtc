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
        statusBar: true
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
                // Migrate: ensure all configs have cmd field
                Object.keys(this.configs).forEach(name => {
                    if (!this.configs[name].cmd) {
                        this.configs[name].cmd = JSON.parse(
                            JSON.stringify(this.defaultConfigTemplate.cmd)
                        );
                    }
                });
            }
            const currentName = localStorage.getItem('webrtc_current_config');
            if (currentName) {
                this.currentConfigName = currentName;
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
