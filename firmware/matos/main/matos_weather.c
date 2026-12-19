#include "matos_task.h"
#include "matos_weather.h"
#include "esp_heap_caps.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "cJSON.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "matos_config.h"
#include "matos_http.h"
#include "matos_mic_ptt.h"
#include "matos_wifi_ota.h"

static const char *TAG = "weather";

static matos_weather_state_t s_wx = {
    .valid = false,
    .busy = false,
    .is_day = true,
    .weather_code = 0,
    .location = "Vienna",
    .condition = "--",
    .status_msg = "Press M5 to sync",
};

static const char *wmo_to_label(int code) {
    if (code == 0) return "Clear";
    if (code <= 2) return "Partly Cloudy";
    if (code == 3) return "Overcast";
    if (code == 45 || code == 48) return "Fog";
    if ((code >= 51 && code <= 67) || (code >= 80 && code <= 82)) return "Rain";
    if ((code >= 71 && code <= 77) || code == 85 || code == 86) return "Snow";
    if (code >= 95) return "Storm";
    return "Cloudy";
}

static float json_num(const cJSON *obj, const char *key, float fallback) {
    if (!obj) return fallback;
    const cJSON *it = cJSON_GetObjectItem(obj, key);
    if (it && cJSON_IsNumber(it)) return (float)it->valuedouble;
    return fallback;
}

static float json_arr0(const cJSON *obj, const char *key, float fallback) {
    if (!obj) return fallback;
    const cJSON *arr = cJSON_GetObjectItem(obj, key);
    if (arr && cJSON_IsArray(arr) && cJSON_GetArraySize(arr) > 0) {
        const cJSON *it = cJSON_GetArrayItem(arr, 0);
        if (it && cJSON_IsNumber(it)) return (float)it->valuedouble;
    }
    return fallback;
}

static void weather_run(void) {
    s_wx.busy = true;
    matos_config_t cfg;
    matos_config_get(&cfg);
    strncpy(s_wx.location, cfg.weather_location, sizeof(s_wx.location) - 1);
    s_wx.location[sizeof(s_wx.location) - 1] = '\0';

    matos_net_state_t net;
    matos_wifi_get_state(&net);
    if (!matos_ble_proxy_ready() && !net.connected) {
        matos_wifi_request();
        snprintf(s_wx.status_msg, sizeof(s_wx.status_msg), "Wi-Fi...");
        for (int i = 0; i < 40 && !net.connected && !matos_ble_proxy_ready(); i++) {
            vTaskDelay(pdMS_TO_TICKS(200));
            matos_wifi_get_state(&net);
        }
    }

    if (!matos_ble_proxy_ready() && !net.connected) {
        snprintf(s_wx.status_msg, sizeof(s_wx.status_msg), "No Wi-Fi");
        s_wx.busy = false;
        return;
    }

    snprintf(s_wx.status_msg, sizeof(s_wx.status_msg), "Fetching...");
    const char *lat = strlen(cfg.weather_lat) > 0 ? cfg.weather_lat : "48.2082";
    const char *lon = strlen(cfg.weather_lon) > 0 ? cfg.weather_lon : "16.3738";

    char url[384];
    snprintf(url, sizeof(url),
             "https://api.open-meteo.com/v1/forecast?latitude=%s&longitude=%s"
             "&current=temperature_2m,apparent_temperature,relative_humidity_2m,weather_code,wind_speed_10m,is_day"
             "&daily=temperature_2m_max,temperature_2m_min,uv_index_max,precipitation_probability_max"
             "&forecast_days=1&timezone=auto",
             lat, lon);

    char *resp = calloc(1, 3500);
    if (resp) {
        matos_http_req_t req = {
            .method = "GET",
            .url = url,
            .resp_buf = resp,
            .resp_cap = 3500,
        };
        int code = matos_http_perform(&req);
        ESP_LOGI(TAG, "Open-Meteo (%s) -> HTTP %d", s_wx.location, code);

        if (code >= 200 && code < 300) {
            cJSON *root = cJSON_Parse(resp);
            if (root) {
                const cJSON *cur = cJSON_GetObjectItem(root, "current");
                const cJSON *day = cJSON_GetObjectItem(root, "daily");
                {
                    // Local UTC offset of the weather location (timezone=auto): lets the stick know the local time of day
                    int off = (int)json_num(root, "utc_offset_seconds", 0.0f);
                    if (matos_config_nv_get_u32("tz_off", 0) != (uint32_t)(off + 100000)) {
                        matos_config_nv_set_u32("tz_off", (uint32_t)(off + 100000));
                    }
                }
                if (cur) {
                    s_wx.temp_c = json_num(cur, "temperature_2m", 0.0f);
                    s_wx.feels_c = json_num(cur, "apparent_temperature", s_wx.temp_c);
                    s_wx.humidity_pct = (int)json_num(cur, "relative_humidity_2m", 0.0f);
                    s_wx.weather_code = (int)json_num(cur, "weather_code", 0.0f);
                    s_wx.wind_kmh = json_num(cur, "wind_speed_10m", 0.0f);
                    s_wx.is_day = json_num(cur, "is_day", 1.0f) > 0.5f;
                    strncpy(s_wx.condition, wmo_to_label(s_wx.weather_code), sizeof(s_wx.condition) - 1);
                }
                if (day) {
                    s_wx.temp_max_c = json_arr0(day, "temperature_2m_max", s_wx.temp_c);
                    s_wx.temp_min_c = json_arr0(day, "temperature_2m_min", s_wx.temp_c);
                    s_wx.uv_max = json_arr0(day, "uv_index_max", 0.0f);
                    s_wx.rain_prob_pct = (int)json_arr0(day, "precipitation_probability_max", 0.0f);
                }
                cJSON_Delete(root);
                s_wx.valid = true;
                snprintf(s_wx.status_msg, sizeof(s_wx.status_msg), "Live");
            } else {
                snprintf(s_wx.status_msg, sizeof(s_wx.status_msg), "Parse err");
            }
        } else {
            snprintf(s_wx.status_msg, sizeof(s_wx.status_msg), "HTTP %d", code);
        }
        free(resp);
    }

    s_wx.busy = false;
}

// Persistent worker with its stack in PSRAM (internal RAM is too fragmented to start 8 KB stacks on demand)
#define WX_STACK_BYTES 8192
static StaticTask_t s_wx_tcb;
static TaskHandle_t s_wx_handle = NULL;

static void weather_worker(void *arg) {
    (void)arg;
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        weather_run();
    }
}

int matos_weather_utc_offset_s(void) {
    uint32_t v = matos_config_nv_get_u32("tz_off", 0);
    return v ? (int)v - 100000 : 0;
}

void matos_weather_refresh(void) {
    if (s_wx.busy) return;
    if (!s_wx_handle) {
        s_wx_handle = matos_task_start_psram(weather_worker, "matos_wx", WX_STACK_BYTES, NULL, 5, &s_wx_tcb);
    }
    if (!s_wx_handle) {
        snprintf(s_wx.status_msg, sizeof(s_wx.status_msg), "Low memory");
        return;
    }
    s_wx.busy = true;
    xTaskNotifyGive(s_wx_handle);
}

void matos_weather_get_state(matos_weather_state_t *out) {
    matos_config_t cfg;
    matos_config_get(&cfg);
    if (strlen(cfg.weather_location) > 0) {
        strncpy(s_wx.location, cfg.weather_location, sizeof(s_wx.location) - 1);
        s_wx.location[sizeof(s_wx.location) - 1] = '\0';
    }
    *out = s_wx;
}
