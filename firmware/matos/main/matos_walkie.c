#include "matos_task.h"
#include "matos_walkie.h"

#include <math.h>
#include "esp_heap_caps.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "bsp_m5sticks3.h"
#include "esp_log.h"
#include "esp_now.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "matos_mic_ptt.h"
#include "matos_wifi_ota.h"

static const char *TAG = "matos_wt";

#define WT_MAGIC_0      'M'
#define WT_MAGIC_1      'W'
#define WT_PKT_AUDIO    1
#define WT_PKT_PTT_START 2
#define WT_PKT_PTT_END  3
#define WT_PKT_CALL_BEEP 4

#define WT_RF_CHANNEL   1
#define WT_FRAME_SAMPLES_8K 160 // 20ms @ 8 kHz
#define WT_FRAME_ADPCM_BYTES 80 // 4-bit IMA-ADPCM (4 KB/s)

typedef struct __attribute__((packed)) {
    uint8_t  magic[2];
    uint8_t  type;
    uint8_t  channel;
    uint16_t seq;
    char     sender[12];
    int16_t  adpcm_pred;
    uint8_t  adpcm_idx;
    uint8_t  payload_len;
    uint8_t  payload[WT_FRAME_ADPCM_BYTES];
} wt_pkt_t;

typedef struct {
    wt_pkt_t pkt;
    bool     from_ble; // true = received from Companion BLE, false = received from ESP-NOW
} wt_rx_item_t;

// Standard IMA-ADPCM step tables
static const int8_t s_ima_index_table[16] = {
    -1, -1, -1, -1, 2, 4, 6, 8,
    -1, -1, -1, -1, 2, 4, 6, 8
};

static const int16_t s_ima_step_table[89] = {
    7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31,
    34, 37, 41, 45, 50, 55, 60, 66, 73, 80, 88, 97, 107, 118, 130, 143,
    157, 173, 190, 209, 230, 253, 279, 307, 337, 371, 408, 449, 494, 544,
    598, 658, 724, 796, 876, 963, 1060, 1166, 1282, 1411, 1552, 1707, 1878,
    2066, 2272, 2499, 2749, 3024, 3327, 3660, 4026, 4428, 4871, 5358, 5894,
    6484, 7132, 7845, 8630, 9493, 10442, 11487, 12635, 13899, 15289, 16818,
    18500, 20350, 22385, 24623, 27086, 29794, 32767
};

static uint8_t ima_encode_sample(int16_t sample, int32_t *pred, int *idx) {
    int step = s_ima_step_table[*idx];
    int diff = (int)sample - *pred;
    uint8_t nibble = 0;
    if (diff < 0) {
        nibble = 8;
        diff = -diff;
    }
    int vpdiff = step >> 3;
    if (diff >= step) { nibble |= 4; diff -= step; vpdiff += step; }
    step >>= 1;
    if (diff >= step) { nibble |= 2; diff -= step; vpdiff += step; }
    step >>= 1;
    if (diff >= step) { nibble |= 1; vpdiff += step; }

    if (nibble & 8) *pred -= vpdiff;
    else *pred += vpdiff;
    if (*pred > 32767) *pred = 32767;
    if (*pred < -32768) *pred = -32768;

    *idx += s_ima_index_table[nibble];
    if (*idx < 0) *idx = 0;
    if (*idx > 88) *idx = 88;
    return nibble & 0x0F;
}

static int16_t ima_decode_nibble(uint8_t nibble, int32_t *pred, int *idx) {
    int step = s_ima_step_table[*idx];
    int vpdiff = step >> 3;
    if (nibble & 4) vpdiff += step;
    if (nibble & 2) vpdiff += step >> 1;
    if (nibble & 1) vpdiff += step >> 2;
    if (nibble & 8) *pred -= vpdiff;
    else *pred += vpdiff;
    if (*pred > 32767) *pred = 32767;
    if (*pred < -32768) *pred = -32768;

    *idx += s_ima_index_table[nibble & 0x0F];
    if (*idx < 0) *idx = 0;
    if (*idx > 88) *idx = 88;
    return (int16_t)*pred;
}

static const uint8_t s_bcast_mac[6] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};

static SemaphoreHandle_t s_mu = NULL;
static QueueHandle_t s_rx_q = NULL;
static matos_walkie_state_t s_st = {.channel = 1, .volume = 60};
static char s_self_id[12] = "MatOS";
static volatile bool s_screen_open = false;
static volatile bool s_relay_listen = false;
static volatile bool s_ptt_pressed = false;
static volatile bool s_pending_beep = false;
static volatile bool s_pending_vol_blip = false;
static volatile bool s_wake_req = false;
static bool s_espnow_running = false;
static uint16_t s_tx_seq = 1;

static void push_vu(int vu) {
    if (vu < 0) vu = 0;
    if (vu > 100) vu = 100;
    xSemaphoreTake(s_mu, portMAX_DELAY);
    s_st.vu_percent = vu;
    memmove(&s_st.wave[0], &s_st.wave[1], 14);
    s_st.wave[14] = (uint8_t)vu;
    s_st.wave_seq++;
    xSemaphoreGive(s_mu);
}

static void espnow_recv_cb(const esp_now_recv_info_t *info, const uint8_t *data, int len) {
    (void)info;
    if (!data || len < (int)(sizeof(wt_pkt_t) - WT_FRAME_ADPCM_BYTES)) return;
    if (data[0] != WT_MAGIC_0 || data[1] != WT_MAGIC_1) return;

    wt_rx_item_t item;
    memset(&item, 0, sizeof(item));
    size_t cpy = (size_t)len;
    if (cpy > sizeof(wt_pkt_t)) cpy = sizeof(wt_pkt_t);
    memcpy(&item.pkt, data, cpy);
    item.pkt.sender[sizeof(item.pkt.sender) - 1] = '\0';
    item.from_ble = false;

    // Ignore our own echoed packets & packets on other channels
    if (strncmp(item.pkt.sender, s_self_id, sizeof(s_self_id)) == 0) return;
    if (item.pkt.channel != s_st.channel) return;

    if (s_rx_q) {
        xQueueSend(s_rx_q, &item, 0);
    }
}

static bool espnow_start_if_needed(void) {
    if (s_espnow_running) return true;
    matos_wifi_pause_for_espnow(true);
    esp_err_t err = esp_now_init();
    if (err != ESP_OK && err != ESP_ERR_ESPNOW_EXIST) {
        ESP_LOGE(TAG, "esp_now_init failed: %s", esp_err_to_name(err));
        matos_wifi_pause_for_espnow(false);
        return false;
    }
    esp_now_register_recv_cb(espnow_recv_cb);
    if (!esp_now_is_peer_exist(s_bcast_mac)) {
        esp_now_peer_info_t peer = {0};
        memcpy(peer.peer_addr, s_bcast_mac, 6);
        peer.channel = WT_RF_CHANNEL;
        peer.ifidx = WIFI_IF_STA;
        peer.encrypt = false;
        esp_now_add_peer(&peer);
    }
    s_espnow_running = true;
    ESP_LOGI(TAG, "ESP-NOW Walkie-Talkie active (RF-Ch %d, Logical CH %u)", WT_RF_CHANNEL, s_st.channel);
    return true;
}

static void espnow_stop_if_running(void) {
    if (!s_espnow_running) return;
    esp_now_unregister_recv_cb();
    esp_now_deinit();
    s_espnow_running = false;
    matos_wifi_pause_for_espnow(false);
    ESP_LOGI(TAG, "ESP-NOW Walkie-Talkie stopped");
}

static void broadcast_packet(const wt_pkt_t *pkt, bool also_ble) {
    size_t pkt_len = (sizeof(wt_pkt_t) - WT_FRAME_ADPCM_BYTES) + pkt->payload_len;
    if (s_espnow_running) {
        esp_now_send(s_bcast_mac, (const uint8_t *)pkt, pkt_len);
    }
    if (also_ble && s_relay_listen && matos_ble_is_connected()) {
        matos_ble_walkie_send((const uint8_t *)pkt, (uint16_t)pkt_len);
    }
}

static int16_t spk_boost(int16_t s) {
    float x = ((float)s * 1.6f) / 32768.0f;
    x = x / (1.0f + 0.5f * fabsf(x));
    if (x > 0.98f) x = 0.98f;
    if (x < -0.98f) x = -0.98f;
    return (int16_t)(x * 32767.0f);
}

static void play_call_beep(void) {
    // Smooth rising two-note chime (E5 -> A5), no gap
    bsp_spk_play_tone(659, 110, 80);
    bsp_spk_play_tone(880, 190, 85);
}

static void play_roger_beep(void) {
    // Single short soft tone
    bsp_spk_play_tone(1047, 70, 60);
}

static void walkie_task(void *arg) {
    (void)arg;
    int16_t *mic_16k = malloc(320 * sizeof(int16_t));
    int16_t *pcm_8k = malloc(WT_FRAME_SAMPLES_8K * sizeof(int16_t));
    int16_t *spk_16k = malloc(320 * sizeof(int16_t));

    bool was_tx = false;
    bool spk_on = false;
    int64_t last_rx_audio_us = 0;
    int32_t tx_pred = 0;
    int tx_idx = 0;
    int16_t last_rx_sample = 0;

    while (true) {
        bool want_active = s_screen_open; // Walkie-Talkie (and Listen) only exist while the app screen is open

        if (!want_active) {
            if (was_tx) {
                bsp_mic_set_active(false);
                was_tx = false;
            }
            if (spk_on) {
                bsp_spk_set_active(false);
                spk_on = false;
            }
            espnow_stop_if_running();
            xSemaphoreTake(s_mu, portMAX_DELAY);
            s_st.active = false;
            s_st.tx_active = false;
            s_st.rx_active = false;
            s_st.vu_percent = 0;
            xSemaphoreGive(s_mu);
            vTaskDelay(pdMS_TO_TICKS(100));
            continue;
        }

        if (!s_espnow_running) {
            espnow_start_if_needed();
            xSemaphoreTake(s_mu, portMAX_DELAY);
            s_st.active = true;
            s_st.relay_listen = s_relay_listen;
            s_st.wave_seq++;
            xSemaphoreGive(s_mu);
        }

        if (s_pending_vol_blip) {
            s_pending_vol_blip = false;
            bsp_spk_play_tone(1319, 90, 60); // Volume preview
        }

        // 1. Handle outgoing Call-Beep button tap (plays audibly on sender too!)
        if (s_pending_beep) {
            s_pending_beep = false;
            wt_pkt_t bp = {0};
            bp.magic[0] = WT_MAGIC_0;
            bp.magic[1] = WT_MAGIC_1;
            bp.type = WT_PKT_CALL_BEEP;
            bp.channel = s_st.channel;
            bp.seq = s_tx_seq++;
            strncpy(bp.sender, s_self_id, sizeof(bp.sender) - 1);
            bp.payload_len = 0;
            broadcast_packet(&bp, true);
            xSemaphoreTake(s_mu, portMAX_DELAY);
            snprintf(s_st.last_event, sizeof(s_st.last_event), "Beep sent!");
            s_st.tx_packets++;
            s_st.wave_seq++;
            xSemaphoreGive(s_mu);
            play_call_beep();
        }

        // 2. Local PTT Transmit (Half-Duplex: Speaker OFF, Mic ON)
        if (s_ptt_pressed && s_screen_open) {
            if (!was_tx) {
                if (spk_on) {
                    bsp_spk_set_active(false);
                    spk_on = false;
                }
                bsp_mic_set_active(true);
                was_tx = true;
                tx_pred = 0;
                tx_idx = 0;
                // Flush initial stale I2S DMA frames
                for (int f = 0; f < 2; f++) {
                    if (bsp_mic_read(mic_16k, 320, 10) <= 0) break;
                }
                // Drain RX queue while transmitting
                wt_rx_item_t dummy;
                while (xQueueReceive(s_rx_q, &dummy, 0) == pdTRUE) {}

                wt_pkt_t sp = {0};
                sp.magic[0] = WT_MAGIC_0;
                sp.magic[1] = WT_MAGIC_1;
                sp.type = WT_PKT_PTT_START;
                sp.channel = s_st.channel;
                sp.seq = s_tx_seq++;
                strncpy(sp.sender, s_self_id, sizeof(sp.sender) - 1);
                broadcast_packet(&sp, true);

                xSemaphoreTake(s_mu, portMAX_DELAY);
                s_st.tx_active = true;
                s_st.rx_active = false;
                snprintf(s_st.last_event, sizeof(s_st.last_event), "TX CH %u", s_st.channel);
                s_st.wave_seq++;
                xSemaphoreGive(s_mu);
            }

            int got = bsp_mic_read(mic_16k, 320, 40);
            if (got <= 0) vTaskDelay(pdMS_TO_TICKS(10)); // never spin: starves IDLE0 / trips the task watchdog
            if (got >= 320) {
                int64_t sum_sq = 0;
                for (int i = 0; i < WT_FRAME_SAMPLES_8K; i++) {
                    int32_t avg = ((int32_t)mic_16k[i * 2] + (int32_t)mic_16k[i * 2 + 1]) >> 1;
                    // 4x mic boost with soft limiter
                    float xb = ((float)avg * 4.0f) / 32768.0f;
                    xb = xb / (1.0f + 0.5f * fabsf(xb));
                    if (xb > 0.98f) xb = 0.98f;
                    if (xb < -0.98f) xb = -0.98f;
                    avg = (int32_t)(xb * 32767.0f);
                    pcm_8k[i] = (int16_t)avg;
                    sum_sq += (int64_t)avg * avg;
                }
                float rms = sqrtf((float)sum_sq / (float)WT_FRAME_SAMPLES_8K);
                int vu = (int)((rms / 9000.0f) * 100.0f);
                push_vu(vu);

                wt_pkt_t ap = {0};
                ap.magic[0] = WT_MAGIC_0;
                ap.magic[1] = WT_MAGIC_1;
                ap.type = WT_PKT_AUDIO;
                ap.channel = s_st.channel;
                ap.seq = s_tx_seq++;
                strncpy(ap.sender, s_self_id, sizeof(ap.sender) - 1);
                ap.adpcm_pred = (int16_t)tx_pred;
                ap.adpcm_idx = (uint8_t)tx_idx;
                ap.payload_len = WT_FRAME_ADPCM_BYTES;
                for (int i = 0; i < WT_FRAME_ADPCM_BYTES; i++) {
                    uint8_t lo = ima_encode_sample(pcm_8k[i * 2], &tx_pred, &tx_idx);
                    uint8_t hi = ima_encode_sample(pcm_8k[i * 2 + 1], &tx_pred, &tx_idx);
                    ap.payload[i] = (uint8_t)(lo | (hi << 4));
                }
                broadcast_packet(&ap, true);
                xSemaphoreTake(s_mu, portMAX_DELAY);
                s_st.tx_packets++;
                xSemaphoreGive(s_mu);
            }
            continue;
        }

        // 2b. PTT just released -> send PTT_END & local confirm chirp
        if (was_tx) {
            bsp_mic_set_active(false);
            was_tx = false;
            wt_pkt_t ep = {0};
            ep.magic[0] = WT_MAGIC_0;
            ep.magic[1] = WT_MAGIC_1;
            ep.type = WT_PKT_PTT_END;
            ep.channel = s_st.channel;
            ep.seq = s_tx_seq++;
            strncpy(ep.sender, s_self_id, sizeof(ep.sender) - 1);
            broadcast_packet(&ep, true);

            xSemaphoreTake(s_mu, portMAX_DELAY);
            s_st.tx_active = false;
            s_st.vu_percent = 0;
            snprintf(s_st.last_event, sizeof(s_st.last_event), "Roger");
            s_st.wave_seq++;
            xSemaphoreGive(s_mu);
            bsp_spk_play_tone(2093, 40, 30); // short, high, quiet blip
        }

        // 3. Receive & Play (ESP-NOW or Companion BLE) + Cross-Relay!
        wt_rx_item_t item;
        if (xQueueReceive(s_rx_q, &item, pdMS_TO_TICKS(25)) == pdTRUE) {
            const wt_pkt_t *p = &item.pkt;

            // Relay bridging:
            // - From ESP-NOW -> forward to Companion BLE if Listen is ON
            // - From Companion BLE -> broadcast over ESP-NOW to all other sticks on this channel
            if (!item.from_ble && s_relay_listen && matos_ble_is_connected()) {
                size_t pkt_len = (sizeof(wt_pkt_t) - WT_FRAME_ADPCM_BYTES) + p->payload_len;
                matos_ble_walkie_send((const uint8_t *)p, (uint16_t)pkt_len);
            } else if (item.from_ble && s_espnow_running) {
                size_t pkt_len = (sizeof(wt_pkt_t) - WT_FRAME_ADPCM_BYTES) + p->payload_len;
                esp_now_send(s_bcast_mac, (const uint8_t *)p, pkt_len);
            }

            if (p->type == WT_PKT_CALL_BEEP) {
                s_wake_req = true;
                xSemaphoreTake(s_mu, portMAX_DELAY);
                snprintf(s_st.rx_sender, sizeof(s_st.rx_sender), "%.12s", p->sender);
                snprintf(s_st.last_event, sizeof(s_st.last_event), "CALL: %.12s", p->sender);
                s_st.rx_packets++;
                s_st.wave_seq++;
                xSemaphoreGive(s_mu);
                play_call_beep();
            } else if (p->type == WT_PKT_PTT_START) {
                s_wake_req = true;
                last_rx_sample = 0;
                last_rx_audio_us = esp_timer_get_time();
                if (!spk_on) {
                    bsp_spk_set_active(true);
                    spk_on = true;
                }
                xSemaphoreTake(s_mu, portMAX_DELAY);
                s_st.rx_active = true;
                snprintf(s_st.rx_sender, sizeof(s_st.rx_sender), "%.12s", p->sender);
                snprintf(s_st.last_event, sizeof(s_st.last_event), "RX: %.12s", p->sender);
                s_st.wave_seq++;
                xSemaphoreGive(s_mu);
            } else if (p->type == WT_PKT_AUDIO && p->payload_len > 0) {
                last_rx_audio_us = esp_timer_get_time();
                if (!spk_on) {
                    bsp_spk_set_active(true);
                    spk_on = true;
                }
                int32_t pred = p->adpcm_pred;
                int idx = p->adpcm_idx;
                if (idx > 88) idx = 88;
                int bytes = p->payload_len;
                if (bytes > WT_FRAME_ADPCM_BYTES) bytes = WT_FRAME_ADPCM_BYTES;

                int out_n = 0;
                int64_t sum_sq = 0;
                for (int i = 0; i < bytes; i++) {
                    uint8_t b = p->payload[i];
                    int16_t s0 = ima_decode_nibble(b & 0x0F, &pred, &idx);
                    int16_t s1 = ima_decode_nibble((b >> 4) & 0x0F, &pred, &idx);
                    // 1.6x playback boost with soft limiter
                    s0 = spk_boost(s0);
                    s1 = spk_boost(s1);
                    // Linear upsample 8kHz -> 16kHz (2 samples per 8kHz sample)
                    spk_16k[out_n++] = (int16_t)(((int32_t)last_rx_sample + (int32_t)s0) >> 1);
                    spk_16k[out_n++] = s0;
                    spk_16k[out_n++] = (int16_t)(((int32_t)s0 + (int32_t)s1) >> 1);
                    spk_16k[out_n++] = s1;
                    last_rx_sample = s1;
                    sum_sq += (int64_t)s0 * s0 + (int64_t)s1 * s1;
                }
                bsp_spk_write(spk_16k, (size_t)out_n, 40);
                float rms = sqrtf((float)sum_sq / (float)(bytes * 2));
                push_vu((int)((rms / 9000.0f) * 100.0f));
                xSemaphoreTake(s_mu, portMAX_DELAY);
                s_st.rx_active = true;
                snprintf(s_st.rx_sender, sizeof(s_st.rx_sender), "%.12s", p->sender);
                s_st.rx_packets++;
                xSemaphoreGive(s_mu);
            } else if (p->type == WT_PKT_PTT_END) {
                if (spk_on) {
                    play_roger_beep();
                    bsp_spk_set_active(false);
                    spk_on = false;
                }
                xSemaphoreTake(s_mu, portMAX_DELAY);
                s_st.rx_active = false;
                s_st.vu_percent = 0;
                snprintf(s_st.last_event, sizeof(s_st.last_event), "Roger");
                s_st.wave_seq++;
                xSemaphoreGive(s_mu);
            }
        } else if (spk_on && (esp_timer_get_time() - last_rx_audio_us) > 400000LL) {
            // Auto-close speaker if PTT_END packet was lost
            play_roger_beep();
            bsp_spk_set_active(false);
            spk_on = false;
            xSemaphoreTake(s_mu, portMAX_DELAY);
            s_st.rx_active = false;
            s_st.vu_percent = 0;
            s_st.wave_seq++;
            xSemaphoreGive(s_mu);
        }
    }
}

void matos_walkie_init(void) {
    bsp_spk_set_volume(60);
    if (s_mu) return;
    s_mu = xSemaphoreCreateMutex();
    s_rx_q = xQueueCreate(16, sizeof(wt_rx_item_t));
    bsp_get_device_id(s_self_id, sizeof(s_self_id));
    s_st.channel = 1;
    // Stack lives in PSRAM (internal RAM is nearly exhausted); TCB is static
    static StaticTask_t tcb;
    if (!matos_task_start_psram(walkie_task, "matos_wt", 8192, NULL, 5, &tcb)) {
        ESP_LOGE(TAG, "Walkie task creation failed");
    }
}

void matos_walkie_set_screen_open(bool open) {
    bool was_open = s_screen_open;
    s_screen_open = open;
    if (was_open && !open) matos_walkie_yield_relay(); // leaving the app turns Listen off
    if (!open) s_ptt_pressed = false;
}

void matos_walkie_set_ptt(bool pressed) {
    s_ptt_pressed = pressed;
}

void matos_walkie_set_channel(uint8_t ch) {
    if (ch < MATOS_WALKIE_MIN_CH || ch > MATOS_WALKIE_MAX_CH) return;
    xSemaphoreTake(s_mu, portMAX_DELAY);
    s_st.channel = ch;
    snprintf(s_st.last_event, sizeof(s_st.last_event), "CH %u", ch);
    s_st.wave_seq++;
    xSemaphoreGive(s_mu);
    if (matos_ble_is_connected()) {
        char msg[24];
        int n = snprintf(msg, sizeof(msg), "C:CH:%u", ch);
        matos_ble_walkie_send((const uint8_t *)msg, (uint16_t)n);
    }
}

void matos_walkie_set_volume(uint8_t pct) {
    if (pct < 10) pct = 10;
    if (pct > 100) pct = 100;
    pct = (uint8_t)((pct / 10) * 10);
    bsp_spk_set_volume(pct);
    xSemaphoreTake(s_mu, portMAX_DELAY);
    s_st.volume = pct;
    snprintf(s_st.last_event, sizeof(s_st.last_event), "VOL %u%%", pct);
    s_st.wave_seq++;
    xSemaphoreGive(s_mu);
    s_pending_vol_blip = true;
    if (matos_ble_is_connected()) {
        char msg[24];
        int n = snprintf(msg, sizeof(msg), "C:VOL:%u", pct);
        matos_ble_walkie_send((const uint8_t *)msg, (uint16_t)n);
    }
}

void matos_walkie_volume_step(void) {
    uint8_t v = s_st.volume + 10;
    if (v > 100) v = 10;
    matos_walkie_set_volume(v);
}

void matos_walkie_next_channel(void) {
    uint8_t next = s_st.channel + 1;
    if (next > MATOS_WALKIE_MAX_CH) next = MATOS_WALKIE_MIN_CH;
    matos_walkie_set_channel(next);
}

void matos_walkie_send_beep(void) {
    s_pending_beep = true;
}

void matos_walkie_get_state(matos_walkie_state_t *out) {
    if (!out) return;
    if (!s_mu) {
        memset(out, 0, sizeof(*out));
        out->channel = 1;
        return;
    }
    xSemaphoreTake(s_mu, portMAX_DELAY);
    *out = s_st;
    out->relay_listen = s_relay_listen;
    xSemaphoreGive(s_mu);
}

bool matos_walkie_consume_wake_request(void) {
    if (!s_wake_req) return false;
    s_wake_req = false;
    return true;
}

bool matos_walkie_is_active(void) {
    return s_screen_open || s_relay_listen;
}

void matos_walkie_on_ble_rx(const uint8_t *data, uint16_t len) {
    if (!data || len < 2) return;

    // Control command from Companion: C:LISTEN:1:3 / C:LISTEN:0:3 / C:CH:3 / C:BEEP:Mac
    if (data[0] == 'C' && data[1] == ':') {
        char cmd[48];
        size_t n = len < sizeof(cmd) - 1 ? len : sizeof(cmd) - 1;
        memcpy(cmd, data, n);
        cmd[n] = '\0';
        if (strncmp(cmd, "C:LISTEN:", 9) == 0) {
            int en = (cmd[9] == '1') ? 1 : 0;
            int ch = s_st.channel;
            if (cmd[10] == ':' && cmd[11] >= '1' && cmd[11] <= '8') {
                ch = cmd[11] - '0';
            }
            if (en && !s_screen_open) {
                // Listen is only allowed while the Walkie-Talkie app is open on the Stick
                en = 0;
                matos_ble_walkie_send((const uint8_t *)"C:LISTEN:0", 10);
            }
            s_relay_listen = (en != 0);
            xSemaphoreTake(s_mu, portMAX_DELAY);
            s_st.channel = (uint8_t)ch;
            s_st.relay_listen = s_relay_listen;
            snprintf(s_st.last_event, sizeof(s_st.last_event), s_relay_listen ? "Relay ON CH%d" : "Relay OFF", ch);
            s_st.wave_seq++;
            xSemaphoreGive(s_mu);
            ESP_LOGI(TAG, "Companion Walkie Relay=%d CH=%d", en, ch);
        } else if (strncmp(cmd, "C:VOL:", 6) == 0) {
            matos_walkie_set_volume((uint8_t)atoi(&cmd[6]));
        } else if (strncmp(cmd, "C:CH:", 5) == 0 && cmd[5] >= '1' && cmd[5] <= '8') {
            uint8_t ch = (uint8_t)(cmd[5] - '0');
            xSemaphoreTake(s_mu, portMAX_DELAY);
            s_st.channel = ch;
            snprintf(s_st.last_event, sizeof(s_st.last_event), "CH %u", ch);
            s_st.wave_seq++;
            xSemaphoreGive(s_mu);
        } else if (strncmp(cmd, "C:BEEP:", 7) == 0) {
            wt_rx_item_t item;
            memset(&item, 0, sizeof(item));
            item.pkt.magic[0] = WT_MAGIC_0;
            item.pkt.magic[1] = WT_MAGIC_1;
            item.pkt.type = WT_PKT_CALL_BEEP;
            item.pkt.channel = s_st.channel;
            item.pkt.seq = s_tx_seq++;
            snprintf(item.pkt.sender, sizeof(item.pkt.sender), "%.11s", cmd[7] ? &cmd[7] : "Mac");
            item.from_ble = true;
            if (s_rx_q) xQueueSend(s_rx_q, &item, 0);
        }
        return;
    }

    // Binary Walkie-Talkie voice/PTT packet from Companion
    if (data[0] == WT_MAGIC_0 && data[1] == WT_MAGIC_1 && len >= (sizeof(wt_pkt_t) - WT_FRAME_ADPCM_BYTES)) {
        wt_rx_item_t item;
        memset(&item, 0, sizeof(item));
        size_t cpy = len > sizeof(wt_pkt_t) ? sizeof(wt_pkt_t) : len;
        memcpy(&item.pkt, data, cpy);
        item.pkt.sender[sizeof(item.pkt.sender) - 1] = '\0';
        item.from_ble = true;
        if (s_rx_q) {
            xQueueSend(s_rx_q, &item, 0);
        }
    }
}

// Wi-Fi needs the radio (ESP-NOW locks RF channel 1): drop background relay so Wi-Fi/OTA can connect.
void matos_walkie_yield_relay(void) {
    if (s_relay_listen) matos_ble_walkie_send((const uint8_t *)"C:LISTEN:0", 10);
    matos_walkie_on_ble_disconnected();
}

void matos_walkie_on_ble_disconnected(void) {
    if (s_relay_listen) {
        s_relay_listen = false;
        if (s_mu) {
            xSemaphoreTake(s_mu, portMAX_DELAY);
            s_st.relay_listen = false;
            s_st.wave_seq++;
            xSemaphoreGive(s_mu);
        }
    }
}
