#include "matos_http.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <time.h>
#include "cJSON.h"
#include "driver/uart.h"
#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#include "matos_config.h"
#include "matos_mic_ptt.h"
#include "matos_wifi_ota.h"

static const char *TAG = "matos_http";

static bool s_uart_rx_ready = false;
static SemaphoreHandle_t s_bridge_mu = NULL;
static uint32_t s_next_req_id = 1;

typedef struct {
    char *buf;
    int len;
    int cap;
    int retry_after;
} http_buf_t;

static esp_err_t native_http_event_cb(esp_http_client_event_t *evt) {
    http_buf_t *b = (http_buf_t *)evt->user_data;
    if (evt->event_id == HTTP_EVENT_ON_HEADER && b && evt->header_key && evt->header_value) {
        if (strcasecmp(evt->header_key, "Retry-After") == 0) b->retry_after = atoi(evt->header_value);
        if (esp_http_client_get_status_code(evt->client) == 429) {
            ESP_LOGI(TAG, "429 header %s: %.60s", evt->header_key, evt->header_value); // see what the server tells us
        }
    }
    if (evt->event_id == HTTP_EVENT_ON_DATA && b && evt->data && evt->data_len > 0) {
        int copy = evt->data_len;
        if (b->len + copy >= b->cap) {
            copy = b->cap - 1 - b->len;
        }
        if (copy > 0) {
            memcpy(b->buf + b->len, evt->data, copy);
            b->len += copy;
            b->buf[b->len] = '\0';
        }
    }
    return ESP_OK;
}

static esp_http_client_method_t parse_method(const char *m) {
    if (!m) return HTTP_METHOD_GET;
    if (strcmp(m, "POST") == 0) return HTTP_METHOD_POST;
    if (strcmp(m, "PATCH") == 0) return HTTP_METHOD_PATCH;
    if (strcmp(m, "PUT") == 0) return HTTP_METHOD_PUT;
    if (strcmp(m, "DELETE") == 0) return HTTP_METHOD_DELETE;
    return HTTP_METHOD_GET;
}

static int perform_native(const matos_http_req_t *req) {
    http_buf_t hb = {.buf = req->resp_buf, .len = 0, .cap = req->resp_cap};
    if (req->resp_buf && req->resp_cap > 0) req->resp_buf[0] = '\0';

    esp_http_client_config_t cfg = {
        .url = req->url,
        .method = parse_method(req->method),
        .timeout_ms = 12000,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .event_handler = native_http_event_cb,
        .user_data = &hb,
    };
    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    if (!client) return -1;

    esp_http_client_set_header(client, "Accept", "application/json");
    if (req->header_key && req->header_val && strlen(req->header_key) > 0) {
        esp_http_client_set_header(client, req->header_key, req->header_val);
    }
    if (req->body && strlen(req->body) > 0) {
        esp_http_client_set_header(client, "Content-Type", "application/json");
        esp_http_client_set_post_field(client, req->body, strlen(req->body));
    }

    esp_err_t err = esp_http_client_perform(client);
    int status = (err == ESP_OK) ? esp_http_client_get_status_code(client) : -1;
    if (req->out_retry_after_s) *req->out_retry_after_s = hb.retry_after;
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "HTTP perform failed: %s (errno %d, int_free=%u int_max=%u) %s", esp_err_to_name(err),
                 esp_http_client_get_errno(client), (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                 (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL), req->url);
    }
    esp_http_client_cleanup(client);
    return status;
}

static int perform_uart_bridge(const matos_http_req_t *req) {
    if (!s_bridge_mu) {
        s_bridge_mu = xSemaphoreCreateMutex();
    }
    xSemaphoreTake(s_bridge_mu, portMAX_DELAY);

    if (!s_uart_rx_ready) {
        if (!uart_is_driver_installed(UART_NUM_0)) {
            uart_driver_install(UART_NUM_0, 8192, 0, 0, NULL, 0);
        }
        s_uart_rx_ready = true;
    }
    uart_flush_input(UART_NUM_0);

    uint32_t req_id = s_next_req_id++;
    cJSON *obj = cJSON_CreateObject();
    cJSON_AddNumberToObject(obj, "id", (double)req_id);
    cJSON_AddStringToObject(obj, "method", req->method ? req->method : "GET");
    cJSON_AddStringToObject(obj, "url", req->url);

    cJSON *hdrs = cJSON_CreateObject();
    cJSON_AddStringToObject(hdrs, "Accept", "application/json");
    if (req->header_key && req->header_val && strlen(req->header_key) > 0) {
        cJSON_AddStringToObject(hdrs, req->header_key, req->header_val);
    }
    if (req->body && strlen(req->body) > 0) {
        cJSON_AddStringToObject(hdrs, "Content-Type", "application/json");
        cJSON_AddStringToObject(obj, "body", req->body);
    }
    cJSON_AddItemToObject(obj, "headers", hdrs);

    char *wire = cJSON_PrintUnformatted(obj);
    cJSON_Delete(obj);
    if (!wire) {
        xSemaphoreGive(s_bridge_mu);
        return -1;
    }

    printf("\n@MATOS_HTTP_REQ %s\n", wire);
    fflush(stdout);
    free(wire);

    // Read response line "@MATOS_HTTP_RES {...}\n" from UART0 (up to 15s timeout)
    const int line_cap = 4608;
    char *line = calloc(1, line_cap);
    if (!line) {
        xSemaphoreGive(s_bridge_mu);
        return -1;
    }

    int status = -1;
    int pos = 0;
    int64_t deadline = esp_timer_get_time() + 15000000LL;

    while (esp_timer_get_time() < deadline) {
        uint8_t ch = 0;
        int n = uart_read_bytes(UART_NUM_0, &ch, 1, pdMS_TO_TICKS(100));
        if (n <= 0) continue;

        if (ch == '\r') continue;
        if (ch == '\n') {
            line[pos] = '\0';
            if (strncmp(line, "@MATOS_HTTP_RES ", 16) == 0) {
                cJSON *res = cJSON_Parse(line + 16);
                if (res) {
                    cJSON *jid = cJSON_GetObjectItem(res, "id");
                    if (jid && cJSON_IsNumber(jid) && (uint32_t)jid->valueint == req_id) {
                        cJSON *jst = cJSON_GetObjectItem(res, "status");
                        cJSON *jep = cJSON_GetObjectItem(res, "epoch");
                        cJSON *jbd = cJSON_GetObjectItem(res, "body");
                        cJSON *jra = cJSON_GetObjectItem(res, "retry_after");
                        if (req->out_retry_after_s) *req->out_retry_after_s = (jra && cJSON_IsNumber(jra)) ? jra->valueint : 0;
                        if (jst && cJSON_IsNumber(jst)) status = jst->valueint;
                        if (req->out_epoch && jep && cJSON_IsNumber(jep)) {
                            *req->out_epoch = (int64_t)jep->valuedouble;
                        }
                        if (req->resp_buf && req->resp_cap > 0) {
                            if (jbd && cJSON_IsString(jbd)) {
                                strncpy(req->resp_buf, jbd->valuestring, req->resp_cap - 1);
                                req->resp_buf[req->resp_cap - 1] = '\0';
                            } else {
                                req->resp_buf[0] = '\0';
                            }
                        }
                        cJSON_Delete(res);
                        break;
                    }
                    cJSON_Delete(res);
                }
            }
            pos = 0;
        } else if (pos < line_cap - 1) {
            line[pos++] = (char)ch;
        }
    }

    free(line);
    xSemaphoreGive(s_bridge_mu);
    return status;
}

// Logs one request/response pair for every app (Clockify, Weather, ...). Never logs headers (API keys), bodies of
// requests or query strings; only method, host/path, status, duration and the first bytes of the response.
static void log_http_result(const matos_http_req_t *req, const char *via, int status, int64_t t0_us) {
    char path[96];
    const char *u = req->url;
    const char *scheme = strstr(u, "://");
    if (scheme) u = scheme + 3;
    size_t n = strcspn(u, "?");
    if (n >= sizeof(path)) n = sizeof(path) - 1;
    memcpy(path, u, n);
    path[n] = '\0';

    char head[96] = {0};
    if (req->resp_buf && req->resp_cap > 0) {
        size_t i = 0;
        for (; i < sizeof(head) - 1 && req->resp_buf[i]; i++) {
            char c = req->resp_buf[i];
            head[i] = (c == '\n' || c == '\r') ? ' ' : c;
        }
        head[i] = '\0';
    }
    ESP_LOGI(TAG, "HTTP %s %s -> %d (%d ms, %s) %s", req->method ? req->method : "GET", path, status,
             (int)((esp_timer_get_time() - t0_us) / 1000), via, head);
}

int matos_http_perform(const matos_http_req_t *req) {
    if (!req || !req->url) return -1;
    matos_net_state_t net;
    matos_wifi_get_state(&net);
    int64_t t0 = esp_timer_get_time();

    // 1. Inside esp-emu (10.0.2.x or MatOS-Lab), route through the zero-sudo UART0 HTTP Bridge
    if (strncmp(net.ip, "10.0.2.", 7) == 0 || strcmp(net.ssid, "MatOS-Lab") == 0) {
        int st = perform_uart_bridge(req);
        log_http_result(req, "bridge", st, t0);
        return st;
    }

    // 2. BLE Companion Proxy (preferred when connected to MatOS Studio via BLE — ZERO Wi-Fi power!)
    if (matos_ble_proxy_ready()) {
        int64_t mac_epoch = 0;
        int st = matos_ble_http_request(
            req->method, req->url, req->header_key, req->header_val,
            req->body, req->resp_buf, req->resp_cap,
            &mac_epoch, req->out_retry_after_s
        );
        if (mac_epoch > 1700000000LL) {
            if (req->out_epoch) *req->out_epoch = mac_epoch;
            // Keep stick RTC accurate even when Wi-Fi/SNTP never ran
            if (time(NULL) < 1700000000LL) {
                struct timeval tv = {.tv_sec = (time_t)mac_epoch, .tv_usec = 0};
                settimeofday(&tv, NULL);
            }
        }
        if (st != -1) {
            log_http_result(req, "ble-proxy", st, t0);
            return st;
        }
        ESP_LOGW(TAG, "BLE proxy failed (-1), falling back to on-demand Wi-Fi...");
    }

    // 3. On-Demand Wi-Fi: ensure radio is connected (without staying on permanently)
    matos_wifi_touch_demand();
    if (!net.connected) {
        matos_wifi_request();
        for (int i = 0; i < 45 && !net.connected; i++) {
            vTaskDelay(pdMS_TO_TICKS(200));
            matos_wifi_get_state(&net);
        }
        if (!net.connected) {
            log_http_result(req, "no-wifi", -1, t0);
            return -1;
        }
    }

    // TLS certificate validation needs real wall-clock time: wait for SNTP (e.g. right after boot / wake)
    for (int i = 0; i < 60 && time(NULL) < 1700000000LL; i++) {
        vTaskDelay(pdMS_TO_TICKS(100));
    }
    int status = perform_native(req);
    if (status == -1) {
        // Retry 1: quick transient retry (DNS / TLS handshake right after radio came up)
        ESP_LOGW(TAG, "HTTP %s failed (-1), retrying once", req->method ? req->method : "GET");
        vTaskDelay(pdMS_TO_TICKS(900));
        status = perform_native(req);
    }
    if (status == -1) {
        // Retry 2 (Self-Healing): recycle Wi-Fi + DHCP + DNS stack and retry cleanly!
        ESP_LOGW(TAG, "HTTP %s still -1 -> triggering Wi-Fi self-heal", req->method ? req->method : "GET");
        if (matos_wifi_self_heal("HTTP -1")) {
            status = perform_native(req);
        }
    }
    matos_wifi_touch_demand();
    log_http_result(req, "native", status, t0);
    return status;
}

static volatile bool s_sim_wake = false;

bool matos_sim_take_wake(void) {
    bool w = s_sim_wake;
    s_sim_wake = false;
    return w;
}

void matos_sim_poll(void) {
    if (!s_bridge_mu) {
        s_bridge_mu = xSemaphoreCreateMutex();
    }
    // Non-blocking lock: skip if an HTTP bridge call is currently reading UART0
    if (xSemaphoreTake(s_bridge_mu, 0) != pdTRUE) return;

    if (!s_uart_rx_ready) {
        if (!uart_is_driver_installed(UART_NUM_0)) {
            uart_driver_install(UART_NUM_0, 8192, 0, 0, NULL, 0);
        }
        s_uart_rx_ready = true;
    }

    // Large enough for a full config JSON (@MATOS_CFG ...) pushed by Studio over the emulator console
    #define SIM_LINE_CAP 3072
    static char *sim_line = NULL;
    static int sim_pos = 0;
    if (!sim_line) sim_line = calloc(1, SIM_LINE_CAP);
    if (!sim_line) {
        xSemaphoreGive(s_bridge_mu);
        return;
    }
    uint8_t ch = 0;
    while (uart_read_bytes(UART_NUM_0, &ch, 1, 0) > 0) {
        if (ch == '\r') continue;
        if (ch == '\n') {
            sim_line[sim_pos] = '\0';
            if (strncmp(sim_line, "@MATOS_SIM ", 11) == 0) {
                cJSON *obj = cJSON_Parse(sim_line + 11);
                if (obj) {
                    cJSON *jw = cJSON_GetObjectItem(obj, "wifi");
                    cJSON *jb = cJSON_GetObjectItem(obj, "ble");
                    if (jw && cJSON_IsBool(jw)) {
                        matos_wifi_set_sim_blocked(!cJSON_IsTrue(jw));
                    }
                    if (jb && cJSON_IsBool(jb)) {
                        matos_mic_set_sim_blocked(!cJSON_IsTrue(jb));
                    }
                    cJSON *jwk = cJSON_GetObjectItem(obj, "wake");
                    if (jwk && cJSON_IsTrue(jwk)) s_sim_wake = true;
                    cJSON *jss = cJSON_GetObjectItem(obj, "wifi_ssid");
                    cJSON *jsp = cJSON_GetObjectItem(obj, "wifi_password");
                    if (jss && cJSON_IsString(jss)) {
                        matos_wifi_set_sim_network(jss->valuestring,
                                                   (jsp && cJSON_IsString(jsp)) ? jsp->valuestring : "");
                    }
                    cJSON_Delete(obj);
                }
            } else if (strncmp(sim_line, "@MATOS_CFG ", 11) == 0) {
                // Same as the USB-C path: trusted local config push (no Wi-Fi / pairing needed)
                bool ok = matos_config_apply_json(sim_line + 11, true);
                printf("\n%s\n", ok ? "@MATOS_CFG_OK" : "@MATOS_CFG_ERR");
                fflush(stdout);
            } else if (strcmp(sim_line, "@MATOS_GET_CFG") == 0) {
                char *json = matos_config_build_json(true);
                printf("\n@MATOS_CFG_DATA %s\n", json ? json : "{}");
                fflush(stdout);
                free(json);
            }
            sim_pos = 0;
        } else if (sim_pos < SIM_LINE_CAP - 1) {
            sim_line[sim_pos++] = (char)ch;
        }
    }

    xSemaphoreGive(s_bridge_mu);
}
