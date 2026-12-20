#include "matos_config.h"

#include <stdlib.h>
#include <string.h>
#include "cJSON.h"
#include "driver/usb_serial_jtag.h"
#include "esp_http_server.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "esp_memory_utils.h"
#include "nvs.h"
#include "nvs_flash.h"

#include "bsp_m5sticks3.h"
#include "matos_wifi_ota.h"

static const char *TAG = "matos_cfg";
static const char *NVS_NS = "matos_cfg";

static matos_config_t s_cfg;
static char s_fw_version[20] = "";
static SemaphoreHandle_t s_cfg_mu = NULL;
static SemaphoreHandle_t s_nvs_mu = NULL;
static httpd_handle_t s_httpd = NULL;

void matos_config_set_fw_version(const char *ver) {
    if (!ver) return;
    strncpy(s_fw_version, ver, sizeof(s_fw_version) - 1);
    s_fw_version[sizeof(s_fw_version) - 1] = '\0';
}

const char *matos_config_get_fw_version(void) {
    return s_fw_version;
}

static void copy_str(char *dst, size_t dst_sz, const char *src) {
    if (!src) return;
    strncpy(dst, src, dst_sz - 1);
    dst[dst_sz - 1] = '\0';
}

static void default_app_order(uint8_t o[8]) {
    static const uint8_t d[8] = {7, 0, 1, 2, 3, 4, 5, 6}; // Matty first
    memcpy(o, d, 8);
}

static bool app_order_valid(const uint8_t o[8]) {
    uint16_t seen = 0;
    for (int i = 0; i < 8; i++) {
        if (o[i] > 7) return false;
        seen |= (uint16_t)(1u << o[i]);
    }
    return seen == 0xFF;
}

static void load_nvs_str(nvs_handle_t h, const char *key, char *dst, size_t dst_sz) {
    size_t len = dst_sz;
    if (nvs_get_str(h, key, dst, &len) == ESP_OK) {
        dst[dst_sz - 1] = '\0';
    }
}

// Flash (NVS) writes disable the cache, which asserts when the calling task's stack lives in PSRAM (workers with
// PSRAM stacks: Clockify, Weather, OTA check, Walkie ...). Such callers are transparently handed to a small task
// with an internal stack; callers on internal stacks run the write directly.
typedef struct {
    void (*fn)(void *);
    void *arg;
    SemaphoreHandle_t done;
} nv_job_t;

#define NV_TASK_STACK_BYTES 4096
static StackType_t s_nv_stack[NV_TASK_STACK_BYTES / sizeof(StackType_t)];
static StaticTask_t s_nv_tcb;
static QueueHandle_t s_nv_q = NULL;

static void nv_task(void *arg) {
    nv_job_t job;
    while (true) {
        if (xQueueReceive(s_nv_q, &job, portMAX_DELAY) == pdTRUE) {
            job.fn(job.arg);
            xSemaphoreGive(job.done);
        }
    }
}

static void nv_run(void (*fn)(void *), void *arg) {
    if (!esp_ptr_external_ram(__builtin_frame_address(0)) || !s_nv_q) {
        fn(arg);
        return;
    }
    nv_job_t job = {.fn = fn, .arg = arg, .done = xSemaphoreCreateBinary()};
    if (!job.done) {
        fn(arg);
        return;
    }
    xQueueSend(s_nv_q, &job, portMAX_DELAY);
    xSemaphoreTake(job.done, portMAX_DELAY);
    vSemaphoreDelete(job.done);
}

void matos_config_init(void) {
    if (!s_cfg_mu) s_cfg_mu = xSemaphoreCreateMutex();
    if (!s_nvs_mu) s_nvs_mu = xSemaphoreCreateMutex();
    if (!s_nv_q) {
        s_nv_q = xQueueCreate(4, sizeof(nv_job_t));
        xTaskCreateStatic(nv_task, "nv_writer", NV_TASK_STACK_BYTES / sizeof(StackType_t), NULL, 5, s_nv_stack, &s_nv_tcb);
    }
    // 1. Load compile-time defaults (from Kconfig / secrets.defaults)
    memset(&s_cfg, 0, sizeof(s_cfg));
    copy_str(s_cfg.wifi_ssid, sizeof(s_cfg.wifi_ssid), CONFIG_MATOS_WIFI_SSID);
    copy_str(s_cfg.wifi_password, sizeof(s_cfg.wifi_password), CONFIG_MATOS_WIFI_PASSWORD);
    copy_str(s_cfg.wifi_list, sizeof(s_cfg.wifi_list), CONFIG_MATOS_WIFI_LIST);
    copy_str(s_cfg.companion_host, sizeof(s_cfg.companion_host), CONFIG_MATOS_AUDIO_HOST);
    s_cfg.companion_port = (uint16_t)CONFIG_MATOS_COMPANION_PORT;
    s_cfg.companion_audio_port = (uint16_t)CONFIG_MATOS_AUDIO_PORT;
    copy_str(s_cfg.ota_url, sizeof(s_cfg.ota_url), CONFIG_MATOS_OTA_URL);
    copy_str(s_cfg.clockify_api_key, sizeof(s_cfg.clockify_api_key), CONFIG_MATOS_CLOCKIFY_API_KEY);
    copy_str(s_cfg.clockify_workspace_id, sizeof(s_cfg.clockify_workspace_id), CONFIG_MATOS_CLOCKIFY_WORKSPACE_ID);
    copy_str(s_cfg.clockify_user_id, sizeof(s_cfg.clockify_user_id), CONFIG_MATOS_CLOCKIFY_USER_ID);
    copy_str(s_cfg.clockify_project_id, sizeof(s_cfg.clockify_project_id), CONFIG_MATOS_CLOCKIFY_PROJECT_ID);
    copy_str(s_cfg.clockify_project_name, sizeof(s_cfg.clockify_project_name), CONFIG_MATOS_CLOCKIFY_PROJECT_NAME);
    copy_str(s_cfg.clockify_description, sizeof(s_cfg.clockify_description), CONFIG_MATOS_CLOCKIFY_DESCRIPTION);
    copy_str(s_cfg.weather_location, sizeof(s_cfg.weather_location), CONFIG_MATOS_WEATHER_LOCATION);
    copy_str(s_cfg.weather_lat, sizeof(s_cfg.weather_lat), CONFIG_MATOS_WEATHER_LAT);
    copy_str(s_cfg.weather_lon, sizeof(s_cfg.weather_lon), CONFIG_MATOS_WEATHER_LON);
    copy_str(s_cfg.config_sha, sizeof(s_cfg.config_sha), CONFIG_MATOS_CONFIG_SHA);
    s_cfg.radio_wifi = true;
    s_cfg.radio_ble = true;
    s_cfg.shake_wake = false;
    s_cfg.clockify_keep_awake = false;
    s_cfg.clockify_merge_min = 5;
    s_cfg.clockify_rotate = false;
    s_cfg.pomo_auto = false;
    s_cfg.pomo_sound = 2;
    s_cfg.pomo_work_min = 25;
    s_cfg.pomo_break_min = 5;
    s_cfg.pomo_long_min = 15;
    s_cfg.matty_hat = 0;
    s_cfg.matty_color = 0;
    s_cfg.matty_item = 0;
    s_cfg.matty_sound = 1;
    s_cfg.matty_time = 0;
    s_cfg.matty_weather = 0;
    s_cfg.matty_events = 1;
    s_cfg.update_channel = MATOS_CH_STABLE;
    s_cfg.display_off_bat_s = 60;
    s_cfg.auto_off_bat_s = 300;
    s_cfg.display_off_usb_s = 300;
    s_cfg.auto_off_usb_s = 0;
    s_cfg.charge_limit_pct = 100;
    s_cfg.display_brightness_pct = 80;
    s_cfg.enabled_apps = MATOS_APP_ALL;
    default_app_order(s_cfg.app_order);
    s_cfg.wispr_enabled = false;
    copy_str(s_cfg.wispr_hotkey, sizeof(s_cfg.wispr_hotkey), "fn");

    // 2. Init NVS and overlay any runtime-saved values
    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        nvs_flash_erase();
        ret = nvs_flash_init();
    }
    if (ret != ESP_OK) return;

    nvs_handle_t h;
    bool need_persist_fw_cfg = false;
    bool need_record_fw_sha = false;
    const char *built_sha = CONFIG_MATOS_CONFIG_SHA;
    bool has_built_sha = (built_sha && strlen(built_sha) > 0);

    if (nvs_open(NVS_NS, NVS_READONLY, &h) == ESP_OK) {
        char prev_fw_sha[16] = {0};
        char prev_cfg_sha[16] = {0};
        load_nvs_str(h, "fw_cfg_sha", prev_fw_sha, sizeof(prev_fw_sha));
        load_nvs_str(h, "cfg_sha", prev_cfg_sha, sizeof(prev_cfg_sha));

        // Detect whether a new OTA / USB-C build carries an updated Deploy Config-JSON!
        // If yes: apply the new Wi-Fi / Clockify / Weather defaults while ALWAYS keeping Pairing & Mic Mode intact.
        bool apply_new_fw_config = has_built_sha && (
            strlen(prev_fw_sha) > 0
                ? (strcmp(prev_fw_sha, built_sha) != 0 && strcmp(prev_cfg_sha, built_sha) != 0)
                : (strlen(prev_cfg_sha) > 0 && strcmp(prev_cfg_sha, built_sha) != 0)
        );

        // Always keep device-bound Pairing, Studio Host & user preferences from NVS
        load_nvs_str(h, "comp_host", s_cfg.companion_host, sizeof(s_cfg.companion_host));
        uint16_t p = 0;
        if (nvs_get_u16(h, "comp_port", &p) == ESP_OK && p > 0) s_cfg.companion_port = p;
        if (nvs_get_u16(h, "comp_aud", &p) == ESP_OK && p > 0) s_cfg.companion_audio_port = p;
        load_nvs_str(h, "ota_url", s_cfg.ota_url, sizeof(s_cfg.ota_url));
        load_nvs_str(h, "pair_tok", s_cfg.pair_token, sizeof(s_cfg.pair_token));
        load_nvs_str(h, "pair_old", s_cfg.pair_tokens_old, sizeof(s_cfg.pair_tokens_old));
        load_nvs_str(h, "stu_nam", s_cfg.studio_name, sizeof(s_cfg.studio_name));
        uint8_t mm = 0;
        if (nvs_get_u8(h, "mic_mode", &mm) == ESP_OK) s_cfg.mic_mode = (mm == 1) ? 1 : 0;
        uint8_t rw = 1, rb = 1;
        if (nvs_get_u8(h, "rad_wifi", &rw) == ESP_OK) s_cfg.radio_wifi = (rw != 0);
        if (nvs_get_u8(h, "rad_ble", &rb) == ESP_OK) s_cfg.radio_ble = (rb != 0);
        uint8_t sk = 0, ck = 0, cm = 5;
        if (nvs_get_u8(h, "shake_wk", &sk) == ESP_OK) s_cfg.shake_wake = (sk != 0);
        if (nvs_get_u8(h, "clk_awk", &ck) == ESP_OK) s_cfg.clockify_keep_awake = (ck != 0);
        if (nvs_get_u8(h, "clk_mrg", &cm) == ESP_OK) s_cfg.clockify_merge_min = cm > 60 ? 60 : cm;
        uint8_t cr = 0;
        if (nvs_get_u8(h, "clk_rot", &cr) == ESP_OK) s_cfg.clockify_rotate = (cr != 0);
        uint8_t pv = 0;
        if (nvs_get_u8(h, "pm_auto", &pv) == ESP_OK) s_cfg.pomo_auto = (pv != 0);
        if (nvs_get_u8(h, "pm_vol", &pv) == ESP_OK) s_cfg.pomo_sound = pv > 3 ? 3 : pv;
        else if (nvs_get_u8(h, "pm_snd", &pv) == ESP_OK) s_cfg.pomo_sound = pv ? 2 : 0; // legacy on/off flag
        if (nvs_get_u8(h, "pm_work", &pv) == ESP_OK && pv >= 1 && pv <= 180) s_cfg.pomo_work_min = pv;
        if (nvs_get_u8(h, "pm_brk", &pv) == ESP_OK && pv >= 1 && pv <= 60) s_cfg.pomo_break_min = pv;
        if (nvs_get_u8(h, "pm_long", &pv) == ESP_OK && pv >= 1 && pv <= 120) s_cfg.pomo_long_min = pv;
        if (nvs_get_u8(h, "my_hat", &pv) == ESP_OK && pv <= 6) s_cfg.matty_hat = pv;
        if (nvs_get_u8(h, "my_col", &pv) == ESP_OK && pv <= 6) s_cfg.matty_color = pv;
        if (nvs_get_u8(h, "my_itm", &pv) == ESP_OK && pv <= 4) s_cfg.matty_item = pv;
        if (nvs_get_u8(h, "my_snd", &pv) == ESP_OK && pv <= 3) s_cfg.matty_sound = pv;
        if (nvs_get_u8(h, "my_time", &pv) == ESP_OK && pv <= 4) s_cfg.matty_time = pv;
        if (nvs_get_u8(h, "my_wx", &pv) == ESP_OK && pv <= 6) s_cfg.matty_weather = pv;
        if (nvs_get_u8(h, "my_ev", &pv) == ESP_OK && pv <= 2) s_cfg.matty_events = pv;
        if (nvs_get_u8(h, "upd_ch", &pv) == ESP_OK && pv <= MATOS_CH_ALPHA) s_cfg.update_channel = pv;
        uint16_t u16v = 0;
        if (nvs_get_u16(h, "dsp_bat", &u16v) == ESP_OK) {
            s_cfg.display_off_bat_s = u16v > 14400 ? 14400 : u16v;
        } else {
            uint32_t leg = 0;
            if (nvs_get_u32(h, "sleep_idx", &leg) == ESP_OK && leg < 4) {
                static const uint16_t leg_sleep[4] = {60, 120, 300, 0};
                s_cfg.display_off_bat_s = leg_sleep[leg];
            }
        }
        if (nvs_get_u16(h, "off_bat", &u16v) == ESP_OK) {
            s_cfg.auto_off_bat_s = u16v > 14400 ? 14400 : u16v;
        } else {
            uint32_t leg = 0;
            if (nvs_get_u32(h, "autooff_idx", &leg) == ESP_OK && leg < 5) {
                static const uint16_t leg_off[5] = {300, 900, 1800, 3600, 0};
                s_cfg.auto_off_bat_s = leg_off[leg];
            }
        }
        if (nvs_get_u16(h, "dsp_usb", &u16v) == ESP_OK) {
            s_cfg.display_off_usb_s = u16v > 14400 ? 14400 : u16v;
        }
        if (nvs_get_u16(h, "off_usb", &u16v) == ESP_OK) {
            s_cfg.auto_off_usb_s = u16v > 14400 ? 14400 : u16v;
        }
        uint8_t cl = 100;
        if (nvs_get_u8(h, "chg_lim", &cl) == ESP_OK) {
            s_cfg.charge_limit_pct = (cl < 50) ? 50 : (cl > 100 ? 100 : cl);
        } else {
            uint32_t leg = 0;
            if (nvs_get_u32(h, "chg_idx", &leg) == ESP_OK && leg < 3) {
                static const uint8_t leg_chg[3] = {100, 80, 60};
                s_cfg.charge_limit_pct = leg_chg[leg];
            }
        }
        uint8_t bri = 80;
        if (nvs_get_u8(h, "dsp_bri", &bri) == ESP_OK) {
            s_cfg.display_brightness_pct = (bri < 10) ? 10 : (bri > 100 ? 100 : bri);
        }
        if (nvs_get_u16(h, "en_apps", &u16v) == ESP_OK) {
            s_cfg.enabled_apps = u16v & MATOS_APP_ALL;
        }
        {
            uint8_t ord[8];
            size_t ol = sizeof(ord);
            if (nvs_get_blob(h, "app_ord", ord, &ol) == ESP_OK && ol == sizeof(ord) && app_order_valid(ord)) {
                memcpy(s_cfg.app_order, ord, sizeof(ord));
            }
        }
        uint8_t we = 0;
        if (nvs_get_u8(h, "wsp_en", &we) == ESP_OK) s_cfg.wispr_enabled = (we != 0);
        load_nvs_str(h, "wsp_key", s_cfg.wispr_hotkey, sizeof(s_cfg.wispr_hotkey));
        if (s_cfg.wispr_hotkey[0] == '\0') copy_str(s_cfg.wispr_hotkey, sizeof(s_cfg.wispr_hotkey), "fn");

        if (!apply_new_fw_config) {
            // Normal reboot or code-only OTA: keep all live-pushed Wi-Fi, Clockify & Weather values from NVS
            load_nvs_str(h, "wifi_ssid", s_cfg.wifi_ssid, sizeof(s_cfg.wifi_ssid));
            load_nvs_str(h, "wifi_pass", s_cfg.wifi_password, sizeof(s_cfg.wifi_password));
            load_nvs_str(h, "wifi_list", s_cfg.wifi_list, sizeof(s_cfg.wifi_list));
            load_nvs_str(h, "clk_key", s_cfg.clockify_api_key, sizeof(s_cfg.clockify_api_key));
            load_nvs_str(h, "clk_ws", s_cfg.clockify_workspace_id, sizeof(s_cfg.clockify_workspace_id));
            load_nvs_str(h, "clk_usr", s_cfg.clockify_user_id, sizeof(s_cfg.clockify_user_id));
            load_nvs_str(h, "clk_prj", s_cfg.clockify_project_id, sizeof(s_cfg.clockify_project_id));
            load_nvs_str(h, "clk_pnm", s_cfg.clockify_project_name, sizeof(s_cfg.clockify_project_name));
            load_nvs_str(h, "clk_dsc", s_cfg.clockify_description, sizeof(s_cfg.clockify_description));
            load_nvs_str(h, "wx_loc", s_cfg.weather_location, sizeof(s_cfg.weather_location));
            load_nvs_str(h, "wx_lat", s_cfg.weather_lat, sizeof(s_cfg.weather_lat));
            load_nvs_str(h, "wx_lon", s_cfg.weather_lon, sizeof(s_cfg.weather_lon));
            load_nvs_str(h, "cfg_sha", s_cfg.config_sha, sizeof(s_cfg.config_sha));
            if (has_built_sha && strcmp(prev_fw_sha, built_sha) != 0) {
                need_record_fw_sha = true;
            }
            ESP_LOGI(TAG, "Loaded runtime config from NVS (cfg #%s, Clockify: '%s')",
                     s_cfg.config_sha, s_cfg.clockify_project_name);
        } else {
            // New OTA/Flash Deploy Config-JSON detected -> adopt it & preserve Pairing!
            copy_str(s_cfg.config_sha, sizeof(s_cfg.config_sha), built_sha);
            need_persist_fw_cfg = true;
            ESP_LOGI(TAG, "Applied updated OTA/Flash Config-JSON #%s (kept Studio pairing intact!)", built_sha);
        }
        nvs_close(h);
    } else if (has_built_sha) {
        need_record_fw_sha = true;
    }

    if (need_persist_fw_cfg) {
        matos_config_save(&s_cfg);
        need_record_fw_sha = true;
    }
    if (need_record_fw_sha && has_built_sha) {
        if (nvs_open(NVS_NS, NVS_READWRITE, &h) == ESP_OK) {
            nvs_set_str(h, "fw_cfg_sha", built_sha);
            nvs_commit(h);
            nvs_close(h);
        }
    }
}

void matos_config_get(matos_config_t *out) {
    if (s_cfg_mu) xSemaphoreTake(s_cfg_mu, portMAX_DELAY);
    *out = s_cfg;
    if (s_cfg_mu) xSemaphoreGive(s_cfg_mu);
}

static volatile uint16_t s_matty_test;
uint16_t matos_config_matty_test(void) { return s_matty_test; }

void matos_config_get_matty(uint8_t out[7]) {
    if (s_cfg_mu) xSemaphoreTake(s_cfg_mu, portMAX_DELAY);
    out[0] = s_cfg.matty_hat;
    out[1] = s_cfg.matty_color;
    out[2] = s_cfg.matty_item;
    out[3] = s_cfg.matty_sound;
    out[4] = s_cfg.matty_time;
    out[5] = s_cfg.matty_weather;
    out[6] = s_cfg.matty_events;
    if (s_cfg_mu) xSemaphoreGive(s_cfg_mu);
}

void matos_config_get_radios(bool *wifi_on_demand, bool *ble_on_demand) {
    if (s_cfg_mu) xSemaphoreTake(s_cfg_mu, portMAX_DELAY);
    if (wifi_on_demand) *wifi_on_demand = s_cfg.radio_wifi;
    if (ble_on_demand) *ble_on_demand = s_cfg.radio_ble;
    if (s_cfg_mu) xSemaphoreGive(s_cfg_mu);
}

void matos_config_set_radios(bool wifi_on_demand, bool ble_on_demand) {
    if (s_cfg_mu) xSemaphoreTake(s_cfg_mu, portMAX_DELAY);
    s_cfg.radio_wifi = wifi_on_demand;
    s_cfg.radio_ble = ble_on_demand;
    if (s_cfg_mu) xSemaphoreGive(s_cfg_mu);

    if (s_nvs_mu) xSemaphoreTake(s_nvs_mu, portMAX_DELAY);
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_u8(h, "rad_wifi", wifi_on_demand ? 1 : 0);
        nvs_set_u8(h, "rad_ble", ble_on_demand ? 1 : 0);
        nvs_commit(h);
        nvs_close(h);
    }
    if (s_nvs_mu) xSemaphoreGive(s_nvs_mu);
    ESP_LOGI(TAG, "Master radios updated: Wi-Fi=%s BLE=%s",
             wifi_on_demand ? "ON-DEMAND" : "OFF",
             ble_on_demand ? "ON-DEMAND" : "OFF");
}

// NVS reads also go through the flash driver, which disables the cache: a task whose stack lives in PSRAM would assert.
// Like the writes, the reads therefore hop to the internal-stack nv_writer task when called from such a task.
typedef struct {
    const char *key;
    void *buf;
    size_t len;
    uint32_t val;
    bool ok;
} nv_get_args_t;

static void nv_get_u32_impl(void *a) {
    nv_get_args_t *g = (nv_get_args_t *)a;
    if (s_nvs_mu) xSemaphoreTake(s_nvs_mu, portMAX_DELAY);
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) == ESP_OK) {
        uint32_t v = g->val;
        if (nvs_get_u32(h, g->key, &v) == ESP_OK) g->val = v;
        nvs_close(h);
    }
    if (s_nvs_mu) xSemaphoreGive(s_nvs_mu);
}

uint32_t matos_config_nv_get_u32(const char *key, uint32_t def) {
    nv_get_args_t a = {.key = key, .val = def};
    nv_run(nv_get_u32_impl, &a);
    return a.val;
}

static void nv_get_blob_impl(void *a) {
    nv_get_args_t *g = (nv_get_args_t *)a;
    if (s_nvs_mu) xSemaphoreTake(s_nvs_mu, portMAX_DELAY);
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) == ESP_OK) {
        size_t n = g->len;
        g->ok = (nvs_get_blob(h, g->key, g->buf, &n) == ESP_OK && n == g->len);
        nvs_close(h);
    }
    if (s_nvs_mu) xSemaphoreGive(s_nvs_mu);
}

bool matos_config_nv_get_blob(const char *key, void *buf, size_t len) {
    nv_get_args_t a = {.key = key, .buf = buf, .len = len, .ok = false};
    nv_run(nv_get_blob_impl, &a);
    return a.ok;
}

typedef struct {
    const char *key;
    const void *buf;
    size_t len;
    uint32_t val;
} nv_set_args_t;

static void nv_set_blob_impl(void *a) {
    const char *key = ((nv_set_args_t *)a)->key;
    const void *buf = ((nv_set_args_t *)a)->buf;
    size_t len = ((nv_set_args_t *)a)->len;
    if (s_nvs_mu) xSemaphoreTake(s_nvs_mu, portMAX_DELAY);
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_blob(h, key, buf, len);
        nvs_commit(h);
        nvs_close(h);
    }
    if (s_nvs_mu) xSemaphoreGive(s_nvs_mu);
}

void matos_config_nv_set_blob(const char *key, const void *buf, size_t len) {
    nv_set_args_t a = {.key = key, .buf = buf, .len = len};
    nv_run(nv_set_blob_impl, &a);
}

static void nv_set_u32_impl(void *a) {
    const char *key = ((nv_set_args_t *)a)->key;
    uint32_t val = ((nv_set_args_t *)a)->val;
    if (s_nvs_mu) xSemaphoreTake(s_nvs_mu, portMAX_DELAY);
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_u32(h, key, val);
        nvs_commit(h);
        nvs_close(h);
    }
    if (s_nvs_mu) xSemaphoreGive(s_nvs_mu);
}

void matos_config_nv_set_u32(const char *key, uint32_t val) {
    nv_set_args_t a = {.key = key, .val = val};
    nv_run(nv_set_u32_impl, &a);
}

void matos_config_get_display_opts(bool *shake_wake, bool *clockify_keep_awake) {
    if (s_cfg_mu) xSemaphoreTake(s_cfg_mu, portMAX_DELAY);
    if (shake_wake) *shake_wake = s_cfg.shake_wake;
    if (clockify_keep_awake) *clockify_keep_awake = s_cfg.clockify_keep_awake;
    if (s_cfg_mu) xSemaphoreGive(s_cfg_mu);
}

void matos_config_set_display_opts(bool shake_wake, bool clockify_keep_awake) {
    matos_config_t *c = calloc(1, sizeof(matos_config_t));
    if (!c) return;
    matos_config_get(c);
    c->shake_wake = shake_wake;
    c->clockify_keep_awake = clockify_keep_awake;
    matos_config_save(c);
    free(c);
}

void matos_config_get_power(matos_power_cfg_t *out) {
    if (!out) return;
    if (s_cfg_mu) xSemaphoreTake(s_cfg_mu, portMAX_DELAY);
    out->display_off_bat_s = s_cfg.display_off_bat_s;
    out->auto_off_bat_s = s_cfg.auto_off_bat_s;
    out->display_off_usb_s = s_cfg.display_off_usb_s;
    out->auto_off_usb_s = s_cfg.auto_off_usb_s;
    out->charge_limit_pct = s_cfg.charge_limit_pct;
    out->display_brightness_pct = s_cfg.display_brightness_pct;
    out->shake_wake = s_cfg.shake_wake;
    out->clockify_keep_awake = s_cfg.clockify_keep_awake;
    if (s_cfg_mu) xSemaphoreGive(s_cfg_mu);
}

void matos_config_set_power(const matos_power_cfg_t *in) {
    if (!in) return;
    matos_config_t *c = calloc(1, sizeof(matos_config_t));
    if (!c) return;
    matos_config_get(c);
    c->display_off_bat_s = in->display_off_bat_s > 14400 ? 14400 : in->display_off_bat_s;
    c->auto_off_bat_s = in->auto_off_bat_s > 14400 ? 14400 : in->auto_off_bat_s;
    c->display_off_usb_s = in->display_off_usb_s > 14400 ? 14400 : in->display_off_usb_s;
    c->auto_off_usb_s = in->auto_off_usb_s > 14400 ? 14400 : in->auto_off_usb_s;
    c->charge_limit_pct = (in->charge_limit_pct < 50) ? 50 : (in->charge_limit_pct > 100 ? 100 : in->charge_limit_pct);
    c->display_brightness_pct = (in->display_brightness_pct < 10) ? 10 : (in->display_brightness_pct > 100 ? 100 : in->display_brightness_pct);
    c->shake_wake = in->shake_wake;
    c->clockify_keep_awake = in->clockify_keep_awake;
    matos_config_save(c);
    free(c);
}

void matos_config_get_app_order(uint8_t out[8]) {
    if (s_cfg_mu) xSemaphoreTake(s_cfg_mu, portMAX_DELAY);
    memcpy(out, s_cfg.app_order, 8);
    if (s_cfg_mu) xSemaphoreGive(s_cfg_mu);
}

uint16_t matos_config_get_enabled_apps(void) {
    uint16_t mask = MATOS_APP_ALL;
    if (s_cfg_mu) xSemaphoreTake(s_cfg_mu, portMAX_DELAY);
    mask = s_cfg.enabled_apps & MATOS_APP_ALL;
    if (s_cfg_mu) xSemaphoreGive(s_cfg_mu);
    return mask;
}

// Several Companions (e.g. the web app and local development) can be paired at once: a new pairing token becomes the
// current one and the previous one moves to pair_tokens_old (max 3 kept). An empty token unpairs all of them.
static void rotate_pair_tokens_locked(const char *prev_tok, const char *prev_old) {
    if (!s_cfg.pair_token[0]) {
        s_cfg.pair_tokens_old[0] = '\0';
        return;
    }
    if (strcmp(prev_tok, s_cfg.pair_token) == 0) {
        snprintf(s_cfg.pair_tokens_old, sizeof(s_cfg.pair_tokens_old), "%s", prev_old);
        return;
    }
    char list[sizeof(s_cfg.pair_tokens_old)] = "";
    int kept = 0;
    char src[sizeof(s_cfg.pair_tokens_old) + sizeof(s_cfg.pair_token) + 2];
    snprintf(src, sizeof(src), "%s,%s", prev_tok, prev_old);
    for (char *save = NULL, *t = strtok_r(src, ",", &save); t && kept < 3; t = strtok_r(NULL, ",", &save)) {
        if (!*t || strcmp(t, s_cfg.pair_token) == 0 || strstr(list, t)) continue;
        if (strlen(list) + strlen(t) + 2 > sizeof(list)) break;
        if (kept++) strcat(list, ",");
        strcat(list, t);
    }
    snprintf(s_cfg.pair_tokens_old, sizeof(s_cfg.pair_tokens_old), "%s", list);
}

static esp_err_t config_save_impl(const matos_config_t *cfg) {
    if (s_cfg_mu) xSemaphoreTake(s_cfg_mu, portMAX_DELAY);
    char prev_tok[sizeof(s_cfg.pair_token)];
    char prev_old[sizeof(s_cfg.pair_tokens_old)];
    snprintf(prev_tok, sizeof(prev_tok), "%s", s_cfg.pair_token);
    snprintf(prev_old, sizeof(prev_old), "%s", s_cfg.pair_tokens_old);
    s_cfg = *cfg;
    rotate_pair_tokens_locked(prev_tok, prev_old);
    if (s_cfg_mu) xSemaphoreGive(s_cfg_mu);

    matos_config_t *snap = calloc(1, sizeof(matos_config_t));
    if (!snap) return ESP_ERR_NO_MEM;
    matos_config_get(snap);

    if (s_nvs_mu) xSemaphoreTake(s_nvs_mu, portMAX_DELAY);
    nvs_handle_t h;
    esp_err_t err = nvs_open(NVS_NS, NVS_READWRITE, &h);
    if (err != ESP_OK) {
        if (s_nvs_mu) xSemaphoreGive(s_nvs_mu);
        free(snap);
        return err;
    }

    nvs_set_str(h, "wifi_ssid", snap->wifi_ssid);
    nvs_set_str(h, "wifi_pass", snap->wifi_password);
    nvs_set_str(h, "wifi_list", snap->wifi_list);
    nvs_set_str(h, "comp_host", snap->companion_host);
    nvs_set_u16(h, "comp_port", snap->companion_port);
    nvs_set_u16(h, "comp_aud", snap->companion_audio_port);
    nvs_set_str(h, "ota_url", snap->ota_url);
    nvs_set_str(h, "pair_tok", snap->pair_token);
    nvs_set_str(h, "pair_old", snap->pair_tokens_old);
    nvs_set_str(h, "stu_nam", snap->studio_name);
    nvs_set_str(h, "clk_key", snap->clockify_api_key);
    nvs_set_str(h, "clk_ws", snap->clockify_workspace_id);
    nvs_set_str(h, "clk_usr", snap->clockify_user_id);
    nvs_set_str(h, "clk_prj", snap->clockify_project_id);
    nvs_set_str(h, "clk_pnm", snap->clockify_project_name);
    nvs_set_str(h, "clk_dsc", snap->clockify_description);
    nvs_set_str(h, "wx_loc", snap->weather_location);
    nvs_set_str(h, "wx_lat", snap->weather_lat);
    nvs_set_str(h, "wx_lon", snap->weather_lon);
    nvs_set_str(h, "cfg_sha", snap->config_sha);
    nvs_set_u8(h, "mic_mode", snap->mic_mode);
    nvs_set_u8(h, "rad_wifi", snap->radio_wifi ? 1 : 0);
    nvs_set_u8(h, "rad_ble", snap->radio_ble ? 1 : 0);
    nvs_set_u8(h, "shake_wk", snap->shake_wake ? 1 : 0);
    nvs_set_u8(h, "clk_awk", snap->clockify_keep_awake ? 1 : 0);
    nvs_set_u8(h, "clk_mrg", snap->clockify_merge_min);
    nvs_set_u8(h, "clk_rot", snap->clockify_rotate ? 1 : 0);
    nvs_set_u8(h, "pm_auto", snap->pomo_auto ? 1 : 0);
    nvs_set_u8(h, "pm_vol", snap->pomo_sound);
    nvs_set_u8(h, "pm_work", snap->pomo_work_min);
    nvs_set_u8(h, "pm_brk", snap->pomo_break_min);
    nvs_set_u8(h, "pm_long", snap->pomo_long_min);
    nvs_set_u8(h, "my_hat", snap->matty_hat);
    nvs_set_u8(h, "my_col", snap->matty_color);
    nvs_set_u8(h, "my_itm", snap->matty_item);
    nvs_set_u8(h, "my_snd", snap->matty_sound);
    nvs_set_u8(h, "my_time", snap->matty_time);
    nvs_set_u8(h, "my_wx", snap->matty_weather);
    nvs_set_u8(h, "my_ev", snap->matty_events);
    nvs_set_u8(h, "upd_ch", snap->update_channel);
    nvs_set_u16(h, "dsp_bat", snap->display_off_bat_s);
    nvs_set_u16(h, "off_bat", snap->auto_off_bat_s);
    nvs_set_u16(h, "dsp_usb", snap->display_off_usb_s);
    nvs_set_u16(h, "off_usb", snap->auto_off_usb_s);
    nvs_set_u8(h, "chg_lim", snap->charge_limit_pct);
    nvs_set_u8(h, "dsp_bri", snap->display_brightness_pct);
    nvs_set_u16(h, "en_apps", snap->enabled_apps & MATOS_APP_ALL);
    nvs_set_blob(h, "app_ord", snap->app_order, sizeof(snap->app_order));
    nvs_set_u8(h, "wsp_en", snap->wispr_enabled ? 1 : 0);
    nvs_set_str(h, "wsp_key", snap->wispr_hotkey);
    err = nvs_commit(h);
    nvs_close(h);
    if (s_nvs_mu) xSemaphoreGive(s_nvs_mu);
    ESP_LOGI(TAG, "Saved config to NVS (Clockify project: '%s')", snap->clockify_project_name);
    free(snap);
    return err;
}

typedef struct {
    const matos_config_t *cfg;
    esp_err_t err;
} nv_save_args_t;

static void nv_save_job(void *a) {
    nv_save_args_t *sa = (nv_save_args_t *)a;
    sa->err = config_save_impl(sa->cfg);
}

esp_err_t matos_config_save(const matos_config_t *cfg) {
    nv_save_args_t a = {.cfg = cfg, .err = ESP_OK};
    nv_run(nv_save_job, &a);
    return a.err;
}

// --- Lightweight HTTP & USB-C Config API on the stick (read + write) ---

static char *build_config_json(bool include_secrets) {
    matos_config_t *snap = calloc(1, sizeof(matos_config_t));
    if (!snap) return NULL;
    matos_config_get(snap);

    cJSON *root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "wifi_ssid", snap->wifi_ssid);
    if (include_secrets) {
        cJSON_AddStringToObject(root, "wifi_password", snap->wifi_password);
        cJSON_AddStringToObject(root, "wifi_list", snap->wifi_list);
        cJSON_AddStringToObject(root, "clockify_api_key", snap->clockify_api_key);
    } else {
        // Without token, expose SSIDs only (no passwords or API keys)
        cJSON *pub_arr = cJSON_CreateArray();
        cJSON *old_arr = (strlen(snap->wifi_list) >= 2) ? cJSON_Parse(snap->wifi_list) : NULL;
        if (old_arr && cJSON_IsArray(old_arr)) {
            int n = cJSON_GetArraySize(old_arr);
            for (int i = 0; i < n; i++) {
                cJSON *it = cJSON_GetArrayItem(old_arr, i);
                cJSON *s = it ? cJSON_GetObjectItem(it, "ssid") : NULL;
                if (s && cJSON_IsString(s) && strlen(s->valuestring) > 0) {
                    cJSON *o = cJSON_CreateObject();
                    cJSON_AddStringToObject(o, "ssid", s->valuestring);
                    cJSON_AddStringToObject(o, "password", "");
                    cJSON_AddItemToArray(pub_arr, o);
                }
            }
        }
        if (old_arr) cJSON_Delete(old_arr);
        char *pub_str = cJSON_PrintUnformatted(pub_arr);
        cJSON_Delete(pub_arr);
        cJSON_AddStringToObject(root, "wifi_list", pub_str ? pub_str : "[]");
        free(pub_str);
    }
    cJSON_AddStringToObject(root, "companion_host", snap->companion_host);
    cJSON_AddNumberToObject(root, "companion_port", snap->companion_port);
    cJSON_AddNumberToObject(root, "companion_audio_port", snap->companion_audio_port);
    cJSON_AddStringToObject(root, "ota_url", snap->ota_url);
    cJSON_AddBoolToObject(root, "paired", strlen(snap->pair_token) > 0);
    cJSON_AddStringToObject(root, "studio_name", snap->studio_name);
    cJSON_AddBoolToObject(root, "clockify_configured", strlen(snap->clockify_api_key) > 0);
    cJSON_AddStringToObject(root, "clockify_workspace_id", snap->clockify_workspace_id);
    cJSON_AddStringToObject(root, "clockify_user_id", snap->clockify_user_id);
    cJSON_AddStringToObject(root, "clockify_project_id", snap->clockify_project_id);
    cJSON_AddStringToObject(root, "clockify_project_name", snap->clockify_project_name);
    cJSON_AddStringToObject(root, "clockify_description", snap->clockify_description);
    cJSON_AddStringToObject(root, "weather_location", snap->weather_location);
    cJSON_AddStringToObject(root, "weather_lat", snap->weather_lat);
    cJSON_AddStringToObject(root, "weather_lon", snap->weather_lon);
    cJSON_AddStringToObject(root, "config_sha", snap->config_sha);
    cJSON_AddBoolToObject(root, "display_shake_wake", snap->shake_wake);
    cJSON_AddBoolToObject(root, "clockify_keep_awake", snap->clockify_keep_awake);
    cJSON_AddNumberToObject(root, "clockify_merge_min", snap->clockify_merge_min);
    cJSON_AddBoolToObject(root, "clockify_rotate", snap->clockify_rotate);
    cJSON_AddBoolToObject(root, "pomodoro_auto", snap->pomo_auto);
    cJSON_AddNumberToObject(root, "pomodoro_sound", snap->pomo_sound);
    cJSON_AddNumberToObject(root, "pomodoro_work_min", snap->pomo_work_min);
    cJSON_AddNumberToObject(root, "pomodoro_break_min", snap->pomo_break_min);
    cJSON_AddNumberToObject(root, "pomodoro_long_min", snap->pomo_long_min);
    cJSON_AddNumberToObject(root, "matty_hat", snap->matty_hat);
    cJSON_AddNumberToObject(root, "matty_color", snap->matty_color);
    cJSON_AddNumberToObject(root, "matty_item", snap->matty_item);
    cJSON_AddNumberToObject(root, "matty_sound", snap->matty_sound);
    cJSON_AddNumberToObject(root, "matty_time", snap->matty_time);
    cJSON_AddNumberToObject(root, "matty_weather", snap->matty_weather);
    cJSON_AddNumberToObject(root, "matty_events", snap->matty_events);
    cJSON_AddStringToObject(root, "update_channel", matos_update_channel_name(snap->update_channel));
    cJSON_AddNumberToObject(root, "display_off_bat_s", snap->display_off_bat_s);
    cJSON_AddNumberToObject(root, "auto_off_bat_s", snap->auto_off_bat_s);
    cJSON_AddNumberToObject(root, "display_off_usb_s", snap->display_off_usb_s);
    cJSON_AddNumberToObject(root, "auto_off_usb_s", snap->auto_off_usb_s);
    cJSON_AddNumberToObject(root, "charge_limit_pct", snap->charge_limit_pct);
    cJSON_AddNumberToObject(root, "display_brightness_pct", snap->display_brightness_pct);
    cJSON_AddBoolToObject(root, "radio_wifi", snap->radio_wifi);
    cJSON_AddBoolToObject(root, "radio_ble", snap->radio_ble);
    cJSON_AddBoolToObject(root, "wispr_enabled", snap->wispr_enabled);
    cJSON_AddStringToObject(root, "wispr_hotkey", snap->wispr_hotkey);
    {
        static const struct { uint16_t bit; const char *id; } app_map[] = {
            {MATOS_APP_CLOCKIFY, "clockify"},
            {MATOS_APP_WEATHER,  "weather"},
            {MATOS_APP_MIC_PTT,  "mic_ptt"},
            {MATOS_APP_IMU,      "imu"},
            {MATOS_APP_WALKIE,   "walkie"},
            {MATOS_APP_GAMES,    "games"},
            {MATOS_APP_POMODORO, "pomodoro"},
            {MATOS_APP_MATTY,    "matty"},
        };
        cJSON *arr = cJSON_CreateArray();
        for (int k = 0; k < 8; k++) { // Home order
            int b = snap->app_order[k] & 7;
            if (snap->enabled_apps & app_map[b].bit) {
                cJSON_AddItemToArray(arr, cJSON_CreateString(app_map[b].id));
            }
        }
        cJSON_AddItemToObject(root, "enabled_apps", arr);
    }
    if (s_fw_version[0]) {
        cJSON_AddStringToObject(root, "version", s_fw_version);
    }
    char dev_id[24];
    bsp_get_device_id(dev_id, sizeof(dev_id));
    cJSON_AddStringToObject(root, "device_id", dev_id);

    free(snap);
    char *json = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    return json;
}

char *matos_config_build_json(bool full) {
    return build_config_json(full);
}

static bool pair_token_ok_locked(const char *token) {
    if (!token || !token[0] || !s_cfg.pair_token[0]) return false;
    if (strcmp(token, s_cfg.pair_token) == 0) return true;
    size_t n = strlen(token);
    for (const char *p = s_cfg.pair_tokens_old; *p;) {
        size_t len = strcspn(p, ",");
        if (len == n && strncmp(p, token, n) == 0) return true;
        p += len;
        if (*p == ',') p++;
    }
    return false;
}

bool matos_config_pair_token_ok(const char *token) {
    if (s_cfg_mu) xSemaphoreTake(s_cfg_mu, portMAX_DELAY);
    bool ok = pair_token_ok_locked(token);
    if (s_cfg_mu) xSemaphoreGive(s_cfg_mu);
    return ok;
}

bool matos_config_revoke_pair_token(const char *token, int *left) {
    if (left) *left = 0;
    if (s_cfg_mu) xSemaphoreTake(s_cfg_mu, portMAX_DELAY);
    if (!pair_token_ok_locked(token)) {
        if (s_cfg_mu) xSemaphoreGive(s_cfg_mu);
        return false;
    }
    // Remaining tokens, newest first: the first becomes the current token, the rest stay in the old list
    char src[sizeof(s_cfg.pair_token) + sizeof(s_cfg.pair_tokens_old) + 2];
    snprintf(src, sizeof(src), "%s,%s", s_cfg.pair_token, s_cfg.pair_tokens_old);
    char cur[sizeof(s_cfg.pair_token)] = "";
    char rest[sizeof(s_cfg.pair_tokens_old)] = "";
    int n = 0;
    for (char *save = NULL, *t = strtok_r(src, ",", &save); t; t = strtok_r(NULL, ",", &save)) {
        if (!*t || strcmp(t, token) == 0) continue;
        if (n == 0) {
            snprintf(cur, sizeof(cur), "%s", t);
        } else if (strlen(rest) + strlen(t) + 2 <= sizeof(rest)) {
            if (rest[0]) strcat(rest, ",");
            strcat(rest, t);
        }
        n++;
    }
    // Updating s_cfg first makes config_save_impl see an unchanged current token, so it keeps `rest` as is
    snprintf(s_cfg.pair_token, sizeof(s_cfg.pair_token), "%s", cur);
    snprintf(s_cfg.pair_tokens_old, sizeof(s_cfg.pair_tokens_old), "%s", rest);
    if (s_cfg_mu) xSemaphoreGive(s_cfg_mu);

    matos_config_t *snap = calloc(1, sizeof(matos_config_t));
    if (snap) {
        matos_config_get(snap);
        matos_config_save(snap);
        free(snap);
    }
    if (left) *left = n;
    return true;
}

const char *matos_update_channel_name(uint8_t ch) {
    return ch == MATOS_CH_ALPHA ? "alpha" : ch == MATOS_CH_BETA ? "beta" : "stable";
}

uint8_t matos_config_get_update_channel(void) {
    if (s_cfg_mu) xSemaphoreTake(s_cfg_mu, portMAX_DELAY);
    uint8_t ch = s_cfg.update_channel;
    if (s_cfg_mu) xSemaphoreGive(s_cfg_mu);
    return ch;
}

void matos_config_set_update_channel(uint8_t ch) {
    if (ch > MATOS_CH_ALPHA) return;
    matos_config_t *c = heap_caps_calloc(1, sizeof(matos_config_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!c) return;
    matos_config_get(c);
    c->update_channel = ch;
    matos_config_save(c);
    free(c);
}

bool matos_config_is_paired(void) {
    if (s_cfg_mu) xSemaphoreTake(s_cfg_mu, portMAX_DELAY);
    bool paired = s_cfg.pair_token[0] != '\0';
    if (s_cfg_mu) xSemaphoreGive(s_cfg_mu);
    return paired;
}

static esp_err_t handle_get_config(httpd_req_t *req) {
    bool authed = false;
    char tok[48] = {0};
    if (httpd_req_get_hdr_value_str(req, "X-Pair-Token", tok, sizeof(tok)) == ESP_OK) {
        if (s_cfg_mu) xSemaphoreTake(s_cfg_mu, portMAX_DELAY);
        authed = pair_token_ok_locked(tok);
        if (s_cfg_mu) xSemaphoreGive(s_cfg_mu);
    }
    if (!authed) {
        matos_net_state_t ns;
        matos_wifi_get_state(&ns);
        if (strncmp(ns.ip, "10.0.2.", 7) == 0) authed = true; // Emulator localhost
    }

    char *json = build_config_json(authed);
    httpd_resp_set_type(req, "application/json");
    httpd_resp_sendstr(req, json ? json : "{}");
    free(json);
    return ESP_OK;
}

// Unauthenticated reads hide Wi-Fi passwords, so a client may echo a saved network back with an empty password.
// An empty password for an SSID the stick already knows keeps the stored password instead of wiping it.
static bool saved_wifi_password(const matos_config_t *cfg, const char *ssid, char *out, size_t out_sz) {
    if (!ssid || !ssid[0]) return false;
    bool found = false;
    cJSON *arr = (strlen(cfg->wifi_list) > 2) ? cJSON_Parse(cfg->wifi_list) : NULL;
    if (arr && cJSON_IsArray(arr)) {
        const cJSON *it;
        cJSON_ArrayForEach(it, arr) {
            const cJSON *s = cJSON_GetObjectItem(it, "ssid");
            const cJSON *p = cJSON_GetObjectItem(it, "password");
            if (cJSON_IsString(s) && strcmp(s->valuestring, ssid) == 0 && cJSON_IsString(p) && p->valuestring[0]) {
                copy_str(out, out_sz, p->valuestring);
                found = true;
                break;
            }
        }
    }
    if (arr) cJSON_Delete(arr);
    if (!found && strcmp(cfg->wifi_ssid, ssid) == 0 && cfg->wifi_password[0]) {
        copy_str(out, out_sz, cfg->wifi_password);
        found = true;
    }
    return found;
}

static void merge_wifi_list(const matos_config_t *cur, const char *incoming, char *out, size_t out_sz) {
    copy_str(out, out_sz, incoming);
    cJSON *arr = cJSON_Parse(incoming);
    if (!arr || !cJSON_IsArray(arr)) {
        if (arr) cJSON_Delete(arr);
        return;
    }
    bool changed = false;
    cJSON *it;
    cJSON_ArrayForEach(it, arr) {
        const cJSON *s = cJSON_GetObjectItem(it, "ssid");
        const cJSON *p = cJSON_GetObjectItem(it, "password");
        char pw[65];
        if (cJSON_IsString(s) && !(cJSON_IsString(p) && p->valuestring[0]) &&
            saved_wifi_password(cur, s->valuestring, pw, sizeof(pw))) {
            cJSON_DeleteItemFromObject(it, "password");
            cJSON_AddStringToObject(it, "password", pw);
            changed = true;
        }
    }
    if (changed) {
        char *merged = cJSON_PrintUnformatted(arr);
        if (merged && strlen(merged) < out_sz) copy_str(out, out_sz, merged);
        free(merged);
    }
    cJSON_Delete(arr);
}

bool matos_config_apply_json(const char *json_str, bool trusted_local) {
    if (!json_str) return false;
    cJSON *root = cJSON_Parse(json_str);
    if (!root) return false;

    const cJSON *j_cmd = cJSON_GetObjectItem(root, "cmd");
    // Universal PIN Pairing command (works over BLE, USB-C, or HTTP — always requires matching 4-digit PIN!)
    if (j_cmd && cJSON_IsString(j_cmd) && strcmp(j_cmd->valuestring, "pair") == 0) {
        const cJSON *j_code = cJSON_GetObjectItem(root, "code");
        const cJSON *j_tok  = cJSON_GetObjectItem(root, "token");
        const cJSON *j_name = cJSON_GetObjectItem(root, "studio_name");
        if (!j_name) j_name = cJSON_GetObjectItem(root, "studio");
        const cJSON *j_host = cJSON_GetObjectItem(root, "host");
        const cJSON *j_port = cJSON_GetObjectItem(root, "port");
        const cJSON *j_aud  = cJSON_GetObjectItem(root, "audio_port");
        bool ok = matos_pair_complete_with_code(
            (j_code && cJSON_IsString(j_code)) ? j_code->valuestring : "",
            (j_tok && cJSON_IsString(j_tok)) ? j_tok->valuestring : "",
            (j_name && cJSON_IsString(j_name)) ? j_name->valuestring : "MatOS Studio",
            (j_host && cJSON_IsString(j_host)) ? j_host->valuestring : "",
            (j_port && cJSON_IsNumber(j_port)) ? j_port->valueint : 8765,
            (j_aud && cJSON_IsNumber(j_aud)) ? j_aud->valueint : 8766
        );
        cJSON_Delete(root);
        return ok;
    }

    // Strict Security Check for wireless transports (Wi-Fi HTTP & BLE GATT):
    // 1. If NOT paired yet: reject wireless config writes (must pair with 4-digit PIN first! Emulator/USB-C are trusted_local).
    // 2. If paired: require exact matching 24-char secret pair_token!
    if (!trusted_local) {
        if (strlen(s_cfg.pair_token) == 0) {
            // Allow emulator localhost (10.0.2.x) to push freely in Develop; block real hardware until paired with PIN!
            matos_net_state_t ns;
            matos_wifi_get_state(&ns);
            bool is_emu = (strncmp(ns.ip, "10.0.2.", 7) == 0);
            if (!is_emu) {
                ESP_LOGW(TAG, "Rejected wireless config write: stick is not paired yet (pair with 4-digit PIN first!)");
                cJSON_Delete(root);
                return false;
            }
        } else {
            const cJSON *j_tok = cJSON_GetObjectItem(root, "pair_token");
            if (!j_tok || !cJSON_IsString(j_tok) || !matos_config_pair_token_ok(j_tok->valuestring)) {
                ESP_LOGW(TAG, "Rejected unauthorized wireless config write (missing/invalid pair_token)");
                cJSON_Delete(root);
                return false;
            }
        }
    }

    // Matty test button in Studio: a transient command, never stored
    const cJSON *j_mt = cJSON_GetObjectItem(root, "matty_test");
    if (j_mt && cJSON_IsNumber(j_mt)) {
        s_matty_test = (uint16_t)j_mt->valueint;
        cJSON_Delete(root);
        return true;
    }

    // Remote OTA trigger from MatOS Studio (works over USB-C, Wi-Fi HTTP, or BLE GATT after auth check)
    if (j_cmd && cJSON_IsString(j_cmd) && strcmp(j_cmd->valuestring, "ota") == 0) {
        const cJSON *j_url = cJSON_GetObjectItem(root, "ota_url");
        const cJSON *j_host = cJSON_GetObjectItem(root, "companion_host");
        const cJSON *j_port = cJSON_GetObjectItem(root, "companion_port");
        const char *url = (j_url && cJSON_IsString(j_url)) ? j_url->valuestring : "";
        // https:// = one-shot download (web Companion -> GitHub release asset): used for this run only, never stored,
        // so the paired LAN Studio's http:// OTA URL stays intact
        bool one_shot = strncmp(url, "https://", 8) == 0;
        if ((!one_shot && strlen(url) > 0) ||
            (j_host && cJSON_IsString(j_host) && strlen(j_host->valuestring) > 0)) {
            matos_config_t *u = calloc(1, sizeof(matos_config_t));
            if (u) {
                matos_config_get(u);
                if (!one_shot && strlen(url) > 0)
                    copy_str(u->ota_url, sizeof(u->ota_url), url);
                if (j_host && cJSON_IsString(j_host) && strlen(j_host->valuestring) > 0)
                    copy_str(u->companion_host, sizeof(u->companion_host), j_host->valuestring);
                if (j_port && cJSON_IsNumber(j_port))
                    u->companion_port = (uint16_t)j_port->valueint;
                matos_config_save(u);
                free(u);
            }
        }
        bool ok = true;
        if (one_shot) {
            ESP_LOGI(TAG, "Remote one-shot HTTPS OTA triggered by Companion");
            ok = matos_ota_trigger_url(url, true);
        } else {
            ESP_LOGI(TAG, "Remote OTA update triggered by Studio");
            matos_ota_trigger();
        }
        cJSON_Delete(root);
        return ok;
    }

    // Heap-allocate config copy: zero stack usage & thread-safe across BLE/HTTP/USB
    matos_config_t *updated = calloc(1, sizeof(matos_config_t));
    if (!updated) {
        cJSON_Delete(root);
        return false;
    }
    matos_config_get(updated);
    char new_wifi_ssid[33] = {0};
    char new_wifi_pass[65] = {0};
    bool has_wifi_change = false;
    bool has_wifi_list_replace = false;
    bool force_wifi = false;

    const cJSON *item;
    if ((item = cJSON_GetObjectItem(root, "cmd")) && cJSON_IsString(item) && strcmp(item->valuestring, "wifi") == 0) {
        force_wifi = true;
    }
    if ((item = cJSON_GetObjectItem(root, "wifi_apply")) && cJSON_IsBool(item) && cJSON_IsTrue(item)) {
        force_wifi = true;
    }
    bool wifi_replace = ((item = cJSON_GetObjectItem(root, "wifi_replace")) && cJSON_IsBool(item) && cJSON_IsTrue(item));

    const cJSON *j_wlist = cJSON_GetObjectItem(root, "wifi_list");
    const cJSON *j_ssid = cJSON_GetObjectItem(root, "wifi_ssid");
    if (!j_ssid) j_ssid = cJSON_GetObjectItem(root, "ssid");
    const cJSON *j_pass = cJSON_GetObjectItem(root, "wifi_password");
    if (!j_pass) j_pass = cJSON_GetObjectItem(root, "pass");

    if (wifi_replace || (j_wlist && cJSON_IsString(j_wlist))) {
        char pass[65] = {0};
        if (j_pass && cJSON_IsString(j_pass)) {
            copy_str(pass, sizeof(pass), j_pass->valuestring);
            const char *ssid = (j_ssid && cJSON_IsString(j_ssid)) ? j_ssid->valuestring : updated->wifi_ssid;
            if (!pass[0]) saved_wifi_password(updated, ssid, pass, sizeof(pass));
        }
        if (j_wlist && cJSON_IsString(j_wlist)) {
            char *list = calloc(1, sizeof(updated->wifi_list));
            if (list) {
                merge_wifi_list(updated, j_wlist->valuestring, list, sizeof(updated->wifi_list));
                if (strcmp(list, updated->wifi_list) != 0) {
                    has_wifi_list_replace = true;
                }
                copy_str(updated->wifi_list, sizeof(updated->wifi_list), list);
                free(list);
            }
        }
        if (j_ssid && cJSON_IsString(j_ssid)) {
            if (strcmp(j_ssid->valuestring, updated->wifi_ssid) != 0) {
                has_wifi_list_replace = true;
            }
            copy_str(updated->wifi_ssid, sizeof(updated->wifi_ssid), j_ssid->valuestring);
        }
        if (j_pass && cJSON_IsString(j_pass)) {
            if (strcmp(pass, updated->wifi_password) != 0) {
                has_wifi_list_replace = true;
            }
            copy_str(updated->wifi_password, sizeof(updated->wifi_password), pass);
        }
        if (force_wifi) {
            has_wifi_list_replace = true;
        }
    } else if (j_ssid && cJSON_IsString(j_ssid) && strlen(j_ssid->valuestring) > 0) {
        copy_str(new_wifi_ssid, sizeof(new_wifi_ssid), j_ssid->valuestring);
        if (j_pass && cJSON_IsString(j_pass) && j_pass->valuestring[0]) {
            copy_str(new_wifi_pass, sizeof(new_wifi_pass), j_pass->valuestring);
        } else if (!saved_wifi_password(updated, new_wifi_ssid, new_wifi_pass, sizeof(new_wifi_pass))) {
            new_wifi_pass[0] = '\0';
        }
        if (force_wifi || strcmp(new_wifi_ssid, updated->wifi_ssid) != 0 || strcmp(new_wifi_pass, updated->wifi_password) != 0) {
            has_wifi_change = true;
        }
        copy_str(updated->wifi_ssid, sizeof(updated->wifi_ssid), new_wifi_ssid);
        copy_str(updated->wifi_password, sizeof(updated->wifi_password), new_wifi_pass);
    }

    if ((item = cJSON_GetObjectItem(root, "companion_host")) && cJSON_IsString(item))
        copy_str(updated->companion_host, sizeof(updated->companion_host), item->valuestring);
    if ((item = cJSON_GetObjectItem(root, "companion_port")) && cJSON_IsNumber(item))
        updated->companion_port = (uint16_t)item->valueint;
    if ((item = cJSON_GetObjectItem(root, "companion_audio_port")) && cJSON_IsNumber(item))
        updated->companion_audio_port = (uint16_t)item->valueint;
    if ((item = cJSON_GetObjectItem(root, "ota_url")) && cJSON_IsString(item))
        copy_str(updated->ota_url, sizeof(updated->ota_url), item->valuestring);
    if ((item = cJSON_GetObjectItem(root, "pair_token")) && cJSON_IsString(item))
        copy_str(updated->pair_token, sizeof(updated->pair_token), item->valuestring);
    if ((item = cJSON_GetObjectItem(root, "studio_name")) && cJSON_IsString(item))
        copy_str(updated->studio_name, sizeof(updated->studio_name), item->valuestring);
    if ((item = cJSON_GetObjectItem(root, "clockify_api_key")) && cJSON_IsString(item))
        copy_str(updated->clockify_api_key, sizeof(updated->clockify_api_key), item->valuestring);
    if ((item = cJSON_GetObjectItem(root, "clockify_workspace_id")) && cJSON_IsString(item))
        copy_str(updated->clockify_workspace_id, sizeof(updated->clockify_workspace_id), item->valuestring);
    if ((item = cJSON_GetObjectItem(root, "clockify_user_id")) && cJSON_IsString(item))
        copy_str(updated->clockify_user_id, sizeof(updated->clockify_user_id), item->valuestring);
    if ((item = cJSON_GetObjectItem(root, "clockify_project_id")) && cJSON_IsString(item))
        copy_str(updated->clockify_project_id, sizeof(updated->clockify_project_id), item->valuestring);
    if ((item = cJSON_GetObjectItem(root, "clockify_project_name")) && cJSON_IsString(item))
        copy_str(updated->clockify_project_name, sizeof(updated->clockify_project_name), item->valuestring);
    if ((item = cJSON_GetObjectItem(root, "clockify_description")) && cJSON_IsString(item))
        copy_str(updated->clockify_description, sizeof(updated->clockify_description), item->valuestring);
    if ((item = cJSON_GetObjectItem(root, "weather_location")) && cJSON_IsString(item))
        copy_str(updated->weather_location, sizeof(updated->weather_location), item->valuestring);
    if ((item = cJSON_GetObjectItem(root, "weather_lat")) && cJSON_IsString(item))
        copy_str(updated->weather_lat, sizeof(updated->weather_lat), item->valuestring);
    if ((item = cJSON_GetObjectItem(root, "weather_lon")) && cJSON_IsString(item))
        copy_str(updated->weather_lon, sizeof(updated->weather_lon), item->valuestring);
    if ((item = cJSON_GetObjectItem(root, "config_sha")) && cJSON_IsString(item))
        copy_str(updated->config_sha, sizeof(updated->config_sha), item->valuestring);
    bool radio_wifi_changed = false;
    bool new_radio_wifi = updated->radio_wifi;
    if ((item = cJSON_GetObjectItem(root, "display_shake_wake")) && cJSON_IsBool(item))
        updated->shake_wake = cJSON_IsTrue(item);
    if ((item = cJSON_GetObjectItem(root, "clockify_keep_awake")) && cJSON_IsBool(item))
        updated->clockify_keep_awake = cJSON_IsTrue(item);
    if ((item = cJSON_GetObjectItem(root, "wispr_enabled")) && cJSON_IsBool(item))
        updated->wispr_enabled = cJSON_IsTrue(item);
    if ((item = cJSON_GetObjectItem(root, "wispr_hotkey")) && cJSON_IsString(item) && strlen(item->valuestring) > 0)
        copy_str(updated->wispr_hotkey, sizeof(updated->wispr_hotkey), item->valuestring);
    if ((item = cJSON_GetObjectItem(root, "matty_hat")) && cJSON_IsNumber(item) && item->valueint >= 0 && item->valueint <= 6)
        updated->matty_hat = (uint8_t)item->valueint;
    if ((item = cJSON_GetObjectItem(root, "matty_color")) && cJSON_IsNumber(item) && item->valueint >= 0 && item->valueint <= 6)
        updated->matty_color = (uint8_t)item->valueint;
    if ((item = cJSON_GetObjectItem(root, "matty_item")) && cJSON_IsNumber(item) && item->valueint >= 0 && item->valueint <= 4)
        updated->matty_item = (uint8_t)item->valueint;
    if ((item = cJSON_GetObjectItem(root, "matty_sound")) && cJSON_IsNumber(item) && item->valueint >= 0 && item->valueint <= 3)
        updated->matty_sound = (uint8_t)item->valueint;
    if ((item = cJSON_GetObjectItem(root, "matty_time")) && cJSON_IsNumber(item) && item->valueint >= 0 && item->valueint <= 4)
        updated->matty_time = (uint8_t)item->valueint;
    if ((item = cJSON_GetObjectItem(root, "matty_weather")) && cJSON_IsNumber(item) && item->valueint >= 0 && item->valueint <= 6)
        updated->matty_weather = (uint8_t)item->valueint;
    if ((item = cJSON_GetObjectItem(root, "matty_events")) && cJSON_IsNumber(item) && item->valueint >= 0 && item->valueint <= 2)
        updated->matty_events = (uint8_t)item->valueint;
    if ((item = cJSON_GetObjectItem(root, "update_channel")) && cJSON_IsString(item)) {
        if (strcmp(item->valuestring, "stable") == 0) updated->update_channel = MATOS_CH_STABLE;
        else if (strcmp(item->valuestring, "beta") == 0) updated->update_channel = MATOS_CH_BETA;
        else if (strcmp(item->valuestring, "alpha") == 0) updated->update_channel = MATOS_CH_ALPHA;
    }
    if ((item = cJSON_GetObjectItem(root, "pomodoro_auto")) && cJSON_IsBool(item)) updated->pomo_auto = cJSON_IsTrue(item);
    if ((item = cJSON_GetObjectItem(root, "pomodoro_sound"))) {
        if (cJSON_IsBool(item)) updated->pomo_sound = cJSON_IsTrue(item) ? 2 : 0;
        else if (cJSON_IsNumber(item) && item->valueint >= 0 && item->valueint <= 3) updated->pomo_sound = (uint8_t)item->valueint;
    }
    if ((item = cJSON_GetObjectItem(root, "pomodoro_work_min")) && cJSON_IsNumber(item) && item->valueint >= 1 && item->valueint <= 180)
        updated->pomo_work_min = (uint8_t)item->valueint;
    if ((item = cJSON_GetObjectItem(root, "pomodoro_break_min")) && cJSON_IsNumber(item) && item->valueint >= 1 && item->valueint <= 60)
        updated->pomo_break_min = (uint8_t)item->valueint;
    if ((item = cJSON_GetObjectItem(root, "pomodoro_long_min")) && cJSON_IsNumber(item) && item->valueint >= 1 && item->valueint <= 120)
        updated->pomo_long_min = (uint8_t)item->valueint;
    if ((item = cJSON_GetObjectItem(root, "clockify_rotate")) && cJSON_IsBool(item)) updated->clockify_rotate = cJSON_IsTrue(item);
    if ((item = cJSON_GetObjectItem(root, "clockify_merge_min")) && cJSON_IsNumber(item))
        updated->clockify_merge_min = (uint8_t)(item->valueint < 0 ? 0 : (item->valueint > 60 ? 60 : item->valueint));
    if ((item = cJSON_GetObjectItem(root, "display_off_bat_s")) && cJSON_IsNumber(item))
        updated->display_off_bat_s = (uint16_t)(item->valueint < 0 ? 0 : (item->valueint > 14400 ? 14400 : item->valueint));
    if ((item = cJSON_GetObjectItem(root, "auto_off_bat_s")) && cJSON_IsNumber(item))
        updated->auto_off_bat_s = (uint16_t)(item->valueint < 0 ? 0 : (item->valueint > 14400 ? 14400 : item->valueint));
    if ((item = cJSON_GetObjectItem(root, "display_off_usb_s")) && cJSON_IsNumber(item))
        updated->display_off_usb_s = (uint16_t)(item->valueint < 0 ? 0 : (item->valueint > 14400 ? 14400 : item->valueint));
    if ((item = cJSON_GetObjectItem(root, "auto_off_usb_s")) && cJSON_IsNumber(item))
        updated->auto_off_usb_s = (uint16_t)(item->valueint < 0 ? 0 : (item->valueint > 14400 ? 14400 : item->valueint));
    if ((item = cJSON_GetObjectItem(root, "charge_limit_pct")) && cJSON_IsNumber(item))
        updated->charge_limit_pct = (uint8_t)(item->valueint < 50 ? 50 : (item->valueint > 100 ? 100 : item->valueint));
    if ((item = cJSON_GetObjectItem(root, "display_brightness_pct")) && cJSON_IsNumber(item))
        updated->display_brightness_pct = (uint8_t)(item->valueint < 10 ? 10 : (item->valueint > 100 ? 100 : item->valueint));
    if ((item = cJSON_GetObjectItem(root, "radio_wifi")) && cJSON_IsBool(item)) {
        new_radio_wifi = cJSON_IsTrue(item);
        if (new_radio_wifi != updated->radio_wifi) radio_wifi_changed = true;
        updated->radio_wifi = new_radio_wifi;
    }
    if ((item = cJSON_GetObjectItem(root, "radio_ble")) && cJSON_IsBool(item))
        updated->radio_ble = cJSON_IsTrue(item);
    if ((item = cJSON_GetObjectItem(root, "enabled_apps"))) {
        if (cJSON_IsNumber(item)) {
            updated->enabled_apps = ((uint16_t)item->valueint) & MATOS_APP_ALL;
        } else if (cJSON_IsArray(item)) {
            uint16_t m = 0;
            uint8_t ord[8];
            int on = 0;
            int n = cJSON_GetArraySize(item);
            for (int i = 0; i < n; i++) {
                cJSON *el = cJSON_GetArrayItem(item, i);
                if (!el || !cJSON_IsString(el)) continue;
                const char *s = el->valuestring;
                uint16_t before = m;
                if (strcmp(s, "clockify") == 0) m |= MATOS_APP_CLOCKIFY;
                else if (strcmp(s, "weather") == 0) m |= MATOS_APP_WEATHER;
                else if (strcmp(s, "mic_ptt") == 0) m |= MATOS_APP_MIC_PTT;
                else if (strcmp(s, "imu") == 0) m |= MATOS_APP_IMU;
                else if (strcmp(s, "walkie") == 0) m |= MATOS_APP_WALKIE;
                else if (strcmp(s, "games") == 0) m |= MATOS_APP_GAMES;
                else if (strcmp(s, "pomodoro") == 0) m |= MATOS_APP_POMODORO;
                else if (strcmp(s, "matty") == 0) m |= MATOS_APP_MATTY;
                uint16_t added = m & ~before;
                for (int b = 0; b < 8 && added; b++) {
                    if (added & (1u << b)) ord[on++] = (uint8_t)b;
                }
            }
            // Listed apps keep the given order; unlisted apps follow in their previous relative order
            for (int k = 0; k < 8; k++) {
                uint8_t b = updated->app_order[k];
                if (!(m & (1u << b))) ord[on++] = b;
            }
            if (on == 8 && app_order_valid(ord)) memcpy(updated->app_order, ord, 8);
            updated->enabled_apps = m;
        }
    }

    cJSON_Delete(root);
    matos_config_save(updated);
    free(updated);

    if (radio_wifi_changed) {
        matos_wifi_set_user_enabled(new_radio_wifi);
    }
    if (has_wifi_list_replace) {
        matos_wifi_reload_creds();
    } else if (has_wifi_change && strlen(new_wifi_ssid) > 0) {
        matos_wifi_add_and_connect(new_wifi_ssid, new_wifi_pass);
    }
    return true;
}

static esp_err_t handle_post_config(httpd_req_t *req) {
    int total = req->content_len;
    if (total <= 0 || total > 4096) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid body size");
        return ESP_FAIL;
    }
    char *buf = calloc(1, total + 1);
    if (!buf) return ESP_ERR_NO_MEM;
    int received = httpd_req_recv(req, buf, total);
    if (received <= 0) {
        free(buf);
        return ESP_FAIL;
    }

    bool ok = matos_config_apply_json(buf, false);
    free(buf);
    if (!ok) {
        httpd_resp_send_err(req, HTTPD_403_FORBIDDEN, "Unauthorized or invalid JSON");
        return ESP_FAIL;
    }

    httpd_resp_set_type(req, "application/json");
    httpd_resp_sendstr(req, "{\"ok\":true}");
    return ESP_OK;
}

static void usb_config_listener_task(void *arg) {
    // Only install USB-Serial-JTAG driver when a real USB host (SOF) is connected (safe in esp-emu & battery mode!)
    while (!usb_serial_jtag_is_connected()) {
        vTaskDelay(pdMS_TO_TICKS(2500));
    }
    usb_serial_jtag_driver_config_t ucfg = {
        .tx_buffer_size = 2048,
        .rx_buffer_size = 2048,
    };
    if (usb_serial_jtag_driver_install(&ucfg) != ESP_OK) {
        vTaskDelete(NULL);
        return;
    }
    ESP_LOGI(TAG, "USB-C Universal Config listener active (@MATOS_CFG)");

    static char line[3072];
    int pos = 0;
    uint8_t chunk[64];

    while (true) {
        int n = usb_serial_jtag_read_bytes(chunk, sizeof(chunk), pdMS_TO_TICKS(100));
        for (int i = 0; i < n; i++) {
            char c = (char)chunk[i];
            if (c == '\r') continue;
            if (c == '\n') {
                line[pos] = '\0';
                if (strncmp(line, "@MATOS_CFG ", 11) == 0) {
                    bool ok = matos_config_apply_json(line + 11, true);
                    const char *ack = ok ? "@MATOS_CFG_OK\n" : "@MATOS_CFG_ERR\n";
                    usb_serial_jtag_write_bytes(ack, strlen(ack), pdMS_TO_TICKS(200));
                    usb_serial_jtag_wait_tx_done(pdMS_TO_TICKS(200));
                    ESP_LOGI(TAG, "USB-C live config applied: %s", ok ? "OK" : "ERR");
                } else if (strcmp(line, "@MATOS_GET_CFG") == 0) {
                    char *json = build_config_json(true);
                    if (json) {
                        const char *prefix = "@MATOS_CFG_DATA ";
                        usb_serial_jtag_write_bytes(prefix, strlen(prefix), pdMS_TO_TICKS(300));
                        usb_serial_jtag_write_bytes(json, strlen(json), pdMS_TO_TICKS(500));
                        usb_serial_jtag_write_bytes("\n", 1, pdMS_TO_TICKS(200));
                        usb_serial_jtag_wait_tx_done(pdMS_TO_TICKS(300));
                        free(json);
                    }
                }
                pos = 0;
            } else if (pos < (int)sizeof(line) - 1) {
                line[pos++] = c;
            }
        }
    }
}

void matos_config_start_usb_listener(void) {
    static bool started = false;
    if (started) return;
    started = true;
    xTaskCreate(usb_config_listener_task, "matos_usb_cfg", 6144, NULL, 3, NULL);
}

bool matos_config_usb_connected(void) {
    return usb_serial_jtag_is_connected();
}

void matos_config_start_http_server(void) {
    if (s_httpd) return;
    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.server_port = 80;
    cfg.stack_size = 6144;
    if (httpd_start(&s_httpd, &cfg) == ESP_OK) {
        httpd_uri_t get_uri = {.uri = "/api/config", .method = HTTP_GET, .handler = handle_get_config};
        httpd_uri_t post_uri = {.uri = "/api/config", .method = HTTP_POST, .handler = handle_post_config};
        httpd_register_uri_handler(s_httpd, &get_uri);
        httpd_register_uri_handler(s_httpd, &post_uri);
        ESP_LOGI(TAG, "Device Config HTTP server ready on :80 (/api/config)");
    }
}
