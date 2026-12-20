#include "matos_mic_ptt.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "cJSON.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_rom_crc.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "lwip/sockets.h"
#include "lwip/inet.h"

#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "host/ble_hs.h"
#include "host/util/util.h"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"

#include "bsp_m5sticks3.h"
#include "matos_config.h"
#include "matos_task.h"
#include "matos_walkie.h"
#include "matos_wifi_ota.h"

static const char *TAG = "matos_mic";

// UUIDs matching server/audio_bridge.py (NimBLE stores 128-bit UUIDs little-endian)
// Service: 4d61744f-5300-4d69-6300-000000000001
static const ble_uuid128_t GATT_SVC_MIC_UUID = BLE_UUID128_INIT(
    0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x63,
    0x69, 0x4d, 0x00, 0x53, 0x4f, 0x74, 0x61, 0x4d
);
// Audio TX Char (Notify): 4d61744f-5300-4d69-6300-000000000002
static const ble_uuid128_t GATT_CHR_AUDIO_UUID = BLE_UUID128_INIT(
    0x02, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x63,
    0x69, 0x4d, 0x00, 0x53, 0x4f, 0x74, 0x61, 0x4d
);
// Control/Wi-Fi Provisioning Char (Read/Write + Notify for get_config replies): 4d61744f-5300-4d69-6300-000000000003
static const ble_uuid128_t GATT_CHR_CTRL_UUID = BLE_UUID128_INIT(
    0x03, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x63,
    0x69, 0x4d, 0x00, 0x53, 0x4f, 0x74, 0x61, 0x4d
);
// Companion HTTP Proxy Char (Notify TX req / Write RX res): 4d61744f-5300-4d69-6300-000000000004
static const ble_uuid128_t GATT_CHR_PROXY_UUID = BLE_UUID128_INIT(
    0x04, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x63,
    0x69, 0x4d, 0x00, 0x53, 0x4f, 0x74, 0x61, 0x4d
);
// Direct BLE OTA Char (Write/WriteNoRsp chunks + Notify/Read status): 4d61744f-5300-4d69-6300-000000000005
static const ble_uuid128_t GATT_CHR_OTA_UUID = BLE_UUID128_INIT(
    0x05, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x63,
    0x69, 0x4d, 0x00, 0x53, 0x4f, 0x74, 0x61, 0x4d
);
// Walkie-Talkie Relay Char (Write/WriteNoRsp + Notify): 4d61744f-5300-4d69-6300-000000000006
static const ble_uuid128_t GATT_CHR_WALKIE_UUID = BLE_UUID128_INIT(
    0x06, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x63,
    0x69, 0x4d, 0x00, 0x53, 0x4f, 0x74, 0x61, 0x4d
);

static uint16_t s_walkie_val_handle = 0;
static volatile bool s_walkie_subscribed = false;

static int gatt_walkie_access_cb(uint16_t conn_handle, uint16_t attr_handle,
                                 struct ble_gatt_access_ctxt *ctxt, void *arg) {
    (void)conn_handle; (void)attr_handle; (void)arg;
    if (ctxt->op == BLE_GATT_ACCESS_OP_WRITE_CHR) {
        uint8_t buf[220];
        uint16_t len = 0;
        if (ble_hs_mbuf_to_flat(ctxt->om, buf, sizeof(buf), &len) == 0 && len > 0) {
            matos_walkie_on_ble_rx(buf, len);
        }
    }
    return 0;
}

static matos_mic_state_t s_state = {0};
static uint16_t s_conn_handle = BLE_HS_CONN_HANDLE_NONE;
static uint16_t s_audio_val_handle = 0;
static uint16_t s_proxy_val_handle = 0;
static uint16_t s_ota_val_handle = 0;
static uint16_t s_ctrl_val_handle = 0;
static bool s_ota_subscribed = false;
static uint8_t s_own_addr_type = 0;
static bool s_mic_enabled = false;
static bool s_ble_wanted = false;
static bool s_ble_standby = false;
static volatile bool s_ble_yield = false; // Wi-Fi update running: keep the link on its slow timing
static bool s_ble_fast_active = true;
static bool s_ble_sim_blocked = false;
static bool s_ble_inited = false;
static bool s_task_started = false;
static SemaphoreHandle_t s_ptt_sem = NULL;

// BLE HTTP Proxy RPC state (protected by s_proxy_mu)
static SemaphoreHandle_t s_proxy_mu = NULL;
static SemaphoreHandle_t s_proxy_done_sem = NULL;
static char *s_proxy_rx_buf = NULL;
static int s_proxy_rx_cap = 0;
static int s_proxy_rx_len = 0;
static volatile bool s_proxy_in_flight = false;
static uint32_t s_proxy_next_id = 1;

// --- Direct BLE OTA Receiver (8 KB RAM staging window -> esp_ota_write on ota_task) ---
#define BLE_OTA_STAGE_CAP 8192
#define BLE_OTA_OP_NONE   0
#define BLE_OTA_OP_START  1
#define BLE_OTA_OP_SYNC   2
#define BLE_OTA_OP_END    3
#define BLE_OTA_OP_ABORT  4

static SemaphoreHandle_t s_ble_ota_mu = NULL;
static SemaphoreHandle_t s_ble_ota_evt = NULL;
static char s_ble_ota_last_msg[40] = "IDLE";
static struct {
    bool active;
    bool started;
    bool flushing;
    bool window_corrupt;
    uint8_t pending_op;
    uint32_t total_size;
    uint32_t expected_crc;
    uint32_t running_crc;
    uint32_t flashed_offset;
    uint32_t stage_len;
    uint8_t *stage;
    char start_token[48];
} s_ble_ota = {0};

static inline uint32_t read_u32_le(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

void matos_ble_ota_notify(const char *msg) {
    if (!msg) return;
    snprintf(s_ble_ota_last_msg, sizeof(s_ble_ota_last_msg), "%s", msg);
    if (!s_state.ble_connected || s_conn_handle == BLE_HS_CONN_HANDLE_NONE || s_ota_val_handle == 0) {
        return;
    }
    struct os_mbuf *om = ble_hs_mbuf_from_flat(msg, strlen(msg));
    if (om) {
        ble_gatts_notify_custom(s_conn_handle, s_ota_val_handle, om);
    }
}

bool matos_ble_is_connected(void) {
    return s_state.ble_connected && s_conn_handle != BLE_HS_CONN_HANDLE_NONE;
}

bool matos_ble_walkie_send(const uint8_t *data, uint16_t len) {
    if (!data || len == 0 || !s_state.ble_connected || s_conn_handle == BLE_HS_CONN_HANDLE_NONE || s_walkie_val_handle == 0) {
        return false;
    }
    struct os_mbuf *om = ble_hs_mbuf_from_flat(data, len);
    if (!om) return false;
    return ble_gatts_notify_custom(s_conn_handle, s_walkie_val_handle, om) == 0;
}

static int gatt_ota_access_cb(uint16_t conn_handle, uint16_t attr_handle,
                              struct ble_gatt_access_ctxt *ctxt, void *arg) {
    if (ctxt->op == BLE_GATT_ACCESS_OP_READ_CHR) {
        os_mbuf_append(ctxt->om, s_ble_ota_last_msg, strlen(s_ble_ota_last_msg));
        return 0;
    }
    if (ctxt->op == BLE_GATT_ACCESS_OP_WRITE_CHR && ctxt->om) {
        uint8_t pkt[520];
        uint16_t len = 0;
        if (ble_hs_mbuf_to_flat(ctxt->om, pkt, sizeof(pkt), &len) != 0 || len == 0) {
            return 0;
        }
        if (!s_ble_ota_mu || !s_ble_ota_evt) return 0;
        xSemaphoreTake(s_ble_ota_mu, portMAX_DELAY);
        uint8_t op = pkt[0];
        if (!s_ble_ota.active) {
            xSemaphoreGive(s_ble_ota_mu);
            return 0;
        }
        if (op == 0x01 && len >= 9) {
            // START: [0x01][total_size: u32 LE][crc32: u32 LE][optional pair_token UTF-8]
            s_ble_ota.total_size = read_u32_le(pkt + 1);
            s_ble_ota.expected_crc = read_u32_le(pkt + 5);
            size_t tlen = len - 9;
            if (tlen >= sizeof(s_ble_ota.start_token)) tlen = sizeof(s_ble_ota.start_token) - 1;
            memcpy(s_ble_ota.start_token, pkt + 9, tlen);
            s_ble_ota.start_token[tlen] = '\0';
            s_ble_ota.pending_op = BLE_OTA_OP_START;
            xSemaphoreGive(s_ble_ota_evt);
        } else if (op == 0x02 && len > 5) {
            // DATA: [0x02][offset: u32 LE][payload...]
            if (s_ble_ota.started && !s_ble_ota.flushing && !s_ble_ota.window_corrupt && s_ble_ota.stage) {
                uint32_t off = read_u32_le(pkt + 1);
                uint32_t dlen = (uint32_t)(len - 5);
                uint32_t expected = s_ble_ota.flashed_offset + s_ble_ota.stage_len;
                if (off == expected && (s_ble_ota.stage_len + dlen) <= BLE_OTA_STAGE_CAP) {
                    memcpy(s_ble_ota.stage + s_ble_ota.stage_len, pkt + 5, dlen);
                    s_ble_ota.stage_len += dlen;
                } else if (off < expected) {
                    // Duplicate packet already received — safely ignore
                } else {
                    s_ble_ota.window_corrupt = true;
                }
            }
        } else if (op == 0x03) {
            // SYNC: flush staged window to SPI flash and reply ACK:<offset> or NACK:<offset>
            s_ble_ota.pending_op = BLE_OTA_OP_SYNC;
            xSemaphoreGive(s_ble_ota_evt);
        } else if (op == 0x04) {
            // END: flush remainder, verify size + CRC32, finalize OTA & reboot
            s_ble_ota.pending_op = BLE_OTA_OP_END;
            xSemaphoreGive(s_ble_ota_evt);
        } else if (op == 0x05) {
            // ABORT
            s_ble_ota.pending_op = BLE_OTA_OP_ABORT;
            xSemaphoreGive(s_ble_ota_evt);
        }
        xSemaphoreGive(s_ble_ota_mu);
    }
    return 0;
}

static void apply_ble_conn_params(bool fast) {
    if (!s_state.ble_connected || s_conn_handle == BLE_HS_CONN_HANDLE_NONE) return;
    if (fast == s_ble_fast_active) return;
    s_ble_fast_active = fast;
    struct ble_gap_upd_params upd = {0};
    if (fast) {
        // Active / PTT / Proxy: 15-20 ms zero-lag
        upd.itvl_min = 12;
        upd.itvl_max = 16;
        upd.latency = 0;
        upd.supervision_timeout = 400; // 4.0 s
    } else {
        // Low-power standby: 200-250 ms * (latency 3 + 1) = ~1 s effective. Apple needs timeout > 3x that; 6 s also
        // rides out ~5 missed events while Wi-Fi shares the radio (2 s effective dropped the link after 2 misses).
        upd.itvl_min = 160;
        upd.itvl_max = 200;
        upd.latency = 3;
        upd.supervision_timeout = 600; // 6.0 s
    }
    int rc = ble_gap_update_params(s_conn_handle, &upd);
    ESP_LOGI(TAG, "BLE conn interval -> %s (rc=%d)", fast ? "FAST 15ms" : "STANDBY 200-250ms/lat3", rc);
}

static int gatt_proxy_access_cb(uint16_t conn_handle, uint16_t attr_handle,
                                struct ble_gatt_access_ctxt *ctxt, void *arg) {
    if (ctxt->op == BLE_GATT_ACCESS_OP_WRITE_CHR && ctxt->om && s_proxy_in_flight && s_proxy_rx_buf) {
        char chunk[256];
        uint16_t len = 0;
        if (ble_hs_mbuf_to_flat(ctxt->om, chunk, sizeof(chunk) - 1, &len) == 0 && len > 0) {
            for (uint16_t i = 0; i < len; i++) {
                char c = chunk[i];
                if (c == '\r') continue;
                if (c == '\n') {
                    s_proxy_rx_buf[s_proxy_rx_len] = '\0';
                    s_proxy_in_flight = false;
                    if (s_proxy_done_sem) xSemaphoreGive(s_proxy_done_sem);
                    break;
                }
                if (s_proxy_rx_len < s_proxy_rx_cap - 1) {
                    s_proxy_rx_buf[s_proxy_rx_len++] = c;
                }
            }
        }
    }
    return 0;
}

static int gatt_audio_access_cb(uint16_t conn_handle, uint16_t attr_handle,
                                struct ble_gatt_access_ctxt *ctxt, void *arg) {
    return 0;
}

static char s_ble_rx_buf[3072];
static int s_ble_rx_len = 0;
static char s_ble_ctrl_reply[40] = "READY";

// --- BLE config read for the web Companion: {"cmd":"get_config","pair_token":"..."} on CTRL ---
// Reply as CTRL notifications: the full config JSON (same as USB @MATOS_CFG_DATA / HTTP GET /api/config) in chunks of
// <= 180 bytes, the last one ending in '\n'; or "DENIED\n" when the stick is not paired or the token is wrong.
#define CFG_TX_CHUNK 180
#define CFG_TX_STACK_BYTES 4096
static StaticTask_t s_cfg_tx_tcb;
static TaskHandle_t s_cfg_tx_task = NULL;
static volatile bool s_cfg_tx_denied = false;

static bool ctrl_notify(const char *data, size_t len) {
    // NimBLE's mbuf pool runs dry while earlier chunks are still queued: wait and retry
    for (int tries = 0; tries < 25; tries++) {
        if (!matos_ble_is_connected() || s_ctrl_val_handle == 0) return false;
        struct os_mbuf *om = ble_hs_mbuf_from_flat(data, len);
        if (om && ble_gatts_notify_custom(s_conn_handle, s_ctrl_val_handle, om) == 0) return true;
        vTaskDelay(pdMS_TO_TICKS(20));
    }
    return false;
}

// PSRAM-stack worker (never writes flash): builds the JSON and streams it off the NimBLE host task
static void cfg_tx_worker(void *arg) {
    (void)arg;
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        if (s_cfg_tx_denied) {
            ctrl_notify("DENIED\n", 7);
            continue;
        }
        char *json = matos_config_build_json(true);
        size_t len = json ? strlen(json) : 0;
        char *tx = heap_caps_malloc(len + 4, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (tx) {
            len = (size_t)snprintf(tx, len + 4, "%s\n", json ? json : "{}");
            apply_ble_conn_params(true);
            // NimBLE silently truncates notifications to the ATT MTU: never send more than MTU - 3
            uint16_t mtu = ble_att_mtu(s_conn_handle);
            size_t chunk = (mtu < 23) ? 20 : (size_t)(mtu - 3);
            if (chunk > CFG_TX_CHUNK) chunk = CFG_TX_CHUNK;
            for (size_t off = 0; off < len; off += chunk) {
                size_t n = (len - off > chunk) ? chunk : (len - off);
                if (!ctrl_notify(tx + off, n)) {
                    ESP_LOGW(TAG, "BLE get_config: notify failed at %u/%u B", (unsigned)off, (unsigned)len);
                    break;
                }
                if (off + n < len) vTaskDelay(pdMS_TO_TICKS(10));
            }
            ESP_LOGI(TAG, "BLE get_config: sent %u B", (unsigned)len);
            if ((s_ble_standby || s_ble_yield) && !s_state.ptt_active && !s_proxy_in_flight && !s_ble_ota.active) {
                apply_ble_conn_params(false);
            }
            heap_caps_free(tx);
        }
        free(json);
    }
}

// Returns true if msg is a get_config request (and handles it); config writes never get here.
static bool ctrl_handle_get_config(const char *msg) {
    if (!strstr(msg, "\"get_config\"")) return false;
    cJSON *root = cJSON_Parse(msg);
    if (!root) return false;
    const cJSON *j_cmd = cJSON_GetObjectItem(root, "cmd");
    if (!j_cmd || !cJSON_IsString(j_cmd) || strcmp(j_cmd->valuestring, "get_config") != 0) {
        cJSON_Delete(root);
        return false;
    }
    const cJSON *j_tok = cJSON_GetObjectItem(root, "pair_token");
    bool ok = j_tok && cJSON_IsString(j_tok) && matos_config_pair_token_ok(j_tok->valuestring);
    cJSON_Delete(root);

    snprintf(s_ble_ctrl_reply, sizeof(s_ble_ctrl_reply), "%s", ok ? "OK" : "DENIED");
    if (!ok) ESP_LOGW(TAG, "BLE get_config denied (not paired or wrong pair_token)");
    s_cfg_tx_denied = !ok;
    if (!s_cfg_tx_task) {
        s_cfg_tx_task = matos_task_start_psram(cfg_tx_worker, "matos_cfg_tx", CFG_TX_STACK_BYTES, NULL, 4, &s_cfg_tx_tcb);
    }
    if (s_cfg_tx_task) {
        xTaskNotifyGive(s_cfg_tx_task);
    } else {
        ESP_LOGE(TAG, "BLE get_config worker creation failed");
    }
    return true;
}

static int gatt_ctrl_access_cb(uint16_t conn_handle, uint16_t attr_handle,
                               struct ble_gatt_access_ctxt *ctxt, void *arg) {
    if (ctxt->op == BLE_GATT_ACCESS_OP_READ_CHR) {
        char buf[48];
        const char *ver = matos_config_get_fw_version();
        if (strcmp(s_ble_ctrl_reply, "DENIED") != 0 && ver && ver[0]) {
            snprintf(buf, sizeof(buf), "%s:%s", s_ble_ctrl_reply, ver);
        } else {
            snprintf(buf, sizeof(buf), "%s", s_ble_ctrl_reply);
        }
        os_mbuf_append(ctxt->om, buf, strlen(buf));
        return 0;
    }
    if (ctxt->op == BLE_GATT_ACCESS_OP_WRITE_CHR && ctxt->om) {
        char chunk[256];
        uint16_t len = 0;
        if (ble_hs_mbuf_to_flat(ctxt->om, chunk, sizeof(chunk) - 1, &len) == 0 && len > 0) {
            if (chunk[0] == '{' && (s_ble_rx_len == 0 || s_ble_rx_buf[0] != '{')) {
                s_ble_rx_len = 0;
            }
            if (s_ble_rx_len + len >= (int)sizeof(s_ble_rx_buf) - 1) {
                s_ble_rx_len = 0;
            }
            memcpy(&s_ble_rx_buf[s_ble_rx_len], chunk, len);
            s_ble_rx_len += len;
            s_ble_rx_buf[s_ble_rx_len] = '\0';

            bool ends_nl = (s_ble_rx_len > 0 && s_ble_rx_buf[s_ble_rx_len - 1] == '\n');
            if (ends_nl || (s_ble_rx_buf[0] == '{' && s_ble_rx_buf[s_ble_rx_len - 1] == '}')) {
                if (ends_nl) s_ble_rx_buf[--s_ble_rx_len] = '\0';
                if (ctrl_handle_get_config(s_ble_rx_buf)) {
                    s_ble_rx_len = 0;
                    return 0;
                }
                bool ok = matos_config_apply_json(s_ble_rx_buf, false);
                if (ok) {
                    ESP_LOGI(TAG, "BLE CTRL command applied (%d B)", s_ble_rx_len);
                    snprintf(s_ble_ctrl_reply, sizeof(s_ble_ctrl_reply), "OK");
                    snprintf(s_state.last_ble_msg, sizeof(s_state.last_ble_msg), "Synced OK!");
                } else {
                    ESP_LOGW(TAG, "BLE CTRL rejected (wrong PIN or unauthorized)");
                    snprintf(s_ble_ctrl_reply, sizeof(s_ble_ctrl_reply), "DENIED");
                }
                s_ble_rx_len = 0;
            }
        }
    }
    return 0;
}

static const struct ble_gatt_svc_def gatt_svcs[] = {
    {
        .type = BLE_GATT_SVC_TYPE_PRIMARY,
        .uuid = &GATT_SVC_MIC_UUID.u,
        .characteristics = (struct ble_gatt_chr_def[]) {
            {
                .uuid = &GATT_CHR_AUDIO_UUID.u,
                .access_cb = gatt_audio_access_cb,
                .flags = BLE_GATT_CHR_F_NOTIFY,
                .val_handle = &s_audio_val_handle,
            },
            {
                .uuid = &GATT_CHR_CTRL_UUID.u,
                .access_cb = gatt_ctrl_access_cb,
                .flags = BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_WRITE | BLE_GATT_CHR_F_WRITE_NO_RSP | BLE_GATT_CHR_F_NOTIFY,
                .val_handle = &s_ctrl_val_handle,
            },
            {
                .uuid = &GATT_CHR_PROXY_UUID.u,
                .access_cb = gatt_proxy_access_cb,
                .flags = BLE_GATT_CHR_F_NOTIFY | BLE_GATT_CHR_F_WRITE | BLE_GATT_CHR_F_WRITE_NO_RSP,
                .val_handle = &s_proxy_val_handle,
            },
            {
                .uuid = &GATT_CHR_OTA_UUID.u,
                .access_cb = gatt_ota_access_cb,
                .flags = BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_WRITE | BLE_GATT_CHR_F_WRITE_NO_RSP | BLE_GATT_CHR_F_NOTIFY,
                .val_handle = &s_ota_val_handle,
            },
            {
                .uuid = &GATT_CHR_WALKIE_UUID.u,
                .access_cb = gatt_walkie_access_cb,
                .flags = BLE_GATT_CHR_F_WRITE | BLE_GATT_CHR_F_WRITE_NO_RSP | BLE_GATT_CHR_F_NOTIFY,
                .val_handle = &s_walkie_val_handle,
            },
            {0},
        },
    },
    {0},
};

static void ble_advertise(void);

static int ble_gap_event_cb(struct ble_gap_event *event, void *arg) {
    switch (event->type) {
        case BLE_GAP_EVENT_CONNECT:
            if (event->connect.status == 0) {
                s_conn_handle = event->connect.conn_handle;
                s_state.ble_connected = true;
                s_ble_fast_active = (s_ble_standby || s_ble_yield); // force param update
                apply_ble_conn_params(!(s_ble_standby || s_ble_yield));
                ESP_LOGI(TAG, "BLE client connected (handle=%d)", s_conn_handle);
            } else {
                ble_advertise();
            }
            return 0;

        case BLE_GAP_EVENT_DISCONNECT:
            s_conn_handle = BLE_HS_CONN_HANDLE_NONE;
            s_state.ble_connected = false;
            s_state.ble_subscribed = false;
            s_state.ble_proxy_ready = false;
            s_ota_subscribed = false;
            s_walkie_subscribed = false;
            matos_walkie_on_ble_disconnected();
            if (s_proxy_in_flight) {
                s_proxy_in_flight = false;
                if (s_proxy_done_sem) xSemaphoreGive(s_proxy_done_sem);
            }
            if (s_ble_ota.active && s_ble_ota_evt) {
                xSemaphoreGive(s_ble_ota_evt);
            }
            // 0x208 supervision timeout (link lost), 0x213 closed by the computer, 0x216 closed by the stick,
            // 0x23d MIC failure / 0x206 key missing (encryption), 0x23e connection never established
            ESP_LOGI(TAG, "BLE client disconnected (reason 0x%03x)", event->disconnect.reason);
            if (s_ble_wanted && !s_ble_sim_blocked) {
                ble_advertise();
            }
            return 0;

        case BLE_GAP_EVENT_REPEAT_PAIRING: {
            // The stick keeps no bonds across reboots, so a computer that paired before comes back with stale keys:
            // drop them and let it pair again instead of failing the connection
            struct ble_gap_conn_desc desc;
            if (ble_gap_conn_find(event->repeat_pairing.conn_handle, &desc) == 0) {
                ble_store_util_delete_peer(&desc.peer_id_addr);
            }
            ESP_LOGI(TAG, "BLE repeat pairing: old keys dropped, pairing again");
            return BLE_GAP_REPEAT_PAIRING_RETRY;
        }

        case BLE_GAP_EVENT_SUBSCRIBE:
            if (event->subscribe.attr_handle == s_audio_val_handle) {
                s_state.ble_subscribed = event->subscribe.cur_notify != 0;
                ESP_LOGI(TAG, "BLE audio notify %s", s_state.ble_subscribed ? "ON" : "OFF");
            } else if (event->subscribe.attr_handle == s_proxy_val_handle) {
                s_state.ble_proxy_ready = event->subscribe.cur_notify != 0;
                ESP_LOGI(TAG, "BLE companion HTTP proxy %s", s_state.ble_proxy_ready ? "READY" : "OFF");
            } else if (event->subscribe.attr_handle == s_ota_val_handle) {
                s_ota_subscribed = event->subscribe.cur_notify != 0;
                ESP_LOGI(TAG, "BLE OTA notify %s", s_ota_subscribed ? "READY" : "OFF");
            } else if (event->subscribe.attr_handle == s_walkie_val_handle) {
                s_walkie_subscribed = event->subscribe.cur_notify != 0;
                ESP_LOGI(TAG, "BLE Walkie-Talkie notify %s", s_walkie_subscribed ? "READY" : "OFF");
            }
            return 0;

        default:
            return 0;
    }
}

static void ble_advertise(void) {
    char dev_name[24];
    bsp_get_device_id(dev_name, sizeof(dev_name));

    struct ble_hs_adv_fields fields = {0};
    fields.flags = BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP;
    fields.name = (uint8_t *)dev_name;
    fields.name_len = strlen(dev_name);
    fields.name_is_complete = 1;
    ble_gap_adv_set_fields(&fields);

    // Put our 128-bit Mic Service UUID in the Scan Response so macOS / Studio filter reliably
    struct ble_hs_adv_fields rsp = {0};
    rsp.uuids128 = (ble_uuid128_t *)&GATT_SVC_MIC_UUID;
    rsp.num_uuids128 = 1;
    rsp.uuids128_is_complete = 1;
    ble_gap_adv_rsp_set_fields(&rsp);

    struct ble_gap_adv_params adv_params = {0};
    adv_params.conn_mode = BLE_GAP_CONN_MODE_UND;
    adv_params.disc_mode = BLE_GAP_DISC_MODE_GEN;
    // Slower advertising in standby saves substantial power when Mac is away
    adv_params.itvl_min = s_ble_standby ? 480 : 64;   // 300ms standby / 40ms active
    adv_params.itvl_max = s_ble_standby ? 800 : 128;  // 500ms standby / 80ms active
    ble_gap_adv_start(s_own_addr_type, NULL, BLE_HS_FOREVER, &adv_params, ble_gap_event_cb, NULL);
}

static void ble_on_sync(void) {
    ble_att_set_preferred_mtu(512);
    ble_hs_id_infer_auto(0, &s_own_addr_type);
    s_state.ble_ready = true;
    if (s_ble_wanted && !s_ble_sim_blocked) {
        ble_advertise();
        char dev_name[24];
        bsp_get_device_id(dev_name, sizeof(dev_name));
        ESP_LOGI(TAG, "BLE advertising as '%s'", dev_name);
    }
}

static void nimble_host_task(void *param) {
    nimble_port_run();
    nimble_port_freertos_deinit();
}

// --- Standard 4:1 IMA-ADPCM Encoder (fits 20ms @ 16kHz = 320 samples into ONE 168-byte BLE notify!) ---
static const int8_t kImaIndexTable[16] = {
    -1, -1, -1, -1, 2, 4, 6, 8,
    -1, -1, -1, -1, 2, 4, 6, 8
};
static const uint16_t kImaStepTable[89] = {
    7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31,
    34, 37, 41, 45, 50, 55, 60, 66, 73, 80, 88, 97, 107, 118, 130, 143,
    157, 173, 190, 209, 230, 253, 279, 307, 337, 371, 408, 449, 494, 544,
    598, 658, 724, 796, 876, 963, 1060, 1166, 1282, 1411, 1552, 1707, 1878,
    2066, 2272, 2499, 2749, 3024, 3327, 3660, 4026, 4428, 4871, 5358, 5894,
    6484, 7132, 7845, 8630, 9493, 10442, 11487, 12635, 13899, 15289, 16818,
    18500, 20350, 22385, 24623, 27086, 29794, 32767
};
static int s_ima_index = 0;

static void send_ble_chunk(uint8_t flags, const int16_t *samples, int count) {
    if (!s_state.ble_connected || !s_state.ble_subscribed || s_conn_handle == BLE_HS_CONN_HANDLE_NONE) {
        return;
    }
    if (count <= 0 || !samples) {
        s_ima_index = 0;
        uint8_t pkt[4] = {'M', 'T', flags, BSP_MIC_RATE_HZ / 1000};
        struct os_mbuf *om = ble_hs_mbuf_from_flat(pkt, sizeof(pkt));
        if (om) ble_gatts_notify_custom(s_conn_handle, s_audio_val_handle, om);
        return;
    }

    // Encode up to 320 samples as ONE self-contained IMA-ADPCM packet (168 B = 1 BLE notify / 20ms!)
    if (count > 320) count = 320;
    uint8_t pkt[4 + 4 + 160];
    int32_t pred = samples[0];
    int idx = s_ima_index;
    if (idx < 0) idx = 0;
    if (idx > 88) idx = 88;

    int n_nibbles = count - 1;
    pkt[0] = 'M';
    pkt[1] = 'T';
    pkt[2] = flags | 0x80; // Bit 7 = IMA-ADPCM 4:1 compressed block
    pkt[3] = BSP_MIC_RATE_HZ / 1000;
    pkt[4] = (uint8_t)(pred & 0xFF);
    pkt[5] = (uint8_t)((pred >> 8) & 0xFF);
    pkt[6] = (uint8_t)idx;
    pkt[7] = (uint8_t)(n_nibbles & 1); // 1 = last high nibble unused (exact sample count!)

    int out_pos = 8;
    uint8_t cur_byte = 0;
    for (int i = 1; i < count; i++) {
        int32_t step = kImaStepTable[idx];
        int32_t diff = (int32_t)samples[i] - pred;
        uint8_t code = 0;
        if (diff < 0) {
            code = 8;
            diff = -diff;
        }
        int32_t vpdiff = step >> 3;
        if (diff >= step) { code |= 4; diff -= step; vpdiff += step; }
        step >>= 1;
        if (diff >= step) { code |= 2; diff -= step; vpdiff += step; }
        step >>= 1;
        if (diff >= step) { code |= 1; vpdiff += step; }

        if (code & 8) pred -= vpdiff;
        else pred += vpdiff;
        if (pred > 32767) pred = 32767;
        else if (pred < -32768) pred = -32768;

        idx += kImaIndexTable[code];
        if (idx < 0) idx = 0;
        else if (idx > 88) idx = 88;

        if (((i - 1) & 1) == 0) {
            cur_byte = code & 0x0F;
            if (i == count - 1) {
                pkt[out_pos++] = cur_byte;
            }
        } else {
            cur_byte |= (uint8_t)((code & 0x0F) << 4);
            pkt[out_pos++] = cur_byte;
        }
    }
    s_ima_index = idx;

    struct os_mbuf *om = ble_hs_mbuf_from_flat(pkt, out_pos);
    if (om) {
        ble_gatts_notify_custom(s_conn_handle, s_audio_val_handle, om);
    }
}

static void mic_stream_task(void *arg) {
    int sock = -1;
    struct sockaddr_in dest = {0};
    dest.sin_family = AF_INET;
    matos_config_t mcfg;
    matos_config_get(&mcfg);
    dest.sin_port = htons(mcfg.companion_audio_port ? mcfg.companion_audio_port : CONFIG_MATOS_AUDIO_PORT);
    inet_aton(strlen(mcfg.companion_host) ? mcfg.companion_host : CONFIG_MATOS_AUDIO_HOST, &dest.sin_addr);

    static int16_t pcm[320];           // 20ms @ 16kHz
    static uint8_t udp_pkt[6 + 640];
    uint16_t seq = 0;
    bool was_ptt = false;
    bool ptt_ble = false; // transport of the current PTT session
    float dc_prev_x = 0.0f;
    float dc_prev_y = 0.0f;
    int wave_div = 0;

    while (true) {
        bool active = s_mic_enabled && s_state.ptt_active;

        // STRICT PUSH-TO-TALK PRIVACY: NEVER capture or animate mic audio unless Talk (M5) is actively held!
        if (!active) {
            if (was_ptt) {
                matos_net_state_t net;
                matos_wifi_get_state(&net);
                if (ptt_ble) {
                    send_ble_chunk(0x02, NULL, 0);
                } else if (net.connected && sock >= 0 && dest.sin_addr.s_addr != 0) {
                    udp_pkt[0] = 'M';
                    udp_pkt[1] = 'T';
                    udp_pkt[2] = seq & 0xFF;
                    udp_pkt[3] = (seq >> 8) & 0xFF;
                    udp_pkt[4] = 0x02; // END_OF_PTT
                    udp_pkt[5] = BSP_MIC_RATE_HZ / 1000;
                    sendto(sock, udp_pkt, 6, 0, (struct sockaddr *)&dest, sizeof(dest));
                    seq++;
                }
                was_ptt = false;
                bsp_mic_set_active(false);
                if ((s_ble_standby || s_ble_yield) && !s_proxy_in_flight) apply_ble_conn_params(false);
                dc_prev_x = 0.0f;
                dc_prev_y = 0.0f;
                s_state.vu_percent = 0;
                memset(s_state.wave, 0, sizeof(s_state.wave));
                s_state.wave_seq++;
            } else if (s_state.vu_percent != 0) {
                s_state.vu_percent = 0;
                memset(s_state.wave, 0, sizeof(s_state.wave));
                s_state.wave_seq++;
            }
            // Event-driven sleep: ZERO periodic polling wakeups while PTT is inactive!
            if (s_ptt_sem) {
                xSemaphoreTake(s_ptt_sem, portMAX_DELAY);
            } else {
                vTaskDelay(pdMS_TO_TICKS(200));
            }
            continue;
        }

        // Fresh PTT start: power up ES8311 + I2S RX on demand, request fast BLE, and flush stale DMA buffers
        if (!was_ptt) {
            // Wi-Fi mode needs a LAN Studio to receive the UDP audio. Without one (Companion paired over Bluetooth with
            // no LAN host) stream over Bluetooth instead; the emulator keeps its built-in host.
            matos_config_get(&mcfg);
            matos_net_state_t ns;
            matos_wifi_get_state(&ns);
            bool emu = strncmp(ns.ip, "10.0.2.", 7) == 0 || strcmp(ns.ssid, "MatOS-Lab") == 0;
            ptt_ble = (s_state.mode == MIC_MODE_BLE) || (mcfg.companion_host[0] == '\0' && !emu);
            if (ptt_ble) {
                apply_ble_conn_params(true);
            }
            bsp_mic_set_active(true);
            for (int f = 0; f < 4; f++) {
                if (bsp_mic_read(pcm, 320, 4) <= 0) break;
            }
            dc_prev_x = 0.0f;
            dc_prev_y = 0.0f;
            memset(s_state.wave, 0, sizeof(s_state.wave));
        }

        int got = bsp_mic_read(pcm, 320, 40);
        if (got > 0) {
            // 1. DC-blocking high-pass filter + 5x voice boost with smooth soft-limiter
            double acc = 0.0;
            for (int i = 0; i < got; i++) {
                float x = (float)pcm[i];
                float y = x - dc_prev_x + 0.992f * dc_prev_y;
                dc_prev_x = x;
                dc_prev_y = y;

                // Soft-limited 5x gain: crisp arm's-length voice without harsh clipping
                float boosted = (y * 5.0f) / 32768.0f;
                float limited = boosted / (1.0f + 0.35f * fabsf(boosted));
                if (limited > 0.98f) limited = 0.98f;
                if (limited < -0.98f) limited = -0.98f;
                int32_t out = (int32_t)(limited * 32767.0f);
                pcm[i] = (int16_t)out;
                acc += (double)out * (double)out;
            }
            // 2. Logarithmic dB-scaled VU meter (-52 dBFS -> 0%, -6 dBFS -> 100%)
            float rms = sqrtf((float)(acc / (double)got)) / 32768.0f;
            float db = (rms > 1e-5f) ? (20.0f * log10f(rms)) : -100.0f;
            int vu = (int)(((db + 52.0f) / 46.0f) * 100.0f);
            if (vu < 0) vu = 0;
            if (vu > 100) vu = 100;
            s_state.vu_percent = vu;

            // 3. Push into 15-bar live scrolling waveform (~25 Hz visual scroll)
            if ((++wave_div & 1) == 0) {
                memmove(&s_state.wave[0], &s_state.wave[1], sizeof(s_state.wave) - 1);
                s_state.wave[sizeof(s_state.wave) - 1] = (uint8_t)vu;
                s_state.wave_seq++;
            }
        } else {
            s_state.vu_percent = 0;
        }

        matos_net_state_t net;
        matos_wifi_get_state(&net);

        if (net.connected && sock < 0) {
            sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        }

        if (got > 0) {
            if (ptt_ble) {
                // BLE MODE: stream exclusively over Bluetooth LE GATT (4:1 IMA-ADPCM)
                send_ble_chunk(0x01, pcm, got);
            } else {
                // WIFI MODE: stream exclusively over Wi-Fi UDP to paired Studio Connect
                if (!was_ptt) {
                    dest.sin_port = htons(mcfg.companion_audio_port ? mcfg.companion_audio_port : CONFIG_MATOS_AUDIO_PORT);
                    const char *host = strlen(mcfg.companion_host) ? mcfg.companion_host : CONFIG_MATOS_AUDIO_HOST;
                    if (strlen(host) > 0) {
                        inet_aton(host, &dest.sin_addr);
                    } else {
                        dest.sin_addr.s_addr = 0;
                    }
                }
                if (net.connected && sock >= 0 && dest.sin_addr.s_addr != 0) {
                    udp_pkt[0] = 'M';
                    udp_pkt[1] = 'T';
                    udp_pkt[2] = seq & 0xFF;
                    udp_pkt[3] = (seq >> 8) & 0xFF;
                    udp_pkt[4] = 0x01; // PTT_ACTIVE
                    udp_pkt[5] = BSP_MIC_RATE_HZ / 1000;
                    memcpy(&udp_pkt[6], pcm, got * sizeof(int16_t));
                    sendto(sock, udp_pkt, 6 + got * 2, 0, (struct sockaddr *)&dest, sizeof(dest));
                    seq++;
                }
            }
            s_state.packets_sent++;
            was_ptt = true;
        } else {
            vTaskDelay(pdMS_TO_TICKS(15));
        }
    }
}

void matos_mic_ptt_start(void) {
    if (!s_ptt_sem) s_ptt_sem = xSemaphoreCreateBinary();
    if (!s_proxy_mu) s_proxy_mu = xSemaphoreCreateMutex();
    if (!s_proxy_done_sem) s_proxy_done_sem = xSemaphoreCreateBinary();
    matos_config_t cfg;
    matos_config_get(&cfg);
    s_state.mode = (cfg.mic_mode == 1) ? MIC_MODE_BLE : MIC_MODE_WIFI;
    // On-Demand: do not power up BLE or I2S at boot — wait until needed
    if (!s_task_started) {
        s_task_started = true;
        xTaskCreate(mic_stream_task, "matos_mic_ptt", 6144, NULL, 5, NULL);
    }
}

void matos_ble_yield_radio(bool yield) {
    s_ble_yield = yield;
    if (s_state.ble_connected && !s_state.ptt_active && !s_proxy_in_flight && !s_ble_ota.active) {
        apply_ble_conn_params(!(s_ble_standby || yield));
    }
}

void matos_mic_set_ble_standby(bool standby) {
    if (standby == s_ble_standby) return;
    s_ble_standby = standby;
    if (s_state.ble_connected) {
        if (!s_state.ptt_active && !s_proxy_in_flight && !s_ble_ota.active) {
            apply_ble_conn_params(!(standby || s_ble_yield));
        }
    } else if (s_ble_inited && s_state.ble_ready && s_ble_wanted && !s_ble_sim_blocked) {
        // Refresh advertising interval (slower in standby, faster when awake)
        ble_gap_adv_stop();
        ble_advertise();
    }
}

bool matos_ble_proxy_ready(void) {
    return s_state.ble_connected && s_state.ble_proxy_ready && s_conn_handle != BLE_HS_CONN_HANDLE_NONE;
}

int matos_ble_http_request(const char *method, const char *url,
                           const char *hdr_key, const char *hdr_val,
                           const char *body, char *resp_buf, int resp_cap,
                           int64_t *out_epoch, int *out_retry_after_s) {
    if (!matos_ble_proxy_ready() || !url) return -1;
    if (!s_proxy_mu) s_proxy_mu = xSemaphoreCreateMutex();
    if (!s_proxy_done_sem) s_proxy_done_sem = xSemaphoreCreateBinary();

    xSemaphoreTake(s_proxy_mu, portMAX_DELAY);
    if (!matos_ble_proxy_ready()) {
        xSemaphoreGive(s_proxy_mu);
        return -1;
    }

    // Temporarily ensure fast BLE connection interval for snappy proxy round-trip
    apply_ble_conn_params(true);

    uint32_t req_id = s_proxy_next_id++;
    cJSON *obj = cJSON_CreateObject();
    cJSON_AddNumberToObject(obj, "id", (double)req_id);
    cJSON_AddStringToObject(obj, "method", method ? method : "GET");
    cJSON_AddStringToObject(obj, "url", url);
    cJSON *hdrs = cJSON_CreateObject();
    cJSON_AddStringToObject(hdrs, "Accept", "application/json");
    if (hdr_key && hdr_val && strlen(hdr_key) > 0) {
        cJSON_AddStringToObject(hdrs, hdr_key, hdr_val);
    }
    if (body && strlen(body) > 0) {
        cJSON_AddStringToObject(hdrs, "Content-Type", "application/json");
        cJSON_AddStringToObject(obj, "body", body);
    }
    cJSON_AddItemToObject(obj, "headers", hdrs);
    cJSON_AddNumberToObject(obj, "max_body", resp_cap > 128 ? (resp_cap - 64) : 512);

    char *wire = cJSON_PrintUnformatted(obj);
    cJSON_Delete(obj);
    if (!wire) {
        if ((s_ble_standby || s_ble_yield) && !s_state.ptt_active) apply_ble_conn_params(false);
        xSemaphoreGive(s_proxy_mu);
        return -1;
    }

    // The reply is JSON: quotes/escapes in the body inflate it well beyond resp_cap (Clockify bodies are quote-heavy),
    // and a truncated reply fails to parse (-> "Sync Error -1"). Keep generous room and prefer PSRAM.
    const int rx_cap = (resp_cap > 0 ? resp_cap : 512) * 2 + 512;
    char *rx = heap_caps_calloc(1, rx_cap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!rx) rx = calloc(1, rx_cap);
    if (!rx) {
        free(wire);
        if ((s_ble_standby || s_ble_yield) && !s_state.ptt_active) apply_ble_conn_params(false);
        xSemaphoreGive(s_proxy_mu);
        return -1;
    }

    // Drain any stale semaphore token
    xSemaphoreTake(s_proxy_done_sem, 0);
    s_proxy_rx_buf = rx;
    s_proxy_rx_cap = rx_cap;
    s_proxy_rx_len = 0;
    s_proxy_in_flight = true;

    // Transmit newline-terminated JSON in <=160-byte BLE notify chunks
    size_t wire_len = strlen(wire);
    char *tx = malloc(wire_len + 2);
    int tx_ok = 0;
    if (tx) {
        memcpy(tx, wire, wire_len);
        tx[wire_len] = '\n';
        tx[wire_len + 1] = '\0';
        size_t total = wire_len + 1;
        tx_ok = 1;
        for (size_t off = 0; off < total; off += 160) {
            size_t n = (total - off > 160) ? 160 : (total - off);
            struct os_mbuf *om = ble_hs_mbuf_from_flat(tx + off, n);
            if (!om || ble_gatts_notify_custom(s_conn_handle, s_proxy_val_handle, om) != 0) {
                tx_ok = 0;
                break;
            }
            if (off + n < total) vTaskDelay(pdMS_TO_TICKS(15));
        }
        free(tx);
    }
    free(wire);

    int status = -1;
    bool got_reply = tx_ok && xSemaphoreTake(s_proxy_done_sem, pdMS_TO_TICKS(14000)) == pdTRUE && s_proxy_rx_len > 0;
    if (!got_reply) {
        ESP_LOGW(TAG, "BLE proxy: no reply for %s (tx_ok=%d rx_len=%d)", url, tx_ok, s_proxy_rx_len);
    } else {
        cJSON *res = cJSON_Parse(rx);
        if (!res) ESP_LOGW(TAG, "BLE proxy: reply not valid JSON (rx_len=%d cap=%d, truncated?)", s_proxy_rx_len, rx_cap);
        if (res) {
            cJSON *jid = cJSON_GetObjectItem(res, "id");
            if (jid && cJSON_IsNumber(jid) && (uint32_t)jid->valueint == req_id) {
                cJSON *jst = cJSON_GetObjectItem(res, "status");
                cJSON *jep = cJSON_GetObjectItem(res, "epoch");
                cJSON *jbd = cJSON_GetObjectItem(res, "body");
                cJSON *jra = cJSON_GetObjectItem(res, "retry_after");
                if (out_retry_after_s) *out_retry_after_s = (jra && cJSON_IsNumber(jra)) ? jra->valueint : 0;
                if (jst && cJSON_IsNumber(jst)) status = jst->valueint;
                if (out_epoch && jep && cJSON_IsNumber(jep)) *out_epoch = (int64_t)jep->valuedouble;
                if (resp_buf && resp_cap > 0) {
                    if (jbd && cJSON_IsString(jbd)) {
                        strncpy(resp_buf, jbd->valuestring, resp_cap - 1);
                        resp_buf[resp_cap - 1] = '\0';
                    } else {
                        resp_buf[0] = '\0';
                    }
                }
            }
            cJSON_Delete(res);
        }
    }

    s_proxy_in_flight = false;
    s_proxy_rx_buf = NULL;
    s_proxy_rx_cap = 0;
    s_proxy_rx_len = 0;
    free(rx);

    if ((s_ble_standby || s_ble_yield) && !s_state.ptt_active && !s_ble_ota.active) apply_ble_conn_params(false);
    xSemaphoreGive(s_proxy_mu);
    return status;
}

bool matos_ble_ota_run_session(void) {
    if (!matos_ble_is_connected()) return false;
    if (!s_ble_ota_mu) s_ble_ota_mu = xSemaphoreCreateMutex();
    if (!s_ble_ota_evt) s_ble_ota_evt = xSemaphoreCreateBinary();

    uint8_t *stage = malloc(BLE_OTA_STAGE_CAP);
    if (!stage) {
        matos_ota_set_progress(OTA_MODE_BLE, "BLE OTA OOM", "No RAM", -1);
        matos_ble_ota_notify("ERR:oom");
        return false;
    }

    xSemaphoreTake(s_ble_ota_mu, portMAX_DELAY);
    memset(&s_ble_ota, 0, sizeof(s_ble_ota));
    s_ble_ota.stage = stage;
    s_ble_ota.active = true;
    xSemaphoreGive(s_ble_ota_mu);
    xSemaphoreTake(s_ble_ota_evt, 0); // drain stale signal
    // Wi-Fi and Bluetooth share one radio: Wi-Fi traffic during the transfer starved the link until it dropped
    matos_wifi_hold_off(true);

    // Force fast 15ms BLE connection interval for maximum OTA throughput
    apply_ble_conn_params(true);
    matos_ota_set_progress(OTA_MODE_BLE, "BLE OTA Ready", "Waiting for Mac", -1);
    matos_ble_ota_notify("BLE_READY");
    ESP_LOGI(TAG, "Direct BLE OTA session armed — waiting for Companion START");

    const esp_partition_t *update_part = NULL;
    esp_ota_handle_t ota_handle = 0;
    bool ota_open = false;
    bool success = false;
    int64_t last_rx_us = esp_timer_get_time();

    while (true) {
        xSemaphoreTake(s_ble_ota_evt, pdMS_TO_TICKS(500));

        if (!matos_ble_is_connected()) {
            ESP_LOGW(TAG, "BLE OTA aborted: Bluetooth disconnected");
            matos_ota_set_progress(OTA_MODE_BLE, "BLE Disconnected", "Update aborted", -1);
            break;
        }

        xSemaphoreTake(s_ble_ota_mu, portMAX_DELAY);
        uint8_t op = s_ble_ota.pending_op;
        s_ble_ota.pending_op = BLE_OTA_OP_NONE;
        bool is_started = s_ble_ota.started;
        xSemaphoreGive(s_ble_ota_mu);

        if (op == BLE_OTA_OP_NONE) {
            int64_t idle_ms = (esp_timer_get_time() - last_rx_us) / 1000LL;
            int64_t limit_ms = is_started ? 15000LL : 25000LL;
            if (idle_ms > limit_ms) {
                ESP_LOGW(TAG, "BLE OTA timeout after %lld ms (started=%d)", (long long)idle_ms, is_started);
                matos_ota_set_progress(OTA_MODE_BLE, "BLE OTA Timeout", "No data from Mac", -1);
                matos_ble_ota_notify("ERR:timeout");
                break;
            }
            continue;
        }

        last_rx_us = esp_timer_get_time();

        if (op == BLE_OTA_OP_START) {
            // Verify pair_token when stick is paired
            matos_config_t *cfg = calloc(1, sizeof(matos_config_t));
            bool auth_ok = true;
            if (cfg) {
                matos_config_get(cfg);
                if (strlen(cfg->pair_token) > 0 && !matos_config_pair_token_ok(s_ble_ota.start_token)) {
                    auth_ok = false;
                }
                free(cfg);
            }
            if (!auth_ok) {
                ESP_LOGW(TAG, "BLE OTA rejected: invalid pair_token");
                matos_ota_set_progress(OTA_MODE_BLE, "BLE Auth Failed", "Pair Stick again", -1);
                matos_ble_ota_notify("ERR:auth");
                break;
            }
            if (ota_open) {
                esp_ota_abort(ota_handle);
                ota_open = false;
            }
            update_part = esp_ota_get_next_update_partition(NULL);
            if (!update_part || s_ble_ota.total_size < 65536 || s_ble_ota.total_size > update_part->size) {
                ESP_LOGE(TAG, "BLE OTA invalid size=%lu", (unsigned long)s_ble_ota.total_size);
                matos_ota_set_progress(OTA_MODE_BLE, "BLE Size Error", "Invalid binary", -1);
                matos_ble_ota_notify("ERR:size");
                break;
            }
            esp_err_t err = esp_ota_begin(update_part, OTA_WITH_SEQUENTIAL_WRITES, &ota_handle);
            if (err != ESP_OK) {
                ESP_LOGE(TAG, "esp_ota_begin failed: %s", esp_err_to_name(err));
                matos_ota_set_progress(OTA_MODE_BLE, "OTA Begin Err", esp_err_to_name(err), -1);
                matos_ble_ota_notify("ERR:begin");
                break;
            }
            ota_open = true;

            xSemaphoreTake(s_ble_ota_mu, portMAX_DELAY);
            s_ble_ota.flashed_offset = 0;
            s_ble_ota.stage_len = 0;
            s_ble_ota.running_crc = 0;
            s_ble_ota.window_corrupt = false;
            s_ble_ota.started = true;
            uint32_t total_kb = (s_ble_ota.total_size + 1023) / 1024;
            xSemaphoreGive(s_ble_ota_mu);

            char dline[36];
            snprintf(dline, sizeof(dline), "0%%  0/%luKB", (unsigned long)total_kb);
            matos_ota_set_progress(OTA_MODE_BLE, "BLE Updating...", dline, 0);
            matos_ble_ota_notify("ACK:0");
            ESP_LOGI(TAG, "BLE OTA started: %lu bytes (crc=0x%08lx) -> %s",
                     (unsigned long)s_ble_ota.total_size, (unsigned long)s_ble_ota.expected_crc, update_part->label);
        } else if (op == BLE_OTA_OP_SYNC || op == BLE_OTA_OP_END) {
            if (!ota_open) {
                matos_ble_ota_notify("ERR:not_started");
                break;
            }

            xSemaphoreTake(s_ble_ota_mu, portMAX_DELAY);
            s_ble_ota.flushing = true;
            uint32_t slen = s_ble_ota.stage_len;
            bool corrupt = s_ble_ota.window_corrupt;
            uint32_t flashed = s_ble_ota.flashed_offset;
            uint32_t total = s_ble_ota.total_size;
            xSemaphoreGive(s_ble_ota_mu);

            if (corrupt) {
                xSemaphoreTake(s_ble_ota_mu, portMAX_DELAY);
                s_ble_ota.stage_len = 0;
                s_ble_ota.window_corrupt = false;
                s_ble_ota.flushing = false;
                xSemaphoreGive(s_ble_ota_mu);

                char nack[32];
                snprintf(nack, sizeof(nack), "NACK:%lu", (unsigned long)flashed);
                matos_ble_ota_notify(nack);
                ESP_LOGW(TAG, "BLE OTA window gap -> %s", nack);
                continue;
            }

            if (slen > 0) {
                esp_err_t werr = esp_ota_write(ota_handle, stage, slen);
                if (werr != ESP_OK) {
                    ESP_LOGE(TAG, "BLE esp_ota_write failed: %s", esp_err_to_name(werr));
                    matos_ota_set_progress(OTA_MODE_BLE, "Flash Write Err", esp_err_to_name(werr), -1);
                    matos_ble_ota_notify("ERR:write");
                    break;
                }
                uint32_t new_crc = esp_rom_crc32_le(s_ble_ota.running_crc, stage, slen);
                flashed += slen;

                xSemaphoreTake(s_ble_ota_mu, portMAX_DELAY);
                s_ble_ota.running_crc = new_crc;
                s_ble_ota.flashed_offset = flashed;
                s_ble_ota.stage_len = 0;
                s_ble_ota.flushing = false;
                xSemaphoreGive(s_ble_ota_mu);

                int pct = total > 0 ? (int)(((uint64_t)flashed * 100ULL) / total) : 0;
                if (pct > 100) pct = 100;
                char dline[36];
                snprintf(dline, sizeof(dline), "%d%% %lu/%luKB",
                         pct, (unsigned long)(flashed / 1024), (unsigned long)((total + 1023) / 1024));
                matos_ota_set_progress(OTA_MODE_BLE, "BLE Updating...", dline, pct);
            } else {
                xSemaphoreTake(s_ble_ota_mu, portMAX_DELAY);
                s_ble_ota.flushing = false;
                xSemaphoreGive(s_ble_ota_mu);
            }

            if (op == BLE_OTA_OP_SYNC) {
                char ack[32];
                snprintf(ack, sizeof(ack), "ACK:%lu", (unsigned long)flashed);
                matos_ble_ota_notify(ack);
            } else {
                // END: verify exact byte count and IEEE CRC32!
                matos_ota_set_progress(OTA_MODE_BLE, "Verifying...", "Checking CRC32", 100);
                if (flashed != total) {
                    ESP_LOGE(TAG, "BLE OTA size mismatch: got %lu, expected %lu",
                             (unsigned long)flashed, (unsigned long)total);
                    matos_ota_set_progress(OTA_MODE_BLE, "BLE Size Err", "Incomplete DL", -1);
                    matos_ble_ota_notify("ERR:size");
                    break;
                }
                if (s_ble_ota.running_crc != s_ble_ota.expected_crc) {
                    ESP_LOGE(TAG, "BLE OTA CRC mismatch: got 0x%08lx, expected 0x%08lx",
                             (unsigned long)s_ble_ota.running_crc, (unsigned long)s_ble_ota.expected_crc);
                    matos_ota_set_progress(OTA_MODE_BLE, "BLE CRC Error", "Corrupt image", -1);
                    matos_ble_ota_notify("ERR:crc");
                    break;
                }
                esp_err_t eerr = esp_ota_end(ota_handle);
                ota_open = false;
                if (eerr != ESP_OK) {
                    ESP_LOGE(TAG, "esp_ota_end failed: %s", esp_err_to_name(eerr));
                    matos_ota_set_progress(OTA_MODE_BLE, "Verify Failed", esp_err_to_name(eerr), -1);
                    matos_ble_ota_notify("ERR:verify");
                    break;
                }
                esp_err_t berr = esp_ota_set_boot_partition(update_part);
                if (berr != ESP_OK) {
                    ESP_LOGE(TAG, "esp_ota_set_boot_partition failed: %s", esp_err_to_name(berr));
                    matos_ota_set_progress(OTA_MODE_BLE, "Boot Set Err", esp_err_to_name(berr), -1);
                    matos_ble_ota_notify("ERR:boot");
                    break;
                }
                matos_ota_set_progress(OTA_MODE_BLE, "Done! Rebooting", "BLE OTA 100% OK", 100);
                matos_ble_ota_notify("DONE");
                ESP_LOGI(TAG, "Direct BLE OTA succeeded (%lu bytes, CRC=0x%08lx)!",
                         (unsigned long)flashed, (unsigned long)s_ble_ota.running_crc);
                success = true;
                break;
            }
        } else if (op == BLE_OTA_OP_ABORT) {
            ESP_LOGW(TAG, "BLE OTA aborted by Companion");
            matos_ota_set_progress(OTA_MODE_BLE, "BLE OTA Aborted", "Cancelled", -1);
            break;
        }
    }

    if (ota_open) {
        esp_ota_abort(ota_handle);
    }
    xSemaphoreTake(s_ble_ota_mu, portMAX_DELAY);
    s_ble_ota.active = false;
    s_ble_ota.started = false;
    s_ble_ota.stage = NULL;
    xSemaphoreGive(s_ble_ota_mu);
    free(stage);
    matos_wifi_hold_off(false);
    if (!success && (s_ble_standby || s_ble_yield) && !s_state.ptt_active) {
        apply_ble_conn_params(false);
    }
    return success;
}

void matos_mic_toggle_mode(void) {
    s_state.ptt_active = false;
    s_state.mode = (s_state.mode == MIC_MODE_WIFI) ? MIC_MODE_BLE : MIC_MODE_WIFI;
    matos_config_t cfg;
    matos_config_get(&cfg);
    cfg.mic_mode = (uint8_t)s_state.mode;
    matos_config_save(&cfg);
    ESP_LOGI(TAG, "Mic PTT mode switched to %s", s_state.mode == MIC_MODE_BLE ? "BLE" : "WIFI");
}

void matos_mic_set_mode(matos_mic_mode_t mode) {
    if (s_state.mode == mode) return;
    s_state.ptt_active = false;
    s_state.mode = mode;
    ESP_LOGI(TAG, "Mic PTT mode set to %s", mode == MIC_MODE_BLE ? "BLE" : "WIFI");
}

void matos_mic_set_enabled(bool mic_app_active, bool ble_wanted) {
    // 1. I2S mic capture active ONLY inside Mic PTT app
    if (mic_app_active != s_mic_enabled) {
        s_mic_enabled = mic_app_active;
        if (!s_mic_enabled) {
            s_state.ptt_active = false;
            s_state.vu_percent = 0;
        }
        if (s_ptt_sem) xSemaphoreGive(s_ptt_sem);
    }

    // 2. NimBLE radio active ONLY when in Mic PTT (BLE Mode) OR Settings -> Studio Pair (BLE Wi-Fi Provisioning)
    bool want_ble = ble_wanted && !s_ble_sim_blocked;
    if (want_ble == s_ble_wanted) return;
    s_ble_wanted = want_ble;

    if (want_ble) {
        if (!s_ble_inited) {
            s_ble_inited = true;
            if (nimble_port_init() == ESP_OK) {
                char dev_name[24];
                bsp_get_device_id(dev_name, sizeof(dev_name));
                ble_svc_gap_init();
                ble_svc_gatt_init();
                ble_gatts_count_cfg(gatt_svcs);
                ble_gatts_add_svcs(gatt_svcs);
                ble_svc_gap_device_name_set(dev_name);
                ble_hs_cfg.sync_cb = ble_on_sync;
                nimble_port_freertos_init(nimble_host_task);
            } else {
                ESP_LOGW(TAG, "NimBLE init skipped (Wi-Fi PTT still available)");
            }
        } else if (s_state.ble_ready && !s_state.ble_connected) {
            ble_advertise();
        }
        ESP_LOGI(TAG, "BLE advertising enabled (On-Demand)");
    } else {
        if (s_ble_inited && s_state.ble_ready) {
            ble_gap_adv_stop();
            if (s_state.ble_connected && s_conn_handle != BLE_HS_CONN_HANDLE_NONE) {
                ble_gap_terminate(s_conn_handle, BLE_ERR_REM_USER_CONN_TERM);
            }
        }
        ESP_LOGI(TAG, "BLE paused (power save / Wi-Fi mode)");
    }
}

void matos_mic_set_sim_blocked(bool blocked) {
    s_ble_sim_blocked = blocked;
    if (blocked) {
        ESP_LOGW(TAG, "Simulated Bluetooth OFF");
        s_state.ble_connected = false;
        s_state.ble_subscribed = false;
        if (s_ble_inited && s_state.ble_ready) {
            ble_gap_adv_stop();
        }
        s_state.ble_ready = false;
    } else {
        ESP_LOGI(TAG, "Simulated Bluetooth ON");
        if (s_ble_inited) {
            s_state.ble_ready = true;
            if (s_ble_wanted && !s_state.ble_connected) {
                ble_advertise();
            }
        }
    }
}

void matos_mic_set_ptt(bool active) {
    if (s_state.ptt_active == active) return;
    s_state.ptt_active = active;
    if (s_ptt_sem) xSemaphoreGive(s_ptt_sem);
}

void matos_mic_get_state(matos_mic_state_t *out) {
    *out = s_state;
}
