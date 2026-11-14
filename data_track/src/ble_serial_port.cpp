#include "ble_serial_port.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cctype>
#include <deque>
#include <iostream>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <vector>

#ifdef HAVE_GLIB
#include <gio/gio.h>
#include <glib.h>
#endif

namespace {

#ifdef HAVE_GLIB
constexpr const char* kNusServiceUuid = "6e400001-b5a3-f393-e0a9-e50e24dcca9e";
constexpr const char* kNusRxUuid = "6e400002-b5a3-f393-e0a9-e50e24dcca9e";
constexpr const char* kNusTxUuid = "6e400003-b5a3-f393-e0a9-e50e24dcca9e";

constexpr int kConnectTimeoutMs = 10000;   // 单次建链总超时
constexpr int kReconnectBaseMs = 1000;     // 退避 1s -> 2s -> 4s -> 8s -> 15s
constexpr int kReconnectMaxMs = 15000;
constexpr int kTickMs = 250;               // 连接状态机 tick
constexpr int kProbeIntervalMs = 500;      // GetManagedObjects 探测间隔
#endif
constexpr int kLogThrottleMs = 2000;
constexpr size_t kDefaultChunkSize = 20;   // MTU 23 - 3，任何 BLE 链路都可用

[[maybe_unused]] int64_t nowMs() {
    using namespace std::chrono;
    return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}

[[maybe_unused]] void logThrottled(const char* key, const std::string& message, bool warning = false) {
    static std::mutex mutex;
    static std::unordered_map<std::string, int64_t> lastLogMs;
    int64_t now = nowMs();
    {
        std::lock_guard<std::mutex> lock(mutex);
        auto it = lastLogMs.find(key);
        if (it != lastLogMs.end() && now - it->second < kLogThrottleMs) {
            return;
        }
        lastLogMs[key] = now;
    }
    (warning ? std::cerr : std::cout) << "[BleSerialPort] " << message << std::endl;
}

std::string trim(const std::string& value) {
    size_t begin = value.find_first_not_of(" \t\r\n");
    if (begin == std::string::npos) return "";
    size_t end = value.find_last_not_of(" \t\r\n");
    return value.substr(begin, end - begin + 1);
}

/** 归一化成 AA:BB:CC:DD:EE:FF，并返回紧凑形式 AABBCCDDEEFF 用于比较。 */
std::string normalizeMac(const std::string& input, std::string* compact) {
    std::string hex;
    for (char c : trim(input)) {
        if (c == ':' || c == '-' || c == '_' || c == ' ') continue;
        hex.push_back(static_cast<char>(std::toupper(static_cast<unsigned char>(c))));
    }
    std::string normalized;
    for (size_t i = 0; i < hex.size(); ++i) {
        if (i > 0 && i % 2 == 0) normalized.push_back(':');
        normalized.push_back(hex[i]);
    }
    if (compact) *compact = hex;
    return normalized;
}

std::string toLower(std::string value) {
    for (char& c : value) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return value;
}

[[maybe_unused]] bool containsIgnoreCase(const std::string& haystack, const std::string& needle) {
    if (needle.empty()) return true;
    return toLower(haystack).find(toLower(needle)) != std::string::npos;
}

/** 与 App 一致：广播服务 UUID 前缀 6e40000 即视为 NUS 设备。 */
[[maybe_unused]] bool hasNusUuid(const std::vector<std::string>& uuids) {
    for (const auto& uuid : uuids) {
        if (toLower(uuid).rfind("6e40000", 0) == 0) return true;
    }
    return false;
}

bool isMacTarget(const std::string& input) {
    std::string compact;
    normalizeMac(input, &compact);
    return compact.size() == 12 &&
           std::all_of(compact.begin(), compact.end(),
                       [](unsigned char c) { return std::isxdigit(c) != 0; });
}

/** 目标合法：空串(按授权码自动发现)、MAC、或设备名子串。 */
bool isValidTarget(const std::string& input) {
    const std::string value = trim(input);
    if (value.empty() || isMacTarget(value)) return true;
    if (value.size() > 64) return false;
    return std::all_of(value.begin(), value.end(),
                       [](unsigned char c) { return std::isprint(c) != 0; });
}

[[maybe_unused]] std::string preview(const std::vector<uint8_t>& data) {
    static const char* kHex = "0123456789ABCDEF";
    std::string out;
    size_t n = std::min<size_t>(data.size(), 48);
    for (size_t i = 0; i < n; ++i) {
        uint8_t c = data[i];
        if (c >= 0x20 && c < 0x7f) {
            out.push_back(static_cast<char>(c));
        } else {
            out += "\\x";
            out.push_back(kHex[c >> 4]);
            out.push_back(kHex[c & 0x0f]);
        }
    }
    return out;
}

#ifdef HAVE_GLIB

bool uuidEquals(const std::string& a, const char* b) {
    return g_ascii_strcasecmp(a.c_str(), b) == 0;
}

/** GetManagedObjects 返回的对象摘要，只保留建链需要的字段。 */
struct BluezObject {
    std::string path;
    std::string uuid;
    std::string address;
    std::string service;
    std::string name;
    std::string alias;
    std::vector<std::string> uuids;   // Device1 广播的服务 UUID
    int16_t rssi = -32768;
    bool isAdapter = false;
    bool isDevice = false;
    bool isGattService = false;
    bool isGattChar = false;
    bool connected = false;
    bool servicesResolved = false;
    uint16_t mtu = 0;
};

/** 设备匹配：MAC 精确匹配；否则按名称 + 授权码（对齐 App 的 bleAuthCode 过滤）。 */
bool deviceMatchesTarget(const BluezObject& object,
                         const std::string& target, bool targetIsMac,
                         const std::string& authCode, const std::string& deviceName) {
    if (!object.isDevice) return false;
    const std::string name = object.name.empty() ? object.alias : object.name;

    if (targetIsMac) {
        std::string wanted;
        std::string got;
        normalizeMac(target, &wanted);
        normalizeMac(object.address, &got);
        if (!got.empty() && got == wanted) return true;
        std::string pathMac;
        for (size_t i = 0; i < wanted.size(); ++i) {
            if (i > 0 && i % 2 == 0) pathMac.push_back('_');
            pathMac.push_back(wanted[i]);
        }
        return object.path.find("dev_" + pathMac) != std::string::npos;
    }

    if (!containsIgnoreCase(name, deviceName)) return false;
    // 显式写了设备名时不再套授权码，避免自定义名称被默认 XRTC 过滤掉
    if (!target.empty()) return containsIgnoreCase(name, target);

    const bool nus = hasNusUuid(object.uuids);
    const bool hasUuidInfo = !object.uuids.empty();
    if (!authCode.empty()) {
        // 对齐 App：NUS + 名称携带授权码；BlueZ 未给出广播 UUID 时退化为名称匹配
        return containsIgnoreCase(name, authCode) && (nus || !hasUuidInfo);
    }
    return nus || containsIgnoreCase(name, "xrtc") || containsIgnoreCase(name, "crsf");
}

std::vector<BluezObject> parseManagedObjects(GVariant* reply) {
    std::vector<BluezObject> result;
    GVariant* objects = g_variant_get_child_value(reply, 0);
    GVariantIter objectIter;
    g_variant_iter_init(&objectIter, objects);
    GVariant* pathVar = nullptr;
    GVariant* interfaces = nullptr;
    while (g_variant_iter_loop(&objectIter, "{@o@a{sa{sv}}}", &pathVar, &interfaces)) {
        BluezObject object;
        object.path = g_variant_get_string(pathVar, nullptr);

        GVariantIter ifaceIter;
        g_variant_iter_init(&ifaceIter, interfaces);
        GVariant* ifaceVar = nullptr;
        GVariant* props = nullptr;
        while (g_variant_iter_loop(&ifaceIter, "{@s@a{sv}}", &ifaceVar, &props)) {
            const std::string iface = g_variant_get_string(ifaceVar, nullptr);
            const gchar* uuid = nullptr;
            const gchar* address = nullptr;
            const gchar* service = nullptr;
            gboolean connected = FALSE;
            gboolean resolved = FALSE;

            if (iface == "org.bluez.Adapter1") {
                object.isAdapter = true;
            } else if (iface == "org.bluez.Device1") {
                object.isDevice = true;
                const gchar* name = nullptr;
                const gchar* alias = nullptr;
                gint16 rssi = -32768;
                if (g_variant_lookup(props, "Address", "&s", &address)) object.address = address;
                if (g_variant_lookup(props, "Name", "&s", &name)) object.name = name;
                if (g_variant_lookup(props, "Alias", "&s", &alias)) object.alias = alias;
                if (g_variant_lookup(props, "RSSI", "n", &rssi)) object.rssi = rssi;
                if (g_variant_lookup(props, "Connected", "b", &connected)) object.connected = connected;
                if (g_variant_lookup(props, "ServicesResolved", "b", &resolved)) object.servicesResolved = resolved;
                GVariant* uuidsVar = g_variant_lookup_value(props, "UUIDs", G_VARIANT_TYPE("as"));
                if (uuidsVar) {
                    GVariantIter uuidIter;
                    const gchar* uuidItem = nullptr;
                    g_variant_iter_init(&uuidIter, uuidsVar);
                    while (g_variant_iter_loop(&uuidIter, "&s", &uuidItem)) {
                        object.uuids.emplace_back(uuidItem);
                    }
                    g_variant_unref(uuidsVar);
                }
            } else if (iface == "org.bluez.GattService1") {
                object.isGattService = true;
                if (g_variant_lookup(props, "UUID", "&s", &uuid)) object.uuid = uuid;
            } else if (iface == "org.bluez.GattCharacteristic1") {
                object.isGattChar = true;
                if (g_variant_lookup(props, "UUID", "&s", &uuid)) object.uuid = uuid;
                if (g_variant_lookup(props, "Service", "&o", &service)) object.service = service;
                GVariant* mtu = g_variant_lookup_value(props, "MTU", nullptr);
                if (mtu) {
                    if (g_variant_is_of_type(mtu, G_VARIANT_TYPE_UINT16)) {
                        object.mtu = g_variant_get_uint16(mtu);
                    } else if (g_variant_is_of_type(mtu, G_VARIANT_TYPE_UINT32)) {
                        object.mtu = static_cast<uint16_t>(g_variant_get_uint32(mtu));
                    }
                    g_variant_unref(mtu);
                }
            }
        }
        result.push_back(std::move(object));
    }
    g_variant_unref(objects);
    return result;
}

#endif // HAVE_GLIB

} // namespace

struct BleSerialPort::Impl {
    Options options;
    std::string target;             // MAC 或设备名子串；空 = 按授权码自动发现
    bool targetIsMac = false;
    std::string matchedName;        // 实际连上的设备（仅内部线程访问）
    std::string matchedAddress;

    std::string targetDesc() const {
        return target.empty() ? ("auto(auth=" + options.auth_code + ")") : target;
    }

    // writeData() 来自 50Hz 发送线程，drain 在内部 D-Bus 线程执行
    std::mutex frameMutex;
    std::vector<uint8_t> pendingFrame;
    std::deque<std::vector<uint8_t>> currentChunks;
    std::function<void(const std::vector<uint8_t>&)> receiveCallback;

    std::atomic<bool> running{false};
    std::atomic<bool> connected{false};
    std::atomic<uint64_t> dropCount{0};
    std::thread worker;

    // 以下字段仅内部线程访问
    uint64_t writeCount = 0;
    uint64_t txBytes = 0;
    uint64_t rxCount = 0;
    uint64_t rxBytes = 0;
    int64_t lastWriteMs = 0;
    size_t chunkSize = kDefaultChunkSize;

#ifdef HAVE_GLIB
    GDBusConnection* conn = nullptr;
    GMainContext* context = nullptr;
    GMainLoop* loop = nullptr;
    guint propertiesSubId = 0;
    guint nameOwnerSubId = 0;
    GSource* tickSource = nullptr;
    GSource* drainSource = nullptr;

    enum class State { Disconnected, Connecting, Ready };
    State state = State::Disconnected;
    bool attemptActive = false;
    bool probeInFlight = false;
    bool discoveryStarted = false;
    int attempt = 0;
    int64_t attemptStartMs = 0;
    int64_t nextAttemptMs = 0;
    int64_t nextProbeMs = 0;
    int64_t nextBusRetryMs = 0;
    int64_t lastConnectCallMs = 0;
    bool busRequestPending = false;
    std::string adapterPath;
    std::string devicePath;
    std::string servicePath;
    std::string rxPath;
    std::string txPath;
    uint16_t bluezMtu = 0;

    void workerMain();
    void requestBus();
    void tick();
    void probe();
    void handleObjects(GVariant* reply);
    void markReady(uint16_t mtu);
    void failAttempt(const std::string& reason);
    void onDisconnected(const std::string& reason);
    void drain();
    void callVoid(const std::string& path, const char* interfaceName, const char* methodName);
    void callWrite(const std::vector<uint8_t>& part);
    void clearLinkState();
    void stopDiscovery();

    static gboolean onTick(gpointer userData);
    static gboolean onDrain(gpointer userData);
    static void onBusReady(GObject* source, GAsyncResult* result, gpointer userData);
    static void onGetManagedObjects(GObject* source, GAsyncResult* result, gpointer userData);
    static void onMethodDone(GObject* source, GAsyncResult* result, gpointer userData);
    static void onSignal(GDBusConnection* connection, const gchar* sender, const gchar* objectPath,
                         const gchar* interfaceName, const gchar* signalName, GVariant* parameters,
                         gpointer userData);
#endif // HAVE_GLIB
};

#ifdef HAVE_GLIB

void BleSerialPort::Impl::workerMain() {
    // context/loop 由 openPort() 创建：GMainLoop、g_timeout_add 与 GDBus 回调必须使用同一个 context
    g_main_context_push_thread_default(context);

    auto cleanup = [this]() {
        // g_source_remove() 只作用于默认 context，自定义 context 的 source 必须 destroy
        if (tickSource) {
            g_source_destroy(tickSource);
            g_source_unref(tickSource);
            tickSource = nullptr;
        }
        if (drainSource) {
            g_source_destroy(drainSource);
            g_source_unref(drainSource);
            drainSource = nullptr;
        }
        if (propertiesSubId && conn) {
            g_dbus_connection_signal_unsubscribe(conn, propertiesSubId);
            propertiesSubId = 0;
        }
        if (nameOwnerSubId && conn) {
            g_dbus_connection_signal_unsubscribe(conn, nameOwnerSubId);
            nameOwnerSubId = 0;
        }
        if (conn) {
            g_dbus_connection_close(conn, nullptr, nullptr, nullptr);
            g_object_unref(conn);
            conn = nullptr;
        }
        // loop/context 由 closePort() 在 join 之后释放，避免与 g_main_loop_quit() 竞态
        g_main_context_pop_thread_default(context);
        connected = false;
    };

    // g_timeout_add() 会挂到全局默认 context，而本循环迭代的是自定义 context；
    // 必须用 g_source_attach 显式挂到同一个 context，否则 tick/drain 永远不触发。
    tickSource = g_timeout_source_new(kTickMs);
    g_source_set_callback(tickSource, &Impl::onTick, this, nullptr);
    g_source_attach(tickSource, context);   // Impl 持有引用，cleanup 中 destroy + unref

    // 1ms 轮询模拟 Java 的 Handler.post(drainPending)：新帧到达后尽快尝试发送，
    // 真正的写频率仍由 drain() 内的 write_interval_ms 限速，不会超过 100 包/s
    drainSource = g_timeout_source_new(1);
    g_source_set_callback(drainSource, &Impl::onDrain, this, nullptr);
    g_source_attach(drainSource, context);

    nextAttemptMs = nowMs();
    requestBus();

    if (running) {
        g_main_loop_run(loop);
    }
    cleanup();
}

void BleSerialPort::Impl::requestBus() {
    if (!running || conn || busRequestPending) return;
    busRequestPending = true;
    // 异步获取：g_bus_get_sync() 在自定义 thread-default context 上可能等待自身的迭代而卡住
    g_bus_get(G_BUS_TYPE_SYSTEM, nullptr, &Impl::onBusReady, this);
}

void BleSerialPort::Impl::onBusReady(GObject*, GAsyncResult* result, gpointer userData) {
    auto* self = static_cast<Impl*>(userData);
    GError* error = nullptr;
    GDBusConnection* connection = g_bus_get_finish(result, &error);
    self->busRequestPending = false;
    if (!self->running) {
        if (error) g_error_free(error);
        if (connection) g_object_unref(connection);
        return;
    }
    if (!connection) {
        std::string message = "无法连接系统 D-Bus（需挂载 /run/dbus）: ";
        message += (error && error->message) ? error->message : "unknown error";
        logThrottled("ble-dbus", message, true);
        g_clear_error(&error);
        self->nextBusRetryMs = nowMs() + 3000;  // 容器未挂载总线时持续重试
        return;
    }

    self->conn = connection;
    self->propertiesSubId = g_dbus_connection_signal_subscribe(
        self->conn, nullptr, "org.freedesktop.DBus.Properties", "PropertiesChanged",
        nullptr, nullptr, G_DBUS_SIGNAL_FLAGS_NONE, &Impl::onSignal, self, nullptr);
    self->nameOwnerSubId = g_dbus_connection_signal_subscribe(
        self->conn, nullptr, "org.freedesktop.DBus", "NameOwnerChanged",
        "/org/freedesktop/DBus", nullptr, G_DBUS_SIGNAL_FLAGS_NONE,
        &Impl::onSignal, self, nullptr);
    self->nextAttemptMs = nowMs();  // 立即开始首次建链
    std::cout << "[BleSerialPort] [CONN] 系统 D-Bus 已连接" << std::endl;
}

void BleSerialPort::Impl::clearLinkState() {
    std::lock_guard<std::mutex> lock(frameMutex);
    pendingFrame.clear();
    currentChunks.clear();
    adapterPath.clear();
    devicePath.clear();
    servicePath.clear();
    rxPath.clear();
    txPath.clear();
    matchedName.clear();
    matchedAddress.clear();
    bluezMtu = 0;
}

void BleSerialPort::Impl::stopDiscovery() {
    if (discoveryStarted && !adapterPath.empty()) {
        callVoid(adapterPath, "org.bluez.Adapter1", "StopDiscovery");
        discoveryStarted = false;
    }
}

void BleSerialPort::Impl::onDisconnected(const std::string& reason) {
    if (state == State::Disconnected && !attemptActive) return;
    // 释放本会话的 notify/扫描，避免重连后反复堆积 BlueZ 会话
    if (state == State::Ready && !txPath.empty()) {
        callVoid(txPath, "org.bluez.GattCharacteristic1", "StopNotify");
    }
    stopDiscovery();
    connected = false;
    state = State::Disconnected;
    attemptActive = false;
    probeInFlight = false;
    clearLinkState();

    ++attempt;
    int64_t delay = std::min<int64_t>(
        static_cast<int64_t>(kReconnectBaseMs) << std::min(attempt - 1, 4), kReconnectMaxMs);
    nextAttemptMs = nowMs() + delay;
    std::cout << "[BleSerialPort] [CONN] " << reason << " -> retry #" << attempt
              << " in " << delay << "ms" << std::endl;
}

void BleSerialPort::Impl::failAttempt(const std::string& reason) {
    onDisconnected(reason);
}

void BleSerialPort::Impl::tick() {
    if (!conn) {
        // D-Bus 尚未就绪：由 tick 兜底重试，避免阻塞 GMainLoop
        logThrottled("ble-bus-wait", "[CONN] 等待系统 D-Bus 连接", true);
        if (!busRequestPending && nowMs() >= nextBusRetryMs) requestBus();
        return;
    }
    if (state == State::Ready) return;
    int64_t now = nowMs();

    if (attemptActive && now - attemptStartMs > kConnectTimeoutMs) {
        failAttempt("connect timeout");
        return;
    }
    if (!attemptActive) {
        if (now < nextAttemptMs) return;
        attemptActive = true;
        attemptStartMs = now;
        nextProbeMs = now;
        probeInFlight = false;
        std::cout << "[BleSerialPort] [CONN] connecting " << targetDesc()
                  << " (attempt " << (attempt + 1) << ")" << std::endl;
    }
    if (!probeInFlight && now >= nextProbeMs) {
        probe();
    }
}

void BleSerialPort::Impl::probe() {
    if (!conn || g_dbus_connection_is_closed(conn)) return;
    probeInFlight = true;
    g_dbus_connection_call(
        conn, "org.bluez", "/", "org.freedesktop.DBus.ObjectManager", "GetManagedObjects",
        nullptr, G_VARIANT_TYPE("(a{oa{sa{sv}}})"), G_DBUS_CALL_FLAGS_NONE, 5000, nullptr,
        &Impl::onGetManagedObjects, this);
}

void BleSerialPort::Impl::onGetManagedObjects(GObject* source, GAsyncResult* result, gpointer userData) {
    auto* self = static_cast<Impl*>(userData);
    GError* error = nullptr;
    GVariant* reply = g_dbus_connection_call_finish(G_DBUS_CONNECTION(source), result, &error);
    if (!self->running) {
        if (error) g_error_free(error);
        if (reply) g_variant_unref(reply);
        return;
    }
    self->probeInFlight = false;
    self->nextProbeMs = nowMs() + kProbeIntervalMs;
    if (error) {
        logThrottled("ble-probe", std::string("[CONN] GetManagedObjects failed: ") + error->message, true);
        g_error_free(error);
        return;
    }
    self->handleObjects(reply);
    g_variant_unref(reply);
}

void BleSerialPort::Impl::handleObjects(GVariant* reply) {
    if (state == State::Ready) return;
    const auto objects = parseManagedObjects(reply);

    std::vector<std::string> adapters;
    const BluezObject* device = nullptr;
    for (const auto& object : objects) {
        if (object.isAdapter) adapters.push_back(object.path);
        if (!deviceMatchesTarget(object, target, targetIsMac,
                                 options.auth_code, options.device_name)) {
            continue;
        }
        // 同名设备取信号更强的一个
        if (!device || object.rssi > device->rssi) device = &object;
    }

    if (!device) {
        if (adapters.empty()) {
            logThrottled("ble-adapter", "[CONN] 未发现 BLE 适配器（bluetoothd 是否运行？）", true);
            return;
        }
        adapterPath = adapters.front();
        if (!discoveryStarted) {
            discoveryStarted = true;
            callVoid(adapterPath, "org.bluez.Adapter1", "StartDiscovery");
            logThrottled("ble-scan", "[CONN] 启动扫描等待 " + targetDesc()
                         + "（NUS 服务 + 授权码匹配）");
        }
        return;
    }

    devicePath = device->path;
    matchedName = device->name.empty() ? device->alias : device->name;
    matchedAddress = device->address;
    for (const auto& adapter : adapters) {
        if (devicePath.rfind(adapter + "/", 0) == 0) {
            adapterPath = adapter;
            break;
        }
    }
    logThrottled("ble-target", "[CONN] 命中 " + matchedName + " [" + matchedAddress
                 + "] rssi=" + std::to_string(device->rssi));

    if (!device->connected) {
        int64_t now = nowMs();
        if (now - lastConnectCallMs > 2000) {
            lastConnectCallMs = now;
            callVoid(devicePath, "org.bluez.Device1", "Connect");
            logThrottled("ble-connect", "[CONN] 调用 Connect: " + devicePath);
        }
        return;
    }
    if (!device->servicesResolved) {
        logThrottled("ble-resolve", "[CONN] 等待 GATT 服务解析完成");
        return;
    }

    const BluezObject* serviceObject = nullptr;
    for (const auto& object : objects) {
        if (object.isGattService && uuidEquals(object.uuid, kNusServiceUuid) &&
            object.path.rfind(devicePath + "/", 0) == 0) {
            serviceObject = &object;
            break;
        }
    }
    if (!serviceObject) {
        logThrottled("ble-nus", "[CONN] 未找到 NUS 服务 (6E400001-...)，检查对端固件", true);
        return;
    }
    servicePath = serviceObject->path;

    rxPath.clear();
    txPath.clear();
    uint16_t mtu = 0;
    for (const auto& object : objects) {
        if (!object.isGattChar || object.service != servicePath) continue;
        if (uuidEquals(object.uuid, kNusRxUuid)) {
            rxPath = object.path;
            mtu = object.mtu;
        } else if (uuidEquals(object.uuid, kNusTxUuid)) {
            txPath = object.path;
        }
    }
    if (rxPath.empty() || txPath.empty()) {
        logThrottled("ble-nus-char", "[CONN] NUS RX/TX 特征缺失", true);
        rxPath.clear();
        txPath.clear();
        return;
    }
    markReady(mtu);
}

void BleSerialPort::Impl::markReady(uint16_t mtu) {
    bluezMtu = mtu;
    chunkSize = kDefaultChunkSize;
    if (options.mtu > 23) {
        size_t wanted = static_cast<size_t>(options.mtu - 3);
        // BlueZ 的 MTU 属性是可写入的最大长度；不足时退回 20 字节，避免写失败
        if (bluezMtu >= wanted) {
            chunkSize = std::min<size_t>(wanted, 512);
        } else {
            std::cout << "[BleSerialPort] BLE MTU=" << bluezMtu
                      << " 小于配置值 " << options.mtu << ", 按 20 字节分片" << std::endl;
        }
    }

    state = State::Ready;
    attemptActive = false;
    attempt = 0;
    connected = true;
    callVoid(txPath, "org.bluez.GattCharacteristic1", "StartNotify");
    // 连接并解析完服务后再停扫描，避免 BlueZ 提前移除尚未连接的临时设备对象
    stopDiscovery();
    std::cout << "[BleSerialPort] [CONN] NUS ready on " << matchedName
              << " [" << matchedAddress << "], bluezMtu=" << bluezMtu
              << ", chunk=" << chunkSize << std::endl;
}

void BleSerialPort::Impl::callVoid(const std::string& path, const char* interfaceName,
                                   const char* methodName) {
    if (!conn || g_dbus_connection_is_closed(conn) || path.empty()) return;
    g_dbus_connection_call(
        conn, "org.bluez", path.c_str(), interfaceName, methodName, nullptr,
        G_VARIANT_TYPE("()"), G_DBUS_CALL_FLAGS_NONE, 5000, nullptr,
        &Impl::onMethodDone, const_cast<char*>(methodName));
}

void BleSerialPort::Impl::onMethodDone(GObject* source, GAsyncResult* result, gpointer userData) {
    GError* error = nullptr;
    GVariant* reply = g_dbus_connection_call_finish(G_DBUS_CONNECTION(source), result, &error);
    const char* method = static_cast<const char*>(userData);
    if (error) {
        logThrottled("ble-method",
                     std::string("[CONN] ") + (method ? method : "method") + " failed: " + error->message,
                     true);
        g_error_free(error);
    } else if (reply) {
        g_variant_unref(reply);
    }
}

gboolean BleSerialPort::Impl::onTick(gpointer userData) {
    auto* self = static_cast<Impl*>(userData);
    if (!self->running) {
        // closePort() 的 quit 可能早于 g_main_loop_run()，这里兜底保证线程能退出
        if (self->loop) g_main_loop_quit(self->loop);
        return G_SOURCE_REMOVE;
    }
    self->tick();
    return G_SOURCE_CONTINUE;
}

gboolean BleSerialPort::Impl::onDrain(gpointer userData) {
    auto* self = static_cast<Impl*>(userData);
    if (!self->running) return G_SOURCE_REMOVE;
    self->drain();
    return G_SOURCE_CONTINUE;
}

void BleSerialPort::Impl::drain() {
    if (state != State::Ready || !conn || g_dbus_connection_is_closed(conn)) return;
    int64_t now = nowMs();
    if (now - lastWriteMs < options.write_interval_ms) return;

    std::vector<uint8_t> part;
    {
        std::lock_guard<std::mutex> lock(frameMutex);
        if (!currentChunks.empty()) {
            part = std::move(currentChunks.front());
            currentChunks.pop_front();
        } else if (!pendingFrame.empty()) {
            // 整帧保存、发送时才分片：同一帧的分片必须连续，不能被新帧插队
            const std::vector<uint8_t> frame = std::move(pendingFrame);
            pendingFrame.clear();
            for (size_t offset = 0; offset < frame.size(); offset += chunkSize) {
                size_t length = std::min(chunkSize, frame.size() - offset);
                currentChunks.emplace_back(frame.begin() + offset, frame.begin() + offset + length);
            }
            part = std::move(currentChunks.front());
            currentChunks.pop_front();
        }
    }
    if (part.empty()) return;

    callWrite(part);
    lastWriteMs = now;
    ++writeCount;
    txBytes += part.size();
    logThrottled("ble-tx", "[TX] n=" + std::to_string(writeCount) +
                              " len=" + std::to_string(part.size()) +
                              " total=" + std::to_string(txBytes) + "B" +
                              " dropped=" + std::to_string(dropCount.load()) +
                              " : " + preview(part));
}

void BleSerialPort::Impl::callWrite(const std::vector<uint8_t>& part) {
    // GBytes 持有数据副本，避免 GDBus 异步序列化时引用已释放的 vector
    GBytes* bytes = g_bytes_new(part.data(), part.size());
    GVariant* value = g_variant_new_from_bytes(G_VARIANT_TYPE("ay"), bytes, TRUE);
    g_bytes_unref(bytes);

    GVariantBuilder paramsBuilder;
    g_variant_builder_init(&paramsBuilder, G_VARIANT_TYPE("(aya{sv})"));
    g_variant_builder_add_value(&paramsBuilder, value);
    g_variant_builder_open(&paramsBuilder, G_VARIANT_TYPE("a{sv}"));
    // "command" = Write Without Response，对应 Android 端 WRITE_TYPE_NO_RESPONSE
    g_variant_builder_add(&paramsBuilder, "{sv}", "type", g_variant_new_string("command"));
    g_variant_builder_close(&paramsBuilder);
    GVariant* params = g_variant_builder_end(&paramsBuilder);

    // callback == nullptr -> D-Bus NO_REPLY_EXPECTED，完全 fire-and-forget
    g_dbus_connection_call(
        conn, "org.bluez", rxPath.c_str(), "org.bluez.GattCharacteristic1", "WriteValue",
        params, nullptr, G_DBUS_CALL_FLAGS_NONE, -1, nullptr, nullptr, nullptr);
}

void BleSerialPort::Impl::onSignal(GDBusConnection*, const gchar*, const gchar* objectPath,
                                   const gchar*, const gchar* signalName, GVariant* parameters,
                                   gpointer userData) {
    auto* self = static_cast<Impl*>(userData);
    if (!self->running) return;

    if (g_strcmp0(signalName, "PropertiesChanged") == 0) {
        const gchar* changedInterface = nullptr;
        GVariant* changed = nullptr;
        GVariant* invalidated = nullptr;
        g_variant_get(parameters, "(&s@a{sv}@as)", &changedInterface, &changed, &invalidated);

        if (g_strcmp0(changedInterface, "org.bluez.GattCharacteristic1") == 0 &&
            !self->txPath.empty() && g_strcmp0(objectPath, self->txPath.c_str()) == 0) {
            GVariant* value = g_variant_lookup_value(changed, "Value", G_VARIANT_TYPE("ay"));
            if (value) {
                gsize length = 0;
                const uint8_t* data = static_cast<const uint8_t*>(
                    g_variant_get_fixed_array(value, &length, 1));
                if (data && length > 0) {
                    std::vector<uint8_t> copy(data, data + length);
                    ++self->rxCount;
                    self->rxBytes += length;
                    logThrottled("ble-rx", "[RX] n=" + std::to_string(self->rxCount) +
                                              " len=" + std::to_string(length) +
                                              " total=" + std::to_string(self->rxBytes) + "B : " +
                                              preview(copy));
                    std::function<void(const std::vector<uint8_t>&)> callback;
                    {
                        std::lock_guard<std::mutex> lock(self->frameMutex);
                        callback = self->receiveCallback;
                    }
                    if (callback) callback(copy);
                }
                g_variant_unref(value);
            }
        }

        if (g_strcmp0(changedInterface, "org.bluez.Device1") == 0 &&
            !self->devicePath.empty() && g_strcmp0(objectPath, self->devicePath.c_str()) == 0) {
            gboolean connected = TRUE;
            if (g_variant_lookup(changed, "Connected", "b", &connected) && !connected) {
                self->onDisconnected("device disconnected");
            }
        }
        g_variant_unref(changed);
        g_variant_unref(invalidated);
    } else if (g_strcmp0(signalName, "NameOwnerChanged") == 0) {
        const gchar* name = nullptr;
        const gchar* oldOwner = nullptr;
        const gchar* newOwner = nullptr;
        g_variant_get(parameters, "(&s&s&s)", &name, &oldOwner, &newOwner);
        if (g_strcmp0(name, "org.bluez") == 0 && (!newOwner || !*newOwner)) {
            self->onDisconnected("bluetoothd stopped");
        }
    }
}

#endif // HAVE_GLIB

BleSerialPort::BleSerialPort(Options options) : impl_(new Impl) {
    impl_->options = std::move(options);
    impl_->options.write_interval_ms = std::max(1, impl_->options.write_interval_ms);
    impl_->options.auth_code = trim(impl_->options.auth_code);
    impl_->options.device_name = trim(impl_->options.device_name);
    impl_->target = trim(impl_->options.target);
    impl_->targetIsMac = isMacTarget(impl_->target);
    if (impl_->targetIsMac) {
        impl_->target = normalizeMac(impl_->target, nullptr);
    }
}

BleSerialPort::~BleSerialPort() {
    closePort();
}

bool BleSerialPort::openPort() {
    if (!isValidTarget(impl_->target)) {
        std::cerr << "[BleSerialPort] 无效的 BLE 目标: '" << impl_->target
                  << "'（可写 MAC、设备名，或留空自动发现）" << std::endl;
        return false;
    }
#ifndef HAVE_GLIB
    std::cerr << "[BleSerialPort] 编译未启用 GLib/GDBus，无法使用 BLE 串口；"
                 "请安装 libglib2.0-dev 后重新构建" << std::endl;
    return false;
#else
    if (impl_->running.exchange(true)) return true;
    // 在启动线程前创建，closePort() 可以安全地 quit（指针不再被并发改写）
    impl_->context = g_main_context_new();
    impl_->loop = g_main_loop_new(impl_->context, FALSE);
    impl_->worker = std::thread(&Impl::workerMain, impl_.get());
    std::cout << "[BleSerialPort] BLE NUS 客户端启动: " << impl_->targetDesc()
              << " (后台建链，断线自动重连)" << std::endl;
    return true;
#endif
}

bool BleSerialPort::writeData(const uint8_t* data, size_t length) {
    if (!data || length == 0) return false;
    std::lock_guard<std::mutex> lock(impl_->frameMutex);
    if (!impl_->running || !impl_->connected) return false;
    // latest-wins：通道是状态量，新帧覆盖未发出的旧帧
    if (!impl_->pendingFrame.empty()) impl_->dropCount.fetch_add(1);
    impl_->pendingFrame.assign(data, data + length);
    return true;
}

void BleSerialPort::closePort() {
    if (!impl_->running.exchange(false)) return;
#ifdef HAVE_GLIB
    if (impl_->loop) g_main_loop_quit(impl_->loop);
#endif
    if (impl_->worker.joinable()) impl_->worker.join();
    {
        std::lock_guard<std::mutex> lock(impl_->frameMutex);
        impl_->pendingFrame.clear();
        impl_->currentChunks.clear();
    }
    impl_->connected = false;
#ifdef HAVE_GLIB
    if (impl_->loop) {
        g_main_loop_unref(impl_->loop);
        impl_->loop = nullptr;
    }
    if (impl_->context) {
        g_main_context_unref(impl_->context);
        impl_->context = nullptr;
    }
#endif
}

bool BleSerialPort::isConnected() const {
    return impl_->running && impl_->connected;
}

void BleSerialPort::setReceiveCallback(std::function<void(const std::vector<uint8_t>&)> callback) {
    std::lock_guard<std::mutex> lock(impl_->frameMutex);
    impl_->receiveCallback = std::move(callback);
}
