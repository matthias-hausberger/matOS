#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

typedef struct {
    char wifi_ssid[33];
    char wifi_password[65];
    char wifi_list[384];
    char companion_host[64];
    uint16_t companion_port;
    uint16_t companion_audio_port;
    char ota_url[128];
    char pair_token[40];       // newest pairing (the Companion that paired last)
    char pair_tokens_old[104]; // earlier pairings that stay valid (other Companions), comma-separated, max 3
    char studio_name[32];
    char clockify_api_key[80];
    char clockify_workspace_id[40];
    char clockify_user_id[40];
    char clockify_project_id[40];
    char clockify_project_name[48];
    char clockify_description[64];
    char weather_location[40];
    char weather_lat[16];
    char weather_lon[16];
    char config_sha[16];
    uint8_t mic_mode; // 0 = Wi-Fi UDP (Connect), 1 = Bluetooth LE
    bool radio_wifi;  // Master Wi-Fi radio: true = ON-DEMAND, false = completely OFF
    bool radio_ble;   // Master BLE radio: true = ON-DEMAND, false = completely OFF
    bool shake_wake;           // Display Off: wake the display by shaking the device (costs extra energy)
    bool clockify_keep_awake;  // Clockify screen blocks Display Off
    bool wispr_enabled;        // Studio: hold the Wispr Flow hotkey on the Mac while M5 push-to-talk is held
    char wispr_hotkey[16];     // "fn" | "right_option" | "right_command"
    bool clockify_rotate;       // Clockify: tilt to landscape starts / upright stops tracking (default off)
    uint8_t clockify_merge_min; // Continue the previous entry if the pause is shorter than this many minutes (0 = off)
    uint16_t display_off_bat_s; // Display Off timeout while on battery (seconds, 0 = Never)
    uint16_t auto_off_bat_s;    // Full Auto Power-Off timeout while on battery (seconds, 0 = Never)
    uint16_t display_off_usb_s; // Display Off timeout while plugged into USB-C (seconds, 0 = Never)
    uint16_t auto_off_usb_s;    // Full Auto Power-Off timeout while plugged into USB-C (seconds, 0 = Never)
    uint8_t charge_limit_pct;   // USB-C battery charge limit (50..100, default 100)
    uint8_t display_brightness_pct; // LCD backlight brightness (10..100, default 80)
    uint16_t enabled_apps;      // Bitmask of enabled home apps (MATOS_APP_*, Settings is always shown)
    uint8_t app_order[8];       // Home order: permutation of app bit indices 0..7 (first = leftmost card)
    bool pomo_auto;             // Pomodoro: switch work/break by orientation (default off = M5 click)
    uint8_t pomo_sound;         // Pomodoro countdown beep volume: 0 = off, 1 = low, 2 = medium (default), 3 = high
    uint8_t pomo_work_min;      // Pomodoro work length (minutes, default 25)
    uint8_t pomo_break_min;     // Pomodoro break length (minutes, default 5)
    uint8_t pomo_long_min;      // Pomodoro long-break length (minutes, default 15)
    uint8_t matty_hat;          // Matty hat: 0 auto, 1 none, 2 party, 3 crown, 4 santa, 5 sprout, 6 shades
    uint8_t matty_color;        // Matty color: 0 auto (changes daily), 1..6 fixed
    uint8_t matty_item;         // Matty toss item: 0 random, 1 cookie, 2 ball, 3 star, 4 mushroom
    uint8_t matty_sound;        // Matty sound: 0 off, 1 low (default), 2 medium, 3 high
    uint8_t matty_time;         // Matty time of day: 0 system (clock at the Weather location), 1 day, 2 night
    uint8_t matty_weather;      // Matty weather: 0 system (Weather tool), 1 sunny, 2 cloudy, 3 rain, 4 downpour, 5 storm, 6 snow
    uint8_t matty_events;       // Matty surprise events: 0 often (~5 min), 1 sometimes (~15 min, default), 2 rarely (~60 min)
    uint8_t update_channel;     // Software Update: MATOS_CH_STABLE (default), MATOS_CH_BETA or MATOS_CH_ALPHA
} matos_config_t;

#define MATOS_CH_STABLE 0
#define MATOS_CH_BETA   1
#define MATOS_CH_ALPHA  2
const char *matos_update_channel_name(uint8_t ch); // "stable" | "beta" | "alpha"
uint8_t matos_config_get_update_channel(void);
void matos_config_set_update_channel(uint8_t ch); // persisted at once

#define MATOS_APP_CLOCKIFY (1u << 0)
#define MATOS_APP_WEATHER  (1u << 1)
#define MATOS_APP_MIC_PTT  (1u << 2)
#define MATOS_APP_IMU      (1u << 3)
#define MATOS_APP_WALKIE   (1u << 4)
#define MATOS_APP_GAMES    (1u << 5)
#define MATOS_APP_POMODORO (1u << 6)
#define MATOS_APP_MATTY    (1u << 7)
#define MATOS_APP_ALL      (MATOS_APP_CLOCKIFY | MATOS_APP_WEATHER | MATOS_APP_MIC_PTT | MATOS_APP_IMU | MATOS_APP_WALKIE | MATOS_APP_GAMES | MATOS_APP_POMODORO | MATOS_APP_MATTY)

typedef struct {
    uint16_t display_off_bat_s;
    uint16_t auto_off_bat_s;
    uint16_t display_off_usb_s;
    uint16_t auto_off_usb_s;
    uint8_t charge_limit_pct;
    uint8_t display_brightness_pct;
    bool shake_wake;
    bool clockify_keep_awake;
} matos_power_cfg_t;

void matos_config_init(void);
void matos_config_set_fw_version(const char *ver);
const char *matos_config_get_fw_version(void);
void matos_config_get(matos_config_t *out);
void matos_config_get_matty(uint8_t out[7]); // hat, color, item, sound, time, weather, events
uint16_t matos_config_matty_test(void); // last Studio test command for Matty (RAM only, never saved): cmd + 256 * counter
void matos_config_get_radios(bool *wifi_on_demand, bool *ble_on_demand);
void matos_config_set_radios(bool wifi_on_demand, bool ble_on_demand);
uint32_t matos_config_nv_get_u32(const char *key, uint32_t def);
bool matos_config_nv_get_blob(const char *key, void *buf, size_t len);
void matos_config_nv_set_blob(const char *key, const void *buf, size_t len);
void matos_config_nv_set_u32(const char *key, uint32_t val);
void matos_config_get_display_opts(bool *shake_wake, bool *clockify_keep_awake);
void matos_config_set_display_opts(bool shake_wake, bool clockify_keep_awake);
void matos_config_get_power(matos_power_cfg_t *out);
void matos_config_set_power(const matos_power_cfg_t *in);
uint16_t matos_config_get_enabled_apps(void);
void matos_config_get_app_order(uint8_t out[8]); // Bit indices in Home order (enabled and disabled apps)
esp_err_t matos_config_save(const matos_config_t *cfg);
char *matos_config_build_json(bool full); // caller frees
bool matos_config_pair_token_ok(const char *token); // true iff the stick is paired and token matches any pairing
// Removes one Companion's pairing token; returns false if unknown. *left = pairings still valid afterwards.
bool matos_config_revoke_pair_token(const char *token, int *left);
bool matos_config_is_paired(void);                 // true iff a pair token is stored
bool matos_config_apply_json(const char *json_str, bool trusted_local);
void matos_config_start_http_server(void);
void matos_config_start_usb_listener(void);
bool matos_config_usb_connected(void);
