#pragma once

#include <stdbool.h>
#include "esp_err.h"

typedef enum {
    OTA_MODE_NONE = 0,
    OTA_MODE_WIFI = 1,
    OTA_MODE_BLE  = 2,
} matos_ota_mode_t;

typedef struct {
    bool active;       // Wi-Fi radio currently powered on
    bool connecting;   // Actively searching / connecting
    bool connected;    // Associated + got IP
    char ssid[33];
    char ip[20];
    char wifi_err[24];  // why the last join failed ("" = no error); the radio gives up after a few rounds
    char ota_status[48];
    char ota_detail[36];
    matos_ota_mode_t ota_mode;
    int ota_progress_pct; // -1 = indeterminate, 0..100 = live percentage
    bool ota_running;
    bool sw_checking;       // Software Update check running
    bool sw_checked;        // last check succeeded (sw_update_avail / sw_latest_ver / sw_source are valid)
    bool sw_update_avail;
    bool sw_config_changed; // Studio (local development): same version, but settings or the build changed
    uint8_t sw_source;      // matos_sw_source_t that answered the last check
    char sw_latest_ver[24];
    char sw_status[32];
} matos_net_state_t;

typedef enum {
    MATOS_SW_NONE = 0,
    MATOS_SW_COMPANION_BLE = 1, // Companion over Bluetooth (web app or local Studio)
    MATOS_SW_STUDIO_LAN = 2,    // Studio on this Wi-Fi (local development)
    MATOS_SW_GITHUB = 3,        // GitHub releases over Wi-Fi, no Companion involved
} matos_sw_source_t;

typedef struct {
    bool paired;
    bool pairing;
    bool studio_seen;
    char code[8];
    char studio_name[32];
    char studio_host[64];
    char status_msg[40];
} matos_pair_state_t;

void matos_wifi_init(void);
void matos_wifi_request(void);   // Power on Wi-Fi & connect (on-demand)
void matos_wifi_touch_demand(void); // Reset on-demand idle timer (call during active Wi-Fi use)
void matos_wifi_tick_idle(bool allow_sleep); // Auto-sleep Wi-Fi after idle window when on battery
void matos_wifi_hold_off(bool hold); // Wi-Fi off and kept off (Bluetooth update owns the radio); release does not reconnect
void matos_wifi_pause_for_espnow(bool pause); // Pause STA Wi-Fi & lock RF channel 1 for ESP-NOW Walkie-Talkie
bool matos_wifi_self_heal(const char *reason); // Recycle Wi-Fi/DHCP/lwIP stack after HTTP -1 or OTA stall
void matos_wifi_sleep(void);     // Disconnect & power off Wi-Fi radio (on sleep / idle)
void matos_wifi_add_and_connect(const char *ssid, const char *password); // Async safe Wi-Fi apply (no stack overflow/reboot!)
void matos_wifi_reload_creds(void); // Async safe full Wi-Fi list replace & reconnect from NVS
void matos_wifi_poll_pending(void); // Call from main loop to apply queued Wi-Fi changes cleanly
void matos_wifi_set_sim_blocked(bool blocked);
void matos_wifi_set_sim_network(const char *ssid, const char *password);
void matos_wifi_set_user_enabled(bool on_demand); // Master Wi-Fi radio switch: ON-DEMAND vs completely OFF
void matos_wifi_get_state(matos_net_state_t *out);
bool matos_studio_wifi_reachable(void); // True iff Studio Wi-Fi is enabled AND Studio replied on this LAN recently!
// Software Update: checks the stick's update channel via the connected Companion (Bluetooth, then Studio on the LAN)
// or GitHub releases over Wi-Fi; install uses the same route.
void matos_sw_check(const char *current_version);
void matos_sw_install(void);
void matos_ota_trigger(void);
// One-shot https:// OTA (web Companion / GitHub release): the URL is used for this run only, never stored.
// ble_fallback: switch to BLE OTA when the Wi-Fi download is impossible and a BLE client is connected.
bool matos_ota_trigger_url(const char *url, bool ble_fallback);
void matos_ota_set_progress(matos_ota_mode_t mode, const char *status, const char *detail, int progress_pct);

// Zero-Config Studio Pairing over Wi-Fi / BLE / USB-C (strict 4-digit PIN verified on stick!)
void matos_pair_start(void);
void matos_pair_cancel(void);
void matos_pair_unpair(void);
void matos_pair_get_state(matos_pair_state_t *out);
bool matos_pair_is_active(void);
bool matos_pair_verify_code(const char *code);
bool matos_pair_complete_with_code(const char *code, const char *token, const char *studio_name,
                                   const char *host, int port, int audio_port);
