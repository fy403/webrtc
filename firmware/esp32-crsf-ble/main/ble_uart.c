#include "ble_uart.h"

#include <string.h>

#include "esp_log.h"
#include "esp_nimble_hci.h"
#include "pwm_out.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/stream_buffer.h"
#include "host/ble_att.h"
#include "host/ble_hs.h"
#include "host/ble_uuid.h"
#include "host/util/util.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"

static const char *TAG = "ble_uart";

/*
 * NUS UUID（逆序 / 小端写法，BLE_UUID128_INIT 要求逆序传入）
 * 6E400001-B5A3-F393-E0A9-E50E24DCCA9E  服务
 * 6E400002-B5A3-F393-E0A9-E50E24DCCA9E  RX（手机 -> ESP32）
 * 6E400003-B5A3-F393-E0A9-E50E24DCCA9E  TX（ESP32 -> 手机，notify）
 */
#define NUS_UUID128_TAIL 0x9e, 0xca, 0xdc, 0x24, 0x0e, 0xe5, 0xa9, 0xe0, 0x93, 0xf3, 0xa3, 0xb5

static const ble_uuid128_t s_nus_svc_uuid =
    BLE_UUID128_INIT(NUS_UUID128_TAIL, 0x01, 0x00, 0x40, 0x6e);
static const ble_uuid128_t s_nus_rx_uuid =
    BLE_UUID128_INIT(NUS_UUID128_TAIL, 0x02, 0x00, 0x40, 0x6e);
static const ble_uuid128_t s_nus_tx_uuid =
    BLE_UUID128_INIT(NUS_UUID128_TAIL, 0x03, 0x00, 0x40, 0x6e);

/* NimBLE 存储初始化（由 nimble 组件提供） */
extern void ble_store_config_init(void);

static StreamBufferHandle_t s_rx_stream = NULL;
static uint16_t s_conn_handle = 0xffff; /* BLE_HS_CONN_HANDLE_NONE */
static uint16_t s_tx_val_handle = 0;
static bool s_notify_enabled = false;
static uint16_t s_mtu = 23;
static uint8_t s_own_addr_type = 0;
static uint32_t s_rx_dropped = 0;

static void start_advertise(void);
static int ble_uart_gap_event(struct ble_gap_event *event, void *arg);

static int nus_chr_access(uint16_t conn_handle, uint16_t attr_handle,
                          struct ble_gatt_access_ctxt *ctxt, void *arg)
{
    static uint32_t s_access_cnt = 0;
    s_access_cnt++;
    if (s_access_cnt <= 3 || (s_access_cnt % 20) == 0) {
        ESP_LOGI(TAG, "access op=%d attr=%u cnt=%u", (int)ctxt->op, attr_handle, (unsigned)s_access_cnt);
    }
    switch (ctxt->op) {
    case BLE_GATT_ACCESS_OP_WRITE_CHR: {
        uint8_t tmp[512];
        uint16_t len = 0;
        int rc = ble_hs_mbuf_to_flat(ctxt->om, tmp, sizeof(tmp), &len);
        if (rc != 0) {
            return BLE_ATT_ERR_UNLIKELY;
        }
        if (len == 0) {
            return 0;
        }
        if (s_rx_stream != NULL) {
            size_t sent = xStreamBufferSend(s_rx_stream, tmp, len, 0);
            if (sent < len) {
                s_rx_dropped += (uint32_t)(len - sent);
            }
        }
        return 0;
    }
    default:
        return 0;
    }
}

static const struct ble_gatt_svc_def s_gatt_svcs[] = {
    {
        /*** NUS 串口服务 */
        .type = BLE_GATT_SVC_TYPE_PRIMARY,
        .uuid = &s_nus_svc_uuid.u,
        .characteristics = (struct ble_gatt_chr_def[]) {
            {
                /* RX：手机写入 CRSF 字节流 */
                .uuid = &s_nus_rx_uuid.u,
                .access_cb = nus_chr_access,
                .flags = BLE_GATT_CHR_F_WRITE | BLE_GATT_CHR_F_WRITE_NO_RSP,
            },
            {
                /* TX：ESP32 notify 状态文本 */
                .uuid = &s_nus_tx_uuid.u,
                .access_cb = nus_chr_access,
                .val_handle = &s_tx_val_handle,
                .flags = BLE_GATT_CHR_F_NOTIFY,
            },
            {
                0, /* 该服务特征结束 */
            }
        },
    },
    {
        0, /* 服务表结束 */
    },
};

static void gatt_svr_register_cb(struct ble_gatt_register_ctxt *ctxt, void *arg)
{
    char buf[BLE_UUID_STR_LEN];

    switch (ctxt->op) {
    case BLE_GATT_REGISTER_OP_SVC:
        ESP_LOGD(TAG, "registered service %s handle=%d",
                 ble_uuid_to_str(ctxt->svc.svc_def->uuid, buf), ctxt->svc.handle);
        break;
    case BLE_GATT_REGISTER_OP_CHR:
        ESP_LOGD(TAG, "registered chr %s def_handle=%d val_handle=%d",
                 ble_uuid_to_str(ctxt->chr.chr_def->uuid, buf),
                 ctxt->chr.def_handle, ctxt->chr.val_handle);
        break;
    default:
        break;
    }
}

static void start_advertise(void)
{
    struct ble_gap_adv_params adv_params;
    struct ble_hs_adv_fields fields;
    const char *name;
    int rc;

    memset(&fields, 0, sizeof(fields));
    fields.flags = BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP;
    fields.uuids128 = (ble_uuid128_t[]) { s_nus_svc_uuid };
    fields.num_uuids128 = 1;
    fields.uuids128_is_complete = 1;

    rc = ble_gap_adv_set_fields(&fields);
    if (rc != 0) {
        ESP_LOGE(TAG, "adv set fields failed: %d", rc);
        return;
    }

    /* 设备名放扫描响应里，避免广播包超过 31 字节 */
    name = ble_svc_gap_device_name();
    if (name != NULL) {
        struct ble_hs_adv_fields rsp;
        memset(&rsp, 0, sizeof(rsp));
        rsp.name = (uint8_t *)name;
        rsp.name_len = (uint8_t)strlen(name);
        rsp.name_is_complete = 1;
        rc = ble_gap_adv_rsp_set_fields(&rsp);
        if (rc != 0) {
            ESP_LOGW(TAG, "adv rsp set fields failed: %d", rc);
        }
    }

    memset(&adv_params, 0, sizeof(adv_params));
    adv_params.conn_mode = BLE_GAP_CONN_MODE_UND;
    adv_params.disc_mode = BLE_GAP_DISC_MODE_GEN;
    /* 单位 0.625ms */
    uint32_t itvl = (uint32_t)CONFIG_XRTC_BLE_ADV_INTERVAL_MS * 1000 / 625;
    if (itvl == 0) {
        itvl = 1;
    }
    adv_params.itvl_min = (uint16_t)itvl;
    adv_params.itvl_max = (uint16_t)itvl;

    ESP_LOGI(TAG, "advertising as \"%s\" (%ums)", CONFIG_XRTC_BLE_DEVICE_NAME,
             (unsigned)CONFIG_XRTC_BLE_ADV_INTERVAL_MS);
    rc = ble_gap_adv_start(s_own_addr_type, NULL, BLE_HS_FOREVER, &adv_params,
                           ble_uart_gap_event, NULL);
    if (rc != 0) {
        ESP_LOGE(TAG, "adv start failed: %d", rc);
    }
}

static int ble_uart_gap_event(struct ble_gap_event *event, void *arg)
{
    switch (event->type) {
    case BLE_GAP_EVENT_CONNECT:
        if (event->connect.status == 0) {
            s_conn_handle = event->connect.conn_handle;
            ESP_LOGI(TAG, "connected, handle=%d", s_conn_handle);
        } else {
            ESP_LOGW(TAG, "connect failed, status=%d, restart advertising",
                     event->connect.status);
            start_advertise();
        }
        return 0;

    case BLE_GAP_EVENT_DISCONNECT:
        ESP_LOGI(TAG, "disconnected, reason=%d", event->disconnect.reason);
        s_conn_handle = 0xffff;
        s_notify_enabled = false;
        /* 断连立即进失败保护：不等 1s 帧超时，且清掉残留 RX 字节，
           避免残留帧继续喂看门狗、把最后一帧的打杆值一直输出出去 */
        if (s_rx_stream != NULL) {
            xStreamBufferReset(s_rx_stream);
        }
        pwm_out_failsafe("ble disconnect");
        start_advertise();
        return 0;

    case BLE_GAP_EVENT_SUBSCRIBE:
        s_notify_enabled = event->subscribe.cur_notify;
        ESP_LOGI(TAG, "subscribe: notify=%d indicate=%d",
                 event->subscribe.cur_notify, event->subscribe.cur_indicate);
        return 0;

    case BLE_GAP_EVENT_MTU:
        s_mtu = event->mtu.value;
        ESP_LOGI(TAG, "mtu=%d", s_mtu);
        return 0;

    case BLE_GAP_EVENT_CONN_UPDATE:
        ESP_LOGI(TAG, "conn update, status=%d", event->conn_update.status);
        return 0;

    case BLE_GAP_EVENT_ADV_COMPLETE:
        start_advertise();
        return 0;

    default:
        return 0;
    }
}

static void ble_uart_on_reset(int reason)
{
    ESP_LOGW(TAG, "BLE reset, reason=%d", reason);
}

static void ble_uart_on_sync(void)
{
    int rc = ble_hs_util_ensure_addr(0);
    if (rc != 0) {
        ESP_LOGE(TAG, "ensure addr failed: %d", rc);
        return;
    }

    rc = ble_hs_id_infer_auto(0, &s_own_addr_type);
    if (rc != 0) {
        ESP_LOGE(TAG, "infer addr type failed: %d", rc);
        return;
    }

    ble_att_set_preferred_mtu((uint16_t)CONFIG_XRTC_BLE_PREFERRED_MTU);

    uint8_t addr_val[6] = {0};
    ble_hs_id_copy_addr(s_own_addr_type, addr_val, NULL);
    ESP_LOGI(TAG, "device addr: %02X:%02X:%02X:%02X:%02X:%02X",
             addr_val[5], addr_val[4], addr_val[3], addr_val[2], addr_val[1], addr_val[0]);

    start_advertise();
}

static void ble_uart_host_task(void *param)
{
    ESP_LOGI(TAG, "NimBLE host task started");
    nimble_port_run();           /* 阻塞，直到 nimble_port_stop() */
    nimble_port_freertos_deinit();
}

/*
 * 广播看门狗：断开后 NimBLE 偶发不会真正恢复广播（曾出现断开后 12 分钟才重新广播，
 * 期间手机完全扫不到设备）。这里每 2 秒检查一次：无连接且广播未激活就重新开启广播。
 */
static void ble_adv_watchdog_task(void *param)
{
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(2000));
        if (s_conn_handle == 0xffff && !ble_gap_adv_active()) {
            ESP_LOGW(TAG, "advertising inactive without connection, restart advertising");
            start_advertise();
        }
    }
}

esp_err_t ble_uart_init(void)
{
    s_rx_stream = xStreamBufferCreate((size_t)CONFIG_XRTC_BLE_RX_BUFFER_SIZE, 1);
    if (s_rx_stream == NULL) {
        return ESP_ERR_NO_MEM;
    }

    /* ESP-IDF v5：controller/HCI 初始化由 nimble_port_init() 内部完成，
       v4 的 esp_nimble_hci_and_controller_init() 已移除。 */
    nimble_port_init();

    ble_hs_cfg.reset_cb = ble_uart_on_reset;
    ble_hs_cfg.sync_cb = ble_uart_on_sync;
    ble_hs_cfg.gatts_register_cb = gatt_svr_register_cb;
    ble_hs_cfg.store_status_cb = ble_store_util_status_rr;

    /* GAP / GATT 基础服务（设备名等） */
    ble_svc_gap_init();
    ble_svc_gatt_init();

    int rc = ble_gatts_count_cfg(s_gatt_svcs);
    if (rc != 0) {
        ESP_LOGE(TAG, "gatts_count_cfg failed: %d", rc);
        return ESP_FAIL;
    }
    rc = ble_gatts_add_svcs(s_gatt_svcs);
    if (rc != 0) {
        ESP_LOGE(TAG, "gatts_add_svcs failed: %d", rc);
        return ESP_FAIL;
    }

    rc = ble_svc_gap_device_name_set(CONFIG_XRTC_BLE_DEVICE_NAME);
    if (rc != 0) {
        ESP_LOGW(TAG, "device name set failed: %d", rc);
    }

    ble_store_config_init();
    nimble_port_freertos_init(ble_uart_host_task);

    if (xTaskCreate(ble_adv_watchdog_task, "ble_adv_wd", 2048, NULL, 4, NULL) != pdPASS) {
        ESP_LOGW(TAG, "failed to create adv watchdog task");
    }

    return ESP_OK;
}

size_t ble_uart_read(uint8_t *buf, size_t len, TickType_t wait_ticks)
{
    if (s_rx_stream == NULL || buf == NULL || len == 0) {
        return 0;
    }
    return xStreamBufferReceive(s_rx_stream, buf, len, wait_ticks);
}

esp_err_t ble_uart_notify(const uint8_t *data, size_t len)
{
    if (data == NULL || len == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    if (s_conn_handle == 0xffff || s_tx_val_handle == 0) {
        return ESP_ERR_INVALID_STATE;
    }

    struct os_mbuf *om = ble_hs_mbuf_from_flat(data, (uint16_t)len);
    if (om == NULL) {
        return ESP_ERR_NO_MEM;
    }

    int rc = ble_gattc_notify_custom(s_conn_handle, s_tx_val_handle, om);
    if (rc != 0) {
        return ESP_FAIL;
    }
    return ESP_OK;
}

bool ble_uart_is_connected(void)
{
    return s_conn_handle != 0xffff;
}

bool ble_uart_notify_enabled(void)
{
    return s_notify_enabled;
}

uint16_t ble_uart_mtu(void)
{
    return s_mtu;
}

const char *ble_uart_device_name(void)
{
    return CONFIG_XRTC_BLE_DEVICE_NAME;
}
