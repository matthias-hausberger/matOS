#include "matos_task.h"
#include "matos_wifi_ota.h"
#include "esp_heap_caps.h"
#include "matos_walkie.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "cJSON.h"
#include "esp_crt_bundle.h"
#include "esp_event.h"
#include "esp_http_client.h"
#include "esp_https_ota.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_netif_sntp.h"
#include "esp_random.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "lwip/inet.h"
#include "lwip/sockets.h"
#include "mbedtls/sha256.h"

#include "bsp_m5sticks3.h"
#include "matos_config.h"
#include "matos_http.h"
#include "matos_mic_ptt.h"

static const char *TAG = "matos_net";

#define MAX_WIFI_NETS 6

typedef struct {
    char ssid[33];
    char password[65];
} wifi_cred_t;

static wifi_cred_t s_wifi_creds[MAX_WIFI_NETS];
static int s_wifi_count = 0;
static int s_wifi_idx = 0;
static bool s_wifi_inited = false;
static bool s_wifi_sim_blocked = false;
static bool s_wifi_user_disabled = false;
static int64_t s_wifi_last_demand_us = 0;
static int64_t s_last_self_heal_us = 0;
static SemaphoreHandle_t s_heal_mu = NULL;
static SemaphoreHandle_t s_beacon_wake_sem = NULL;

static matos_net_state_t s_net = {
    .active = false,
    .connecting = false,
    .connected = false,
    .ssid = CONFIG_MATOS_WIFI_SSID,
    .ip = "0.0.0.0",
    .ota_status = "Ready",
    .ota_detail = "",
    .ota_mode = OTA_MODE_NONE,
    .ota_progress_pct = -1,
    .ota_running = false,
};

static bool s_sntp_started = false;
static bool s_beacon_started = false;
static esp_netif_t *s_sta_netif = NULL;
static uint32_t s_subnet_bcast = 0;
static volatile int64_t s_last_studio_wifi_us = 0;
static volatile bool s_espnow_paused = false;
static volatile bool s_wifi_hold = false; // a Bluetooth update owns the shared 2.4 GHz radio
static volatile bool s_wifi_demand_while_paused = false;

static matos_pair_state_t s_pair = {
    .paired = false,
    .pairing = false,
    .studio_seen = false,
    .code = "",
    .studio_name = "",
    .studio_host = "",
    .status_msg = "Not paired",
};

static void sync_pair_state_from_config(void) {
    matos_config_t *cfg = calloc(1, sizeof(matos_config_t));
    if (!cfg) return;
    matos_config_get(cfg);
    s_pair.paired = strlen(cfg->pair_token) > 0;
    strncpy(s_pair.studio_name, cfg->studio_name, sizeof(s_pair.studio_name) - 1);
    s_pair.studio_name[sizeof(s_pair.studio_name) - 1] = '\0';
    strncpy(s_pair.studio_host, cfg->companion_host, sizeof(s_pair.studio_host) - 1);
    s_pair.studio_host[sizeof(s_pair.studio_host) - 1] = '\0';
    if (s_pair.paired && !s_pair.pairing) {
        snprintf(s_pair.status_msg, sizeof(s_pair.status_msg), "Paired");
    } else if (!s_pair.pairing) {
        snprintf(s_pair.status_msg, sizeof(s_pair.status_msg), "Not paired");
    }
    free(cfg);
}

static void apply_studio_info(const char *token, const char *studio_name, const char *host, int port, int audio_port) {
    matos_config_t *cfg = calloc(1, sizeof(matos_config_t));
    if (!cfg) return;
    matos_config_get(cfg);
    if (token && strlen(token) > 0) {
        strncpy(cfg->pair_token, token, sizeof(cfg->pair_token) - 1);
        cfg->pair_token[sizeof(cfg->pair_token) - 1] = '\0';
    }
    if (studio_name && strlen(studio_name) > 0) {
        strncpy(cfg->studio_name, studio_name, sizeof(cfg->studio_name) - 1);
        cfg->studio_name[sizeof(cfg->studio_name) - 1] = '\0';
    }
    bool lan_host = host && strlen(host) > 0;
    // Companion without a LAN host (web app over Bluetooth / USB): keep a Studio paired earlier (its token stays valid),
    // otherwise there is no Wi-Fi audio target and Push-to-Talk streams over Bluetooth.
    bool to_ble_mic = !lan_host && strlen(cfg->companion_host) == 0;
    if (lan_host) {
        strncpy(cfg->companion_host, host, sizeof(cfg->companion_host) - 1);
        cfg->companion_host[sizeof(cfg->companion_host) - 1] = '\0';
        cfg->companion_port = (port > 0) ? (uint16_t)port : 8765;
        cfg->companion_audio_port = (audio_port > 0) ? (uint16_t)audio_port : 8766;
        snprintf(cfg->ota_url, sizeof(cfg->ota_url), "http://%.48s:%u/api/ota/matos.bin",
                 cfg->companion_host, (unsigned)cfg->companion_port);
    }
    if (to_ble_mic) cfg->mic_mode = 1;
    matos_config_save(cfg);
    if (to_ble_mic) matos_mic_set_mode(MIC_MODE_BLE);
    s_pair.pairing = false;
    s_pair.paired = strlen(cfg->pair_token) > 0;
    s_pair.studio_seen = true;
    strncpy(s_pair.studio_name, cfg->studio_name, sizeof(s_pair.studio_name) - 1);
    s_pair.studio_name[sizeof(s_pair.studio_name) - 1] = '\0';
    strncpy(s_pair.studio_host, cfg->companion_host, sizeof(s_pair.studio_host) - 1);
    s_pair.studio_host[sizeof(s_pair.studio_host) - 1] = '\0';
    snprintf(s_pair.status_msg, sizeof(s_pair.status_msg), "Paired OK!");
    ESP_LOGI(TAG, "Studio paired/synced: %s (%s:%u, OTA=%s)",
             cfg->studio_name, cfg->companion_host, (unsigned)cfg->companion_port, cfg->ota_url);
    free(cfg);
}

static void clear_pairing_nvs(const char *reason) {
    matos_config_t *cfg = calloc(1, sizeof(matos_config_t));
    if (!cfg) return;
    matos_config_get(cfg);
    cfg->pair_token[0] = '\0';
    cfg->studio_name[0] = '\0';
    cfg->companion_host[0] = '\0';
    cfg->ota_url[0] = '\0';
    matos_config_save(cfg);
    free(cfg);
    s_pair.paired = false;
    s_pair.pairing = false;
    s_pair.studio_seen = false;
    s_pair.code[0] = '\0';
    s_pair.studio_name[0] = '\0';
    s_pair.studio_host[0] = '\0';
    snprintf(s_pair.status_msg, sizeof(s_pair.status_msg), "%.35s", reason ? reason : "Unpaired");
    ESP_LOGI(TAG, "Studio pairing cleared (%s)", s_pair.status_msg);
}

// The beacon task runs on a PSRAM stack, and NVS/flash writes must never run on a PSRAM stack (cache is disabled
// during the write -> assert). Studio info / unpair received there is queued and applied from the main loop.
typedef struct {
    volatile int kind; // 0 none, 1 apply info, 2 unpair
    char token[48];
    char name[32];
    char host[40];
    int port;
    int audio_port;
} pending_studio_t;
static pending_studio_t s_pend_studio;

static void queue_studio_info(const char *token, const char *name, const char *host, int port, int audio_port) {
    pending_studio_t *q = &s_pend_studio;
    snprintf(q->token, sizeof(q->token), "%s", token ? token : "");
    snprintf(q->name, sizeof(q->name), "%s", name ? name : "");
    snprintf(q->host, sizeof(q->host), "%s", host ? host : "");
    q->port = port;
    q->audio_port = audio_port;
    q->kind = 1;
}

static void send_udp_all_targets(int sock, const char *msg, int len, const char *unicast_host) {
    // 1. Global LAN broadcast
    struct sockaddr_in baddr = {0};
    baddr.sin_family = AF_INET;
    baddr.sin_port = htons(8767);
    baddr.sin_addr.s_addr = htonl(INADDR_BROADCAST);
    sendto(sock, msg, len, 0, (struct sockaddr *)&baddr, sizeof(baddr));

    // 2. Directed subnet broadcast (e.g. 192.168.1.255) for routers that filter 255.255.255.255
    if (s_subnet_bcast != 0 && s_subnet_bcast != htonl(INADDR_BROADCAST)) {
        struct sockaddr_in saddr = {0};
        saddr.sin_family = AF_INET;
        saddr.sin_port = htons(8767);
        saddr.sin_addr.s_addr = s_subnet_bcast;
        sendto(sock, msg, len, 0, (struct sockaddr *)&saddr, sizeof(saddr));
    }

    // 3. Direct unicast to known/paired Studio host
    if (unicast_host && strlen(unicast_host) > 0) {
        struct sockaddr_in uaddr = {0};
        uaddr.sin_family = AF_INET;
        uaddr.sin_port = htons(8767);
        if (inet_aton(unicast_host, &uaddr.sin_addr)) {
            sendto(sock, msg, len, 0, (struct sockaddr *)&uaddr, sizeof(uaddr));
        }
    }
}

// Studio address discovered at runtime: every Studio UDP reply carries the Mac's real LAN address as its UDP source,
// so the stick never has to trust a stored IP (stale after DHCP / network / VPN changes).
static char s_studio_ip[16] = "";
static uint16_t s_studio_port = 0;
static volatile int64_t s_studio_ip_us = 0;
#define STUDIO_IP_FRESH_US (45LL * 1000000LL)

static bool studio_discovered(char *out, size_t n, uint16_t *port, int wait_ms) {
    int64_t end_us = esp_timer_get_time() + (int64_t)wait_ms * 1000;
    while (true) {
        if (s_studio_ip[0] && esp_timer_get_time() - s_studio_ip_us < STUDIO_IP_FRESH_US) {
            snprintf(out, n, "%s", s_studio_ip);
            if (port) *port = s_studio_port ? s_studio_port : 8765;
            return true;
        }
        if (esp_timer_get_time() >= end_us || !s_net.connected) return false;
        vTaskDelay(pdMS_TO_TICKS(150));
    }
}

static void handle_studio_udp_packet(int sock, const struct sockaddr_in *from, const char *dev_id, const char *json_str) {
    cJSON *root = cJSON_Parse(json_str);
    if (!root) return;
    cJSON *cmd = cJSON_GetObjectItem(root, "cmd");
    if (!cmd || !cJSON_IsString(cmd)) {
        cJSON_Delete(root);
        return;
    }

    const char *c = cmd->valuestring;
    cJSON *j_id = cJSON_GetObjectItem(root, "id");
    if (j_id && cJSON_IsString(j_id) && strcmp(j_id->valuestring, dev_id) != 0) {
        cJSON_Delete(root);
        return;
    }
    if (from && from->sin_addr.s_addr != 0 &&
        (strcmp(c, "studio_pong") == 0 || strcmp(c, "studio_sync") == 0 || strcmp(c, "studio_seen") == 0)) {
        cJSON *jp = cJSON_GetObjectItem(root, "port");
        inet_ntoa_r(from->sin_addr, s_studio_ip, sizeof(s_studio_ip));
        s_studio_port = (jp && cJSON_IsNumber(jp) && jp->valueint > 0) ? (uint16_t)jp->valueint : 0;
        s_studio_ip_us = esp_timer_get_time();
    }

    cJSON *j_host = cJSON_GetObjectItem(root, "host");
    cJSON *j_port = cJSON_GetObjectItem(root, "port");
    cJSON *j_aud  = cJSON_GetObjectItem(root, "audio_port");
    cJSON *j_name = cJSON_GetObjectItem(root, "studio_name");
    if (!j_name) j_name = cJSON_GetObjectItem(root, "studio");
    cJSON *j_tok  = cJSON_GetObjectItem(root, "token");
    cJSON *j_code = cJSON_GetObjectItem(root, "code");

    const char *host = (j_host && cJSON_IsString(j_host)) ? j_host->valuestring : "";
    const char *sname = (j_name && cJSON_IsString(j_name)) ? j_name->valuestring : "MatOS Studio";
    const char *tok = (j_tok && cJSON_IsString(j_tok)) ? j_tok->valuestring : "";
    const char *code = (j_code && cJSON_IsString(j_code)) ? j_code->valuestring : "";
    int port = (j_port && cJSON_IsNumber(j_port)) ? j_port->valueint : 8765;
    int aud  = (j_aud  && cJSON_IsNumber(j_aud))  ? j_aud->valueint  : 8766;

    if (strcmp(c, "studio_pong") == 0) {
        s_last_studio_wifi_us = esp_timer_get_time();
    } else if (strcmp(c, "studio_seen") == 0 && s_pair.pairing) {
        s_last_studio_wifi_us = esp_timer_get_time();
        s_pair.studio_seen = true;
        strncpy(s_pair.studio_name, sname, sizeof(s_pair.studio_name) - 1);
        s_pair.studio_name[sizeof(s_pair.studio_name) - 1] = '\0';
        strncpy(s_pair.studio_host, host, sizeof(s_pair.studio_host) - 1);
        s_pair.studio_host[sizeof(s_pair.studio_host) - 1] = '\0';
        snprintf(s_pair.status_msg, sizeof(s_pair.status_msg), "Enter Code in Studio");
    } else if (strcmp(c, "pair_approved") == 0 && s_pair.pairing && strlen(tok) > 0) {
        // Security: verify the 4-digit PIN shown ONLY on this physical stick's OLED display!
        bool matched = (strcmp(code, s_pair.code) == 0);
        char ack[96];
        int an = snprintf(ack, sizeof(ack), "{\"cmd\":\"pair_ack\",\"id\":\"%s\",\"ok\":%s}",
                          dev_id, matched ? "true" : "false");
        if (sock >= 0 && from && an > 0) {
            sendto(sock, ack, an, 0, (const struct sockaddr *)from, sizeof(*from));
        }
        if (matched) {
            s_last_studio_wifi_us = esp_timer_get_time();
            queue_studio_info(tok, sname, host, port, aud);
        } else {
            ESP_LOGW(TAG, "Rejected pair_approved: wrong 4-digit pairing PIN!");
            snprintf(s_pair.status_msg, sizeof(s_pair.status_msg), "Wrong PIN!");
        }
    } else if (strcmp(c, "pair_rejected") == 0 && s_pair.pairing) {
        s_pair.pairing = false;
        s_pair.studio_seen = false;
        snprintf(s_pair.status_msg, sizeof(s_pair.status_msg), "Rejected by Studio");
    } else if (strcmp(c, "studio_sync") == 0) {
        matos_config_t *cfg = calloc(1, sizeof(matos_config_t));
        if (cfg) {
            matos_config_get(cfg);
            bool ok_sync = matos_config_pair_token_ok(tok);
            free(cfg);
            if (ok_sync) {
                s_last_studio_wifi_us = esp_timer_get_time();
                queue_studio_info(tok, sname, host, port, aud);
            }
        }
    } else if (strcmp(c, "unpair") == 0) {
        // Only a Studio holding one of this stick's pairing tokens may unpair, and only its own pairing
        if (matos_config_pair_token_ok(tok)) {
            snprintf(s_pend_studio.token, sizeof(s_pend_studio.token), "%s", tok);
            s_pend_studio.kind = 2;
        } else {
            ESP_LOGW(TAG, "Rejected unpair without the matching pairing token");
        }
    }

    cJSON_Delete(root);
}

// The beacon carries a fingerprint of the pairing token (never the token itself): enough for the
// Studio to recognise its own sticks, useless for authenticating config reads/writes.
static void pair_token_fingerprint(const char *tok, char out[17]) {
    out[0] = '\0';
    if (!tok || !tok[0]) return;
    uint8_t digest[32];
    if (mbedtls_sha256((const unsigned char *)tok, strlen(tok), digest, 0) != 0) return;
    for (int i = 0; i < 8; i++) snprintf(out + i * 2, 3, "%02x", digest[i]);
}

static void discovery_beacon_task(void *arg) {
    char dev_id[24];
    bsp_get_device_id(dev_id, sizeof(dev_id));
    int sock = -1;
    int64_t last_tx_us = 0;

    // Heap-allocate config & IO buffers so beacon task stack stays tiny & never overflows!
    matos_config_t *cfg = calloc(1, sizeof(matos_config_t));
    char *msg = calloc(1, 512);
    char *rx = calloc(1, 512);
    if (!cfg || !msg || !rx) {
        free(cfg);
        free(msg);
        free(rx);
        vTaskDelete(NULL);
        return;
    }

    while (true) {
        if (s_net.connected) {
            if (sock < 0) {
                sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
                if (sock >= 0) {
                    int bcast = 1;
                    setsockopt(sock, SOL_SOCKET, SO_BROADCAST, &bcast, sizeof(bcast));
                    struct timeval tv = {.tv_sec = 0, .tv_usec = 150000};
                    setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
                }
            }
            if (sock >= 0) {
                int64_t now_us = esp_timer_get_time();
                int64_t interval_us = s_pair.pairing ? 1500000LL : 3000000LL;
                if (now_us - last_tx_us >= interval_us) {
                    last_tx_us = now_us;
                    matos_config_get(cfg);
                    const char *fw_ver = matos_config_get_fw_version();
                    if (!fw_ver || !fw_ver[0]) fw_ver = "0.0.0";
                    int n = 0;
                    if (s_pair.pairing) {
                        // Do NOT broadcast the 4-digit code over LAN — only the person holding the stick can read it!
                        n = snprintf(
                            msg, 512,
                            "{\"cmd\":\"pair_request\",\"id\":\"%s\",\"name\":\"%s\",\"version\":\"%s\",\"ip\":\"%s\"}",
                            dev_id, dev_id, fw_ver, s_net.ip
                        );
                    } else {
                        bsp_power_data_t pwr;
                        bsp_read_power(&pwr);
                        char tok_fp[17];
                        pair_token_fingerprint(cfg->pair_token, tok_fp);
                        // Fingerprints of the other paired Companions' tokens, so each Studio still recognizes the stick
                        char old_fps[3 * 17 + 1] = "";
                        {
                            char olds[sizeof(cfg->pair_tokens_old)];
                            snprintf(olds, sizeof(olds), "%s", cfg->pair_tokens_old);
                            int k = 0;
                            for (char *sv = NULL, *t = strtok_r(olds, ",", &sv); t && k < 3; t = strtok_r(NULL, ",", &sv), k++) {
                                char fp[17];
                                pair_token_fingerprint(t, fp);
                                if (k) strcat(old_fps, ",");
                                strcat(old_fps, fp);
                            }
                        }
                        n = snprintf(
                            msg, 512,
                            "{\"id\":\"%s\",\"name\":\"%s\",\"version\":\"%s\",\"ip\":\"%s\",\"ssid\":\"%s\",\"battery_pct\":%d,\"usb\":%s,\"token_hash\":\"%s\",\"token_hashes\":\"%s\",\"studio_host\":\"%s\"}",
                            dev_id, dev_id, fw_ver, s_net.ip, s_net.ssid,
                            pwr.ok ? pwr.battery_pct : 0,
                            pwr.usb_connected ? "true" : "false",
                            tok_fp, old_fps, cfg->companion_host
                        );
                    }
                    if (n > 0) {
                        send_udp_all_targets(sock, msg, n, cfg->companion_host);
                    }
                }

                // Listen for Studio replies (studio_seen, pair_approved, studio_sync, unpair)
                struct sockaddr_in from = {0};
                socklen_t flen = sizeof(from);
                int rlen = recvfrom(sock, rx, 511, 0, (struct sockaddr *)&from, &flen);
                if (rlen > 0) {
                    rx[rlen] = '\0';
                    handle_studio_udp_packet(sock, &from, dev_id, rx);
                }
            }
        } else {
            if (sock >= 0) {
                close(sock);
                sock = -1;
            }
            if (s_beacon_wake_sem) {
                xSemaphoreTake(s_beacon_wake_sem, pdMS_TO_TICKS(5000));
            } else {
                vTaskDelay(pdMS_TO_TICKS(2500));
            }
        }
    }
}

void matos_pair_start(void) {
    uint32_t code = 1000u + (esp_random() % 9000u);
    snprintf(s_pair.code, sizeof(s_pair.code), "%04lu", (unsigned long)code);
    s_pair.pairing = true;
    s_pair.studio_seen = false;
    snprintf(s_pair.status_msg, sizeof(s_pair.status_msg), "Searching Studio...");
    matos_wifi_request();
    ESP_LOGI(TAG, "Started Studio Pairing — code=%s", s_pair.code);
}

void matos_pair_cancel(void) {
    s_pair.pairing = false;
    s_pair.studio_seen = false;
    sync_pair_state_from_config();
}

void matos_pair_unpair(void) {
    clear_pairing_nvs("Unpaired");
}

void matos_pair_get_state(matos_pair_state_t *out) {
    // A pair token written over USB-C or Bluetooth bypasses the Wi-Fi pairing flow; pick it up here
    if (!s_pair.pairing && s_pair.paired != matos_config_is_paired()) sync_pair_state_from_config();
    *out = s_pair;
}

bool matos_pair_is_active(void) {
    return s_pair.pairing;
}

bool matos_pair_verify_code(const char *code) {
    return s_pair.pairing && code && strlen(s_pair.code) == 4 && strcmp(code, s_pair.code) == 0;
}

bool matos_pair_complete_with_code(const char *code, const char *token, const char *studio_name,
                                   const char *host, int port, int audio_port) {
    if (!matos_pair_verify_code(code) || !token || strlen(token) == 0) {
        if (s_pair.pairing) {
            snprintf(s_pair.status_msg, sizeof(s_pair.status_msg), "Wrong PIN!");
        }
        return false;
    }
    apply_studio_info(token, studio_name, host, port, audio_port);
    return true;
}

static void start_beacon_once(void) {
    if (s_beacon_started) return;
    s_beacon_started = true;
    static StaticTask_t beacon_tcb;
    if (!matos_task_start_psram(discovery_beacon_task, "matos_beacon", 8192, NULL, 3, &beacon_tcb)) {
        s_beacon_started = false;
    }
}

static void start_sntp_once(void) {
    if (s_sntp_started) return;
    s_sntp_started = true;
    esp_sntp_config_t sntp_cfg = ESP_NETIF_SNTP_DEFAULT_CONFIG("pool.ntp.org");
    esp_netif_sntp_init(&sntp_cfg);
    ESP_LOGI(TAG, "SNTP time sync started (pool.ntp.org)");
}

static void set_fallback_dns(void) {
    if (!s_sta_netif) return;
    esp_netif_dns_info_t dns = {0};
    dns.ip.type = ESP_IPADDR_TYPE_V4;
    dns.ip.u_addr.ip4.addr = esp_ip4addr_aton("1.1.1.1");
    esp_netif_set_dns_info(s_sta_netif, ESP_NETIF_DNS_MAIN, &dns);
    dns.ip.u_addr.ip4.addr = esp_ip4addr_aton("8.8.8.8");
    esp_netif_set_dns_info(s_sta_netif, ESP_NETIF_DNS_BACKUP, &dns);
}

static void apply_current_wifi_cred(void) {
    if (s_wifi_count <= 0) return;
    const wifi_cred_t *c = &s_wifi_creds[s_wifi_idx % s_wifi_count];
    wifi_config_t wifi_cfg = {0};
    strncpy((char *)wifi_cfg.sta.ssid, c->ssid, sizeof(wifi_cfg.sta.ssid) - 1);
    strncpy((char *)wifi_cfg.sta.password, c->password, sizeof(wifi_cfg.sta.password) - 1);
    wifi_cfg.sta.threshold.authmode = strlen(c->password) ? WIFI_AUTH_WPA2_PSK : WIFI_AUTH_OPEN;
    // WPA2/WPA3 transition networks (e.g. mesh routers) need PMF and SAE support
    wifi_cfg.sta.pmf_cfg.capable = true;
    wifi_cfg.sta.sae_pwe_h2e = WPA3_SAE_PWE_BOTH;
    // Scan every channel and join the strongest access point of a mesh, not the first one heard
    wifi_cfg.sta.scan_method = WIFI_ALL_CHANNEL_SCAN;
    wifi_cfg.sta.sort_method = WIFI_CONNECT_AP_BY_SIGNAL;
    strncpy(s_net.ssid, c->ssid, sizeof(s_net.ssid) - 1);
    s_net.ssid[sizeof(s_net.ssid) - 1] = '\0';
    esp_wifi_set_config(WIFI_IF_STA, &wifi_cfg);
    ESP_LOGI(TAG, "Connecting to Wi-Fi [%d/%d] '%s'...", (s_wifi_idx % s_wifi_count) + 1, s_wifi_count, c->ssid);
}

static void load_wifi_creds(const matos_config_t *cfg) {
    s_wifi_count = 0;
    s_wifi_idx = 0;
    if (strlen(cfg->wifi_list) > 2) {
        cJSON *arr = cJSON_Parse(cfg->wifi_list);
        if (arr && cJSON_IsArray(arr)) {
            int n = cJSON_GetArraySize(arr);
            for (int i = 0; i < n && s_wifi_count < MAX_WIFI_NETS; i++) {
                cJSON *item = cJSON_GetArrayItem(arr, i);
                cJSON *s = item ? cJSON_GetObjectItem(item, "ssid") : NULL;
                cJSON *p = item ? cJSON_GetObjectItem(item, "password") : NULL;
                if (s && cJSON_IsString(s) && strlen(s->valuestring) > 0) {
                    strncpy(s_wifi_creds[s_wifi_count].ssid, s->valuestring, 32);
                    s_wifi_creds[s_wifi_count].ssid[32] = '\0';
                    if (p && cJSON_IsString(p)) {
                        strncpy(s_wifi_creds[s_wifi_count].password, p->valuestring, 64);
                        s_wifi_creds[s_wifi_count].password[64] = '\0';
                    } else {
                        s_wifi_creds[s_wifi_count].password[0] = '\0';
                    }
                    s_wifi_count++;
                }
            }
        }
        if (arr) cJSON_Delete(arr);
    }
    if (s_wifi_count == 0 && strlen(cfg->wifi_ssid) > 0) {
        strncpy(s_wifi_creds[0].ssid, cfg->wifi_ssid, 32);
        strncpy(s_wifi_creds[0].password, cfg->wifi_password, 64);
        s_wifi_count = 1;
    }
}

static volatile bool s_wifi_just_connected = false;
static volatile int64_t s_wifi_reconnect_at_us = 0;
static volatile uint8_t s_wifi_last_reason = 0; // set in sys_evt, logged from the main loop
static volatile bool s_wifi_reason_pending = false;
static int s_wifi_fail_count = 0;               // failed joins since the last matos_wifi_request()
#define WIFI_MAX_ROUNDS 3                       // tries per saved network before the radio gives up

static const char *wifi_reason_text(uint8_t r) {
    switch (r) {
        case WIFI_REASON_NO_AP_FOUND:
        case WIFI_REASON_NO_AP_FOUND_IN_RSSI_THRESHOLD:
            return "Network not found";
        case WIFI_REASON_NO_AP_FOUND_W_COMPATIBLE_SECURITY:
        case WIFI_REASON_NO_AP_FOUND_IN_AUTHMODE_THRESHOLD:
            return "Unsupported security";
        case WIFI_REASON_AUTH_FAIL:
        case WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT:
        case WIFI_REASON_HANDSHAKE_TIMEOUT:
        case WIFI_REASON_MIC_FAILURE:
            return "Wrong password?";
        case WIFI_REASON_ASSOC_FAIL:
        case WIFI_REASON_CONNECTION_FAIL:
        case WIFI_REASON_AUTH_EXPIRE:
        case WIFI_REASON_BEACON_TIMEOUT:
            return "Weak signal";
        default:
            return "Connect failed";
    }
}

static void wifi_event_handler(void *arg, esp_event_base_t base, int32_t id, void *data) {
    // Keep sys_evt handler ultra-lightweight (<200 B stack, zero blocking calls or task creation!)
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
        if (s_net.active) {
            s_net.connecting = true;
            esp_wifi_connect();
        }
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        s_wifi_last_reason = ((wifi_event_sta_disconnected_t *)data)->reason;
        s_wifi_reason_pending = true;
        s_net.connected = false;
        strcpy(s_net.ip, "0.0.0.0");
        if (s_net.active) {
            s_net.connecting = true;
            // Clean 2s backoff in app_main() instead of hammering esp_wifi_connect() inside sys_evt
            s_wifi_reconnect_at_us = esp_timer_get_time() + 2000000LL;
        } else {
            s_net.connecting = false;
            s_wifi_reconnect_at_us = 0;
        }
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *event = (ip_event_got_ip_t *)data;
        snprintf(s_net.ip, sizeof(s_net.ip), IPSTR, IP2STR(&event->ip_info.ip));
        s_subnet_bcast = event->ip_info.ip.addr | ~event->ip_info.netmask.addr;
        s_net.connected = true;
        s_net.connecting = false;
        s_net.wifi_err[0] = '\0';
        s_wifi_reconnect_at_us = 0;
        s_wifi_fail_count = 0;
        s_wifi_just_connected = true;
    }
}

void matos_wifi_init(void) {
    if (s_wifi_inited) return;
    s_wifi_inited = true;
    if (!s_heal_mu) s_heal_mu = xSemaphoreCreateMutex();
    if (!s_beacon_wake_sem) s_beacon_wake_sem = xSemaphoreCreateBinary();

    matos_config_t *cfg = calloc(1, sizeof(matos_config_t));
    if (cfg) {
        matos_config_get(cfg);
        load_wifi_creds(cfg);
        // Never overwrite OTA's temporary Wi-Fi wake-up with cfg->radio_wifi=false!
        if (!s_net.ota_running) {
            s_wifi_user_disabled = !cfg->radio_wifi;
        }
        free(cfg);
    }
    sync_pair_state_from_config();

    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    s_sta_netif = esp_netif_create_default_wifi_sta();

    wifi_init_config_t wcfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&wcfg));
    // Never let the Wi-Fi driver write credentials to NVS flash: callers may run on PSRAM stacks (no flash ops there)
    esp_wifi_set_storage(WIFI_STORAGE_RAM);
    ESP_ERROR_CHECK(esp_event_handler_instance_register(WIFI_EVENT, ESP_EVENT_ANY_ID, &wifi_event_handler, NULL, NULL));
    ESP_ERROR_CHECK(esp_event_handler_instance_register(IP_EVENT, IP_EVENT_STA_GOT_IP, &wifi_event_handler, NULL, NULL));
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_LOGI(TAG, "Wi-Fi initialized in On-Demand power-save mode (radio OFF until needed)");
}

void matos_wifi_touch_demand(void) {
    s_wifi_last_demand_us = esp_timer_get_time();
}

void matos_wifi_tick_idle(bool allow_sleep) {
    if (!allow_sleep || !s_net.active || s_net.ota_running || s_net.sw_checking || s_pair.pairing) return;
    // Never auto-sleep inside esp-emu virtual network (10.0.2.x / MatOS-Lab)
    if (strncmp(s_net.ip, "10.0.2.", 7) == 0 || strcmp(s_net.ssid, "MatOS-Lab") == 0) return;
    int64_t now_us = esp_timer_get_time();
    if (s_wifi_last_demand_us == 0) {
        s_wifi_last_demand_us = now_us;
        return;
    }
    if ((now_us - s_wifi_last_demand_us) >= 20000000LL) {
        ESP_LOGI(TAG, "Wi-Fi idle 20s on battery -> auto power-down (true on-demand)");
        matos_wifi_sleep();
    }
}

bool matos_wifi_self_heal(const char *reason) {
    if (s_wifi_sim_blocked || s_wifi_user_disabled) return false;
    if (strncmp(s_net.ip, "10.0.2.", 7) == 0 || strcmp(s_net.ssid, "MatOS-Lab") == 0) return s_net.connected;
    if (!s_heal_mu) s_heal_mu = xSemaphoreCreateMutex();
    xSemaphoreTake(s_heal_mu, portMAX_DELAY);

    int64_t now_us = esp_timer_get_time();
    if (s_last_self_heal_us > 0 && (now_us - s_last_self_heal_us) < 15000000LL && s_net.connected) {
        xSemaphoreGive(s_heal_mu);
        return true;
    }
    s_last_self_heal_us = now_us;
    ESP_LOGW(TAG, "Self-heal Wi-Fi stack (%s): resetting radio, DHCP & DNS...", reason ? reason : "error");

    s_net.connected = false;
    s_net.connecting = true;
    s_wifi_reconnect_at_us = 0;
    strcpy(s_net.ip, "0.0.0.0");
    esp_wifi_disconnect();
    esp_wifi_stop();
    vTaskDelay(pdMS_TO_TICKS(300));

    s_net.active = true;
    s_wifi_last_demand_us = esp_timer_get_time();
    apply_current_wifi_cred();
    if (esp_wifi_start() == ESP_OK) {
        esp_wifi_set_ps(WIFI_PS_MIN_MODEM);
    }

    bool ok = false;
    for (int i = 0; i < 45; i++) {
        if (s_net.connected) {
            ok = true;
            break;
        }
        vTaskDelay(pdMS_TO_TICKS(200));
    }
    if (ok) {
        set_fallback_dns();
        s_wifi_last_demand_us = esp_timer_get_time();
        ESP_LOGI(TAG, "Self-heal Wi-Fi succeeded (IP=%s)", s_net.ip);
    } else {
        ESP_LOGW(TAG, "Self-heal Wi-Fi did not reconnect within 9s");
    }
    xSemaphoreGive(s_heal_mu);
    return ok;
}

void matos_wifi_request(void) {
    if (!s_wifi_inited) matos_wifi_init();
    s_wifi_last_demand_us = esp_timer_get_time();
    if (s_espnow_paused && !s_wifi_sim_blocked && !s_wifi_user_disabled) {
        // Walkie relay holds the radio on RF channel 1: release it and reconnect as soon as ESP-NOW stops
        s_wifi_demand_while_paused = true;
        matos_walkie_yield_relay();
    }
    if (s_wifi_sim_blocked || s_wifi_user_disabled || s_espnow_paused || s_wifi_hold) {
        s_net.active = false;
        s_net.connecting = false;
        s_net.connected = false;
        s_wifi_reconnect_at_us = 0;
        strcpy(s_net.ip, "0.0.0.0");
        return;
    }
    if (s_net.active) return;

    matos_config_t *cfg = calloc(1, sizeof(matos_config_t));
    if (cfg) {
        matos_config_get(cfg);
        load_wifi_creds(cfg);
        // Never overwrite OTA's temporary Wi-Fi wake-up with cfg->radio_wifi=false!
        if (!s_net.ota_running) {
            s_wifi_user_disabled = !cfg->radio_wifi;
        }
        free(cfg);
    }

    s_net.active = true;
    s_net.connecting = true;
    s_net.connected = false;
    s_net.wifi_err[0] = '\0';
    s_wifi_fail_count = 0;
    s_wifi_reconnect_at_us = 0;
    apply_current_wifi_cred();
    esp_err_t err = esp_wifi_start();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_wifi_start failed: %s", esp_err_to_name(err));
        s_net.active = false;
        s_net.connecting = false;
        return;
    }
    // Modem sleep keeps Wi-Fi responsive while cutting idle radio power significantly
    esp_wifi_set_ps(WIFI_PS_MIN_MODEM);
}

void matos_wifi_sleep(void) {
    if (!s_net.active || s_net.ota_running || s_espnow_paused) return;
    ESP_LOGI(TAG, "Entering sleep -> disconnecting & powering down Wi-Fi radio");
    s_net.active = false;
    s_net.connecting = false;
    s_net.connected = false;
    s_wifi_reconnect_at_us = 0;
    s_wifi_just_connected = false;
    strcpy(s_net.ip, "0.0.0.0");
    esp_wifi_disconnect();
    esp_wifi_stop();
}

static volatile bool s_pend_wifi_apply = false;
static volatile bool s_pend_wifi_reload = false;
static char s_pend_wifi_ssid[33] = {0};
static char s_pend_wifi_pass[65] = {0};

void matos_wifi_add_and_connect(const char *ssid, const char *password) {
    if (!ssid || strlen(ssid) == 0) return;
    if (!password) password = "";
    // Queue Wi-Fi change asynchronously so BLE/HTTP callbacks NEVER overflow stack or drop responses!
    strncpy(s_pend_wifi_ssid, ssid, sizeof(s_pend_wifi_ssid) - 1);
    s_pend_wifi_ssid[sizeof(s_pend_wifi_ssid) - 1] = '\0';
    strncpy(s_pend_wifi_pass, password, sizeof(s_pend_wifi_pass) - 1);
    s_pend_wifi_pass[sizeof(s_pend_wifi_pass) - 1] = '\0';
    s_pend_wifi_apply = true;
}

void matos_wifi_reload_creds(void) {
    // Queue full Wi-Fi list reload asynchronously (exact 1:1 mirror of Studio's Wi-Fi list!)
    s_pend_wifi_apply = false;
    s_pend_wifi_reload = true;
}

void matos_wifi_poll_pending(void) {
    if (s_pend_studio.kind == 1) {
        pending_studio_t q = s_pend_studio;
        s_pend_studio.kind = 0;
        apply_studio_info(q.token, q.name, q.host, q.port, q.audio_port);
    } else if (s_pend_studio.kind == 2) {
        s_pend_studio.kind = 0;
        int left = 0;
        if (matos_config_revoke_pair_token(s_pend_studio.token, &left) && left > 0) {
            sync_pair_state_from_config();
            ESP_LOGI(TAG, "One Companion unpaired, %d pairing(s) left", left);
        } else {
            clear_pairing_nvs("Unpaired by Studio");
        }
    }
    // 1. Start network services safely on app_main() 8KB stack (never inside sys_evt!)
    if (s_wifi_just_connected) {
        s_wifi_just_connected = false;
        set_fallback_dns();
        ESP_LOGI(TAG, "Wi-Fi connected to '%s'! IP=%s (PS=MIN_MODEM)", s_net.ssid, s_net.ip);
        start_sntp_once();
        matos_config_start_http_server();
        start_beacon_once();
        if (s_beacon_wake_sem) xSemaphoreGive(s_beacon_wake_sem);
        s_wifi_last_demand_us = esp_timer_get_time();
    }

    // 1b. Reload exact full Wi-Fi list from NVS (after multi-Wi-Fi list push from Studio!)
    if (s_pend_wifi_reload) {
        s_pend_wifi_reload = false;
        s_wifi_reconnect_at_us = 0;
        s_last_studio_wifi_us = 0;
        s_wifi_fail_count = 0;
        s_net.wifi_err[0] = '\0';

        matos_config_t *cfg = calloc(1, sizeof(matos_config_t));
        if (cfg) {
            matos_config_get(cfg);
            load_wifi_creds(cfg);
            free(cfg);
        }
        s_wifi_idx = 0;
        ESP_LOGI(TAG, "Reloaded exact Wi-Fi list (%d network(s)) — reconnecting cleanly...", s_wifi_count);

        if (!s_wifi_inited) matos_wifi_init();
        if (s_wifi_count == 0) {
            // User cleared all Wi-Fi networks -> disconnect cleanly & stay offline
            s_net.active = false;
            s_net.connecting = false;
            s_net.connected = false;
            s_net.ssid[0] = '\0';
            strcpy(s_net.ip, "0.0.0.0");
            esp_wifi_disconnect();
            esp_wifi_stop();
        } else if (!s_wifi_sim_blocked && !s_wifi_user_disabled) {
            if (!s_net.active) {
                s_net.active = true;
                s_net.connecting = true;
                s_net.connected = false;
                apply_current_wifi_cred();
                esp_wifi_start();
                esp_wifi_set_ps(WIFI_PS_MIN_MODEM);
            } else {
                s_net.active = false;
                s_net.connected = false;
                strcpy(s_net.ip, "0.0.0.0");
                esp_wifi_disconnect();
                vTaskDelay(pdMS_TO_TICKS(120));
                s_net.active = true;
                s_net.connecting = true;
                apply_current_wifi_cred();
                esp_wifi_connect();
            }
        }
        return;
    }

    // 2. Apply queued live Wi-Fi credential change cleanly (no reboot!)
    if (s_pend_wifi_apply) {
        s_pend_wifi_apply = false;
        s_wifi_reconnect_at_us = 0;

        char ssid[33];
        char password[65];
        strncpy(ssid, s_pend_wifi_ssid, sizeof(ssid) - 1);
        ssid[sizeof(ssid) - 1] = '\0';
        strncpy(password, s_pend_wifi_pass, sizeof(password) - 1);
        password[sizeof(password) - 1] = '\0';
        if (strlen(ssid) > 0) {
            matos_config_t *cfg = calloc(1, sizeof(matos_config_t));
            if (cfg) {
                matos_config_get(cfg);

                // Prepend new Wi-Fi to JSON wifi_list (deduplicating same SSID, max MAX_WIFI_NETS)
                cJSON *out_arr = cJSON_CreateArray();
                cJSON *first = cJSON_CreateObject();
                cJSON_AddStringToObject(first, "ssid", ssid);
                cJSON_AddStringToObject(first, "password", password);
                cJSON_AddItemToArray(out_arr, first);

                cJSON *old_arr = (strlen(cfg->wifi_list) > 2) ? cJSON_Parse(cfg->wifi_list) : NULL;
                int added = 1;
                if (old_arr && cJSON_IsArray(old_arr)) {
                    int n = cJSON_GetArraySize(old_arr);
                    for (int i = 0; i < n && added < MAX_WIFI_NETS; i++) {
                        cJSON *item = cJSON_GetArrayItem(old_arr, i);
                        cJSON *s = item ? cJSON_GetObjectItem(item, "ssid") : NULL;
                        cJSON *p = item ? cJSON_GetObjectItem(item, "password") : NULL;
                        if (s && cJSON_IsString(s) && strlen(s->valuestring) > 0 && strcmp(s->valuestring, ssid) != 0) {
                            cJSON *dup = cJSON_CreateObject();
                            cJSON_AddStringToObject(dup, "ssid", s->valuestring);
                            cJSON_AddStringToObject(dup, "password", (p && cJSON_IsString(p)) ? p->valuestring : "");
                            cJSON_AddItemToArray(out_arr, dup);
                            added++;
                        }
                    }
                } else if (strlen(cfg->wifi_ssid) > 0 && strcmp(cfg->wifi_ssid, ssid) != 0) {
                    cJSON *prev = cJSON_CreateObject();
                    cJSON_AddStringToObject(prev, "ssid", cfg->wifi_ssid);
                    cJSON_AddStringToObject(prev, "password", cfg->wifi_password);
                    cJSON_AddItemToArray(out_arr, prev);
                }
                if (old_arr) cJSON_Delete(old_arr);

                char *serialized = cJSON_PrintUnformatted(out_arr);
                cJSON_Delete(out_arr);
                if (serialized) {
                    strncpy(cfg->wifi_list, serialized, sizeof(cfg->wifi_list) - 1);
                    cfg->wifi_list[sizeof(cfg->wifi_list) - 1] = '\0';
                    free(serialized);
                }
                strncpy(cfg->wifi_ssid, ssid, sizeof(cfg->wifi_ssid) - 1);
                cfg->wifi_ssid[sizeof(cfg->wifi_ssid) - 1] = '\0';
                strncpy(cfg->wifi_password, password, sizeof(cfg->wifi_password) - 1);
                cfg->wifi_password[sizeof(cfg->wifi_password) - 1] = '\0';
                matos_config_save(cfg);

                ESP_LOGI(TAG, "Applying new Wi-Fi '%s' smoothly (no reboot)...", ssid);
                load_wifi_creds(cfg);
                free(cfg);
                s_wifi_idx = 0;

                if (!s_wifi_inited) matos_wifi_init();
                if (!s_wifi_sim_blocked && !s_wifi_user_disabled) {
                    if (!s_net.active) {
                        s_net.active = true;
                        s_net.connecting = true;
                        s_net.connected = false;
                        apply_current_wifi_cred();
                        esp_wifi_start();
                        esp_wifi_set_ps(WIFI_PS_MIN_MODEM);
                    } else {
                        s_net.active = false;
                        s_net.connected = false;
                        strcpy(s_net.ip, "0.0.0.0");
                        esp_wifi_disconnect();
                        vTaskDelay(pdMS_TO_TICKS(120));
                        s_net.active = true;
                        s_net.connecting = true;
                        apply_current_wifi_cred();
                        esp_wifi_connect();
                    }
                }
            }
        }
        return;
    }

    // 3. Why the last join failed; after WIFI_MAX_ROUNDS rounds over all saved networks give up and power the radio
    //    down: endless retries keep the shared 2.4 GHz radio busy and make Bluetooth drop.
    if (s_wifi_reason_pending) {
        s_wifi_reason_pending = false;
        uint8_t r = s_wifi_last_reason;
        // *_LEAVE / STA_LEAVING come from our own disconnect (list reload, network switch), not a failed join
        bool self_left = (r == WIFI_REASON_AUTH_LEAVE || r == WIFI_REASON_ASSOC_LEAVE || r == WIFI_REASON_STA_LEAVING);
        if (s_net.active && !s_net.connected && s_wifi_count > 0 && !self_left) {
            s_wifi_fail_count++;
            snprintf(s_net.wifi_err, sizeof(s_net.wifi_err), "%s", wifi_reason_text(r));
            ESP_LOGW(TAG, "Wi-Fi '%s' failed: reason %u (%s), attempt %d/%d", s_net.ssid, (unsigned)r,
                     s_net.wifi_err, s_wifi_fail_count, WIFI_MAX_ROUNDS * s_wifi_count);
            if (s_wifi_fail_count >= WIFI_MAX_ROUNDS * s_wifi_count && !s_net.ota_running) {
                ESP_LOGW(TAG, "Wi-Fi: giving up for now (%s)", s_net.wifi_err);
                s_net.active = false;
                s_net.connecting = false;
                s_wifi_reconnect_at_us = 0;
                esp_wifi_disconnect();
                esp_wifi_stop();
                return;
            }
            // Leave the radio to Bluetooth for longer while a Companion is connected
            if (s_wifi_reconnect_at_us > 0 && matos_ble_is_connected()) {
                s_wifi_reconnect_at_us = esp_timer_get_time() + 5000000LL;
            }
        }
    }

    // 4. Throttled Wi-Fi reconnect on disconnect (2s backoff, safe on app_main() stack)
    if (s_wifi_reconnect_at_us > 0 && esp_timer_get_time() >= s_wifi_reconnect_at_us) {
        s_wifi_reconnect_at_us = 0;
        if (s_net.active && !s_net.connected && !s_wifi_sim_blocked && !s_wifi_user_disabled && s_wifi_count > 0) {
            if (s_wifi_count > 1) {
                s_wifi_idx = (s_wifi_idx + 1) % s_wifi_count;
                apply_current_wifi_cred();
            }
            esp_err_t err = esp_wifi_connect();
            if (err != ESP_OK) {
                ESP_LOGW(TAG, "Wi-Fi reconnect retry (%s)", esp_err_to_name(err));
                s_wifi_reconnect_at_us = esp_timer_get_time() + 3000000LL;
            }
        }
    }
}

void matos_wifi_hold_off(bool hold) {
    s_wifi_hold = hold;
    if (!hold || !s_wifi_inited) return;
    if (s_net.active || s_net.connected || s_net.connecting) {
        ESP_LOGI(TAG, "Wi-Fi off during the Bluetooth update (shared radio)");
        s_net.active = false;
        s_net.connecting = false;
        s_net.connected = false;
        s_wifi_reconnect_at_us = 0;
        strcpy(s_net.ip, "0.0.0.0");
        esp_wifi_disconnect();
        esp_wifi_stop();
    }
}

void matos_wifi_pause_for_espnow(bool pause) {
    if (pause == s_espnow_paused) return;
    s_espnow_paused = pause;
    if (!s_wifi_inited) matos_wifi_init();
    if (pause) {
        if (s_net.active || s_net.connected || s_net.connecting) {
            s_net.active = false;
            s_net.connecting = false;
            s_net.connected = false;
            s_wifi_reconnect_at_us = 0;
            strcpy(s_net.ip, "0.0.0.0");
            esp_wifi_disconnect();
        }
        esp_wifi_set_mode(WIFI_MODE_STA);
        esp_wifi_start();
        esp_wifi_set_ps(WIFI_PS_MIN_MODEM);
        // Cap TX power to 11 dBm (44 * 0.25 dBm) to save ~150mA peak current alongside speaker amp on battery
        esp_wifi_set_max_tx_power(44);
        esp_wifi_set_channel(1, WIFI_SECOND_CHAN_NONE);
        ESP_LOGI(TAG, "Wi-Fi STA paused -> RF channel 1 locked for ESP-NOW (11 dBm)");
    } else {
        esp_wifi_set_max_tx_power(78);
        esp_wifi_stop();
        ESP_LOGI(TAG, "ESP-NOW released -> Wi-Fi back to normal on-demand");
        if (s_wifi_demand_while_paused) {
            s_wifi_demand_while_paused = false;
            matos_wifi_request();
        }
    }
}

void matos_wifi_set_sim_blocked(bool blocked) {
    s_wifi_sim_blocked = blocked;
    if (blocked) {
        ESP_LOGW(TAG, "Simulated Wi-Fi OFF (Offline mode)");
        if (s_net.active) {
            s_net.active = false;
            s_net.connecting = false;
            s_net.connected = false;
            s_wifi_reconnect_at_us = 0;
            strcpy(s_net.ip, "0.0.0.0");
            esp_wifi_disconnect();
            esp_wifi_stop();
        }
    } else if (!s_wifi_user_disabled) {
        ESP_LOGI(TAG, "Simulated Wi-Fi ON -> reconnecting...");
        matos_wifi_request();
    }
}

// Emulator only: Studio tells the virtual stick which network its simulated AP offers. The real Wi-Fi list from
// the firmware defaults is replaced IN MEMORY (never saved) so the emulator never uses real credentials.
void matos_wifi_set_sim_network(const char *ssid, const char *password) {
    if (!ssid || !ssid[0]) return;
    if (!password) password = "";
    if (s_wifi_count == 1 && strcmp(s_wifi_creds[0].ssid, ssid) == 0 && strcmp(s_wifi_creds[0].password, password) == 0) {
        return; // already using this network
    }
    memset(s_wifi_creds, 0, sizeof(s_wifi_creds));
    strncpy(s_wifi_creds[0].ssid, ssid, sizeof(s_wifi_creds[0].ssid) - 1);
    strncpy(s_wifi_creds[0].password, password, sizeof(s_wifi_creds[0].password) - 1);
    s_wifi_count = 1;
    s_wifi_idx = 0;
    ESP_LOGI(TAG, "Emulator Wi-Fi set to '%s'", ssid);
    if (!s_wifi_inited) matos_wifi_init();
    if (s_wifi_sim_blocked || s_wifi_user_disabled) return;
    if (!s_net.active) {
        s_net.active = true;
        s_net.connecting = true;
        s_net.connected = false;
        apply_current_wifi_cred();
        esp_wifi_start();
        esp_wifi_set_ps(WIFI_PS_MIN_MODEM);
    } else {
        s_net.connected = false;
        s_net.connecting = true;
        strcpy(s_net.ip, "0.0.0.0");
        esp_wifi_disconnect();
        vTaskDelay(pdMS_TO_TICKS(120));
        apply_current_wifi_cred();
        esp_wifi_connect();
    }
}

void matos_wifi_set_user_enabled(bool on_demand) {
    s_wifi_user_disabled = !on_demand;
    if (!on_demand) {
        ESP_LOGI(TAG, "Wi-Fi Radio set to OFF by user -> powering down radio");
        s_last_studio_wifi_us = 0;
        if (s_net.active) {
            s_net.active = false;
            s_net.connecting = false;
            s_net.connected = false;
            s_wifi_reconnect_at_us = 0;
            strcpy(s_net.ip, "0.0.0.0");
            esp_wifi_disconnect();
            esp_wifi_stop();
        }
    } else if (!s_wifi_sim_blocked) {
        ESP_LOGI(TAG, "Wi-Fi Radio set to ON-DEMAND -> connecting...");
        matos_wifi_request();
    }
}

void matos_wifi_get_state(matos_net_state_t *out) {
    *out = s_net;
}

bool matos_studio_wifi_reachable(void) {
    if (!s_net.connected || s_last_studio_wifi_us == 0) return false;
    return (esp_timer_get_time() - s_last_studio_wifi_us) < 12000000LL;
}

// --- Software Update: ask the Companion when one is connected (Bluetooth or Studio on this LAN), else GitHub ---

#define GH_RELEASES_URL "https://api.github.com/repos/" CONFIG_MATOS_GITHUB_REPO "/releases?per_page=15"
#define GH_OTA_URL_FMT "https://github.com/" CONFIG_MATOS_GITHUB_REPO "/releases/download/%s/MatOS-m5sticks3-ota.bin"
#define GH_RELEASES_CAP (96 * 1024)
// GitHub answers release downloads with a 302 to a signed release-assets.githubusercontent.com URL of >1 KB;
// esp_http_client must fit that whole request line into its TX buffer.
#define GH_HTTP_TX_BUF 4096

static char s_sw_cur_ver[24] = "0.0.0";
// Bumped by every matos_sw_check(): a running check that sees a newer generation stops and the worker starts over
static volatile uint32_t s_sw_gen = 0;
static uint32_t s_sw_run_gen = 0;
#define SW_STALE() (s_sw_run_gen != s_sw_gen)
static char s_sw_ota_url[256] = ""; // https:// image of the version found by the last check (GitHub), if any

static void sw_status(const char *msg) {
    if (SW_STALE()) return;
    snprintf(s_net.sw_status, sizeof(s_net.sw_status), "%s", msg);
}

// Compares "X.Y.Z[-pre.release]" (leading 'v' ignored) like strcmp; a prerelease sorts before its release.
static int semver_cmp(const char *a, const char *b) {
    if (*a == 'v' || *a == 'V') a++;
    if (*b == 'v' || *b == 'V') b++;
    for (int i = 0; i < 3; i++) {
        char *ea, *eb;
        long na = strtol(a, &ea, 10), nb = strtol(b, &eb, 10);
        if (na != nb) return na < nb ? -1 : 1;
        a = (*ea == '.') ? ea + 1 : ea;
        b = (*eb == '.') ? eb + 1 : eb;
    }
    bool pa = (*a == '-'), pb = (*b == '-');
    if (pa != pb) return pa ? -1 : 1;
    if (!pa) return 0;
    a++;
    b++;
    // Prerelease identifiers, dot-separated: numeric ones compare numerically and sort before alphanumeric ones
    while (*a && *a != '+' && *b && *b != '+') {
        size_t la = strcspn(a, ".+"), lb = strcspn(b, ".+");
        bool da = la > 0 && strspn(a, "0123456789") >= la, db = lb > 0 && strspn(b, "0123456789") >= lb;
        int c;
        if (da && db) {
            long na = strtol(a, NULL, 10), nb = strtol(b, NULL, 10);
            c = (na > nb) - (na < nb);
        } else if (da != db) {
            c = da ? -1 : 1;
        } else {
            c = strncmp(a, b, la < lb ? la : lb);
            if (c == 0) c = (la > lb) - (la < lb);
        }
        if (c != 0) return c;
        a += la;
        b += lb;
        if (*a == '.') a++;
        if (*b == '.') b++;
    }
    bool ea = (!*a || *a == '+'), eb = (!*b || *b == '+');
    return (ea && eb) ? 0 : (ea ? -1 : 1);
}

// Channel of a version: no prerelease = stable, beta/rc = beta, anything else (alpha, nightly, dev) = alpha.
static uint8_t release_channel_of(const char *ver) {
    const char *pre = strchr(ver, '-');
    if (!pre) return MATOS_CH_STABLE;
    char low[24];
    size_t n = 0;
    for (pre++; *pre && *pre != '+' && n < sizeof(low) - 1; pre++) low[n++] = (char)tolower((unsigned char)*pre);
    low[n] = '\0';
    return (strstr(low, "beta") || strstr(low, "rc")) ? MATOS_CH_BETA : MATOS_CH_ALPHA;
}

// Newer in the channel, or the running build belongs to a less stable channel than the one now selected.
static bool sw_needs_change(const char *latest, const char *cur, uint8_t ch) {
    int c = semver_cmp(latest, cur);
    return c > 0 || (c != 0 && release_channel_of(cur) > ch);
}

// Brings Wi-Fi up for the check (up to 15 s for scan + DHCP; BLE coexistence slows the first connect).
static bool sw_wifi_up(void) {
    if (s_net.connected) return true;
    sw_status("Connecting Wi-Fi");
    matos_wifi_request();
    if (s_wifi_user_disabled) {
        sw_status("Wi-Fi is OFF");
        return false;
    }
    if (s_wifi_count == 0) {
        sw_status("Set Wi-Fi first!");
        return false;
    }
    // Until connected, the radio gave up (s_net.active drops after a few failed rounds) or 25 s passed
    for (int i = 0; i < 125 && !s_net.connected && s_net.active && !SW_STALE(); i++) {
        if (s_net.wifi_err[0]) {
            char msg[32];
            snprintf(msg, sizeof(msg), "Wi-Fi: %.22s", s_net.wifi_err);
            sw_status(msg);
        }
        vTaskDelay(pdMS_TO_TICKS(200));
    }
    if (!s_net.connected) {
        char msg[32];
        snprintf(msg, sizeof(msg), "Wi-Fi: %.22s", s_net.wifi_err[0] ? s_net.wifi_err : "not found");
        sw_status(msg);
        return false;
    }
    return true;
}

// Asks a Companion: over the Bluetooth proxy (host NULL: 127.0.0.1 is the Companion itself) or Studio on this LAN.
// The reply follows Studio's /api/ota/check; the web Companion adds "ota_url" (the GitHub image of that version).
static bool sw_companion_check(const matos_config_t *cfg, const char *host, uint16_t port) {
    const char *sha = strlen(cfg->config_sha) ? cfg->config_sha : CONFIG_MATOS_CONFIG_SHA;
    char url[224];
    snprintf(url, sizeof(url), "http://%s:%u/api/ota/check?v=%.20s&cfg=%.12s&channel=%s", host ? host : "127.0.0.1",
             (unsigned)port, s_sw_cur_ver, sha, matos_update_channel_name(cfg->update_channel));
    sw_status(host ? "Asking Studio" : "Asking Companion");

    char *resp = heap_caps_calloc(1, 768, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!resp) return false;
    matos_http_req_t req = {.method = "GET", .url = url, .resp_buf = resp, .resp_cap = 768};
    int status = matos_http_perform(&req);
    cJSON *root = (status == 200) ? cJSON_Parse(resp) : NULL;
    free(resp);
    ESP_LOGI(TAG, "Software Update check %s -> %d", url, status);
    if (!root) return false;
    if (SW_STALE()) {
        cJSON_Delete(root);
        return true;
    }

    cJSON *j_lv = cJSON_GetObjectItem(root, "latest_version");
    cJSON *j_vc = cJSON_GetObjectItem(root, "version_changed");
    cJSON *j_cc = cJSON_GetObjectItem(root, "config_changed");
    cJSON *j_ua = cJSON_GetObjectItem(root, "update_available");
    cJSON *j_sm = cJSON_GetObjectItem(root, "summary");
    cJSON *j_url = cJSON_GetObjectItem(root, "ota_url");
    s_net.sw_checked = true;
    s_net.sw_update_avail = cJSON_IsTrue(j_ua);
    s_net.sw_config_changed = cJSON_IsTrue(j_cc) && !cJSON_IsTrue(j_vc);
    if (cJSON_IsString(j_lv)) snprintf(s_net.sw_latest_ver, sizeof(s_net.sw_latest_ver), "%s", j_lv->valuestring);
    if (cJSON_IsString(j_url) && strncmp(j_url->valuestring, "https://", 8) == 0 &&
        strlen(j_url->valuestring) < sizeof(s_sw_ota_url)) {
        snprintf(s_sw_ota_url, sizeof(s_sw_ota_url), "%s", j_url->valuestring);
    }
    if (cJSON_IsString(j_sm) && j_sm->valuestring[0]) {
        sw_status(j_sm->valuestring);
    } else {
        sw_status(s_net.sw_update_avail ? "Update ready" : "Up to date");
    }
    cJSON_Delete(root);
    return true;
}

typedef struct {
    char *buf;
    int len;
    int cap;
} gh_buf_t;

static esp_err_t gh_http_event_cb(esp_http_client_event_t *evt) {
    gh_buf_t *b = (gh_buf_t *)evt->user_data;
    // Redirect hops deliver their (empty) bodies too: keep only the final 200 body
    if (evt->event_id == HTTP_EVENT_ON_DATA && b && evt->data_len > 0 &&
        esp_http_client_get_status_code(evt->client) == 200) {
        int n = evt->data_len;
        if (b->len + n > b->cap - 1) n = b->cap - 1 - b->len;
        if (n > 0) {
            memcpy(b->buf + b->len, evt->data, n);
            b->len += n;
            b->buf[b->len] = '\0';
        }
    }
    return ESP_OK;
}

// Newest GitHub release of the selected channel, straight over Wi-Fi (never the BLE proxy: works without Companion).
// Only the "tag_name" values of the release list are read; a list cut off at the buffer end loses old releases only.
static void sw_github_check(uint8_t ch) {
    if (!sw_wifi_up()) return;
    matos_wifi_touch_demand();
    sw_status("Checking GitHub");

    gh_buf_t b = {.buf = heap_caps_calloc(1, GH_RELEASES_CAP, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT), .cap = GH_RELEASES_CAP};
    if (!b.buf) {
        sw_status("Low memory");
        return;
    }
    esp_http_client_config_t hc = {
        .url = GH_RELEASES_URL,
        .timeout_ms = 15000,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .buffer_size_tx = GH_HTTP_TX_BUF,
        .keep_alive_enable = false,
        .event_handler = gh_http_event_cb,
        .user_data = &b,
    };
    int status = -1;
    // The first TLS session right after joining Wi-Fi often dies mid-handshake: retry transport errors
    for (int attempt = 1; attempt <= 3 && status < 0 && !SW_STALE(); attempt++) {
        if (attempt > 1) vTaskDelay(pdMS_TO_TICKS(1000));
        b.len = 0;
        b.buf[0] = '\0';
        esp_http_client_handle_t c = esp_http_client_init(&hc);
        if (!c) break;
        esp_http_client_set_header(c, "Accept", "application/vnd.github+json");
        esp_http_client_set_header(c, "User-Agent", "MatOS");
        esp_err_t err = esp_http_client_perform(c);
        status = (err == ESP_OK) ? esp_http_client_get_status_code(c) : -1;
        if (err != ESP_OK) ESP_LOGW(TAG, "GitHub release list failed (attempt %d/3): %s", attempt, esp_err_to_name(err));
        esp_http_client_cleanup(c);
    }
    matos_wifi_touch_demand();
    ESP_LOGI(TAG, "GitHub releases -> %d (%d B)", status, b.len);

    if (SW_STALE()) {
        free(b.buf);
        return;
    }
    if (status == 200) {
        char best[24] = "";
        for (const char *p = strstr(b.buf, "\"tag_name\""); p; p = strstr(p + 1, "\"tag_name\"")) {
            const char *q = p + strlen("\"tag_name\"");
            while (*q == ' ' || *q == ':') q++;
            if (*q != '"') continue;
            q++;
            size_t n = strcspn(q, "\"");
            if (n == 0 || n >= sizeof(best)) continue;
            char tag[24];
            memcpy(tag, q, n);
            tag[n] = '\0';
            if (release_channel_of(tag) > ch) continue;
            if (!best[0] || semver_cmp(tag, best) > 0) snprintf(best, sizeof(best), "%s", tag);
        }
        if (best[0]) {
            snprintf(s_net.sw_latest_ver, sizeof(s_net.sw_latest_ver), "%s", best + ((best[0] == 'v' || best[0] == 'V') ? 1 : 0));
            snprintf(s_sw_ota_url, sizeof(s_sw_ota_url), GH_OTA_URL_FMT, best);
            s_net.sw_update_avail = sw_needs_change(best, s_sw_cur_ver, ch);
            s_net.sw_checked = true;
            sw_status(s_net.sw_update_avail ? "Update ready" : "Up to date");
            ESP_LOGI(TAG, "GitHub %s: latest %s, running v%s -> %s", matos_update_channel_name(ch), best, s_sw_cur_ver,
                     s_net.sw_update_avail ? "update available" : "up to date");
        } else {
            sw_status("No release found");
        }
    } else if (status == 403 || status == 429) {
        sw_status("GitHub busy, retry");
    } else {
        char msg[24];
        snprintf(msg, sizeof(msg), "GitHub error %d", status);
        sw_status(msg);
    }
    free(b.buf);
}

static void sw_check_run(void) {
    matos_config_t *cfg = heap_caps_calloc(1, sizeof(matos_config_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!cfg) {
        sw_status("Low memory");
        s_net.sw_checking = false;
        return;
    }
    matos_config_get(cfg);
    uint16_t port = cfg->companion_port ? cfg->companion_port : 8765;

    if (matos_ble_proxy_ready() && sw_companion_check(cfg, NULL, port)) {
        // A Companion on Bluetooth: no Wi-Fi needed at all
        s_net.sw_source = MATOS_SW_COMPANION_BLE;
    } else if (strlen(cfg->companion_host) > 0 && strlen(cfg->pair_token) > 0) {
        // Paired with a Studio (local development): use it when it answers on this LAN, else GitHub
        if (sw_wifi_up()) {
            char dhost[16];
            uint16_t dport = 0;
            if (studio_discovered(dhost, sizeof(dhost), &dport, 3000) &&
                sw_companion_check(cfg, dhost, dport ? dport : port)) {
                s_net.sw_source = MATOS_SW_STUDIO_LAN;
            } else {
                s_net.sw_source = MATOS_SW_GITHUB;
                sw_github_check(cfg->update_channel);
            }
        }
    } else {
        s_net.sw_source = MATOS_SW_GITHUB;
        sw_github_check(cfg->update_channel);
    }
    free(cfg);
    // A newer check was requested meanwhile: the worker runs again and that run reports
    if (!SW_STALE()) s_net.sw_checking = false;
}

// Persistent worker for the check with its stack in PSRAM and its TCB in .bss: internal RAM is nearly exhausted
// (largest free internal block was ~1.6 KB), so a normal xTaskCreate() of this task fails. It never writes flash.
#define SW_CHECK_STACK_BYTES 8192
static StaticTask_t s_sw_chk_tcb;
static TaskHandle_t s_sw_chk_handle = NULL;

static void sw_check_worker(void *arg) {
    (void)arg;
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        s_sw_run_gen = s_sw_gen;
        sw_check_run();
    }
}

void matos_sw_check(const char *current_version) {
    if (s_net.ota_running) return;
    s_sw_gen++; // a check that is still running stops and this one starts right after it
    snprintf(s_sw_cur_ver, sizeof(s_sw_cur_ver), "%s", current_version ? current_version : "0.0.0");
    // Show feedback immediately (before the task is scheduled) and surface task-creation failures
    s_net.sw_checking = true;
    s_net.sw_checked = false;
    s_net.sw_update_avail = false;
    s_net.sw_config_changed = false;
    s_net.sw_source = MATOS_SW_NONE;
    s_net.sw_latest_ver[0] = '\0';
    s_sw_ota_url[0] = '\0';
    sw_status("Checking...");
    if (!s_sw_chk_handle) {
        s_sw_chk_handle = matos_task_start_psram(sw_check_worker, "matos_sw_chk", SW_CHECK_STACK_BYTES, NULL, 4,
                                                 &s_sw_chk_tcb);
    }
    if (!s_sw_chk_handle) {
        ESP_LOGE(TAG, "Software Update worker creation failed (internal largest block %u)",
                 (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
        s_net.sw_checking = false;
        sw_status("Low memory - retry");
        return;
    }
    xTaskNotifyGive(s_sw_chk_handle);
}

void matos_ota_set_progress(matos_ota_mode_t mode, const char *status, const char *detail, int progress_pct) {
    s_net.ota_mode = mode;
    s_net.ota_progress_pct = progress_pct;
    if (status) {
        snprintf(s_net.ota_status, sizeof(s_net.ota_status), "%s", status);
    }
    if (detail) {
        snprintf(s_net.ota_detail, sizeof(s_net.ota_detail), "%s", detail);
    } else {
        s_net.ota_detail[0] = '\0';
    }
}

static esp_err_t run_wifi_https_ota(const char *url, int timeout_ms, bool *out_connected_host) {
    if (out_connected_host) *out_connected_host = false;
    // https:// (GitHub release asset): Mozilla CA bundle; redirects (github.com -> release-assets.githubusercontent.com)
    // are followed by esp_https_ota. TLS buffers live in PSRAM (CONFIG_MBEDTLS_EXTERNAL_MEM_ALLOC).
    esp_http_client_config_t http_cfg = {
        .url = url,
        .timeout_ms = timeout_ms,
        .keep_alive_enable = false,
        .buffer_size = 16384, // also the OTA read/write chunk: 1 KB chunks made every flash write a separate stall
        // GitHub's signed redirect URL is >1 KB and must fit the request line (LAN http:// keeps the 512 B default)
        .buffer_size_tx = (strncmp(url, "https://", 8) == 0) ? GH_HTTP_TX_BUF : 0,
        .crt_bundle_attach = esp_crt_bundle_attach,
    };
    esp_https_ota_config_t ota_cfg = {
        .http_config = &http_cfg,
        .bulk_flash_erase = true, // one fast block erase up front instead of ~380 slow 4 KB erases while downloading
        .buffer_caps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT,
    };
    esp_https_ota_handle_t handle = NULL;
    esp_err_t err = esp_https_ota_begin(&ota_cfg, &handle);
    if (err != ESP_OK) {
        return err;
    }
    if (out_connected_host) *out_connected_host = true;
    matos_ble_ota_notify("WIFI_OK");

    int total = esp_https_ota_get_image_size(handle);
    int last_pct = -2;
    matos_ota_set_progress(OTA_MODE_WIFI, "Wi-Fi Updating", "0%", 0);

    while (true) {
        err = esp_https_ota_perform(handle);
        if (err != ESP_ERR_HTTPS_OTA_IN_PROGRESS) {
            break;
        }
        int read_len = esp_https_ota_get_image_len_read(handle);
        int pct = (total > 0) ? (int)(((int64_t)read_len * 100LL) / total) : -1;
        if (pct > 100) pct = 100;
        if (pct != last_pct) {
            last_pct = pct;
            char dline[36];
            if (total > 0) {
                snprintf(dline, sizeof(dline), "%d%% %d/%dKB", pct, read_len / 1024, (total + 1023) / 1024);
            } else {
                snprintf(dline, sizeof(dline), "%d KB", read_len / 1024);
            }
            matos_ota_set_progress(OTA_MODE_WIFI, "Wi-Fi Updating", dline, pct);
        }
    }

    if (err == ESP_OK && esp_https_ota_is_complete_data_received(handle)) {
        matos_ota_set_progress(OTA_MODE_WIFI, "Verifying...", "Wi-Fi OTA 100%", 100);
        return esp_https_ota_finish(handle);
    }
    esp_https_ota_abort(handle);
    return (err == ESP_OK) ? ESP_FAIL : err;
}

// Direct Wi-Fi probe (plain HTTP, short timeout): deliberately bypasses the BLE proxy and Wi-Fi self-heal of
// matos_http_perform(), so it answers "is the Mac reachable over Wi-Fi" quickly and honestly. Returns HTTP status or -1.
static int ota_probe_http(const char *url, char *buf, int cap) {
    esp_http_client_config_t hc = {.url = url, .timeout_ms = 4000, .keep_alive_enable = false};
    esp_http_client_handle_t c = esp_http_client_init(&hc);
    if (!c) return -1;
    int status = -1;
    if (esp_http_client_open(c, 0) == ESP_OK) {
        esp_http_client_fetch_headers(c);
        status = esp_http_client_get_status_code(c);
        int n = esp_http_client_read(c, buf, cap - 1);
        buf[n > 0 ? n : 0] = 0;
        esp_http_client_close(c);
    }
    esp_http_client_cleanup(c);
    return status;
}

// One-shot https:// OTA URL for the next run only (web Companion command / GitHub update); never persisted.
static char s_ota_direct_url[256] = "";
static bool s_ota_direct_ble_fallback = false;

static void ota_run(void) {
    s_net.ota_running = true;
    bool wifi_was_disabled = s_wifi_user_disabled;

    char direct_url[sizeof(s_ota_direct_url)];
    snprintf(direct_url, sizeof(direct_url), "%s", s_ota_direct_url);
    s_ota_direct_url[0] = '\0';
    bool direct = direct_url[0] != '\0';
    // ble_link: a BLE client is connected (Wi-Fi/BLE coexistence -> modem sleep, shorter timeouts).
    // ble_avail: that client may take over with BLE OTA when the Wi-Fi download is impossible.
    bool ble_link = matos_ble_is_connected();
    bool ble_avail = ble_link && (!direct || s_ota_direct_ble_fallback);

    // Config copy in PSRAM: this task's internal stack must keep room for the TLS handshake of https:// downloads
    char stored_url[128] = "";
    uint16_t companion_port = 8765;
    matos_config_t *cfg = heap_caps_calloc(1, sizeof(matos_config_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (cfg) {
        matos_config_get(cfg);
        load_wifi_creds(cfg);
        snprintf(stored_url, sizeof(stored_url), "%s", cfg->ota_url);
        if (cfg->companion_port) companion_port = cfg->companion_port;
        free(cfg);
    }

    bool wifi_ota_ok = false;
    bool try_ble_fallback = false;
    const char *fallback_reason = "";

    // Phase 1: Try fast Wi-Fi OTA first whenever Wi-Fi credentials & an OTA URL exist. With a Companion on Bluetooth
    // and Wi-Fi not already up, use Bluetooth at once: searching for a Wi-Fi that may not be in range only stalls.
    if (ble_avail && !s_net.connected) {
        try_ble_fallback = true;
        fallback_reason = "Bluetooth link";
        ESP_LOGI(TAG, "OTA: Companion on Bluetooth, Wi-Fi down -> BLE OTA");
    } else if (s_wifi_count == 0 || (!direct && strlen(stored_url) < 8)) {
        if (ble_avail) {
            try_ble_fallback = true;
            fallback_reason = (s_wifi_count == 0) ? "No Wi-Fi saved" : "No LAN OTA URL";
            ESP_LOGI(TAG, "OTA: %s -> switching directly to BLE OTA", fallback_reason);
        } else {
            matos_ota_set_progress(OTA_MODE_WIFI, "Set Wi-Fi first!", "No Wi-Fi saved", -1);
            ESP_LOGW(TAG, "OTA aborted: no Wi-Fi credentials configured");
            snprintf(s_net.sw_status, sizeof(s_net.sw_status), "Set Wi-Fi first!");
            s_net.sw_checked = false;
            s_net.sw_update_avail = false;
            s_net.ota_running = false;
            return;
        }
    } else {
        matos_ble_ota_notify("WIFI_TRY");
        if (!s_net.connected) {
            // Temporarily wake Wi-Fi for this explicit OTA download even if Master Wi-Fi Radio was turned OFF!
            if (wifi_was_disabled) {
                ESP_LOGI(TAG, "OTA -> temporarily enabling Wi-Fi radio for fast download");
                s_wifi_user_disabled = false;
            }
            matos_ota_set_progress(OTA_MODE_WIFI, "Searching Wi-Fi", s_wifi_creds[0].ssid, -1);
            matos_wifi_request();
            // Allow enough time for multi-Wi-Fi scan + DHCP even under 2.4 GHz BLE coexistence
            int wait_ticks = ble_link ? (s_wifi_count > 1 ? 80 : 65) : 75;
            for (int i = 0; i < wait_ticks && !s_net.connected; i++) {
                vTaskDelay(pdMS_TO_TICKS(200));
            }
            if (s_net.connected) {
                // Brief settle after DHCP before opening TCP socket (avoids first-SYN drop on mesh routers)
                vTaskDelay(pdMS_TO_TICKS(250));
            }
        }

        if (!s_net.connected) {
            if (ble_avail) {
                try_ble_fallback = true;
                fallback_reason = "Wi-Fi not found";
                ESP_LOGW(TAG, "OTA Wi-Fi connect timed out -> falling back to BLE OTA");
            } else {
                matos_ota_set_progress(OTA_MODE_WIFI, "No Wi-Fi for OTA", "Connect timeout", -1);
            }
        } else {
            char ota_url[128];
            const char *url = direct_url;
            const char *unreachable = "Server unreachable";
            bool reachable = true;
            int http_timeout_ms = 30000;
            // ESP32-S3 SW Wi-Fi+BLE coexistence requires WIFI_PS_MIN_MODEM when BLE is active!
            // Only disable modem sleep (WIFI_PS_NONE) when BLE is NOT active.
            if (direct) {
                // One-shot https:// URL: no Studio discovery, no /api/ota/prepare probe, generous timeout
                matos_ota_set_progress(OTA_MODE_WIFI, "Wi-Fi Connected", "Connecting...", -1);
                ESP_LOGI(TAG, "Starting one-shot HTTPS OTA from %s (ble_fallback=%d)", url, (int)ble_avail);
                esp_wifi_set_ps(ble_link ? WIFI_PS_MIN_MODEM : WIFI_PS_NONE);
            } else {
                unreachable = "Mac not reachable";
                matos_ota_set_progress(OTA_MODE_WIFI, "Wi-Fi Connected", "Finding Studio...", -1);
                // Find Studio on the LAN right now (its UDP reply carries the Mac's real address); the stored URL is only a fallback.
                snprintf(ota_url, sizeof(ota_url), "%s", stored_url);
                {
                    char dhost[16];
                    uint16_t dport = 0;
                    if (studio_discovered(dhost, sizeof(dhost), &dport, 5000)) {
                        snprintf(ota_url, sizeof(ota_url), "http://%s:%u/api/ota/matos.bin", dhost,
                                 (unsigned)(dport ? dport : companion_port));
                        ESP_LOGI(TAG, "OTA: Studio found on LAN at %s", dhost);
                    } else {
                        ESP_LOGW(TAG, "OTA: Studio not found via UDP, using stored URL %s", stored_url);
                    }
                }
                url = ota_url;
                matos_ota_set_progress(OTA_MODE_WIFI, "Wi-Fi Connected", "Connecting Mac...", -1);
                ESP_LOGI(TAG, "Starting MatOS Wi-Fi OTA from %s (ble_avail=%d)", ota_url, (int)ble_avail);
                esp_wifi_set_ps(ble_link ? WIFI_PS_MIN_MODEM : WIFI_PS_NONE);

                // Allow 2 attempts even with BLE fallback so a single dropped SYN during coexistence doesn't force BLE
                http_timeout_ms = ble_avail ? 10000 : 45000;

                // Step 1: is the Mac reachable at all, and is the firmware ready? (/api/ota/prepare answers instantly;
                // "building" = Studio compiles right now). Only a reachable Mac is waited for; otherwise switch at once.
                {
                    char purl[200];
                    snprintf(purl, sizeof(purl), "%s", ota_url);
                    char *api = strstr(purl, "/api/");
                    if (api) {
                        snprintf(api, sizeof(purl) - (size_t)(api - purl), "/api/ota/prepare");
                        int64_t deadline_us = esp_timer_get_time() + 300000000LL;
                        int fails = 0;
                        bool answered = false;
                        while (esp_timer_get_time() < deadline_us) {
                            char presp[96] = {0};
                            int pst = ota_probe_http(purl, presp, sizeof(presp));
                            matos_wifi_touch_demand();
                            if (pst != 200) {
                                if (++fails >= (answered ? 4 : 2)) {
                                    reachable = false;
                                    break;
                                }
                                vTaskDelay(pdMS_TO_TICKS(800));
                                continue;
                            }
                            fails = 0;
                            answered = true;
                            if (strstr(presp, "\"building\"")) {
                                matos_ota_set_progress(OTA_MODE_WIFI, "Mac building...", "Compiling firmware", -1);
                                vTaskDelay(pdMS_TO_TICKS(2000));
                                continue;
                            }
                            if (strstr(presp, "\"failed\"")) {
                                reachable = false;
                                break;
                            }
                            break; // ready
                        }
                    }
                }
                if (!reachable) {
                    if (ble_avail) {
                        try_ble_fallback = true;
                        fallback_reason = "Mac not reachable";
                    } else {
                        matos_ota_set_progress(OTA_MODE_WIFI, "Mac not reachable", "Check Studio / LAN", -1);
                    }
                }
            }
            int max_attempts = reachable ? 2 : 0;
            esp_err_t err = ESP_FAIL;

            for (int attempt = 0; attempt < max_attempts; attempt++) {
                matos_wifi_touch_demand();
                bool host_reached = false;
                err = run_wifi_https_ota(url, http_timeout_ms, &host_reached);
                ESP_LOGI(TAG, "OTA task stack min free: %u B", (unsigned)uxTaskGetStackHighWaterMark(NULL));
                if (err == ESP_OK) {
                    wifi_ota_ok = true;
                    break;
                }
                ESP_LOGE(TAG, "Wi-Fi OTA attempt %d failed: %s (host_reached=%d)",
                         attempt + 1, esp_err_to_name(err), host_reached);
                if (attempt == 0 && ble_avail && !host_reached) {
                    // Server not reachable over this Wi-Fi (other LAN / stale IP / firewall): a 2nd try won't help -> BLE now
                    try_ble_fallback = true;
                    fallback_reason = unreachable;
                    break;
                }
                if (attempt == 0) {
                    if (!ble_avail) {
                        matos_ota_set_progress(OTA_MODE_WIFI, "Healing Wi-Fi...", "Reconnecting", -1);
                        if (!matos_wifi_self_heal("OTA failure")) break;
                        esp_wifi_set_ps(ble_link ? WIFI_PS_MIN_MODEM : WIFI_PS_NONE);
                    } else {
                        vTaskDelay(pdMS_TO_TICKS(400));
                    }
                    matos_ota_set_progress(OTA_MODE_WIFI, "Retrying OTA...", "Wi-Fi attempt 2", -1);
                } else if (ble_avail) {
                    try_ble_fallback = true;
                    fallback_reason = host_reached ? "Wi-Fi DL error" : (direct ? unreachable : "Mac on other LAN");
                }
            }

            if (reachable && !wifi_ota_ok && !try_ble_fallback) {
                esp_wifi_set_ps(WIFI_PS_MIN_MODEM);
                char errmsg[40];
                snprintf(errmsg, sizeof(errmsg), "Err: %s", esp_err_to_name(err));
                matos_ota_set_progress(OTA_MODE_WIFI, errmsg, "Wi-Fi OTA failed", -1);
            }
        }
    }

    if (wifi_ota_ok) {
        matos_ota_set_progress(OTA_MODE_WIFI, "Done! Rebooting", "Wi-Fi OTA 100%", 100);
        ESP_LOGI(TAG, "Wi-Fi OTA update succeeded! Rebooting...");
        vTaskDelay(pdMS_TO_TICKS(1000));
        esp_restart();
    }

    // Phase 2: Automatic direct BLE-OTA fallback (no Wi-Fi / connect failed / Mac on different Wi-Fi!)
    if (try_ble_fallback && matos_ble_is_connected()) {
        // Power down Wi-Fi during BLE OTA so 2.4 GHz radio belongs 100% to Bluetooth (2-3x faster!)
        if (s_net.active) {
            s_net.active = false;
            s_net.connecting = false;
            s_net.connected = false;
            s_wifi_reconnect_at_us = 0;
            strcpy(s_net.ip, "0.0.0.0");
            esp_wifi_disconnect();
            esp_wifi_stop();
        }
        char ble_note[40];
        snprintf(ble_note, sizeof(ble_note), "BLE_REASON:%s", fallback_reason);
        matos_ble_ota_notify(ble_note);
        matos_ota_set_progress(OTA_MODE_BLE, "Wi-Fi -> BLE OTA", fallback_reason, -1);
        vTaskDelay(pdMS_TO_TICKS(1100));

        bool ble_ok = matos_ble_ota_run_session();
        if (ble_ok) {
            ESP_LOGI(TAG, "Direct BLE OTA succeeded! Rebooting...");
            vTaskDelay(pdMS_TO_TICKS(900));
            esp_restart();
        }
    }

    // The Software Update screen shows sw_* state: surface why the install failed there
    snprintf(s_net.sw_status, sizeof(s_net.sw_status), "%.31s", s_net.ota_status);
    s_net.sw_checked = false;
    s_net.sw_update_avail = false;

    // Restore Wi-Fi radio state on failure
    if (wifi_was_disabled) {
        s_wifi_user_disabled = true;
        s_net.ota_running = false;
        matos_wifi_sleep();
    } else {
        esp_wifi_set_ps(WIFI_PS_MIN_MODEM);
        s_net.ota_running = false;
        if (!s_net.active && !s_wifi_sim_blocked && s_wifi_count > 0) {
            matos_wifi_request();
        }
    }
}

// Persistent OTA worker with a statically allocated INTERNAL stack: starting the update must never fail because
// internal RAM is fragmented (xTaskCreate of an 8 KB stack silently failed -> "Confirm Install" did nothing), and the
// stack cannot live in PSRAM because the task writes the flash partition.
#define OTA_TASK_STACK_BYTES 8192
static StackType_t s_ota_stack[OTA_TASK_STACK_BYTES / sizeof(StackType_t)];
static StaticTask_t s_ota_tcb;
static TaskHandle_t s_ota_handle = NULL;

static void ota_worker(void *arg) {
    (void)arg;
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        // A Companion on Bluetooth only watches the progress: give the shared radio to the Wi-Fi download
        matos_ble_yield_radio(true);
        ota_run();
        matos_ble_yield_radio(false);
    }
}

static void ota_start_worker(void) {
    if (!s_ota_handle) {
        s_ota_handle = xTaskCreateStatic(ota_worker, "matos_ota", OTA_TASK_STACK_BYTES / sizeof(StackType_t), NULL, 5,
                                         s_ota_stack, &s_ota_tcb);
    }
    // Mark running immediately so the UI reacts at once and a second press cannot queue another run
    s_net.ota_running = true;
    matos_ota_set_progress(OTA_MODE_NONE, "Starting update...", "", -1);
    xTaskNotifyGive(s_ota_handle);
}

void matos_ota_trigger(void) {
    if (s_net.ota_running || s_net.sw_checking) return;
    matos_config_t cfg;
    matos_config_get(&cfg);
    if (strlen(cfg.ota_url) < 8 && !matos_ble_is_connected()) {
        matos_ota_set_progress(OTA_MODE_NONE, "Pair Studio first!", "", -1);
        return;
    }
    ota_start_worker();
}

bool matos_ota_trigger_url(const char *url, bool ble_fallback) {
    if (!url || strncmp(url, "https://", 8) != 0 || strlen(url) >= sizeof(s_ota_direct_url)) {
        ESP_LOGW(TAG, "One-shot OTA rejected: needs an https:// URL shorter than %u chars",
                 (unsigned)sizeof(s_ota_direct_url));
        return false;
    }
    if (s_net.ota_running) return true; // an update is already running
    snprintf(s_ota_direct_url, sizeof(s_ota_direct_url), "%s", url);
    s_ota_direct_ble_fallback = ble_fallback;
    ota_start_worker();
    return true;
}

void matos_sw_install(void) {
    if (s_net.ota_running || s_net.sw_checking || !s_net.sw_checked || !s_net.sw_update_avail) return;
    switch (s_net.sw_source) {
        case MATOS_SW_COMPANION_BLE:
            // Wi-Fi already up and an https image known: download it directly (Bluetooth if that fails).
            // Otherwise ota_run() lets the Companion send the image over Bluetooth right away.
            if (s_sw_ota_url[0] && s_net.connected) {
                matos_ota_trigger_url(s_sw_ota_url, true);
            } else {
                ota_start_worker();
            }
            break;
        case MATOS_SW_STUDIO_LAN:
            matos_ota_trigger();
            break;
        default:
            if (s_sw_ota_url[0]) matos_ota_trigger_url(s_sw_ota_url, false);
            break;
    }
}
