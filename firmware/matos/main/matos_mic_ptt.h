#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef enum {
    MIC_MODE_WIFI = 0,
    MIC_MODE_BLE = 1,
} matos_mic_mode_t;

typedef struct {
    matos_mic_mode_t mode;
    bool ble_ready;
    bool ble_connected;
    bool ble_subscribed;
    bool ble_proxy_ready;
    bool ptt_active;
    int vu_percent;        // 0..100 live dB-scaled mic level
    uint8_t wave[15];      // 15-bar live scrolling waveform history (0..100)
    uint32_t wave_seq;     // Increments on waveform update for smooth OLED redraw
    uint32_t packets_sent;
    char last_ble_msg[32]; // Status toast when BLE Wi-Fi provisioning succeeds
} matos_mic_state_t;

void matos_mic_ptt_start(void);
void matos_mic_set_enabled(bool mic_app_active, bool ble_wanted);
void matos_mic_set_ble_standby(bool standby);
void matos_mic_toggle_mode(void);
void matos_mic_set_mode(matos_mic_mode_t mode); // runtime only: the caller persists cfg.mic_mode
void matos_mic_set_sim_blocked(bool blocked);
void matos_mic_set_ptt(bool active);
void matos_mic_get_state(matos_mic_state_t *out);
bool matos_ble_proxy_ready(void);
bool matos_ble_is_connected(void);
void matos_ble_yield_radio(bool yield); // slow link timing while Wi-Fi needs the shared radio (Wi-Fi update)
void matos_ble_ota_notify(const char *msg);
bool matos_ble_ota_run_session(void);
bool matos_ble_walkie_send(const uint8_t *data, uint16_t len);
int matos_ble_http_request(const char *method, const char *url,
                           const char *hdr_key, const char *hdr_val,
                           const char *body, char *resp_buf, int resp_cap,
                           int64_t *out_epoch, int *out_retry_after_s);
