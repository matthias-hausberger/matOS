#include <math.h>
#include <stdio.h>
#include <string.h>
#include "esp_chip_info.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_pm.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "bsp_m5sticks3.h"
#include "matos_clockify.h"
#include "matos_config.h"
#include "matos_games.h"
#include "matos_gfx.h"
#include "matos_http.h"
#include "matos_mic_ptt.h"
#include "matos_ruler.h"
#include "matos_walkie.h"
#include <time.h>
#include "matos_pomodoro.h"
#include "matos_matty.h"
#include "matos_weather.h"
#include "matos_wifi_ota.h"

#define MATOS_VERSION "0.11.5-beta.1"

static const char *TAG = "MatOS";

// --- Multi-Layer Navigation Hierarchy ---
// Layer 1: SCREEN_HOME (Horizontal Sliding Card Carousel)
// Layer 2: SCREEN_CLOCKIFY | SCREEN_WEATHER | SCREEN_MIC_PTT | SCREEN_IMU | SCREEN_RULER | SCREEN_GAMES | SCREEN_SETTINGS
// Layer 3 (inside Settings): SCREEN_SET_STUDIO -> (SCREEN_SET_PAIR | SCREEN_SET_SW_UPDATE -> SCREEN_SET_UPDATE_CHANNEL), SCREEN_SET_RADIOS, SCREEN_SET_POWER, SCREEN_SET_SYSTEM
typedef enum {
    SCREEN_HOME = 0,
    SCREEN_CLOCKIFY,
    SCREEN_WEATHER,
    SCREEN_MIC_PTT,
    SCREEN_WALKIE,
    SCREEN_IMU,
    SCREEN_RULER,
    SCREEN_GAMES,
    SCREEN_GAME_PLAY,
    SCREEN_SETTINGS,
    SCREEN_SET_STUDIO,
    SCREEN_SET_RADIOS,
    SCREEN_SET_PAIR,
    SCREEN_SET_SW_UPDATE,
    SCREEN_SET_POWER,
    SCREEN_SET_SYSTEM,
    SCREEN_POWEROFF_COUNTDOWN,
    SCREEN_OVERHEAT_SHUTDOWN,
    SCREEN_SET_DISPLAY, // appended last so persisted screen ids stay valid
    SCREEN_CLOCKIFY_SETTINGS,
    SCREEN_SET_AUTOOFF,
    SCREEN_POMODORO, // appended last so persisted screen ids stay valid
    SCREEN_MATTY,
    SCREEN_SET_UPDATE_CHANNEL,
    SCREEN_UPDATE_PROMPT, // startup check found a newer version
} screen_t;

#define HOME_APP_COUNT    9
#define SETTINGS_COUNT    6
#define STUDIO_MENU_COUNT 2
#define RADIO_MENU_COUNT  2
#define DISPLAY_MENU_COUNT 4
#define AUTOOFF_MENU_COUNT 2
#define CLOCKIFY_MENU_COUNT 2

// Clockify merge-gap presets (minutes; 0 = off)
static const int CLK_MERGE_PRESETS[] = {0, 5, 10, 15, 30};
#define CLK_MERGE_COUNT 5

// Latest dual-sensor temperature state (updated 1x/sec in app_main)
static bsp_temp_data_t s_temp = {0};

// On-stick cycle presets for Display Off, Auto-Off (seconds; 0 = Never), and USB-C charge limit (%)
static const uint16_t DISP_OFF_PRESETS_S[] = {30, 60, 120, 300, 600, 0};
#define DISP_OFF_PRESET_COUNT 6
static const uint16_t AUTO_OFF_PRESETS_S[] = {300, 900, 1800, 3600, 0};
#define AUTO_OFF_PRESET_COUNT 5
static const uint8_t CHARGE_LIMITS_PCT[] = {100, 80, 60};
#define CHARGE_LIMIT_COUNT 3
static const uint8_t BRIGHTNESS_PRESETS_PCT[] = {20, 40, 60, 80, 100};
#define BRIGHTNESS_PRESET_COUNT 5
static bool s_charge_held = false; // true while charging is paused because the limit was reached

static void format_dur_short(uint16_t sec, char *buf, size_t sz) {
    if (sec == 0) {
        snprintf(buf, sz, "Never");
    } else if (sec < 60) {
        snprintf(buf, sz, "%us", (unsigned)sec);
    } else if (sec % 3600 == 0) {
        snprintf(buf, sz, "%uh", (unsigned)(sec / 3600));
    } else if (sec % 60 == 0) {
        snprintf(buf, sz, "%um", (unsigned)(sec / 60));
    } else {
        snprintf(buf, sz, "%um%us", (unsigned)(sec / 60), (unsigned)(sec % 60));
    }
}

static uint16_t cycle_u16_preset(uint16_t cur, const uint16_t *presets, int count) {
    for (int i = 0; i < count; i++) {
        if (presets[i] == cur) return presets[(i + 1) % count];
    }
    return presets[0];
}

static uint8_t cycle_charge_limit(uint8_t cur) {
    for (int i = 0; i < CHARGE_LIMIT_COUNT; i++) {
        if (CHARGE_LIMITS_PCT[i] == cur) return CHARGE_LIMITS_PCT[(i + 1) % CHARGE_LIMIT_COUNT];
    }
    return CHARGE_LIMITS_PCT[0];
}

static uint8_t cycle_brightness(uint8_t cur) {
    for (int i = 0; i < BRIGHTNESS_PRESET_COUNT; i++) {
        if (BRIGHTNESS_PRESETS_PCT[i] == cur) return BRIGHTNESS_PRESETS_PCT[(i + 1) % BRIGHTNESS_PRESET_COUNT];
    }
    return 80;
}

// --- Custom Vector Icons (crisp at 135x240) ---

static void draw_icon_clockify(int cx, int cy, uint16_t accent) {
    // Stopwatch crown
    gfx_fill_round_rect(cx - 5, cy - 23, 10, 4, 1, accent);
    gfx_vline(cx, cy - 19, 3, accent);
    // Outer ring
    gfx_draw_ring(cx, cy, 17, 3, 100, accent, COL_BORDER);
    gfx_fill_circle(cx, cy, 13, COL_SURFACE);
    // Dial ticks (12, 3, 6, 9)
    gfx_vline(cx, cy - 11, 3, COL_MUTED);
    gfx_vline(cx, cy + 9, 3, COL_MUTED);
    gfx_hline(cx - 11, cy, 3, COL_MUTED);
    gfx_hline(cx + 9, cy, 3, COL_MUTED);
    // Hands (static: Home shows settings, never live state)
    float ang = 0.785f;
    int hx = cx + (int)(sinf(ang) * 9.0f);
    int hy = cy - (int)(cosf(ang) * 9.0f);
    gfx_line(cx, cy, hx, hy, COL_TEXT);
    gfx_line(cx, cy, cx + 5, cy + 4, accent);
    gfx_fill_circle(cx, cy, 2, COL_TEXT);
}

static void draw_icon_weather(int cx, int cy, int wmo_code, bool is_day) {
    bool is_rain = (wmo_code >= 51 && wmo_code <= 67) || (wmo_code >= 80 && wmo_code <= 82);
    bool is_snow = (wmo_code >= 71 && wmo_code <= 77) || wmo_code == 85 || wmo_code == 86;
    bool is_storm = (wmo_code >= 95);
    bool has_cloud = (wmo_code >= 1);

    // Sun or Moon behind/alone
    if (wmo_code <= 2) {
        int sx = has_cloud ? cx + 8 : cx;
        int sy = has_cloud ? cy - 8 : cy;
        if (is_day) {
            gfx_fill_circle(sx, sy, has_cloud ? 7 : 10, COL_ORANGE);
            if (!has_cloud) {
                // Crisp sun rays
                gfx_vline(sx, sy - 16, 4, COL_ORANGE);
                gfx_vline(sx, sy + 13, 4, COL_ORANGE);
                gfx_hline(sx - 16, sy, 4, COL_ORANGE);
                gfx_hline(sx + 13, sy, 4, COL_ORANGE);
                gfx_line(sx - 11, sy - 11, sx - 8, sy - 8, COL_ORANGE);
                gfx_line(sx + 11, sy - 11, sx + 8, sy - 8, COL_ORANGE);
                gfx_line(sx - 11, sy + 11, sx - 8, sy + 8, COL_ORANGE);
                gfx_line(sx + 11, sy + 11, sx + 8, sy + 8, COL_ORANGE);
            }
        } else {
            gfx_fill_circle(sx, sy, has_cloud ? 7 : 10, COL_SKY);
            gfx_fill_circle(sx + 4, sy - 2, has_cloud ? 5 : 8, COL_CARD);
        }
    }

    if (has_cloud) {
        uint16_t ccol = is_storm ? COL_MUTED : COL_TEXT;
        gfx_fill_circle(cx - 7, cy + 2, 7, ccol);
        gfx_fill_circle(cx + 2, cy - 2, 9, ccol);
        gfx_fill_circle(cx + 10, cy + 3, 6, ccol);
        gfx_fill_round_rect(cx - 13, cy + 2, 28, 7, 3, ccol);

        if (is_rain) {
            gfx_line(cx - 7, cy + 12, cx - 9, cy + 17, COL_SKY);
            gfx_line(cx, cy + 12, cx - 2, cy + 17, COL_SKY);
            gfx_line(cx + 7, cy + 12, cx + 5, cy + 17, COL_SKY);
        } else if (is_snow) {
            gfx_fill_circle(cx - 7, cy + 14, 1, COL_TEXT);
            gfx_fill_circle(cx, cy + 16, 1, COL_TEXT);
            gfx_fill_circle(cx + 7, cy + 14, 1, COL_TEXT);
        } else if (is_storm) {
            gfx_line(cx + 1, cy + 10, cx - 3, cy + 15, COL_ORANGE);
            gfx_hline(cx - 3, cy + 15, 6, COL_ORANGE);
            gfx_line(cx + 3, cy + 15, cx - 1, cy + 20, COL_ORANGE);
        }
    }
}

static void draw_icon_mic(int cx, int cy, uint16_t accent, bool active) {
    // Capsule body
    gfx_fill_round_rect(cx - 6, cy - 17, 13, 20, 6, active ? COL_RED : accent);
    // Grille lines
    gfx_hline(cx - 3, cy - 11, 7, COL_SURFACE);
    gfx_hline(cx - 3, cy - 7, 7, COL_SURFACE);
    // U-cradle & stand
    gfx_draw_circle(cx, cy - 1, 10, COL_TEXT);
    gfx_fill_rect(cx - 11, cy - 12, 23, 11, COL_SURFACE);
    // Redraw capsule cleanly over cradle mask
    gfx_fill_round_rect(cx - 6, cy - 17, 13, 20, 6, active ? COL_RED : accent);
    gfx_hline(cx - 3, cy - 11, 7, COL_SURFACE);
    gfx_hline(cx - 3, cy - 7, 7, COL_SURFACE);
    gfx_vline(cx, cy + 9, 7, COL_TEXT);
    gfx_hline(cx - 6, cy + 16, 13, COL_TEXT);
    // Subtle sound waves on sides
    gfx_vline(cx - 14, cy - 10, 6, accent);
    gfx_vline(cx + 14, cy - 10, 6, accent);
}

static void draw_icon_imu(int cx, int cy, uint16_t accent, float roll_deg) {
    gfx_draw_ring(cx, cy, 17, 2, 100, accent, COL_BORDER);
    gfx_fill_circle(cx, cy, 14, COL_SURFACE);
    float rad = roll_deg * 0.017453f;
    int dx = (int)(cosf(rad) * 11.0f);
    int dy = (int)(sinf(rad) * 11.0f);
    gfx_line(cx - dx, cy - dy, cx + dx, cy + dy, accent);
    gfx_line(cx - dx, cy - dy + 1, cx + dx, cy + dy + 1, accent);
    gfx_fill_circle(cx, cy, 3, COL_ORANGE);
}

static void draw_icon_ruler(int cx, int cy, uint16_t accent) {
    // Sleek angled/horizontal ruler bar with precision tick marks
    gfx_fill_round_rect(cx - 19, cy - 8, 38, 16, 4, COL_SURFACE);
    gfx_draw_round_rect(cx - 19, cy - 8, 38, 16, 4, accent);
    for (int i = 0; i <= 6; i++) {
        int tx = cx - 15 + i * 5;
        int th = (i % 2 == 0) ? 8 : 5;
        gfx_vline(tx, cy - 7, th, (i == 0 || i == 6) ? COL_TEXT : accent);
    }
    // Small double-headed measurement arrows underneath
    gfx_hline(cx - 14, cy + 13, 28, COL_MUTED);
    gfx_pixel(cx - 13, cy + 12, COL_MUTED);
    gfx_pixel(cx - 13, cy + 14, COL_MUTED);
    gfx_pixel(cx + 13, cy + 12, COL_MUTED);
    gfx_pixel(cx + 13, cy + 14, COL_MUTED);
}

static void draw_icon_games(int cx, int cy, uint16_t accent) {
    // Sleek retro-modern gamepad silhouette
    gfx_fill_round_rect(cx - 19, cy - 10, 38, 22, 8, COL_SURFACE);
    gfx_draw_round_rect(cx - 19, cy - 10, 38, 22, 8, accent);
    // D-pad on left
    gfx_fill_rect(cx - 13, cy - 1, 10, 3, COL_TEXT);
    gfx_fill_rect(cx - 9, cy - 5, 3, 11, COL_TEXT);
    // Action buttons on right
    gfx_fill_circle(cx + 8, cy + 2, 3, accent);
    gfx_fill_circle(cx + 13, cy - 3, 3, COL_ORANGE);
}

static void draw_icon_settings(int cx, int cy, uint16_t accent) {
    // 3 sleek horizontal slider bars (modern Settings symbol)
    int ys[3] = {cy - 10, cy, cy + 10};
    int knobs[3] = {cx - 5, cx + 6, cx - 2};
    for (int i = 0; i < 3; i++) {
        gfx_fill_round_rect(cx - 14, ys[i] - 1, 28, 3, 1, COL_BORDER_HI);
        gfx_fill_round_rect(cx - 14, ys[i] - 1, (knobs[i] - (cx - 14)), 3, 1, accent);
        gfx_fill_circle(knobs[i], ys[i], 4, COL_TEXT);
        gfx_draw_circle(knobs[i], ys[i], 4, accent);
    }
}

// --- Shared Chrome: Modern Top Status Bar & Bottom Action Pill ---

static void draw_status_bar(const char *title, const bsp_power_data_t *pwr, const matos_net_state_t *net, const matos_mic_state_t *mic) {
    bool hot = s_temp.high_warn || s_temp.critical;
    if (hot) {
        // High-Temperature Alert Top Bar (replaces normal title with unmistakable red warning bar!)
        gfx_fill_rect(0, 0, BSP_LCD_W, 22, COL_RED);
        gfx_hline(0, 21, BSP_LCD_W, COL_ORANGE);
        char hbuf[20];
        snprintf(hbuf, sizeof(hbuf), "HIGH TEMP %dC", (int)roundf(s_temp.max_display_c));
        gfx_text(5, 7, hbuf, COL_TEXT, 1);

        int pct = pwr->ok ? pwr->battery_pct : 0;
        gfx_draw_round_rect(94, 6, 18, 10, 2, COL_TEXT);
        gfx_fill_rect(112, 9, 2, 4, COL_TEXT);
        int fill_w = (pct * 14) / 100;
        if (fill_w > 0) {
            gfx_fill_rect(96, 8, fill_w, 6, COL_TEXT);
        }
        char pbuf[16];
        snprintf(pbuf, sizeof(pbuf), "%d", pct);
        gfx_text(116, 7, pbuf, COL_TEXT, 1);
        return;
    }

    gfx_fill_rect(0, 0, BSP_LCD_W, 22, COL_BG);
    gfx_hline(8, 21, BSP_LCD_W - 16, COL_SURFACE);

    // Left: accent dot + label
    gfx_fill_circle(11, 11, 3, COL_ORANGE);
    gfx_text(18, 7, title, COL_TEXT, 1);

    // Right: BLE dot + Wi-Fi indicator + Battery capsule
    if (mic->ble_connected || mic->ble_ready) {
        gfx_fill_circle(76, 11, 2, mic->ble_connected ? COL_SKY : COL_DIM);
    }
    uint16_t wifi_col = net->connected ? COL_GREEN : (net->connecting ? COL_ORANGE : COL_DIM);
    gfx_fill_circle(85, 11, 3, wifi_col);
    if (net->connecting && !net->connected) {
        gfx_pixel(85, 6, COL_ORANGE);
    }

    // Mini battery capsule (x=94..112)
    int pct = pwr->ok ? pwr->battery_pct : 0;
    uint16_t bat_col = pwr->usb_connected ? COL_SKY : (pct > 25 ? COL_GREEN : COL_RED);
    gfx_draw_round_rect(94, 6, 18, 10, 2, COL_MUTED);
    gfx_fill_rect(112, 9, 2, 4, COL_MUTED);
    int fill_w = (pct * 14) / 100;
    if (fill_w > 0) {
        gfx_fill_rect(96, 8, fill_w, 6, bat_col);
    }
    char pbuf[16];
    snprintf(pbuf, sizeof(pbuf), "%d", pct);
    gfx_text(116, 7, pbuf, COL_MUTED, 1);
}

static void draw_footer(const char *hint_a, const char *hint_b, const bsp_buttons_t *btn) {
    int y = BSP_LCD_H - 22;
    gfx_fill_round_rect(6, y, BSP_LCD_W - 12, 18, 6, COL_SURFACE);
    gfx_draw_round_rect(6, y, BSP_LCD_W - 12, 18, 6, COL_BORDER);

    // Animated Long-Press hold fill bars (Left/M5 = Blue, Right/Side = Orange)
    if (btn && btn->a_hold_pct > 5 && hint_a && hint_a[0] != '\0') {
        int w = (btn->a_hold_pct * (BSP_LCD_W / 2 - 10)) / 100;
        gfx_fill_round_rect(8, y + 14, w, 3, 1, COL_SKY);
    }
    if (btn && btn->b_hold_pct > 5 && hint_b && hint_b[0] != '\0') {
        int w = (btn->b_hold_pct * (BSP_LCD_W / 2 - 10)) / 100;
        gfx_fill_round_rect(BSP_LCD_W - 8 - w, y + 14, w, 3, 1, COL_ORANGE);
    }

    // Left = M5 button action in BLUE (hidden when empty); Right = Side/Back action in ORANGE (hidden when empty)
    if (hint_a && hint_a[0] != '\0') {
        gfx_text(11, y + 5, hint_a, COL_SKY, 1);
    }
    if (hint_b && hint_b[0] != '\0') {
        int bw = (int)strlen(hint_b) * 6;
        gfx_text(BSP_LCD_W - 11 - bw, y + 5, hint_b, COL_ORANGE, 1);
    }
}

// Without a valid clock (fresh boot) the weather refresh also fetches the time and time zone
static int64_t s_matty_clock_try_us = 0;
static void matty_kick_clock(void) {
    s_matty_clock_try_us = esp_timer_get_time();
    if (time(NULL) < 1700000000) {
        if (!matos_ble_proxy_ready()) matos_wifi_request();
        matos_weather_refresh();
    }
}

static void matty_open(void) {
    matty_kick_clock();
    matos_matty_enter();
}

// --- Layer 1: Horizontal Sliding Card Carousel ---

// Home shows SETTINGS only (project, location, mode, ...) - never live data, so it needs no queries or redraws.
static int build_visible_home_apps(uint16_t mask, int out_apps[HOME_APP_COUNT]) {
    // Order comes from the config (bit index = app bit, home idx = bit except Matty: bit 7 -> idx 8)
    uint8_t order[8];
    matos_config_get_app_order(order);
    int n = 0;
    for (int k = 0; k < 8; k++) {
        int b = order[k] & 7;
        if (mask & (1u << b)) {
            out_apps[n++] = (b == 7) ? 8 : b;
        }
    }
    out_apps[n++] = 7; // Settings is always accessible
    return n;
}

static void render_home_carousel(float carousel_pos, int selected, const int *visible_apps, int visible_count,
                                 const bsp_buttons_t *btn, const bsp_power_data_t *pwr,
                                 const matos_net_state_t *net, const matos_mic_state_t *mic,
                                 const matos_clockify_state_t *clk,
                                 const matos_ruler_state_t *ruler, const matos_weather_state_t *wx) {
    gfx_clear(COL_BG);
    draw_status_bar("MatOS", pwr, net, mic);

    const char *titles[HOME_APP_COUNT] = {"Clockify", "Weather", "Mic PTT", "Horizon", "Walkie", "Games", "Pomodoro", "Settings", "Matty on"};
    uint16_t accents[HOME_APP_COUNT] = {COL_SKY, COL_ORANGE, COL_ROSE, COL_VIOLET, COL_TEAL, COL_GREEN, COL_ROSE, COL_TEAL, gfx_rgb(255, 170, 140)};
    uint16_t darks[HOME_APP_COUNT]   = {COL_SKY_DK, COL_SKY_DK, COL_ROSE_DK, COL_VIOLET_DK, COL_TEAL_DK, COL_GREEN_DK, COL_ROSE_DK, COL_TEAL_DK, gfx_rgb(92, 46, 38)};

    const int card_w = 104;
    const int card_h = 152;
    const int card_y = 32;
    const int stride = 114;
    const int center_x = (BSP_LCD_W - card_w) / 2; // 15

    // Draw enabled app cards (+ circular wrap when >= 3 cards)
    for (int slot = 0; slot < visible_count; slot++) {
        int i = visible_apps[slot];
        float diff = (float)slot - carousel_pos;
        if (visible_count >= 3) {
            if (diff > visible_count / 2.0f) diff -= visible_count;
            if (diff < -visible_count / 2.0f) diff += visible_count;
        }
        if (fabsf(diff) > 1.35f) continue;

        int cx_card = center_x + (int)roundf(diff * stride);
        float focus = 1.0f - fminf(1.0f, fabsf(diff));
        int y_off = (int)((1.0f - focus) * 8.0f); // Neighbor cards sit slightly lower for depth
        int ch = card_h - y_off * 2;
        int cy_card = card_y + y_off;

        uint16_t acc = accents[i];
        uint16_t dk = darks[i];
        uint16_t border_col = (focus > 0.7f) ? acc : COL_BORDER;

        // Card shell + top accent gradient header
        gfx_fill_round_rect(cx_card, cy_card, card_w, ch, 12, COL_CARD);
        gfx_fill_grad_v(cx_card + 2, cy_card + 2, card_w - 4, 48, dk, COL_CARD);
        gfx_draw_round_rect(cx_card, cy_card, card_w, ch, 12, border_col);

        // Top accent pill bar
        gfx_fill_round_rect(cx_card + card_w / 2 - 14, cy_card + 6, 28, 3, 1, acc);

        // Centered vector icon badge
        int icx = cx_card + card_w / 2;
        int icy = cy_card + 48;
        if (i == 0) {
            draw_icon_clockify(icx, icy, acc);
        } else if (i == 1) {
            draw_icon_weather(icx, icy, 1, true);
        } else if (i == 2) {
            draw_icon_mic(icx, icy, acc, false);
        } else if (i == 3) {
            draw_icon_imu(icx, icy, acc, 0.0f);
        } else if (i == 4) {
            // Walkie-Talkie icon (radio body + antenna + wave arcs)
            gfx_fill_round_rect(icx - 9, icy - 4, 18, 22, 4, acc);
            gfx_fill_rect(icx - 5, icy - 14, 3, 11, acc);
            gfx_fill_round_rect(icx - 6, icy + 1, 12, 7, 2, COL_BG);
            gfx_fill_rect(icx - 5, icy + 11, 10, 2, COL_BG);
            gfx_fill_rect(icx - 5, icy + 14, 10, 2, COL_BG);
            gfx_draw_circle(icx + 4, icy - 11, 4, COL_SKY);
            gfx_draw_circle(icx + 4, icy - 11, 8, COL_SKY);
        } else if (i == 5) {
            draw_icon_games(icx, icy, acc);
        } else if (i == 6) {
            // Tomato icon (red body + green leaf)
            gfx_fill_circle(icx, icy + 4, 15, acc);
            gfx_fill_rect(icx - 1, icy - 14, 3, 5, COL_GREEN);
            gfx_fill_rect(icx - 8, icy - 10, 7, 3, COL_GREEN);
            gfx_fill_rect(icx + 2, icy - 10, 7, 3, COL_GREEN);
        } else if (i == 8) {
            // Matty icon (round bear head with ears, big eyes and a cat mouth)
            gfx_fill_circle(icx - 11, icy - 9, 6, acc);
            gfx_fill_circle(icx + 11, icy - 9, 6, acc);
            gfx_fill_circle(icx - 11, icy - 9, 3, COL_ROSE);
            gfx_fill_circle(icx + 11, icy - 9, 3, COL_ROSE);
            gfx_fill_circle(icx - 6, icy + 4, 15, acc);
            gfx_fill_circle(icx + 6, icy + 4, 15, acc);
            gfx_fill_circle(icx - 7, icy + 1, 4, gfx_rgb(34, 26, 52));
            gfx_fill_circle(icx + 7, icy + 1, 4, gfx_rgb(34, 26, 52));
            gfx_fill_circle(icx - 8, icy, 1, COL_TEXT);
            gfx_fill_circle(icx + 6, icy, 1, COL_TEXT);
            gfx_fill_circle(icx - 12, icy + 8, 2, COL_ROSE);
            gfx_fill_circle(icx + 12, icy + 8, 2, COL_ROSE);
            gfx_hline(icx - 4, icy + 9, 3, gfx_rgb(60, 36, 64));
            gfx_hline(icx + 2, icy + 9, 3, gfx_rgb(60, 36, 64));
            gfx_pixel(icx - 4, icy + 8, gfx_rgb(60, 36, 64));
            gfx_pixel(icx + 4, icy + 8, gfx_rgb(60, 36, 64));
        } else {
            draw_icon_settings(icx, icy, acc);
        }

        // App Title
        gfx_text_centered_in(cx_card, card_w, cy_card + 82, titles[i], COL_TEXT, 2);
        if (i == 8) gfx_text_centered_in(cx_card, card_w, cy_card + 100, "a Stick", COL_TEXT, 2); // full name: Matty on a Stick

        // Live contextual status pill inside each card
        char pill[20] = "";
        uint16_t pill_bg = COL_SURFACE;
        uint16_t pill_fg = COL_MUTED;
        if (i == 0) {
            snprintf(pill, sizeof(pill), "%.12s", clk->project_name);
            pill_bg = COL_SKY_DK;
            pill_fg = COL_SKY;
        } else if (i == 1) {
            snprintf(pill, sizeof(pill), "%.12s", wx->location);
            pill_bg = COL_SKY_DK;
            pill_fg = COL_SKY;
        } else if (i == 2) {
            snprintf(pill, sizeof(pill), "%s", mic->mode == MIC_MODE_BLE ? "BLE MODE" : "WIFI MODE");
            pill_bg = mic->mode == MIC_MODE_BLE ? COL_SKY_DK : COL_GREEN_DK;
            pill_fg = mic->mode == MIC_MODE_BLE ? COL_SKY : COL_GREEN;
        } else if (i == 3) {
            snprintf(pill, sizeof(pill), "6-DOF");
            pill_bg = COL_VIOLET_DK;
            pill_fg = COL_VIOLET;
        } else if (i == 4) {
            snprintf(pill, sizeof(pill), "ESP-NOW");
            pill_bg = COL_TEAL_DK;
            pill_fg = COL_TEAL;
        } else if (i == 5) {
            snprintf(pill, sizeof(pill), "%d GAMES", GAME_COUNT);
            pill_bg = COL_GREEN_DK;
            pill_fg = COL_GREEN;
        } else if (i == 6) {
            matos_pomo_state_t ps;
            matos_pomodoro_get_state(&ps);
            snprintf(pill, sizeof(pill), "%u/%u MIN", (unsigned)ps.work_min, (unsigned)ps.break_min);
            pill_bg = COL_ROSE_DK;
            pill_fg = COL_ROSE;
        } else if (i == 8) {
            snprintf(pill, sizeof(pill), "%s", matos_matty_mood_label());
            pill_bg = gfx_rgb(92, 46, 38);
            pill_fg = gfx_rgb(255, 170, 140);
        } else {
            snprintf(pill, sizeof(pill), "5 OPTIONS");
            pill_bg = COL_TEAL_DK;
            pill_fg = COL_TEAL;
        }

        if (i != 8) { // Matty needs no status badge
            gfx_fill_round_rect(cx_card + 12, cy_card + 114, card_w - 24, 22, 6, pill_bg);
            gfx_text_centered_in(cx_card + 12, card_w - 24, cy_card + 121, pill, pill_fg, 1);
        }
    }

    // Modern Pagination Dots (active dot expands into pill)
    int total_dots_w = (visible_count - 1) * 10 + 18;
    int dx = (BSP_LCD_W - total_dots_w) / 2;
    int dy = 196;
    for (int slot = 0; slot < visible_count; slot++) {
        if (slot == selected) {
            gfx_fill_round_rect(dx, dy, 16, 5, 2, accents[visible_apps[slot]]);
            dx += 20;
        } else {
            gfx_fill_circle(dx + 2, dy + 2, 2, COL_BORDER_HI);
            dx += 10;
        }
    }

    draw_footer("Next/Open", "Prev", btn);
    gfx_flush();
}

// --- Layer 2: Multi-Layer Games Hub ---

static void render_games_menu(int game_sel, const bsp_buttons_t *btn,
                              const bsp_power_data_t *pwr, const matos_net_state_t *net,
                              const matos_mic_state_t *mic) {
    gfx_clear(COL_BG);
    draw_status_bar("GAMES", pwr, net, mic);

    uint16_t cols[GAME_COUNT] = {COL_SKY, COL_ROSE, COL_GREEN};

    for (int i = 0; i < GAME_COUNT; i++) {
        int y = 32 + i * 56;
        bool active = (i == game_sel);
        gfx_fill_round_rect(8, y, BSP_LCD_W - 16, 48, 10, active ? COL_CARD_HI : COL_CARD);
        gfx_draw_round_rect(8, y, BSP_LCD_W - 16, 48, 10, active ? cols[i] : COL_BORDER);
        gfx_fill_round_rect(13, y + 8, 3, 32, 1, cols[i]);

        gfx_text(22, y + 8, matos_games_name((matos_game_id_t)i), active ? COL_TEXT : COL_MUTED, 1);
        gfx_text(22, y + 21, matos_games_subtitle((matos_game_id_t)i), active ? cols[i] : COL_DIM, 1);

        char hi[18];
        snprintf(hi, sizeof(hi), "BEST: %d", matos_games_get_highscore((matos_game_id_t)i));
        gfx_text(22, y + 34, hi, active ? COL_ORANGE : COL_DIM, 1);
        gfx_text(BSP_LCD_W - 20, y + 20, ">", active ? cols[i] : COL_DIM, 1);
    }

    draw_footer("Next/Play", "Prev/Home", btn);
    gfx_flush();
}

// --- Layer 2: Multi-Layer Settings Hub ---

// Compact version for narrow lines: "0.11.4-beta.1" -> "0.11.4b1", "-alpha.2" -> "a2", "-rc.1" -> "rc1"
static void short_ver(const char *v, char *out, size_t n) {
    if (*v == 'v' || *v == 'V') v++;
    int core = (int)strcspn(v, "-+");
    snprintf(out, n, "%.*s", core, v);
    if (v[core] != '-') return;
    const char *pre = v + core + 1;
    const char *num = pre + strcspn(pre, "0123456789+");
    char tag[4];
    if (strncmp(pre, "beta", 4) == 0) snprintf(tag, sizeof(tag), "b");
    else if (strncmp(pre, "alpha", 5) == 0) snprintf(tag, sizeof(tag), "a");
    else if (strncmp(pre, "rc", 2) == 0) snprintf(tag, sizeof(tag), "rc");
    else snprintf(tag, sizeof(tag), "-%.2s", pre);
    size_t len = strlen(out);
    if (len < n) snprintf(out + len, n - len, "%s%.*s", tag, (int)strcspn(num, ".+"), num);
}

// The full version if it has at most max_chars characters, else the compact one
static void fit_ver(const char *v, int max_chars, char *out, size_t n) {
    if (*v == 'v' || *v == 'V') v++;
    if ((int)strlen(v) <= max_chars) snprintf(out, n, "%s", v);
    else short_ver(v, out, n);
}

static void render_settings_menu(int set_sel, const bsp_buttons_t *btn,
                                 const bsp_power_data_t *pwr, const matos_net_state_t *net,
                                 const matos_mic_state_t *mic, const matos_pair_state_t *pair) {
    gfx_clear(COL_BG);
    draw_status_bar("SETTINGS", pwr, net, mic);

    bool rw = true, rb = true;
    matos_config_get_radios(&rw, &rb);
    bool usb_host = matos_config_usb_connected();
    bool stu_wifi_ok = matos_studio_wifi_reachable();

    const char *names[SETTINGS_COUNT] = {"Studio", "Wi-Fi & BLE", "Display Off", "Auto-Off", "Power & Bat", "System Info"};
    char subs[SETTINGS_COUNT][24];
    if (!pair->paired) {
        snprintf(subs[0], sizeof(subs[0]), "Not paired");
    } else if (usb_host) {
        snprintf(subs[0], sizeof(subs[0]), "Link: USB-C");
    } else if (stu_wifi_ok) {
        snprintf(subs[0], sizeof(subs[0]), "Link: Wi-Fi");
    } else if (mic->ble_connected) {
        snprintf(subs[0], sizeof(subs[0]), "Link: BLE");
    } else if (!rw && !rb) {
        snprintf(subs[0], sizeof(subs[0]), "Radios: OFF");
    } else {
        snprintf(subs[0], sizeof(subs[0]), "%.15s", strlen(pair->studio_name) ? pair->studio_name : "Paired");
    }
    matos_power_cfg_t pcfg;
    matos_config_get_power(&pcfg);
    char d_bat[8], d_usb[8], o_bat[8], o_usb[8];
    format_dur_short(pcfg.display_off_bat_s, d_bat, sizeof(d_bat));
    format_dur_short(pcfg.display_off_usb_s, d_usb, sizeof(d_usb));
    format_dur_short(pcfg.auto_off_bat_s, o_bat, sizeof(o_bat));
    format_dur_short(pcfg.auto_off_usb_s, o_usb, sizeof(o_usb));
    snprintf(subs[1], sizeof(subs[1]), "W:%s B:%s", rw ? "Auto" : "OFF", rb ? "Auto" : "OFF");
    snprintf(subs[2], sizeof(subs[2]), "B:%s U:%s", d_bat, d_usb);
    snprintf(subs[3], sizeof(subs[3]), "B:%s U:%s", o_bat, o_usb);
    snprintf(subs[4], sizeof(subs[4]), "%umV (%d%%)", pwr->battery_mv, pwr->battery_pct);
    char sv[20];
    fit_ver(MATOS_VERSION, 14, sv, sizeof(sv));
    snprintf(subs[5], sizeof(subs[5]), "v%s", sv);
    uint16_t cols[SETTINGS_COUNT] = {pair->paired ? COL_GREEN : COL_TEAL, COL_SKY, COL_ORANGE, COL_RED, COL_GREEN, COL_VIOLET};

    for (int i = 0; i < SETTINGS_COUNT; i++) {
        int y = 24 + i * 31;
        bool active = (i == set_sel);
        gfx_fill_round_rect(8, y, BSP_LCD_W - 16, 28, 8, active ? COL_CARD_HI : COL_CARD);
        gfx_draw_round_rect(8, y, BSP_LCD_W - 16, 28, 8, active ? cols[i] : COL_BORDER);
        // Colored left accent pill
        gfx_fill_round_rect(13, y + 5, 3, 18, 1, cols[i]);
        gfx_text(21, y + 3, names[i], active ? COL_TEXT : COL_MUTED, 1);
        gfx_text(21, y + 15, subs[i], active ? cols[i] : COL_DIM, 1);
        // Right chevron
        gfx_text(BSP_LCD_W - 21, y + 10, ">", active ? cols[i] : COL_DIM, 1);
    }

    draw_footer("Next/Open", "Prev/Home", btn);
    gfx_flush();
}

// --- Layer 3a (Settings -> Studio): Studio Link Controls + Pairing + OTA ---

static const char *channel_label(uint8_t ch) {
    return ch == MATOS_CH_ALPHA ? "Alpha" : ch == MATOS_CH_BETA ? "Beta" : "Stable";
}

static void render_settings_studio(int studio_sel, const bsp_buttons_t *btn,
                                   const bsp_power_data_t *pwr, const matos_net_state_t *net,
                                   const matos_mic_state_t *mic, const matos_pair_state_t *pair) {
    gfx_clear(COL_BG);
    draw_status_bar("STUDIO", pwr, net, mic);

    bool rw = true, rb = true;
    matos_config_get_radios(&rw, &rb);
    bool usb_host = matos_config_usb_connected();
    bool stu_wifi_ok = matos_studio_wifi_reachable();

    // Live Studio Link Banner (auto-selects USB-C -> Wi-Fi -> BLE)
    const char *link_lbl = "STUDIO: SEARCHING";
    uint16_t link_col = COL_ORANGE;
    uint16_t link_bg  = COL_ORANGE_DK;
    if (usb_host) {
        link_lbl = "ACTIVE: USB-C";
        link_col = COL_ORANGE;
        link_bg  = COL_ORANGE_DK;
    } else if (stu_wifi_ok) {
        link_lbl = "ACTIVE: WI-FI";
        link_col = COL_GREEN;
        link_bg  = COL_GREEN_DK;
    } else if (mic->ble_connected) {
        link_lbl = "ACTIVE: BLE";
        link_col = COL_SKY;
        link_bg  = COL_SKY_DK;
    } else if (!rw && !rb) {
        link_lbl = "WIRELESS: OFF";
        link_col = COL_MUTED;
        link_bg  = COL_SURFACE;
    }
    gfx_fill_round_rect(8, 26, BSP_LCD_W - 16, 20, 6, link_bg);
    gfx_draw_round_rect(8, 26, BSP_LCD_W - 16, 20, 6, link_col);
    gfx_text_centered(32, link_lbl, link_col, 1);

    const char *names[STUDIO_MENU_COUNT] = {"Pairing", "Software Update"};
    char subs[STUDIO_MENU_COUNT][24];
    snprintf(subs[0], sizeof(subs[0]), "%.15s", pair->paired ? (strlen(pair->studio_name) ? pair->studio_name : "Paired") : "Not paired");
    char sv[20];
    if (net->sw_checked && net->sw_update_avail) {
        fit_ver(net->sw_latest_ver, 9, sv, sizeof(sv));
        snprintf(subs[1], sizeof(subs[1]), "New: v%.17s", sv);
    } else {
        // 15 characters fit next to the chevron; the channel goes first when space runs out
        const char *chl = channel_label(matos_config_get_update_channel());
        fit_ver(MATOS_VERSION, 13 - (int)strlen(chl), sv, sizeof(sv));
        if (strlen(sv) + strlen(chl) + 2 <= 15) snprintf(subs[1], sizeof(subs[1]), "v%s %s", sv, chl);
        else snprintf(subs[1], sizeof(subs[1]), "v%s", sv);
    }

    uint16_t cols[STUDIO_MENU_COUNT] = {
        pair->paired ? COL_GREEN : COL_ORANGE,
        net->sw_update_avail ? COL_GREEN : COL_VIOLET,
    };

    for (int i = 0; i < STUDIO_MENU_COUNT; i++) {
        int y = 54 + i * 44;
        bool active = (i == studio_sel);
        gfx_fill_round_rect(8, y, BSP_LCD_W - 16, 40, 8, active ? COL_CARD_HI : COL_CARD);
        gfx_draw_round_rect(8, y, BSP_LCD_W - 16, 40, 8, active ? cols[i] : COL_BORDER);
        gfx_fill_round_rect(13, y + 7, 3, 26, 1, cols[i]);
        gfx_text(21, y + 7, names[i], active ? COL_TEXT : COL_MUTED, 1);
        gfx_text(21, y + 22, subs[i], active ? cols[i] : COL_DIM, 1);
        gfx_text(BSP_LCD_W - 21, y + 15, ">", active ? cols[i] : COL_DIM, 1);
    }

    gfx_text_centered(192, "Auto: USB > Wi-Fi > BLE", COL_DIM, 1);
    draw_footer("Next/Open", "Prev/Back", btn);
    gfx_flush();
}

// --- Layer 3b (Settings -> Wi-Fi & BLE): Master Hardware Radios (ON-DEMAND vs OFF) ---

static void render_settings_radios(int radio_sel, const bsp_buttons_t *btn,
                                   const bsp_power_data_t *pwr, const matos_net_state_t *net,
                                   const matos_mic_state_t *mic) {
    gfx_clear(COL_BG);
    draw_status_bar("WIFI & BLE", pwr, net, mic);

    bool rw = true, rb = true;
    matos_config_get_radios(&rw, &rb);

    // Card 0: Master Wi-Fi Radio
    bool a0 = (radio_sel == 0);
    uint16_t c0 = rw ? COL_GREEN : COL_RED;
    gfx_fill_round_rect(8, 30, BSP_LCD_W - 16, 68, 10, a0 ? COL_CARD_HI : COL_CARD);
    gfx_draw_round_rect(8, 30, BSP_LCD_W - 16, 68, 10, a0 ? c0 : COL_BORDER);
    gfx_fill_round_rect(13, 38, 3, 52, 1, c0);
    gfx_text(22, 38, "Wi-Fi Radio", a0 ? COL_TEXT : COL_MUTED, 1);
    gfx_text(22, 54, rw ? "ON-DEMAND" : "COMPLETELY OFF", c0, 1);
    char wsub[22];
    if (!rw) {
        snprintf(wsub, sizeof(wsub), "Internet & LAN off");
    } else if (net->connected) {
        snprintf(wsub, sizeof(wsub), "%.16s", net->ssid);
    } else {
        snprintf(wsub, sizeof(wsub), "%s", net->connecting ? "Connecting..." : "Standby");
    }
    gfx_text(22, 72, wsub, COL_MUTED, 1);

    // Card 1: Master Bluetooth LE Radio
    bool a1 = (radio_sel == 1);
    uint16_t c1 = rb ? COL_SKY : COL_RED;
    gfx_fill_round_rect(8, 106, BSP_LCD_W - 16, 68, 10, a1 ? COL_CARD_HI : COL_CARD);
    gfx_draw_round_rect(8, 106, BSP_LCD_W - 16, 68, 10, a1 ? c1 : COL_BORDER);
    gfx_fill_round_rect(13, 114, 3, 52, 1, c1);
    gfx_text(22, 114, "Bluetooth LE", a1 ? COL_TEXT : COL_MUTED, 1);
    gfx_text(22, 130, rb ? "ON-DEMAND" : "COMPLETELY OFF", c1, 1);
    const char *bsub = !rb ? "All BLE disabled" : (mic->ble_connected ? "Connected" : "Auto / Fallback");
    gfx_text(22, 148, bsub, COL_MUTED, 1);

    // Compact note
    gfx_text_centered(184, "On-Demand saves bat", COL_DIM, 1);
    gfx_text_centered(197, "Hold M5 to toggle", COL_MUTED, 1);

    draw_footer("Next/Tgl", "Prev/Back", btn);
    gfx_flush();
}

// --- Layer 3c (Settings -> Display): Brightness, Battery timeout, USB-C timeout + Shake to Wake ---

static void render_settings_display(int display_sel, const bsp_buttons_t *btn,
                                    const bsp_power_data_t *pwr, const matos_net_state_t *net,
                                    const matos_mic_state_t *mic) {
    gfx_clear(COL_BG);
    draw_status_bar("DISPLAY", pwr, net, mic);

    matos_power_cfg_t pcfg;
    matos_config_get_power(&pcfg);

    const char *names[DISPLAY_MENU_COUNT] = {"Brightness", "On Battery", "Plugged In", "Shake to Wake"};
    char subs[DISPLAY_MENU_COUNT][24];
    char d_bat[12], d_usb[12];
    format_dur_short(pcfg.display_off_bat_s, d_bat, sizeof(d_bat));
    format_dur_short(pcfg.display_off_usb_s, d_usb, sizeof(d_usb));
    snprintf(subs[0], sizeof(subs[0]), "%u%%", (unsigned)pcfg.display_brightness_pct);
    snprintf(subs[1], sizeof(subs[1]), "%s%s", d_bat, !pwr->usb_connected ? " (active)" : "");
    snprintf(subs[2], sizeof(subs[2]), "%s%s", d_usb, pwr->usb_connected ? " (active)" : "");
    snprintf(subs[3], sizeof(subs[3]), "%s", pcfg.shake_wake ? "ON (uses energy)" : "OFF");
    uint16_t cols[DISPLAY_MENU_COUNT] = {COL_ORANGE, COL_ORANGE, COL_SKY, pcfg.shake_wake ? COL_GREEN : COL_MUTED};

    for (int i = 0; i < DISPLAY_MENU_COUNT; i++) {
        int y = 26 + i * 47;
        bool active = (i == display_sel);
        gfx_fill_round_rect(8, y, BSP_LCD_W - 16, 42, 9, active ? COL_CARD_HI : COL_CARD);
        gfx_draw_round_rect(8, y, BSP_LCD_W - 16, 42, 9, active ? cols[i] : COL_BORDER);
        gfx_fill_round_rect(13, y + 7, 3, 28, 1, cols[i]);
        gfx_text(22, y + 6, names[i], active ? COL_TEXT : COL_MUTED, 1);
        gfx_text(22, y + 23, subs[i], cols[i], 1);
    }

    draw_footer("Next/Cycle", "Prev/Back", btn);
    gfx_flush();
}

// --- Layer 3d (Settings -> Auto-Off): Battery vs Plugged In full power-off ---

static void render_settings_autooff(int autooff_sel, const bsp_buttons_t *btn,
                                    const bsp_power_data_t *pwr, const matos_net_state_t *net,
                                    const matos_mic_state_t *mic) {
    gfx_clear(COL_BG);
    draw_status_bar("AUTO-OFF", pwr, net, mic);

    matos_power_cfg_t pcfg;
    matos_config_get_power(&pcfg);

    const char *names[AUTOOFF_MENU_COUNT] = {"On Battery", "Plugged In"};
    char subs[AUTOOFF_MENU_COUNT][24];
    char o_bat[12], o_usb[12];
    format_dur_short(pcfg.auto_off_bat_s, o_bat, sizeof(o_bat));
    format_dur_short(pcfg.auto_off_usb_s, o_usb, sizeof(o_usb));
    snprintf(subs[0], sizeof(subs[0]), "%s%s", o_bat, !pwr->usb_connected ? " (active)" : "");
    snprintf(subs[1], sizeof(subs[1]), "%s%s", o_usb, pwr->usb_connected ? " (active)" : "");
    uint16_t cols[AUTOOFF_MENU_COUNT] = {COL_RED, COL_SKY};

    for (int i = 0; i < AUTOOFF_MENU_COUNT; i++) {
        int y = 32 + i * 62;
        bool active = (i == autooff_sel);
        gfx_fill_round_rect(8, y, BSP_LCD_W - 16, 54, 10, active ? COL_CARD_HI : COL_CARD);
        gfx_draw_round_rect(8, y, BSP_LCD_W - 16, 54, 10, active ? cols[i] : COL_BORDER);
        gfx_fill_round_rect(13, y + 8, 3, 38, 1, cols[i]);
        gfx_text(22, y + 10, names[i], active ? COL_TEXT : COL_MUTED, 1);
        gfx_text(22, y + 30, subs[i], cols[i], 1);
    }

    gfx_text_centered(172, "Full power-off after", COL_DIM, 1);
    gfx_text_centered(186, "idle without buttons", COL_DIM, 1);

    draw_footer("Next/Cycle", "Prev/Back", btn);
    gfx_flush();
}

// --- Layer 3 (Settings): Zero-Config Studio Pairing & Unpairing ---

static void render_settings_pair(const bsp_buttons_t *btn, const bsp_power_data_t *pwr,
                                 const matos_net_state_t *net, const matos_mic_state_t *mic,
                                 const matos_pair_state_t *pair, uint8_t pair_sel, bool unpair_confirm) {
    gfx_clear(COL_BG);
    draw_status_bar("PAIRING", pwr, net, mic);

    char dev_id[24];
    bsp_get_device_id(dev_id, sizeof(dev_id));

    if (pair->pairing) {
        // Active Pairing Mode: giant 4-digit verification code
        gfx_fill_round_rect(8, 28, BSP_LCD_W - 16, 30, 9, COL_ORANGE_DK);
        gfx_draw_round_rect(8, 28, BSP_LCD_W - 16, 30, 9, COL_ORANGE);
        gfx_text_centered(39, pair->studio_seen ? "APPROVE IN STUDIO" : "SEARCHING STUDIO", COL_ORANGE, 1);

        gfx_fill_round_rect(8, 66, BSP_LCD_W - 16, 62, 12, COL_CARD);
        gfx_draw_round_rect(8, 66, BSP_LCD_W - 16, 62, 12, COL_SKY);
        gfx_text_centered(74, "PAIR CODE", COL_MUTED, 1);
        gfx_text_centered(92, pair->code, COL_TEXT, 3);

        gfx_fill_round_rect(8, 136, BSP_LCD_W - 16, 70, 10, COL_SURFACE);
        gfx_draw_round_rect(8, 136, BSP_LCD_W - 16, 70, 10, COL_BORDER);
        gfx_text(16, 144, dev_id, COL_SKY, 1);
        char sline[22];
        snprintf(sline, sizeof(sline), "%.17s", pair->studio_seen ? pair->studio_name : (net->connected ? net->ssid : "BLE Wi-Fi Ready"));
        gfx_text(16, 160, sline, pair->studio_seen ? COL_GREEN : COL_MUTED, 1);
        snprintf(sline, sizeof(sline), "%.17s",
                 strlen(mic->last_ble_msg) ? mic->last_ble_msg : (pair->studio_seen ? pair->studio_host : "Open Connect tab"));
        gfx_text(16, 176, sline, strlen(mic->last_ble_msg) ? COL_GREEN : COL_DIM, 1);
        gfx_text(16, 191, mic->ble_connected ? "BLE: CONNECTED" : "BLE: ADV ON", mic->ble_connected ? COL_SKY : COL_DIM, 1);

        draw_footer("NewCode", "Cancel", btn);
    } else if (pair->paired && unpair_confirm) {
        // Unpair all asks once more: every Companion loses access
        gfx_fill_round_rect(8, 28, BSP_LCD_W - 16, 36, 10, COL_ROSE_DK);
        gfx_draw_round_rect(8, 28, BSP_LCD_W - 16, 36, 10, COL_ROSE);
        gfx_text_centered(39, "UNPAIR ALL?", COL_ROSE, 1);

        gfx_fill_round_rect(8, 72, BSP_LCD_W - 16, 100, 10, COL_CARD);
        gfx_draw_round_rect(8, 72, BSP_LCD_W - 16, 100, 10, COL_BORDER);
        gfx_text(16, 84, "Every Companion", COL_TEXT, 1);
        gfx_text(16, 100, "loses access and", COL_TEXT, 1);
        gfx_text(16, 116, "must pair again", COL_TEXT, 1);
        gfx_text(16, 132, "with a new code.", COL_TEXT, 1);
        gfx_text(16, 152, "Hold M5: unpair", COL_ROSE, 1);

        draw_footer("Unpair", "Cancel", btn);
    } else if (pair->paired) {
        // Paired State: last paired Companion + "Pair" (earlier pairings stay valid) or "Unpair all"
        gfx_fill_round_rect(8, 28, BSP_LCD_W - 16, 36, 10, COL_GREEN_DK);
        gfx_draw_round_rect(8, 28, BSP_LCD_W - 16, 36, 10, COL_GREEN);
        gfx_text_centered(39, "PAIRED", COL_GREEN, 1);

        gfx_fill_round_rect(8, 72, BSP_LCD_W - 16, 70, 10, COL_CARD);
        gfx_draw_round_rect(8, 72, BSP_LCD_W - 16, 70, 10, COL_BORDER);
        gfx_text(16, 81, "LAST PAIRED", COL_MUTED, 1);
        char line[22];
        snprintf(line, sizeof(line), "%.17s", strlen(pair->studio_name) ? pair->studio_name : "MatOS Companion");
        gfx_text(16, 95, line, COL_TEXT, 1);
        snprintf(line, sizeof(line), "%.17s", strlen(pair->studio_host) ? pair->studio_host : "Bluetooth / USB");
        gfx_text(16, 111, line, COL_SKY, 1);
        gfx_text(16, 127, dev_id, COL_DIM, 1);

        const bool add_sel = (pair_sel == 0);
        gfx_fill_round_rect(8, 148, BSP_LCD_W - 16, 26, 8, add_sel ? COL_TEAL_DK : COL_SURFACE);
        gfx_draw_round_rect(8, 148, BSP_LCD_W - 16, 26, 8, add_sel ? COL_TEAL : COL_BORDER);
        gfx_text_centered(157, "PAIR", add_sel ? COL_TEXT : COL_MUTED, 1);
        gfx_fill_round_rect(8, 180, BSP_LCD_W - 16, 26, 8, add_sel ? COL_SURFACE : COL_ROSE_DK);
        gfx_draw_round_rect(8, 180, BSP_LCD_W - 16, 26, 8, add_sel ? COL_BORDER : COL_ROSE);
        gfx_text_centered(189, "UNPAIR ALL", add_sel ? COL_MUTED : COL_ROSE, 1);

        draw_footer("Next/Apply", "Prev/Back", btn);
    } else {
        // Unpaired State
        gfx_fill_round_rect(8, 28, BSP_LCD_W - 16, 36, 10, COL_CARD);
        gfx_draw_round_rect(8, 28, BSP_LCD_W - 16, 36, 10, COL_BORDER);
        gfx_text_centered(42, "NOT PAIRED", COL_MUTED, 1);

        gfx_fill_round_rect(8, 72, BSP_LCD_W - 16, 92, 10, COL_CARD);
        gfx_draw_round_rect(8, 72, BSP_LCD_W - 16, 92, 10, COL_TEAL);
        gfx_text(16, 81, "ZERO-CONFIG LINK", COL_TEAL, 1);
        gfx_text(16, 97, "Wi-Fi: Auto-Pair", COL_TEXT, 1);
        gfx_text(16, 112, "BLE  : Wi-Fi Push", COL_SKY, 1);
        gfx_text(16, 129, mic->ble_connected ? "BLE: CONNECTED" : "BLE: DISCOVERABLE",
                 mic->ble_connected ? COL_GREEN : COL_MUTED, 1);
        if (strlen(mic->last_ble_msg) > 0) {
            char bmsg[20];
            snprintf(bmsg, sizeof(bmsg), "%.17s", mic->last_ble_msg);
            gfx_text(16, 145, bmsg, COL_GREEN, 1);
        } else {
            gfx_text(16, 145, dev_id, COL_DIM, 1);
        }

        gfx_fill_round_rect(8, 172, BSP_LCD_W - 16, 32, 9, COL_TEAL_DK);
        gfx_draw_round_rect(8, 172, BSP_LCD_W - 16, 32, 9, COL_TEAL);
        gfx_text_centered(184, "START PAIRING", COL_TEXT, 1);

        draw_footer("Pair", "Back", btn);
    }

    gfx_flush();
}

// --- Layer 3 (Settings): Power & Battery Detail ---

static void render_settings_power(const bsp_buttons_t *btn, const bsp_power_data_t *pwr,
                                  const matos_net_state_t *net, const matos_mic_state_t *mic) {
    gfx_clear(COL_BG);
    draw_status_bar("POWER", pwr, net, mic);

    int pct = pwr->ok ? pwr->battery_pct : 0;
    uint16_t ring_col = pwr->usb_connected ? COL_SKY : (pct > 25 ? COL_GREEN : COL_RED);
    gfx_draw_ring(BSP_LCD_W / 2, 76, 36, 6, pct, ring_col, COL_SURFACE);

    char pbuf[10];
    snprintf(pbuf, sizeof(pbuf), "%d%%", pct);
    gfx_text_centered(69, pbuf, COL_TEXT, 2);

    matos_power_cfg_t pcfg;
    matos_config_get_power(&pcfg);
    char disp_lbl[10], off_lbl[10];
    format_dur_short(pwr->usb_connected ? pcfg.display_off_usb_s : pcfg.display_off_bat_s, disp_lbl, sizeof(disp_lbl));
    format_dur_short(pwr->usb_connected ? pcfg.auto_off_usb_s : pcfg.auto_off_bat_s, off_lbl, sizeof(off_lbl));

    // Detail card
    gfx_fill_round_rect(8, 116, BSP_LCD_W - 16, 94, 10, COL_CARD);
    gfx_draw_round_rect(8, 116, BSP_LCD_W - 16, 94, 10, COL_BORDER);
    char line[26];
    snprintf(line, sizeof(line), "Volt : %.2f V", pwr->battery_mv / 1000.0f);
    gfx_text(16, 124, line, COL_TEXT, 1);
    const char *usb_state = !pwr->usb_connected ? "BATTERY" : (pwr->charging ? "CHARGING" : (s_charge_held ? "HOLD" : "FULL"));
    snprintf(line, sizeof(line), "USB-C: %s", usb_state);
    gfx_text(16, 139, line, pwr->usb_connected ? COL_SKY : COL_MUTED, 1);
    snprintf(line, sizeof(line), "Limit: %u%%", (unsigned)pcfg.charge_limit_pct);
    gfx_text(16, 154, line, COL_GREEN, 1);
    snprintf(line, sizeof(line), "Disp  : %s", disp_lbl);
    gfx_text(16, 169, line, COL_ORANGE, 1);
    snprintf(line, sizeof(line), "AutoOff: %s", off_lbl);
    gfx_text(16, 184, line, COL_MUTED, 1);

    draw_footer("Chg Limit", "Back", btn);
    gfx_flush();
}

// --- Layer 3 (Settings): Wi-Fi & 2-Step OTA (Check -> Confirm -> Install) from Studio or from GitHub releases ---

// Shown once per start when the startup check finds a newer version for the selected channel
static void render_update_prompt(const bsp_buttons_t *btn, const bsp_power_data_t *pwr, const matos_net_state_t *net,
                                 const matos_mic_state_t *mic) {
    gfx_clear(COL_BG);
    draw_status_bar("UPDATE", pwr, net, mic);

    gfx_fill_round_rect(8, 28, BSP_LCD_W - 16, 36, 10, COL_GREEN_DK);
    gfx_draw_round_rect(8, 28, BSP_LCD_W - 16, 36, 10, COL_GREEN);
    gfx_text_centered(35, "New version", COL_GREEN, 1);
    gfx_text_centered(48, "available", COL_GREEN, 1);

    gfx_fill_round_rect(8, 72, BSP_LCD_W - 16, 86, 10, COL_CARD);
    gfx_draw_round_rect(8, 72, BSP_LCD_W - 16, 86, 10, COL_BORDER);
    char v[20], line[24];
    fit_ver(net->sw_latest_ver, 17, v, sizeof(v));
    snprintf(line, sizeof(line), "v%.18s", v);
    gfx_text_centered(84, line, COL_TEXT, 1);
    fit_ver(MATOS_VERSION, 9, v, sizeof(v));
    snprintf(line, sizeof(line), "Installed v%.9s", v);
    gfx_text_centered(100, line, COL_MUTED, 1);
    gfx_text_centered(122, "Would you like", COL_TEXT, 1);
    gfx_text_centered(136, "to update?", COL_TEXT, 1);

    gfx_text_centered(172, "Hold M5: Update", COL_SKY, 1);
    gfx_text_centered(188, "Side: Skip", COL_MUTED, 1);
    draw_footer("Update", "Skip", btn);
    gfx_flush();
}

static void render_sw_update(const bsp_buttons_t *btn, const bsp_power_data_t *pwr,
                             const matos_net_state_t *net, const matos_mic_state_t *mic) {
    gfx_clear(COL_BG);
    draw_status_bar("SOFTWARE UPDATE", pwr, net, mic);

    // Route card: a Companion on Bluetooth answers without Wi-Fi; otherwise Studio on the LAN or GitHub over Wi-Fi
    bool companion_ble = matos_ble_proxy_ready();
    gfx_fill_round_rect(8, 28, BSP_LCD_W - 16, 68, 10, COL_CARD);
    uint16_t top_border = (companion_ble || (net->ota_running && net->ota_mode == OTA_MODE_BLE))
                              ? COL_SKY
                              : (net->connected ? COL_GREEN : COL_BORDER);
    gfx_draw_round_rect(8, 28, BSP_LCD_W - 16, 68, 10, top_border);
    if (net->ota_running && net->ota_mode == OTA_MODE_BLE) {
        gfx_text(15, 36, "MODE: BLUETOOTH", COL_SKY, 1);
        gfx_text(15, 51, mic->ble_connected ? "BLE CONNECTED" : "BLE OFFLINE",
                 mic->ble_connected ? COL_SKY : COL_RED, 1);
        gfx_text(15, 66, "Wi-Fi paused", COL_MUTED, 1);
    } else if (companion_ble && !net->connected) {
        gfx_text(15, 36, "VIA COMPANION", COL_TEXT, 1);
        gfx_text(15, 51, "BLUETOOTH LINK", COL_SKY, 1);
        gfx_text(15, 66, "No Wi-Fi needed", COL_MUTED, 1);
    } else {
        char sbuf[19];
        snprintf(sbuf, sizeof(sbuf), "%.17s", strlen(net->ssid) ? net->ssid : "No Wi-Fi");
        gfx_text(15, 36, sbuf, COL_TEXT, 1);
        gfx_text(15, 51, net->connected ? "WIFI CONNECTED" : (net->connecting ? "SEARCHING WIFI" : "WIFI OFFLINE"),
                 net->connected ? COL_GREEN : (net->connecting ? COL_ORANGE : COL_RED), 1);
        if (!net->connected && net->wifi_err[0]) {
            char ebuf[19];
            snprintf(ebuf, sizeof(ebuf), "%.17s", net->wifi_err);
            gfx_text(15, 66, ebuf, COL_RED, 1);
        } else {
            gfx_text(15, 66, net->connected ? net->ip : (companion_ble ? "BLE Link Ready" : net->ip),
                     net->connected ? COL_SKY : (companion_ble ? COL_SKY : COL_MUTED), 1);
        }
    }

    char part[32], pv[20];
    const char *chl = channel_label(matos_config_get_update_channel());
    fit_ver(MATOS_VERSION, 17 - (int)strlen(chl), pv, sizeof(pv)); // 19 characters fit from x=12
    snprintf(part, sizeof(part), "v%s %s", pv, chl);
    gfx_text(12, 104, part, COL_MUTED, 1);

    uint16_t ota_accent = (net->ota_mode == OTA_MODE_BLE)
                              ? COL_SKY
                              : ((net->ota_progress_pct >= 0) ? COL_GREEN : COL_ORANGE);
    bool avail = net->sw_checked && net->sw_update_avail;
    uint16_t ota_border = net->ota_running ? ota_accent : (avail ? COL_GREEN : (net->sw_checking ? COL_SKY : COL_BORDER));
    gfx_fill_round_rect(8, 119, BSP_LCD_W - 16, 86, 10, avail && !net->ota_running ? COL_GREEN_DK : COL_CARD);
    gfx_draw_round_rect(8, 119, BSP_LCD_W - 16, 86, 10, ota_border);
    const char *src = net->sw_source == MATOS_SW_GITHUB          ? "GITHUB"
                      : net->sw_source == MATOS_SW_STUDIO_LAN    ? "STUDIO"
                      : net->sw_source == MATOS_SW_COMPANION_BLE ? "COMPANION"
                                                                 : "UPDATE";
    gfx_text(15, 128, src, COL_MUTED, 1);

    if (net->ota_running && net->ota_mode != OTA_MODE_NONE) {
        const char *badge = (net->ota_mode == OTA_MODE_BLE) ? "BLE" : "WIFI";
        int bw = (net->ota_mode == OTA_MODE_BLE) ? 28 : 34;
        int bx = BSP_LCD_W - 14 - bw;
        gfx_fill_round_rect(bx, 125, bw, 13, 4, ota_accent);
        gfx_text(bx + 5, 128, badge, COL_BG, 1);
    }

    char line[20];
    if (net->ota_running) {
        snprintf(line, sizeof(line), "%.17s", net->ota_status);
        gfx_text(15, 145, line, ota_accent, 1);
        if (net->ota_progress_pct >= 0) {
            int pct = net->ota_progress_pct > 100 ? 100 : net->ota_progress_pct;
            int bar_w = BSP_LCD_W - 30;
            gfx_fill_round_rect(15, 161, bar_w, 10, 4, COL_BG);
            gfx_draw_round_rect(15, 161, bar_w, 10, 4, COL_BORDER);
            int fill_w = ((bar_w - 4) * pct) / 100;
            if (fill_w > 0) gfx_fill_round_rect(17, 163, fill_w, 6, 3, ota_accent);
            snprintf(line, sizeof(line), "%.17s", net->ota_detail);
            gfx_text(15, 179, line, COL_TEXT, 1);
        } else {
            snprintf(line, sizeof(line), "%.17s", strlen(net->ota_detail) ? net->ota_detail : "Please wait...");
            gfx_text(15, 163, line, COL_TEXT, 1);
            gfx_text(15, 181, net->ota_mode == OTA_MODE_BLE ? "Direct Bluetooth" : "Trying Wi-Fi...", COL_MUTED, 1);
        }
        draw_footer("", "", btn);
    } else if (net->sw_checking) {
        snprintf(line, sizeof(line), "%.17s", net->sw_status);
        gfx_text(15, 148, line, COL_SKY, 1);
        draw_footer("", "Back", btn);
    } else if (avail) {
        if (net->sw_config_changed) {
            gfx_text(15, 144, "New build ready", COL_ORANGE, 1);
        } else {
            char nv[20];
            fit_ver(net->sw_latest_ver, 12, nv, sizeof(nv)); // 18 characters fit in the card
            snprintf(line, sizeof(line), "NEW: v%.13s", nv);
            gfx_text(15, 144, line, COL_GREEN, 1);
        }
        snprintf(line, sizeof(line), "%.17s", net->sw_status);
        gfx_text(15, 160, line, COL_TEXT, 1);
        gfx_text(15, 178, "Hold M5: Install", COL_SKY, 1);
        draw_footer("Check/Inst", "Chan/Back", btn);
    } else if (net->sw_checked) {
        gfx_text(15, 146, "Up to date!", COL_GREEN, 1);
        char lv[20];
        fit_ver(net->sw_latest_ver, 10, lv, sizeof(lv));
        snprintf(line, sizeof(line), "Latest v%.11s", lv);
        gfx_text(15, 164, line, COL_MUTED, 1);
        draw_footer("Check", "Chan/Back", btn);
    } else {
        snprintf(line, sizeof(line), "%.17s", net->sw_status[0] ? net->sw_status : "Ready");
        gfx_text(15, 148, line, COL_TEXT, 1);
        gfx_text(15, 168, "Press to check", COL_MUTED, 1);
        draw_footer("Check", "Chan/Back", btn);
    }

    gfx_flush();
}

// --- Layer 4 (Software Update): update channel; every change is saved at once ---

static void render_update_channel(uint8_t ch, const bsp_buttons_t *btn, const bsp_power_data_t *pwr,
                                  const matos_net_state_t *net, const matos_mic_state_t *mic) {
    gfx_clear(COL_BG);
    draw_status_bar("UPDATE CHANNEL", pwr, net, mic);
    static const char *names[3] = {"Stable", "Beta", "Alpha"};
    static const char *subs[3] = {"Releases only", "+ Beta & RC", "All builds"};
    const uint16_t cols[3] = {COL_GREEN, COL_SKY, COL_ORANGE};
    for (int i = 0; i < 3; i++) {
        int y = 34 + i * 46;
        bool active = (i == ch);
        gfx_fill_round_rect(8, y, BSP_LCD_W - 16, 40, 8, active ? COL_CARD_HI : COL_CARD);
        gfx_draw_round_rect(8, y, BSP_LCD_W - 16, 40, 8, active ? cols[i] : COL_BORDER);
        gfx_fill_round_rect(13, y + 7, 3, 26, 1, cols[i]);
        gfx_text(21, y + 7, names[i], active ? COL_TEXT : COL_MUTED, 1);
        gfx_text(21, y + 22, subs[i], active ? cols[i] : COL_DIM, 1);
        if (active) gfx_text(BSP_LCD_W - 25, y + 15, "ON", cols[i], 1);
    }
    char st[22];
    if (net->sw_checking) {
        snprintf(st, sizeof(st), "%.20s", net->sw_status);
    } else if (net->sw_checked) {
        char nv[20];
        fit_ver(net->sw_latest_ver, 15, nv, sizeof(nv));
        if (net->sw_update_avail) snprintf(st, sizeof(st), "New: v%.15s", nv);
        else snprintf(st, sizeof(st), "Up to date");
    } else {
        snprintf(st, sizeof(st), "%.20s", net->sw_status[0] ? net->sw_status : "Saved on change");
    }
    gfx_text_centered(178, st, net->sw_update_avail ? COL_GREEN : COL_DIM, 1);
    draw_footer("Next", "Prev/Back", btn);
    gfx_flush();
}

// --- Layer 3 (Settings): System Info ---

static void render_system(const bsp_buttons_t *btn, const bsp_power_data_t *pwr,
                          const matos_net_state_t *net, const matos_mic_state_t *mic) {
    gfx_clear(COL_BG);
    draw_status_bar("SYSTEM", pwr, net, mic);

    esp_chip_info_t chip;
    esp_chip_info(&chip);

    gfx_fill_round_rect(8, 30, BSP_LCD_W - 16, 174, 10, COL_CARD);
    gfx_draw_round_rect(8, 30, BSP_LCD_W - 16, 174, 10, COL_BORDER);

    char dev_id[24];
    bsp_get_device_id(dev_id, sizeof(dev_id));
    char buf[32];
    int y = 37;
    gfx_text(15, y, dev_id, COL_ORANGE, 1); y += 16;
    gfx_text(15, y, "MatOS " MATOS_VERSION, COL_TEXT, 1); y += 16;

    // Live Dual Temperature Readout (BMI270 Board + ESP32-S3 CPU)
    uint16_t bcol = (s_temp.board_c >= BSP_TEMP_BOARD_CRIT_C) ? COL_RED
                    : (s_temp.board_c >= BSP_TEMP_BOARD_WARN_C ? COL_ORANGE : COL_GREEN);
    if (s_temp.board_ok) {
        snprintf(buf, sizeof(buf), "Board: %.1f C", s_temp.board_c);
    } else {
        snprintf(buf, sizeof(buf), "Board: --.- C");
    }
    gfx_text(15, y, buf, bcol, 1); y += 16;

    uint16_t scol = (s_temp.soc_c >= BSP_TEMP_SOC_CRIT_C) ? COL_RED
                    : (s_temp.soc_c >= BSP_TEMP_SOC_WARN_C ? COL_ORANGE : COL_SKY);
    if (s_temp.soc_ok) {
        snprintf(buf, sizeof(buf), "CPU  : %.1f C", s_temp.soc_c);
    } else {
        snprintf(buf, sizeof(buf), "CPU  : Sim N/A");
    }
    gfx_text(15, y, buf, scol, 1); y += 16;

    snprintf(buf, sizeof(buf), "Chip : S3 x%d", chip.cores);
    gfx_text(15, y, buf, COL_MUTED, 1); y += 16;
    snprintf(buf, sizeof(buf), "RAM  : %lu KB", (unsigned long)(esp_get_free_heap_size() / 1024));
    gfx_text(15, y, buf, COL_SKY, 1); y += 16;
    snprintf(buf, sizeof(buf), "PSRAM: %lu KB", (unsigned long)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024));
    gfx_text(15, y, buf, COL_SKY, 1); y += 16;
    snprintf(buf, sizeof(buf), "BLE  : %s", mic->ble_connected ? "PAIRED" : "ON-DEMAND");
    gfx_text(15, y, buf, COL_VIOLET, 1); y += 16;
    snprintf(buf, sizeof(buf), "Up   : %lus", (unsigned long)(esp_timer_get_time() / 1000000ULL));
    gfx_text(15, y, buf, COL_MUTED, 1);

    draw_footer("", "Back", btn);
    gfx_flush();
}

// --- App: Pomodoro (on its side = work timer, laid flat / upright = break timer) ---

// Countdown beep amplitude per volume level (1 = low, 2 = medium, 3 = high); the speaker peak clamp keeps battery safe
static uint8_t pomo_beep_vol(uint8_t level, bool last) {
    static const uint8_t tick[4] = {0, 25, 50, 80};
    static const uint8_t fin[4] = {0, 28, 55, 88};
    return (last ? fin : tick)[level & 3];
}

static bool s_pomo_spk_hold = false; // amplifier kept on during the countdown beeps
static bool s_pomo_settings = false; // Settings sub-screen (auto mode + intervals)
static int s_pomo_row = 0;           // 0 = Auto, 1 = Sound, 2 = Work, 3 = Break, 4 = Long break
#define POMO_ROWS 5

// Footer that also works in landscape (draw_footer() is portrait-only)
static void pomo_footer(int w, int h, const char *hint_a, const char *hint_b, const bsp_buttons_t *btn) {
    int y = h - 22;
    gfx_fill_round_rect(6, y, w - 12, 18, 6, COL_SURFACE);
    gfx_draw_round_rect(6, y, w - 12, 18, 6, COL_BORDER);
    if (btn && btn->a_hold_pct > 5) gfx_fill_round_rect(8, y + 14, (btn->a_hold_pct * (w / 2 - 10)) / 100, 3, 1, COL_SKY);
    if (btn && btn->b_hold_pct > 5) {
        int bw_fill = (btn->b_hold_pct * (w / 2 - 10)) / 100;
        gfx_fill_round_rect(w - 8 - bw_fill, y + 14, bw_fill, 3, 1, COL_ORANGE);
    }
    if (hint_a && hint_a[0]) gfx_text(11, y + 5, hint_a, COL_SKY, 1);
    if (hint_b && hint_b[0]) gfx_text(w - 11 - (int)strlen(hint_b) * 6, y + 5, hint_b, COL_ORANGE, 1);
}

static void render_pomodoro_settings(const matos_pomo_state_t *ps, const bsp_buttons_t *btn,
                                     const bsp_power_data_t *pwr, const matos_net_state_t *net) {
    gfx_set_rotation(0);
    int w = gfx_width();
    int h = gfx_height();
    gfx_clear(COL_BG);
    gfx_fill_rect(0, 0, w, 24, COL_SURFACE);
    gfx_hline(0, 24, w, COL_BORDER);
    gfx_text(10, 8, "POMODORO SET", COL_TEXT, 1);
    char bat[16];
    snprintf(bat, sizeof(bat), "%s %d%%", net->connected ? "W" : "-", pwr->ok ? pwr->battery_pct : 0);
    gfx_text(w - 50, 8, bat, COL_TEXT, 1);

    static const char *names[POMO_ROWS] = {"AUTO SWITCH", "SOUND", "WORK", "BREAK", "LONG BREAK"};
    for (int r = 0; r < POMO_ROWS; r++) {
        int y = 29 + r * 37;
        bool sel = (s_pomo_row == r);
        gfx_fill_round_rect(8, y, w - 16, 34, 8, COL_CARD);
        gfx_draw_round_rect(8, y, w - 16, 34, 8, sel ? COL_ROSE : COL_BORDER);
        gfx_text(16, y + 4, names[r], sel ? COL_ROSE : COL_MUTED, 1);
        char vb[16];
        bool on = false;
        if (r == 0) { snprintf(vb, sizeof(vb), "%s", ps->auto_mode ? "ON" : "OFF"); on = ps->auto_mode; }
        else if (r == 1) {
            static const char *snd_names[4] = {"OFF", "LOW", "MEDIUM", "HIGH"};
            snprintf(vb, sizeof(vb), "%s", snd_names[ps->sound & 3]);
            on = ps->sound > 0;
        }
        else if (r == 2) snprintf(vb, sizeof(vb), "%u MIN", (unsigned)ps->work_min);
        else if (r == 3) snprintf(vb, sizeof(vb), "%u MIN", (unsigned)ps->break_min);
        else snprintf(vb, sizeof(vb), "%u MIN", (unsigned)ps->long_break_min);
        gfx_text(16, y + 15, vb, on ? COL_GREEN : COL_TEXT, 2);
    }
    pomo_footer(w, h, "Next/Chg", "Prev/Back", btn);
    gfx_flush();
}

static void render_pomodoro(int rot, const matos_pomo_state_t *ps, const bsp_buttons_t *btn,
                            const bsp_power_data_t *pwr, const matos_net_state_t *net) {
    gfx_set_rotation(rot);
    int w = gfx_width();
    int h = gfx_height();
    bool land = (rot == 90 || rot == 270);
    gfx_clear(COL_BG);

    uint32_t remaining;
    uint32_t total;
    const char *label;
    uint16_t accent;
    if (!ps->running) {
        total = ps->work_target_s;
        remaining = ps->work_target_s;
        label = "READY";
        accent = COL_MUTED;
    } else if (ps->work_phase) {
        total = ps->work_target_s;
        remaining = ps->awaiting_break ? 0 : (ps->work_target_s - ps->work_s);
        label = ps->awaiting_break ? "DONE! BREAK" : "WORK";
        accent = ps->awaiting_break ? COL_GREEN : COL_ROSE;
    } else {
        total = ps->break_target_s ? ps->break_target_s : 1;
        remaining = ps->break_done ? 0 : (ps->break_target_s - ps->break_s);
        label = ps->break_done ? "BACK TO WORK" : "BREAK";
        accent = ps->break_done ? COL_ORANGE : COL_GREEN;
    }
    if (remaining > total) remaining = total;
    int pct = total ? (int)(((total - remaining) * 100u) / total) : 0;

    // Status bar
    gfx_fill_rect(0, 0, w, 24, COL_SURFACE);
    gfx_hline(0, 24, w, COL_BORDER);
    gfx_fill_circle(14, 12, 4, accent);
    gfx_text(24, 8, ps->auto_mode ? "POMODORO AUTO" : "POMODORO", COL_TEXT, 1);
    char bat[16];
    snprintf(bat, sizeof(bat), "%s %d%%", net->connected ? "W" : "-", pwr->ok ? pwr->battery_pct : 0);
    gfx_text(w - 50, 8, bat, COL_TEXT, 1);

    int cx = land ? 76 : w / 2;
    int cy = land ? 76 : 90;
    int r = land ? 42 : 52;
    gfx_draw_ring(cx, cy, r, 7, pct, accent, COL_SURFACE);
    char tbuf[16];
    snprintf(tbuf, sizeof(tbuf), "%02lu:%02lu", (unsigned long)(remaining / 60), (unsigned long)(remaining % 60));
    gfx_text_centered_in(cx - r, r * 2, cy - 10, tbuf, COL_TEXT, 3);

    char lbuf[24];
    if (land) {
        gfx_text(142, 36, label, accent, 2);
        snprintf(lbuf, sizeof(lbuf), "%u/%u MIN", (unsigned)ps->work_min, (unsigned)ps->break_min);
        gfx_text(142, 60, lbuf, COL_MUTED, 1);
        snprintf(lbuf, sizeof(lbuf), "DONE: %u", (unsigned)ps->completed);
        gfx_text(142, 76, lbuf, COL_TEXT, 1);
        for (int i = 0; i < 4; i++) {
            bool filled = (ps->completed % 4) > i || (ps->completed > 0 && (ps->completed % 4) == 0);
            if (filled) gfx_fill_circle(148 + i * 18, 98, 6, COL_ROSE);
            else gfx_draw_circle(148 + i * 18, 98, 6, COL_BORDER_HI);
        }
    } else {
        gfx_text_centered(154, label, accent, 2);
        snprintf(lbuf, sizeof(lbuf), "%u/%u MIN  DONE: %u", (unsigned)ps->work_min, (unsigned)ps->break_min,
                 (unsigned)ps->completed);
        gfx_text_centered(178, lbuf, COL_MUTED, 1);
        for (int i = 0; i < 4; i++) {
            bool filled = (ps->completed % 4) > i || (ps->completed > 0 && (ps->completed % 4) == 0);
            int dx = w / 2 - 33 + i * 22;
            if (filled) gfx_fill_circle(dx, 198, 6, COL_ROSE);
            else gfx_draw_circle(dx, 198, 6, COL_BORDER_HI);
        }
    }

    const char *hint_a = ps->auto_mode ? "Hold:Reset" : (ps->running ? "Switch" : "Start");
    pomo_footer(w, h, hint_a, "Set/Home", btn);
    gfx_flush();
    gfx_set_rotation(0);
}

// --- App 1: Clockify (Portrait + Auto-Tilt 90°/270° Landscape) ---

// --- Generalized, sticky Portrait <-> Landscape detection (shared by every app that rotates) ---
// Entering landscape needs a clear tilt (>= ORIENT_ENTER_DEG); leaving needs the device to come clearly back
// (< ORIENT_EXIT_DEG), and any change must hold for ORIENT_HOLD_TICKS loop ticks. Small wobbles do nothing.
#define ORIENT_ENTER_DEG 65.0f
#define ORIENT_EXIT_DEG  35.0f
#define ORIENT_HOLD_TICKS 0

typedef struct {
    int stable; // 0 = portrait, 90 / 270 = landscape, -1 = not decided yet
    int cand;
    int ticks;
    int prev;   // value of `stable` before the last change
} orient_t;

static int orient_raw(const bsp_imu_data_t *imu, int cur) {
    if (!imu || !imu->ok) return cur > 0 ? cur : 0;
    float r = imu->roll_deg, p = fabsf(imu->pitch_deg);
    if (cur == 270) {
        if (r >= ORIENT_EXIT_DEG && p < 70.0f) return 270;
        if (r <= -ORIENT_ENTER_DEG && r >= -125.0f && p < 55.0f) return 90;
        return 0;
    }
    if (cur == 90) {
        if (r <= -ORIENT_EXIT_DEG && p < 70.0f) return 90;
        if (r >= ORIENT_ENTER_DEG && r <= 125.0f && p < 55.0f) return 270;
        return 0;
    }
    if (p < 55.0f) {
        if (r >= ORIENT_ENTER_DEG && r <= 125.0f) return 270;
        if (r <= -ORIENT_ENTER_DEG && r >= -125.0f) return 90;
    }
    return 0;
}

// Start deciding from scratch (e.g. when an app opens). `immediate` = adopt the current pose without waiting.
static void orient_reset(orient_t *o, const bsp_imu_data_t *imu, bool immediate) {
    o->prev = -1;
    o->cand = orient_raw(imu, 0);
    o->ticks = 0;
    o->stable = immediate ? o->cand : -1;
}

// Returns true when `stable` changed this tick.
static bool orient_update(orient_t *o, const bsp_imu_data_t *imu) {
    int raw = orient_raw(imu, o->stable);
    if (raw == o->cand) {
        if (o->ticks < 1000) o->ticks++;
    } else {
        o->cand = raw;
        o->ticks = 0;
    }
    if (o->ticks >= ORIENT_HOLD_TICKS && o->cand != o->stable) {
        o->prev = o->stable;
        o->stable = o->cand;
        return true;
    }
    return false;
}

#define ORIENT_IS_LANDSCAPE(o) ((o).stable == 90 || (o).stable == 270)

static void render_clockify_landscape(int rot, const matos_clockify_state_t *clk,
                                      const bsp_power_data_t *pwr, const matos_net_state_t *net) {
    gfx_set_rotation(rot);
    int w = gfx_width();   // 240
    int h = gfx_height();  // 135
    gfx_clear(COL_BG);

    // Top bar (turns bright red on High Temperature alert)
    if (s_temp.high_warn || s_temp.critical) {
        gfx_fill_rect(0, 0, w, 24, COL_RED);
        gfx_hline(0, 24, w, COL_ORANGE);
        char hbuf[32];
        snprintf(hbuf, sizeof(hbuf), "! HIGH TEMPERATURE %dC !", (int)roundf(s_temp.max_display_c));
        gfx_text(10, 8, hbuf, COL_TEXT, 1);
    } else {
        gfx_fill_rect(0, 0, w, 24, COL_SURFACE);
        gfx_hline(0, 24, w, COL_BORDER);
        gfx_fill_circle(14, 12, 4, clk->running ? COL_GREEN : (clk->busy ? COL_SKY : COL_DIM));
        gfx_text(24, 8, clk->busy ? "SYNCING..." : (clk->running ? "TRACKING" : (clk->paused ? "PAUSED" : "STOPPED")),
                 clk->running ? COL_GREEN : (clk->busy ? COL_SKY : (clk->paused ? COL_ORANGE : COL_MUTED)), 1);
    }

    char bat[16];
    snprintf(bat, sizeof(bat), "%s %d%%", net->connected ? "W" : "-", pwr->ok ? pwr->battery_pct : 0);
    gfx_text(w - 50, 8, bat, COL_TEXT, 1);

    // Giant HH:MM:SS timer centered in Landscape (scale=4)
    uint32_t s = clk->elapsed_seconds;
    char tbuf[16];
    snprintf(tbuf, sizeof(tbuf), "%02lu:%02lu:%02lu",
             (unsigned long)(s / 3600), (unsigned long)((s % 3600) / 60), (unsigned long)(s % 60));
    gfx_text_centered(42, tbuf, clk->running ? COL_TEXT : (clk->paused ? COL_ORANGE : COL_MUTED), 4);

    // Rounded bottom project pill
    gfx_fill_round_rect(10, h - 38, w - 20, 28, 8, COL_CARD);
    gfx_draw_round_rect(10, h - 38, w - 20, 28, 8, clk->running ? COL_GREEN : COL_BORDER);
    char pname[32];
    snprintf(pname, sizeof(pname), "%.26s", clk->project_name);
    gfx_text(18, h - 28, pname, COL_ORANGE, 1);
    gfx_text(w - 64, h - 28, "AUTO 90", COL_MUTED, 1);

    gfx_flush();
    gfx_set_rotation(0);
}

static void render_clockify(const bsp_buttons_t *btn, const matos_clockify_state_t *clk,
                            const bsp_power_data_t *pwr, const matos_net_state_t *net,
                            const matos_mic_state_t *mic) {
    gfx_set_rotation(0);
    gfx_clear(COL_BG);
    draw_status_bar("CLOCKIFY", pwr, net, mic);

    // Status Banner (rounded)
    if (clk->busy) {
        gfx_fill_round_rect(8, 30, BSP_LCD_W - 16, 36, 10, COL_SKY_DK);
        gfx_draw_round_rect(8, 30, BSP_LCD_W - 16, 36, 10, COL_SKY);
        gfx_text_centered(44, clk->status_msg, COL_SKY, 1);
    } else if (clk->running) {
        gfx_fill_round_rect(8, 30, BSP_LCD_W - 16, 36, 10, COL_GREEN);
        gfx_text_centered(40, "TRACKING", COL_BG, 2);
    } else {
        gfx_fill_round_rect(8, 30, BSP_LCD_W - 16, 36, 10, COL_CARD);
        gfx_draw_round_rect(8, 30, BSP_LCD_W - 16, 36, 10, COL_BORDER);
        gfx_text_centered(44, !clk->configured ? "NOT SET" : (clk->paused ? "PAUSED (CONTINUE)" : "READY (TILT 90)"),
                          !clk->configured ? COL_ORANGE : (clk->paused ? COL_ORANGE : COL_MUTED), 1);
    }

    // Big Live Timer HH:MM:SS inside rounded container
    gfx_fill_round_rect(8, 76, BSP_LCD_W - 16, 42, 10, COL_SURFACE);
    uint32_t s = clk->elapsed_seconds;
    char tbuf[16];
    snprintf(tbuf, sizeof(tbuf), "%02lu:%02lu:%02lu",
             (unsigned long)(s / 3600), (unsigned long)((s % 3600) / 60), (unsigned long)(s % 60));
    gfx_text_centered(90, tbuf, clk->running ? COL_TEXT : (clk->paused ? COL_ORANGE : COL_MUTED), 2);

    // Project Card
    gfx_fill_round_rect(8, 126, BSP_LCD_W - 16, 62, 10, COL_CARD);
    gfx_draw_round_rect(8, 126, BSP_LCD_W - 16, 62, 10, COL_BORDER);
    gfx_text(16, 134, "PROJECT", COL_MUTED, 1);
    char pname[19];
    snprintf(pname, sizeof(pname), "%.17s", clk->project_name);
    gfx_text(16, 148, pname, COL_ORANGE, 1);
    char smsg[19];
    snprintf(smsg, sizeof(smsg), "%.17s", clk->status_msg);
    gfx_text(16, 168, smsg, COL_SKY, 1);

    bool rot_auto = false;
    {
        matos_config_t *rc = calloc(1, sizeof(matos_config_t));
        if (rc) {
            matos_config_get(rc);
            rot_auto = rc->clockify_rotate;
            free(rc);
        }
    }
    gfx_text_centered(193, clk->running ? "Tracking active" : (rot_auto ? "Tilt 90 for Auto" : "M5 hold to start"), COL_DIM, 1);
    gfx_text_centered(204, "Side: Settings", COL_MUTED, 1);
    draw_footer(clk->running ? "Sync/Stop" : "Sync/Start", "Home", btn);
    gfx_flush();
}

// --- Clockify app settings (opened with Side short press inside Clockify) ---

static void render_clockify_settings(int sel, const bsp_buttons_t *btn, const bsp_power_data_t *pwr,
                                     const matos_net_state_t *net, const matos_mic_state_t *mic) {
    gfx_set_rotation(0);
    gfx_clear(COL_BG);
    draw_status_bar("CLOCKIFY SET", pwr, net, mic);

    matos_config_t *cfg = calloc(1, sizeof(matos_config_t));
    int merge = 5;
    bool rotate = false;
    if (cfg) {
        matos_config_get(cfg);
        merge = cfg->clockify_merge_min;
        rotate = cfg->clockify_rotate;
        free(cfg);
    }

    const char *names[CLOCKIFY_MENU_COUNT] = {"Merge Pause", "Switch on Rotate"};
    char subs[CLOCKIFY_MENU_COUNT][24];
    if (merge == 0) snprintf(subs[0], sizeof(subs[0]), "Off");
    else snprintf(subs[0], sizeof(subs[0]), "< %d min", merge);
    snprintf(subs[1], sizeof(subs[1]), "%s", rotate ? "ON" : "OFF");
    uint16_t cols[CLOCKIFY_MENU_COUNT] = {merge ? COL_SKY : COL_MUTED, rotate ? COL_GREEN : COL_MUTED};

    for (int i = 0; i < CLOCKIFY_MENU_COUNT; i++) {
        int y = 30 + i * 52;
        bool active = (i == sel);
        gfx_fill_round_rect(8, y, BSP_LCD_W - 16, 46, 10, active ? COL_CARD_HI : COL_CARD);
        gfx_draw_round_rect(8, y, BSP_LCD_W - 16, 46, 10, active ? cols[i] : COL_BORDER);
        gfx_fill_round_rect(13, y + 8, 3, 30, 1, cols[i]);
        gfx_text(22, y + 8, names[i], active ? COL_TEXT : COL_MUTED, 1);
        gfx_text(22, y + 26, subs[i], cols[i], 1);
    }
    if (sel == 0) {
        gfx_text_centered(142, "Merge: continue last", COL_DIM, 1);
        gfx_text_centered(153, "entry if pause is", COL_DIM, 1);
        gfx_text_centered(164, "shorter (not counted)", COL_DIM, 1);
    } else {
        gfx_text_centered(142, "Tilt to landscape =", COL_DIM, 1);
        gfx_text_centered(153, "start, upright = stop", COL_DIM, 1);
        gfx_text_centered(164, "(otherwise M5 hold)", COL_DIM, 1);
    }

    draw_footer("Next/Chg", "Prev/Back", btn);
    gfx_flush();
}

// --- App 2: Weather (Portrait 135x240 + Auto-Tilt Landscape 240x135) ---

static uint16_t uv_color(float uv) {
    if (uv < 3.0f) return COL_GREEN;
    if (uv < 6.0f) return COL_ORANGE;
    if (uv < 8.0f) return COL_ROSE;
    return COL_RED;
}

static const char *uv_label(float uv) {
    if (uv < 3.0f) return "LOW";
    if (uv < 6.0f) return "MOD";
    if (uv < 8.0f) return "HIGH";
    return "V.HI";
}

static void render_weather_landscape(int rot, const matos_weather_state_t *wx,
                                     const bsp_power_data_t *pwr, const matos_net_state_t *net) {
    gfx_set_rotation(rot);
    int w = gfx_width();   // 240
    int h = gfx_height();  // 135
    gfx_clear(COL_BG);

    // Compact landscape top bar (turns bright red on High Temperature alert)
    if (s_temp.high_warn || s_temp.critical) {
        gfx_fill_rect(0, 0, w, 22, COL_RED);
        gfx_hline(0, 22, w, COL_ORANGE);
        char hbuf[32];
        snprintf(hbuf, sizeof(hbuf), "! HIGH TEMPERATURE %dC !", (int)roundf(s_temp.max_display_c));
        gfx_text(8, 7, hbuf, COL_TEXT, 1);
    } else {
        gfx_fill_rect(0, 0, w, 22, COL_SURFACE);
        gfx_hline(0, 22, w, COL_BORDER);
        gfx_fill_circle(11, 11, 3, COL_ORANGE);
        char loc[22];
        snprintf(loc, sizeof(loc), "%.18s", wx->location);
        gfx_text(19, 7, loc, COL_TEXT, 1);
    }

    char bat[16];
    snprintf(bat, sizeof(bat), "%s %d%%", net->connected ? "W" : "-", pwr->ok ? pwr->battery_pct : 0);
    gfx_text(w - 50, 7, bat, COL_MUTED, 1);

    // Left Hero Card (Icon + Giant Temp + Condition + H/L)
    gfx_fill_round_rect(6, 28, 112, h - 34, 10, COL_CARD);
    gfx_fill_grad_v(8, 30, 108, 36, COL_SKY_DK, COL_CARD);
    gfx_draw_round_rect(6, 28, 112, h - 34, 10, COL_SKY);

    draw_icon_weather(34, 54, wx->valid ? wx->weather_code : 1, wx->is_day);
    char tbuf[12];
    if (wx->valid) {
        snprintf(tbuf, sizeof(tbuf), "%.0fC", wx->temp_c);
    } else {
        snprintf(tbuf, sizeof(tbuf), "--C");
    }
    gfx_text(58, 44, tbuf, COL_TEXT, 2);

    gfx_text_centered_in(6, 112, 82, wx->busy ? wx->status_msg : wx->condition, COL_SKY, 1);
    char hl[22];
    if (wx->valid) {
        snprintf(hl, sizeof(hl), "H:%.0f L:%.0f  FL:%.0f", wx->temp_max_c, wx->temp_min_c, wx->feels_c);
    } else {
        snprintf(hl, sizeof(hl), "%.20s", wx->status_msg);
    }
    gfx_text_centered_in(6, 112, 100, hl, COL_MUTED, 1);

    // Right Metrics Column (3 stacked sleek cards: Rain%, UV Index, Wind/Humid)
    int rx = 124, rw = w - rx - 6; // 110px wide
    // 1. Rain Probability
    gfx_fill_round_rect(rx, 28, rw, 30, 8, COL_CARD);
    gfx_draw_round_rect(rx, 28, rw, 30, 8, COL_BORDER);
    gfx_text(rx + 8, 33, "RAIN", COL_MUTED, 1);
    char rbuf[12];
    snprintf(rbuf, sizeof(rbuf), "%d%%", wx->valid ? wx->rain_prob_pct : 0);
    gfx_text(rx + rw - 28, 33, rbuf, COL_SKY, 1);
    gfx_fill_round_rect(rx + 8, 46, rw - 16, 6, 2, COL_SURFACE);
    int rfill = ((wx->valid ? wx->rain_prob_pct : 0) * (rw - 16)) / 100;
    if (rfill > 0) gfx_fill_round_rect(rx + 8, 46, rfill, 6, 2, COL_SKY);

    // 2. UV Index
    uint16_t ucol = uv_color(wx->uv_max);
    gfx_fill_round_rect(rx, 63, rw, 30, 8, COL_CARD);
    gfx_draw_round_rect(rx, 63, rw, 30, 8, COL_BORDER);
    gfx_text(rx + 8, 69, "UV INDEX", COL_MUTED, 1);
    char ubuf[16];
    snprintf(ubuf, sizeof(ubuf), "%.1f %s", wx->valid ? wx->uv_max : 0.0f, uv_label(wx->uv_max));
    gfx_text(rx + 8, 81, ubuf, ucol, 1);

    // 3. Wind + Humidity
    gfx_fill_round_rect(rx, 98, rw, 31, 8, COL_CARD);
    gfx_draw_round_rect(rx, 98, rw, 31, 8, COL_BORDER);
    char wbuf[22];
    snprintf(wbuf, sizeof(wbuf), "W:%.0fkm/h", wx->valid ? wx->wind_kmh : 0.0f);
    gfx_text(rx + 8, 104, wbuf, COL_TEAL, 1);
    snprintf(wbuf, sizeof(wbuf), "Hum:%d%%", wx->valid ? wx->humidity_pct : 0);
    gfx_text(rx + 8, 116, wbuf, COL_MUTED, 1);

    gfx_flush();
    gfx_set_rotation(0);
}

static void render_weather_portrait(const bsp_buttons_t *btn, const matos_weather_state_t *wx,
                                    const bsp_power_data_t *pwr, const matos_net_state_t *net,
                                    const matos_mic_state_t *mic) {
    gfx_set_rotation(0);
    gfx_clear(COL_BG);
    draw_status_bar("WEATHER", pwr, net, mic);

    // Hero Weather Card
    gfx_fill_round_rect(8, 28, BSP_LCD_W - 16, 86, 12, COL_CARD);
    gfx_fill_grad_v(10, 30, BSP_LCD_W - 20, 42, COL_SKY_DK, COL_CARD);
    gfx_draw_round_rect(8, 28, BSP_LCD_W - 16, 86, 12, COL_SKY);

    char loc[18];
    snprintf(loc, sizeof(loc), "%.16s", wx->location);
    gfx_text_centered(34, loc, COL_TEXT, 1);

    draw_icon_weather(38, 66, wx->valid ? wx->weather_code : 1, wx->is_day);
    char tbuf[12];
    if (wx->valid) {
        snprintf(tbuf, sizeof(tbuf), "%.0fC", wx->temp_c);
    } else {
        snprintf(tbuf, sizeof(tbuf), "--C");
    }
    gfx_text(64, 56, tbuf, COL_TEXT, 2);

    gfx_text_centered(88, wx->busy ? wx->status_msg : wx->condition, COL_SKY, 1);
    char hl[22];
    if (wx->valid) {
        snprintf(hl, sizeof(hl), "H:%.0fC L:%.0fC", wx->temp_max_c, wx->temp_min_c);
    } else {
        snprintf(hl, sizeof(hl), "%.20s", wx->status_msg);
    }
    gfx_text_centered(101, hl, COL_MUTED, 1);

    // 2x2 Metrics Grid (Rain%, UV Index, Wind, Humidity)
    int mw = 57, mh = 42;
    // Top-Left: Rain %
    gfx_fill_round_rect(8, 120, mw, mh, 9, COL_CARD);
    gfx_draw_round_rect(8, 120, mw, mh, 9, COL_BORDER);
    gfx_text(14, 126, "RAIN", COL_MUTED, 1);
    char m1[12];
    snprintf(m1, sizeof(m1), "%d%%", wx->valid ? wx->rain_prob_pct : 0);
    gfx_text(14, 140, m1, COL_SKY, 1);
    gfx_fill_round_rect(14, 152, mw - 12, 4, 2, COL_SURFACE);
    int rfill = ((wx->valid ? wx->rain_prob_pct : 0) * (mw - 12)) / 100;
    if (rfill > 0) gfx_fill_round_rect(14, 152, rfill, 4, 2, COL_SKY);

    // Top-Right: UV Index
    uint16_t ucol = uv_color(wx->uv_max);
    gfx_fill_round_rect(70, 120, mw, mh, 9, COL_CARD);
    gfx_draw_round_rect(70, 120, mw, mh, 9, COL_BORDER);
    gfx_text(76, 126, "UV", COL_MUTED, 1);
    char m2[12];
    snprintf(m2, sizeof(m2), "%.1f", wx->valid ? wx->uv_max : 0.0f);
    gfx_text(76, 139, m2, ucol, 1);
    gfx_text(76, 150, uv_label(wx->uv_max), ucol, 1);

    // Bottom-Left: Wind
    gfx_fill_round_rect(8, 168, mw, mh, 9, COL_CARD);
    gfx_draw_round_rect(8, 168, mw, mh, 9, COL_BORDER);
    gfx_text(14, 174, "WIND", COL_MUTED, 1);
    char m3[14];
    snprintf(m3, sizeof(m3), "%.0fkmh", wx->valid ? wx->wind_kmh : 0.0f);
    gfx_text(14, 190, m3, COL_TEAL, 1);

    // Bottom-Right: Humidity & Feels-like
    gfx_fill_round_rect(70, 168, mw, mh, 9, COL_CARD);
    gfx_draw_round_rect(70, 168, mw, mh, 9, COL_BORDER);
    gfx_text(76, 174, "HUMID", COL_MUTED, 1);
    char m4[12];
    snprintf(m4, sizeof(m4), "%d%%", wx->valid ? wx->humidity_pct : 0);
    gfx_text(76, 190, m4, COL_VIOLET, 1);

    draw_footer("Sync", "Home", btn);
    gfx_flush();
}

// --- App 3: Mic PTT (Explicit Wi-Fi Mode <-> Bluetooth LE Mode Switch) ---

static void render_mic_ptt(const bsp_buttons_t *btn, const matos_mic_state_t *mic,
                           const bsp_power_data_t *pwr, const matos_net_state_t *net,
                           const matos_pair_state_t *pair) {
    gfx_clear(COL_BG);
    draw_status_bar("MIC PTT", pwr, net, mic);

    bool is_ble = (mic->mode == MIC_MODE_BLE);

    if (mic->ptt_active) {
        gfx_fill_round_rect(8, 28, BSP_LCD_W - 16, 36, 10, COL_RED);
        gfx_text_centered(39, "ON AIR", COL_BG, 2);
    } else {
        gfx_fill_round_rect(8, 28, BSP_LCD_W - 16, 36, 10, COL_CARD);
        gfx_draw_round_rect(8, 28, BSP_LCD_W - 16, 36, 10, COL_BORDER);
        gfx_text_centered(36, "HOLD M5 TO TALK", COL_TEXT, 1);
        gfx_text_centered(49, is_ble ? "via Bluetooth LE" : "via Wi-Fi Connect", is_ble ? COL_SKY : COL_GREEN, 1);
    }

    // Prominent Mode Toggle Pill (Short press Side B to switch Wi-Fi <-> BLE)
    gfx_fill_round_rect(8, 70, BSP_LCD_W - 16, 24, 8, is_ble ? COL_SKY_DK : COL_GREEN_DK);
    gfx_draw_round_rect(8, 70, BSP_LCD_W - 16, 24, 8, is_ble ? COL_SKY : COL_GREEN);
    gfx_fill_circle(18, 82, 3, is_ble ? COL_SKY : COL_GREEN);
    gfx_text(26, 78, is_ble ? "MODE: BLE" : "MODE: WIFI", COL_TEXT, 1);
    gfx_text(BSP_LCD_W - 38, 78, "[B]", is_ble ? COL_SKY : COL_GREEN, 1);

    // Live 15-bar scrolling audio waveform (active ONLY while holding Talk / M5!)
    gfx_fill_round_rect(8, 100, BSP_LCD_W - 16, 44, 10, COL_SURFACE);
    gfx_draw_round_rect(8, 100, BSP_LCD_W - 16, 44, 10, mic->ptt_active ? COL_RED : COL_BORDER);
    if (mic->ptt_active) {
        int bars = 15;
        for (int i = 0; i < bars; i++) {
            int v = mic->wave[i]; // 0..100 dB-scaled
            int bh = 3 + (v * 33) / 100;
            if (bh > 36) bh = 36;
            int bx = 14 + i * 7;
            int by = 122 - bh / 2;
            uint16_t col = (v >= 72) ? COL_RED : (v >= 35 ? COL_ORANGE : COL_ORANGE_DK);
            gfx_fill_round_rect(bx, by, 5, bh, 2, col);
        }
    } else {
        gfx_text_centered(118, "MIC MUTED", COL_DIM, 1);
    }

    // Mode-specific Link Status Card
    gfx_fill_round_rect(8, 148, BSP_LCD_W - 16, 58, 10, COL_CARD);
    gfx_draw_round_rect(8, 148, BSP_LCD_W - 16, 58, 10, COL_BORDER);
    if (is_ble) {
        char dev_id[24];
        bsp_get_device_id(dev_id, sizeof(dev_id));
        gfx_text(16, 156,
                 mic->ble_subscribed ? "BLE : STREAMING" : (mic->ble_connected ? "BLE : CONNECTED" : "BLE : WAITING.."),
                 mic->ble_connected ? COL_SKY : COL_ORANGE, 1);
        gfx_text(16, 172, dev_id, COL_MUTED, 1);
    } else {
        char wline[22];
        if (!net->connected) {
            snprintf(wline, sizeof(wline), "WIFI: OFFLINE");
        } else if (pair->paired && strlen(pair->studio_name) > 0) {
            snprintf(wline, sizeof(wline), "TO: %.13s", pair->studio_name);
        } else if (strlen(pair->studio_host) > 0) {
            snprintf(wline, sizeof(wline), "TO: %.13s", pair->studio_host);
        } else {
            snprintf(wline, sizeof(wline), "Pair Studio first");
        }
        gfx_text(16, 156, wline, (net->connected && strlen(pair->studio_host)) ? COL_GREEN : COL_ORANGE, 1);
        gfx_text(16, 172, "BLE : OFF (SAVE)", COL_DIM, 1);
    }
    char pkts[26];
    if (mic->ptt_active) {
        snprintf(pkts, sizeof(pkts), "LV:%3d%% TX:%lu", mic->vu_percent, (unsigned long)mic->packets_sent);
    } else {
        snprintf(pkts, sizeof(pkts), "TX  : %lu", (unsigned long)mic->packets_sent);
    }
    gfx_text(16, 188, pkts, COL_TEXT, 1);

    draw_footer("Talk", "Mode/Home", btn);
    gfx_flush();
}

// --- App 4: Direct Walkie-Talkie (ESP-NOW CH 1-8 + optional Companion BLE Relay) ---

static bool s_wt_settings = false; // Walkie sub-screen: Channel + Volume
static int s_wt_row = 0;           // 0 = Channel, 1 = Volume

static void render_walkie(const bsp_buttons_t *btn, const matos_walkie_state_t *wt,
                          const bsp_power_data_t *pwr, const matos_net_state_t *net,
                          const matos_mic_state_t *mic) {
    gfx_clear(COL_BG);
    draw_status_bar(s_wt_settings ? "WALKIE SET" : "WALKIE", pwr, net, mic);

    if (s_wt_settings) {
        for (int r = 0; r < 2; r++) {
            int y = 30 + r * 70;
            bool sel = (s_wt_row == r);
            gfx_fill_round_rect(8, y, BSP_LCD_W - 16, 62, 10, COL_CARD);
            gfx_draw_round_rect(8, y, BSP_LCD_W - 16, 62, 10, sel ? COL_SKY : COL_BORDER);
            gfx_text(16, y + 8, r == 0 ? "CHANNEL" : "VOLUME", sel ? COL_SKY : COL_MUTED, 1);
            char vb[16];
            if (r == 0) snprintf(vb, sizeof(vb), "CH %u", wt->channel);
            else snprintf(vb, sizeof(vb), "%u%%", wt->volume);
            gfx_text(16, y + 24, vb, COL_TEXT, 2);
            if (r == 1) {
                int w = ((BSP_LCD_W - 32) * wt->volume) / 100;
                gfx_fill_round_rect(16, y + 50, BSP_LCD_W - 32, 5, 2, COL_SURFACE);
                gfx_fill_round_rect(16, y + 50, w, 5, 2, COL_TEAL);
            }
        }
        draw_footer("Next/Chg", "Prev/Back", btn);
        gfx_flush();
        return;
    }

    // Top Channel & Relay Banner
    gfx_fill_round_rect(8, 25, BSP_LCD_W - 16, 40, 10, COL_CARD);
    gfx_draw_round_rect(8, 25, BSP_LCD_W - 16, 40, 10, wt->relay_listen ? COL_SKY : COL_TEAL);
    char chbuf[12];
    snprintf(chbuf, sizeof(chbuf), "CH %u", wt->channel);
    gfx_text(16, 33, chbuf, COL_TEXT, 2);
    gfx_text(16, 53, "DIRECT ESP-NOW", COL_MUTED, 1);

    if (wt->relay_listen) {
        gfx_fill_round_rect(BSP_LCD_W - 56, 32, 42, 14, 4, COL_SKY);
        gfx_text(BSP_LCD_W - 50, 35, "RELAY", COL_BG, 1);
    } else {
        gfx_fill_round_rect(BSP_LCD_W - 50, 32, 36, 14, 4, COL_TEAL_DK);
        gfx_text(BSP_LCD_W - 45, 35, "1-8", COL_TEAL, 1);
    }

    // Center Live TX / RX / Standby Card
    uint16_t accent = wt->tx_active ? COL_ROSE : (wt->rx_active ? COL_GREEN : COL_TEAL);
    uint16_t bg_card = wt->tx_active ? COL_ROSE_DK : (wt->rx_active ? COL_GREEN_DK : COL_CARD);
    gfx_fill_round_rect(8, 72, BSP_LCD_W - 16, 128, 12, bg_card);
    gfx_draw_round_rect(8, 72, BSP_LCD_W - 16, 128, 12, accent);

    if (wt->tx_active) {
        gfx_text_centered(82, "TALKING", COL_ROSE, 2);
    } else if (wt->rx_active) {
        gfx_text_centered(82, "RECEIVING", COL_GREEN, 2);
    } else {
        gfx_text_centered(82, "STANDBY", COL_TEAL, 2);
    }

    // Live 15-bar audio waveform when TX or RX
    if (wt->tx_active || wt->rx_active) {
        const int bars = 15;
        const int bar_w = 5;
        const int gap = 2;
        const int total_w = bars * bar_w + (bars - 1) * gap;
        const int x0 = (BSP_LCD_W - total_w) / 2;
        const int mid_y = 132;
        for (int i = 0; i < bars; i++) {
            int h = 4 + (wt->wave[i] * 38) / 100;
            if (h > 44) h = 44;
            gfx_fill_round_rect(x0 + i * (bar_w + gap), mid_y - h / 2, bar_w, h, 2, accent);
        }
    } else {
        gfx_text_centered(118, "Tap M5: Beep", COL_TEXT, 1);
        gfx_text_centered(134, "Hold M5: Talk", COL_MUTED, 1);
        gfx_text_centered(150, "Btn B: Settings", COL_DIM, 1);
    }

    // Bottom live event / sender line inside card
    char sub[22];
    if (wt->rx_active && wt->rx_sender[0]) {
        snprintf(sub, sizeof(sub), "FROM: %.13s", wt->rx_sender);
    } else if (wt->last_event[0]) {
        snprintf(sub, sizeof(sub), "%.18s", wt->last_event);
    } else {
        snprintf(sub, sizeof(sub), "TX:%lu RX:%lu", (unsigned long)wt->tx_packets, (unsigned long)wt->rx_packets);
    }
    gfx_text_centered(176, sub, (wt->tx_active || wt->rx_active) ? COL_TEXT : COL_SKY, 1);

    draw_footer("Beep/Talk", "Set / Home", btn);
    gfx_flush();
}

// --- App 3: IMU Horizon (4 Modes: Summary -> Compass -> Gyro -> Accel; M5 Short switches, M5 Long zeros) ---

static const char *heading_cardinal(float deg) {
    static const char *dirs[8] = {"N", "NE", "E", "SE", "S", "SW", "W", "NW"};
    int idx = ((int)roundf(deg / 45.0f)) & 7;
    return dirs[idx];
}

static void draw_signed_bar(int x, int y, int w, int h, float norm, uint16_t col) {
    // norm in [-1.0 .. +1.0], centered at x + w/2
    gfx_fill_round_rect(x, y, w, h, 2, COL_SURFACE);
    int mid = x + w / 2;
    int half = (w / 2) - 1;
    int px = (int)(norm * (float)half);
    if (px > half) px = half;
    if (px < -half) px = -half;
    if (px > 0) {
        gfx_fill_round_rect(mid, y + 1, px, h - 2, 1, col);
    } else if (px < 0) {
        gfx_fill_round_rect(mid + px, y + 1, -px, h - 2, 1, col);
    } else {
        gfx_fill_rect(mid, y + 1, 2, h - 2, COL_DIM);
    }
}

static void render_imu(int imu_mode, const bsp_buttons_t *btn, const bsp_imu_data_t *imu,
                       const matos_ruler_state_t *fus,
                       const bsp_power_data_t *pwr, const matos_net_state_t *net,
                       const matos_mic_state_t *mic) {
    static const char *titles[4] = {"HORIZON", "COMPASS", "GYROSCOPE", "ACCEL LIN"};
    gfx_clear(COL_BG);
    draw_status_bar(titles[imu_mode & 3], pwr, net, mic);

    // 4-mode indicator dots right below status bar (Summary | Compass | Gyro | Accel)
    for (int i = 0; i < 4; i++) {
        int dx = (BSP_LCD_W / 2) - 15 + i * 10;
        gfx_fill_circle(dx, 26, (i == (imu_mode & 3)) ? 2 : 1, (i == (imu_mode & 3)) ? COL_SKY : COL_DIM);
    }

    const char *m_lbl = "STILL";
    uint16_t m_col = COL_MUTED;
    uint16_t m_bg  = COL_SURFACE;
    if (fus->zeroing) {
        m_lbl = "ZEROING...";
        m_col = COL_SKY;
        m_bg  = COL_SKY_DK;
    } else if (fus->motion == MOTION_LATERAL) {
        m_lbl = "LATERAL MOVE";
        m_col = COL_GREEN;
        m_bg  = COL_GREEN_DK;
    } else if (fus->motion == MOTION_ROTATING) {
        m_lbl = "ROTATING";
        m_col = COL_SKY;
        m_bg  = COL_SKY_DK;
    } else if (fus->motion == MOTION_MIXED) {
        m_lbl = "MOVE + ROT";
        m_col = COL_ORANGE;
        m_bg  = COL_ORANGE_DK;
    }

    int mode = imu_mode & 3;
    char line[32];

    if (mode == 0) {
        // MODE 0: SUMMARY (Compass + Horizon + Gyro + Linear Accel all at once!)
        int cx = BSP_LCD_W / 2;
        int cy = 67;
        int r = 34;
        gfx_fill_circle(cx, cy, r, COL_CARD);
        gfx_draw_ring(cx, cy, r, 3, 100, imu->shaking ? COL_RED : (fus->motion == MOTION_STILL ? COL_VIOLET : m_col), COL_BORDER);
        gfx_hline(cx - r + 6, cy, (r - 6) * 2, COL_BORDER);
        gfx_vline(cx, cy - r + 6, (r - 6) * 2, COL_BORDER);

        // Mini rotating North marker on the outer rim of the Horizon ring
        float n_rad = (-fus->heading_deg - 90.0f) * 0.017453f;
        int nx = cx + (int)(cosf(n_rad) * (r - 3));
        int ny = cy + (int)(sinf(n_rad) * (r - 3));
        gfx_fill_circle(nx, ny, 3, COL_RED);

        // 6-DOF Fused Horizon line + tilt bubble
        float roll_deg = fus->fused_roll_deg;
        float pitch_deg = fus->fused_pitch_deg;
        float rad = roll_deg * 0.017453f;
        int lx = (int)(cosf(rad) * 24.0f);
        int ly = (int)(sinf(rad) * 24.0f);
        gfx_line(cx - lx, cy - ly, cx + lx, cy + ly, COL_VIOLET);

        int bx = (int)(roll_deg * 0.28f);
        int by = (int)(pitch_deg * 0.28f);
        if (bx * bx + by * by > 22 * 22) {
            float sc = 22.0f / sqrtf((float)(bx * bx + by * by));
            bx = (int)(bx * sc);
            by = (int)(by * sc);
        }
        gfx_fill_circle(cx + bx, cy + by, 5, imu->shaking ? COL_RED : COL_ORANGE);

        // Live green lateral acceleration vector
        if (fus->lin_mag_g > 0.03f) {
            int vx = (int)(-fus->lin_ay_g * 52.0f);
            int vy = (int)(-fus->lin_ax_g * 52.0f);
            if (vx * vx + vy * vy > 25 * 25) {
                float sc = 25.0f / sqrtf((float)(vx * vx + vy * vy));
                vx = (int)(vx * sc);
                vy = (int)(vy * sc);
            }
            gfx_line(cx, cy, cx + vx, cy + vy, COL_GREEN);
            gfx_fill_circle(cx + vx, cy + vy, 3, COL_GREEN);
        }

        // Motion Classifier Pill
        gfx_fill_round_rect(8, 106, BSP_LCD_W - 16, 19, 6, m_bg);
        gfx_draw_round_rect(8, 106, BSP_LCD_W - 16, 19, 6, m_col);
        gfx_text_centered(112, m_lbl, m_col, 1);

        // Compact 4-Metric Summary Card (Compass, Gyro, Accel Lin, Tilt)
        gfx_fill_round_rect(8, 130, BSP_LCD_W - 16, 78, 10, COL_CARD);
        gfx_draw_round_rect(8, 130, BSP_LCD_W - 16, 78, 10, COL_BORDER);

        snprintf(line, sizeof(line), "CMP %03d %s", ((int)roundf(fus->heading_deg)) % 360, heading_cardinal(fus->heading_deg));
        gfx_text(14, 137, line, COL_ORANGE, 1);

        snprintf(line, sizeof(line), "GYR %3.0f/s", fus->gyro_mag_dps);
        gfx_text(14, 155, line, COL_SKY, 1);
        int gw = (int)(fus->gyro_mag_dps * 0.24f);
        if (gw > 44) gw = 44;
        gfx_fill_round_rect(78, 157, 44, 5, 2, COL_SURFACE);
        if (gw > 0) gfx_fill_round_rect(78, 157, gw, 5, 2, COL_SKY);

        snprintf(line, sizeof(line), "ACC %4.2fg", fus->lin_mag_g);
        gfx_text(14, 173, line, COL_GREEN, 1);
        int aw = (int)(fus->lin_mag_g * 68.0f);
        if (aw > 44) aw = 44;
        gfx_fill_round_rect(78, 175, 44, 5, 2, COL_SURFACE);
        if (aw > 0) gfx_fill_round_rect(78, 175, aw, 5, 2, COL_GREEN);

        snprintf(line, sizeof(line), "TLT P%+3.0f R%+3.0f", pitch_deg, roll_deg);
        gfx_text(14, 191, line, COL_MUTED, 1);
    } else if (mode == 1) {
        // MODE 1: COMPASS (Tilt-Compensated Gyro Compass Rose)
        int cx = BSP_LCD_W / 2;
        int cy = 84;
        int r = 48;
        gfx_fill_circle(cx, cy, r, COL_CARD);
        gfx_draw_ring(cx, cy, r, 3, 100, COL_ORANGE, COL_BORDER);

        // Fixed top lubber marker (current facing direction)
        gfx_fill_rect(cx - 2, cy - r - 3, 5, 6, COL_TEXT);

        // Rotating 30-deg dial ticks & cardinal letters (N, E, S, W)
        for (int a = 0; a < 360; a += 30) {
            float rad = ((float)a - fus->heading_deg - 90.0f) * 0.017453f;
            float cs = cosf(rad), sn = sinf(rad);
            int r0 = (a % 90 == 0) ? (r - 10) : (r - 6);
            gfx_line(cx + (int)(cs * r0), cy + (int)(sn * r0),
                     cx + (int)(cs * (r - 2)), cy + (int)(sn * (r - 2)),
                     (a == 0) ? COL_RED : ((a % 90 == 0) ? COL_TEXT : COL_DIM));
        }
        const char *card[4] = {"N", "E", "S", "W"};
        uint16_t ccol[4] = {COL_RED, COL_TEXT, COL_MUTED, COL_TEXT};
        for (int k = 0; k < 4; k++) {
            float rad = ((float)(k * 90) - fus->heading_deg - 90.0f) * 0.017453f;
            int tx = cx + (int)(cosf(rad) * (r - 17)) - 3;
            int ty = cy + (int)(sinf(rad) * (r - 17)) - 3;
            gfx_text(tx, ty, card[k], ccol[k], 1);
        }

        // Compass Needle (Red -> North, Slate -> South)
        float n_rad = (-fus->heading_deg - 90.0f) * 0.017453f;
        int nx = (int)(cosf(n_rad) * 24.0f);
        int ny = (int)(sinf(n_rad) * 24.0f);
        gfx_line(cx, cy, cx + nx, cy + ny, COL_RED);
        gfx_line(cx + 1, cy, cx + nx + 1, cy + ny, COL_RED);
        gfx_line(cx, cy, cx - nx * 2 / 3, cy - ny * 2 / 3, COL_MUTED);
        gfx_fill_circle(cx, cy, 4, COL_TEXT);

        // Digital Heading Card
        gfx_fill_round_rect(8, 142, BSP_LCD_W - 16, 66, 10, COL_CARD);
        gfx_draw_round_rect(8, 142, BSP_LCD_W - 16, 66, 10, COL_BORDER);
        int hdeg = ((int)roundf(fus->heading_deg)) % 360;
        snprintf(line, sizeof(line), "%03d %s", hdeg, heading_cardinal(fus->heading_deg));
        gfx_text_centered(152, line, COL_TEXT, 2);
        gfx_text_centered(176, "GYRO COMPASS", COL_ORANGE, 1);
        gfx_text_centered(192, "Hold M5 = Set N", COL_MUTED, 1);
    } else if (mode == 2) {
        // MODE 2: GYROSCOPE (Pure 3-Axis Rotation Rates & Fused Tilt)
        gfx_fill_round_rect(8, 34, BSP_LCD_W - 16, 54, 10, COL_CARD);
        gfx_draw_round_rect(8, 34, BSP_LCD_W - 16, 54, 10, fus->motion == MOTION_ROTATING ? COL_SKY : COL_BORDER);
        snprintf(line, sizeof(line), "%3.0f", fus->gyro_mag_dps);
        gfx_text_centered(42, line, COL_SKY, 3);
        gfx_text_centered(72, "DEG / SEC", COL_MUTED, 1);

        // 3-Axis Signed Rate Bars (+/- 250 deg/s)
        gfx_fill_round_rect(8, 96, BSP_LCD_W - 16, 112, 10, COL_CARD);
        gfx_draw_round_rect(8, 96, BSP_LCD_W - 16, 112, 10, COL_BORDER);

        snprintf(line, sizeof(line), "GX %+4.0f", fus->gx_dps);
        gfx_text(14, 104, line, COL_SKY, 1);
        draw_signed_bar(14, 115, BSP_LCD_W - 28, 9, fus->gx_dps / 250.0f, COL_SKY);

        snprintf(line, sizeof(line), "GY %+4.0f", fus->gy_dps);
        gfx_text(14, 130, line, COL_TEAL, 1);
        draw_signed_bar(14, 141, BSP_LCD_W - 28, 9, fus->gy_dps / 250.0f, COL_TEAL);

        snprintf(line, sizeof(line), "GZ %+4.0f", fus->gz_dps);
        gfx_text(14, 156, line, COL_VIOLET, 1);
        draw_signed_bar(14, 167, BSP_LCD_W - 28, 9, fus->gz_dps / 250.0f, COL_VIOLET);

        snprintf(line, sizeof(line), "P%+4.0f  R%+4.0f", fus->fused_pitch_deg, fus->fused_roll_deg);
        gfx_text_centered(188, line, COL_TEXT, 1);
    } else {
        // MODE 3: ACCELEROMETER (Gravity-Free Linear Acceleration Pad + 3-Axis Bars)
        int cx = BSP_LCD_W / 2;
        int cy = 67;
        int r = 34;
        gfx_fill_circle(cx, cy, r, COL_CARD);
        gfx_draw_ring(cx, cy, r, 2, 100, fus->motion == MOTION_LATERAL ? COL_GREEN : COL_BORDER, COL_BORDER);
        gfx_hline(cx - r + 5, cy, (r - 5) * 2, COL_BORDER);
        gfx_vline(cx, cy - r + 5, (r - 5) * 2, COL_BORDER);

        // Live 2D lateral acceleration vector
        int vx = (int)(-fus->lin_ay_g * 56.0f);
        int vy = (int)(-fus->lin_ax_g * 56.0f);
        if (vx * vx + vy * vy > 27 * 27) {
            float sc = 27.0f / sqrtf((float)(vx * vx + vy * vy));
            vx = (int)(vx * sc);
            vy = (int)(vy * sc);
        }
        if (fus->lin_mag_g > 0.02f) {
            gfx_line(cx, cy, cx + vx, cy + vy, COL_GREEN);
        }
        gfx_fill_circle(cx + vx, cy + vy, 5, fus->lin_mag_g > 0.05f ? COL_GREEN : COL_MUTED);

        // 3-Axis Gravity-Free Linear Accel Card (+/- 1.0g bars)
        gfx_fill_round_rect(8, 108, BSP_LCD_W - 16, 100, 10, COL_CARD);
        gfx_draw_round_rect(8, 108, BSP_LCD_W - 16, 100, 10, COL_BORDER);

        snprintf(line, sizeof(line), "LIN %4.2fg  RAW %4.2f", fus->lin_mag_g, imu->total_g);
        gfx_text(14, 115, line, COL_GREEN, 1);

        snprintf(line, sizeof(line), "X %+.2fg", fus->lin_ax_g);
        gfx_text(14, 130, line, COL_TEXT, 1);
        draw_signed_bar(66, 130, 54, 8, fus->lin_ax_g / 0.8f, COL_GREEN);

        snprintf(line, sizeof(line), "Y %+.2fg", -fus->lin_ay_g);
        gfx_text(14, 148, line, COL_TEXT, 1);
        draw_signed_bar(66, 148, 54, 8, -fus->lin_ay_g / 0.8f, COL_SKY);

        snprintf(line, sizeof(line), "Z %+.2fg", fus->lin_az_g);
        gfx_text(14, 166, line, COL_TEXT, 1);
        draw_signed_bar(66, 166, 54, 8, fus->lin_az_g / 0.8f, COL_ORANGE);

        gfx_text_centered(188, m_lbl, m_col, 1);
    }

    draw_footer("Mode/Zero", "Home", btn);
    gfx_flush();
}

// --- App 4: IMU Ruler (200Hz Bidirectional + 100cm Calibration) ---

static void render_ruler(const bsp_buttons_t *btn, const matos_ruler_state_t *r,
                         const bsp_power_data_t *pwr, const matos_net_state_t *net,
                         const matos_mic_state_t *mic) {
    gfx_clear(COL_BG);
    draw_status_bar(r->mode == RULER_MODE_MEASURE ? "RULER" : "CAL 100cm", pwr, net, mic);

    if (r->mode != RULER_MODE_MEASURE) {
        // 100 cm Reference Calibration Flow
        uint16_t box_col = (r->mode == RULER_MODE_CAL_DONE)
                               ? COL_GREEN
                               : (r->mode == RULER_MODE_CAL_RUNNING ? COL_ORANGE : COL_SKY);
        uint16_t bg_col = (r->mode == RULER_MODE_CAL_DONE)
                              ? COL_GREEN_DK
                              : (r->mode == RULER_MODE_CAL_RUNNING ? COL_ORANGE_DK : COL_SKY_DK);

        gfx_fill_round_rect(8, 30, BSP_LCD_W - 16, 44, 10, bg_col);
        gfx_draw_round_rect(8, 30, BSP_LCD_W - 16, 44, 10, box_col);
        if (r->mode == RULER_MODE_CAL_READY) {
            gfx_text_centered(38, "100 cm CAL", COL_TEXT, 1);
            gfx_text_centered(54, "M5: START", COL_SKY, 1);
        } else if (r->mode == RULER_MODE_CAL_RUNNING) {
            gfx_text_centered(38, "SLIDE 100 cm", COL_TEXT, 1);
            gfx_text_centered(54, "M5: STOP", COL_ORANGE, 1);
        } else {
            gfx_text_centered(46, r->status_msg, COL_GREEN, 1);
        }

        // Live Raw distance box
        gfx_fill_round_rect(8, 84, BSP_LCD_W - 16, 56, 10, COL_SURFACE);
        gfx_draw_round_rect(8, 84, BSP_LCD_W - 16, 56, 10, COL_BORDER);
        gfx_text_centered(92, "RAW MEASURED", COL_MUTED, 1);
        char rbuf[20];
        snprintf(rbuf, sizeof(rbuf), "%+.1f cm", r->raw_cm);
        gfx_text_centered(110, rbuf, COL_TEXT, 2);

        // Current calibration factor & instructions
        gfx_fill_round_rect(8, 148, BSP_LCD_W - 16, 56, 10, COL_CARD);
        gfx_draw_round_rect(8, 148, BSP_LCD_W - 16, 56, 10, COL_BORDER);
        char cbuf[24];
        snprintf(cbuf, sizeof(cbuf), "Factor: x%.2f", r->cal_scale);
        gfx_text(16, 157, cbuf, COL_ORANGE, 1);
        gfx_text(16, 173, r->status_msg, COL_MUTED, 1);
        gfx_text(16, 189, "B:Reset x1.00", COL_DIM, 1);

        draw_footer(r->mode == RULER_MODE_CAL_RUNNING ? "Stop" : "Start", "Rst/Exit", btn);
        gfx_flush();
        return;
    }

    // MEASURE MODE: Giant signed centimeter readout
    gfx_fill_round_rect(8, 28, BSP_LCD_W - 16, 62, 12, COL_CARD);
    gfx_draw_round_rect(8, 28, BSP_LCD_W - 16, 62, 12, r->zupt_locked ? COL_BORDER : COL_ORANGE);

    char dbuf[18];
    snprintf(dbuf, sizeof(dbuf), "%+.1f", r->dist_cm);
    gfx_text_centered(38, dbuf, r->zeroing ? COL_SKY : COL_TEXT, 3);
    gfx_text_centered(72, r->zeroing ? "ZEROING..." : "CENTIMETERS", COL_ORANGE, 1);

    // Animated sliding ruler tape (shifts smoothly with dist_cm!)
    int ty = 98;
    gfx_fill_round_rect(8, ty, BSP_LCD_W - 16, 26, 7, COL_SURFACE);
    gfx_draw_round_rect(8, ty, BSP_LCD_W - 16, 26, 7, COL_BORDER);
    int offset_px = ((int)roundf(r->dist_cm * 8.0f)) % 8;
    if (offset_px < 0) offset_px += 8;
    for (int x = 14 + offset_px; x < BSP_LCD_W - 14; x += 8) {
        int tick_idx = (x - 14 - offset_px) / 8;
        int th = (tick_idx % 5 == 0) ? 14 : 8;
        gfx_vline(x, ty + 2, th, (tick_idx % 5 == 0) ? COL_ORANGE : COL_MUTED);
    }
    // Center hairline marker
    gfx_vline(BSP_LCD_W / 2, ty + 1, 24, COL_SKY);

    // Bidirectional live velocity bar
    int vy = 132;
    gfx_fill_round_rect(8, vy, BSP_LCD_W - 16, 14, 5, COL_SURFACE);
    int mid = BSP_LCD_W / 2;
    int vbar = (int)(r->vel_cm_s * 0.45f);
    if (vbar > 52) vbar = 52;
    if (vbar < -52) vbar = -52;
    if (vbar > 0) {
        gfx_fill_round_rect(mid, vy + 3, vbar, 8, 2, COL_GREEN);
    } else if (vbar < 0) {
        gfx_fill_round_rect(mid + vbar, vy + 3, -vbar, 8, 2, COL_SKY);
    } else {
        gfx_fill_rect(mid - 1, vy + 3, 3, 8, COL_DIM);
    }

    // Telemetry card (Peak + Cal, live Accel vs Gyro debug, Motion state)
    gfx_fill_round_rect(8, 152, BSP_LCD_W - 16, 56, 10, COL_CARD);
    gfx_draw_round_rect(8, 152, BSP_LCD_W - 16, 56, 10, COL_BORDER);
    char line[28];
    snprintf(line, sizeof(line), "Pk:%4.1f x%.2f", r->peak_cm, r->cal_scale);
    gfx_text(14, 160, line, COL_TEXT, 1);
    snprintf(line, sizeof(line), "A:%.2fg G:%2.0f", r->accel_g, r->gyro_mag_dps);
    gfx_text(14, 175, line, COL_SKY, 1);
    const char *st_txt = (r->motion == MOTION_ROTATING)
                             ? "ROTATING"
                             : (r->zupt_locked ? "STILL" : "SLIDING");
    uint16_t st_col = (r->motion == MOTION_ROTATING)
                          ? COL_SKY
                          : (r->zupt_locked ? COL_MUTED : COL_GREEN);
    snprintf(line, sizeof(line), "Mode: %s", st_txt);
    gfx_text(14, 190, line, st_col, 1);

    draw_footer("Zero/Cal", "Home", btn);
    gfx_flush();
}

// --- Power-Off Countdown Screen (5s) + CRT Curtain-Close Shutdown Animation ---

static void draw_power_icon(int cx, int cy, uint16_t col) {
    gfx_draw_ring(cx, cy, 12, 3, 100, col, COL_BG);
    // Cut top gap for classic power symbol
    gfx_fill_rect(cx - 4, cy - 14, 9, 8, COL_BG);
    gfx_fill_round_rect(cx - 1, cy - 15, 3, 12, 1, col);
}

static void render_poweroff_countdown(int64_t remaining_ms, const bsp_buttons_t *btn,
                                      const bsp_power_data_t *pwr, const matos_net_state_t *net,
                                      const matos_mic_state_t *mic) {
    if (remaining_ms < 0) remaining_ms = 0;
    int secs = (int)((remaining_ms + 999) / 1000);
    int pct = (int)((remaining_ms * 100) / 5000);
    if (pct > 100) pct = 100;

    gfx_clear(COL_BG);
    draw_status_bar("POWER OFF", pwr, net, mic);

    draw_power_icon(BSP_LCD_W / 2, 46, COL_RED);
    gfx_text_centered(66, "Power Off in", COL_MUTED, 1);

    // Smooth shrinking countdown ring with big number inside
    gfx_draw_ring(BSP_LCD_W / 2, 124, 38, 5, pct, COL_RED, COL_SURFACE);
    char sbuf[8];
    snprintf(sbuf, sizeof(sbuf), "%d", secs);
    gfx_text_centered(113, sbuf, COL_TEXT, 3);

    gfx_fill_round_rect(12, 174, BSP_LCD_W - 24, 28, 8, COL_ROSE_DK);
    gfx_draw_round_rect(12, 174, BSP_LCD_W - 24, 28, 8, COL_RED);
    gfx_text_centered(184, "Full Shutdown", COL_TEXT, 1);

    draw_footer("Cancel", "Cancel", btn);
    gfx_flush();
}

// --- Critical Overheat Protection: Automatic 10-Second Shutdown Screen ---

static void render_overheat_shutdown(int64_t remaining_ms, const bsp_buttons_t *btn,
                                     const bsp_power_data_t *pwr, const matos_net_state_t *net,
                                     const matos_mic_state_t *mic) {
    if (remaining_ms < 0) remaining_ms = 0;
    int secs = (int)((remaining_ms + 999) / 1000);
    int pct = (int)((remaining_ms * 100) / 10000);
    if (pct > 100) pct = 100;

    gfx_clear(COL_BG);
    draw_status_bar("OVERHEAT", pwr, net, mic);

    // Red emergency alert banner
    gfx_fill_round_rect(8, 28, BSP_LCD_W - 16, 36, 9, COL_ROSE_DK);
    gfx_draw_round_rect(8, 28, BSP_LCD_W - 16, 36, 9, COL_RED);
    gfx_text_centered(34, "OVERHEAT ALERT!", COL_RED, 1);
    char tline[24];
    if (s_temp.board_ok && s_temp.soc_ok) {
        snprintf(tline, sizeof(tline), "PCB %.0fC  CPU %.0fC", s_temp.board_c, s_temp.soc_c);
    } else {
        snprintf(tline, sizeof(tline), "Temp: %.1f C", s_temp.max_display_c);
    }
    gfx_text_centered(49, tline, COL_TEXT, 1);

    gfx_text_centered(72, "Shutdown in", COL_ORANGE, 1);

    // Giant red shrinking 10-second countdown ring
    gfx_draw_ring(BSP_LCD_W / 2, 128, 38, 6, pct, COL_RED, COL_SURFACE);
    char sbuf[8];
    snprintf(sbuf, sizeof(sbuf), "%d", secs);
    gfx_text_centered(117, sbuf, COL_TEXT, 3);

    gfx_fill_round_rect(10, 176, BSP_LCD_W - 20, 32, 8, COL_CARD);
    gfx_draw_round_rect(10, 176, BSP_LCD_W - 20, 32, 8, COL_RED);
    gfx_text_centered(183, "THERMAL PROTECT", COL_RED, 1);
    gfx_text_centered(195, "Auto Power-Off", COL_MUTED, 1);

    draw_footer("", "", btn);
    gfx_flush();
}

static void run_curtain_close_animation(bool is_poweroff) {
    uint16_t edge_col = is_poweroff ? COL_RED : COL_TEAL;
    uint16_t glow_col = is_poweroff ? COL_RED : COL_ORANGE;
    for (int step = 1; step <= 8; step++) {
        int h_bar = (step * (BSP_LCD_H / 2)) / 8;
        gfx_fill_rect(0, 0, BSP_LCD_W, h_bar, COL_BG);
        gfx_fill_rect(0, BSP_LCD_H - h_bar, BSP_LCD_W, h_bar, COL_BG);
        int gap = BSP_LCD_H - 2 * h_bar;
        if (gap > 2) {
            gfx_hline(8, h_bar, BSP_LCD_W - 16, edge_col);
            gfx_hline(8, BSP_LCD_H - h_bar - 1, BSP_LCD_W - 16, edge_col);
        } else {
            gfx_clear(COL_BG);
            int line_w = (step == 8) ? 36 : BSP_LCD_W - 16;
            gfx_fill_round_rect((BSP_LCD_W - line_w) / 2, BSP_LCD_H / 2 - 1, line_w, 3, 1, glow_col);
        }
        gfx_flush();
        vTaskDelay(pdMS_TO_TICKS(30));
    }
    gfx_clear(COL_BG);
    gfx_flush();
    vTaskDelay(pdMS_TO_TICKS(40));
}

// --- Animated Boot Splash ---

static void run_boot_splash(void) {
    for (int step = 0; step <= 10; step++) {
        gfx_clear(COL_BG);
        int pct = step * 10;
        gfx_draw_ring(BSP_LCD_W / 2, 96, 30, 4, pct, COL_ORANGE, COL_SURFACE);
        gfx_text_centered(89, "M", COL_TEXT, 2);
        gfx_text_centered(140, "MatOS", COL_ORANGE, 2);
        gfx_text_centered(162, "v" MATOS_VERSION, COL_MUTED, 1);
        int bar_w = (pct * 80) / 100;
        gfx_fill_round_rect((BSP_LCD_W - 80) / 2, 186, 80, 4, 2, COL_SURFACE);
        if (bar_w > 0) {
            gfx_fill_round_rect((BSP_LCD_W - 80) / 2, 186, bar_w, 4, 2, COL_ORANGE);
        }
        gfx_flush();
        vTaskDelay(pdMS_TO_TICKS(45));
    }
}

// After a firmware change (OTA over Wi-Fi/BLE or USB-C flash) show old -> new version until a button is pressed.
// The last booted version lives in NVS, which every update path preserves.
static void show_update_notice_if_needed(void) {
    char prev[16] = {0};
    bool have_prev = matos_config_nv_get_blob("fw_prev", prev, sizeof(prev));
    prev[sizeof(prev) - 1] = '\0';
    if (have_prev && strcmp(prev, MATOS_VERSION) == 0) return;
    char cur[16] = {0};
    snprintf(cur, sizeof(cur), "%s", MATOS_VERSION);
    matos_config_nv_set_blob("fw_prev", cur, sizeof(cur));
    if (!have_prev || prev[0] == '\0') return; // first boot after a factory/NVS reset: nothing to compare

    int64_t t0 = esp_timer_get_time();
    bool drawn = false;
    while (esp_timer_get_time() - t0 < 120000000LL) { // auto-continue after 2 min so an unattended stick still boots
        bsp_buttons_t b;
        bsp_poll_buttons(&b);
        if (b.a_short_press || b.b_short_press || b.a_long_press || b.b_long_press) break;
        if (!drawn) {
            gfx_clear(COL_BG);
            gfx_text_centered(30, "UPDATED", COL_ORANGE, 3);
            gfx_text_centered(76, "from", COL_MUTED, 1);
            // Large "v0.11.4" (11 characters fit at size 2), a prerelease tag like "beta.1" small below it
            const char *vers[2] = {prev, cur};
            const int ys[2] = {92, 138};
            for (int k = 0; k < 2; k++) {
                const char *v = vers[k];
                int core = (int)strcspn(v, "-+");
                uint16_t col = k ? COL_GREEN : COL_MUTED;
                char vb[24];
                snprintf(vb, sizeof(vb), "v%.*s", core, v);
                gfx_text_centered(ys[k], vb, col, strlen(vb) <= 11 ? 2 : 1);
                if (v[core] == '-') {
                    snprintf(vb, sizeof(vb), "%.21s", v + core + 1);
                    gfx_text_centered(ys[k] + 19, vb, col, 1);
                }
            }
            gfx_text_centered(126, "to", COL_MUTED, 1);
            gfx_text_centered(205, "Press any button", COL_MUTED, 1);
            gfx_flush();
            drawn = true;
        }
        vTaskDelay(pdMS_TO_TICKS(40));
    }
    // Swallow the dismissing press so it does not trigger an action on the home screen
    for (int i = 0; i < 50; i++) {
        bsp_buttons_t b;
        bsp_poll_buttons(&b);
        if (!b.a_down && !b.b_down) break;
        vTaskDelay(pdMS_TO_TICKS(20));
    }
}

// --- Persistent UI state (restored after power-off): screen + per-menu selections packed in one u32 ---

#define UI_STATE_VALID (1u << 31)

static bool ui_state_pack(screen_t screen, int home_sel, int settings_sel, int studio_sel,
                          int radio_sel, int games_sel, int imu_mode, uint32_t *out) {
    screen_t s = screen;
    if (s == SCREEN_GAME_PLAY) s = SCREEN_GAMES;
    if (s == SCREEN_CLOCKIFY_SETTINGS) s = SCREEN_CLOCKIFY;
    if (s == SCREEN_SET_PAIR || s == SCREEN_SET_SW_UPDATE || s == SCREEN_SET_UPDATE_CHANNEL) s = SCREEN_SET_STUDIO;
    if (s == SCREEN_UPDATE_PROMPT) s = SCREEN_HOME;
    if (s == SCREEN_POWEROFF_COUNTDOWN || s == SCREEN_OVERHEAT_SHUTDOWN) return false;
    *out = UI_STATE_VALID | ((uint32_t)s & 0x3F) | ((uint32_t)(home_sel & 0xF) << 6) |
           ((uint32_t)(settings_sel & 0xF) << 10) | ((uint32_t)(studio_sel & 0x7) << 14) |
           ((uint32_t)(radio_sel & 0x3) << 17) | ((uint32_t)(games_sel & 0xF) << 19) |
           ((uint32_t)(imu_mode & 0x3) << 23);
    return true;
}

static void ui_state_save(screen_t screen, int home_sel, int settings_sel, int studio_sel,
                          int radio_sel, int games_sel, int imu_mode, uint32_t *last_saved) {
    uint32_t v;
    if (!ui_state_pack(screen, home_sel, settings_sel, studio_sel, radio_sel, games_sel, imu_mode, &v)) return;
    if (v == *last_saved) return;
    matos_config_nv_set_u32("ui_state", v);
    *last_saved = v;
}

static void heap_mark(const char *stage) {
    ESP_LOGI(TAG, "HEAP[%s] int_free=%u int_max=%u", stage, (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
}

void app_main(void) {
    ESP_LOGI(TAG, "Booting MatOS v%s on M5StickS3 (reset_reason=%d)...", MATOS_VERSION, (int)esp_reset_reason());

    // Dynamic Frequency Scaling (240 MHz active <-> 40 MHz XTAL idle; Light Sleep gates CPU to 0 MHz while asleep)
    esp_pm_config_t pm_cfg = {
        .max_freq_mhz = 240,
        .min_freq_mhz = 40,
        .light_sleep_enable = false,
    };
    esp_pm_configure(&pm_cfg);

    heap_mark("boot");
    matos_config_init();
    matos_config_set_fw_version(MATOS_VERSION);
    matos_clockify_init();
    ESP_ERROR_CHECK(bsp_init());
    {
        matos_power_cfg_t boot_pcfg;
        matos_config_get_power(&boot_pcfg);
        bsp_lcd_set_brightness(boot_pcfg.display_brightness_pct);
    }
    gfx_init();
    heap_mark("gfx");
    matos_config_start_usb_listener();

    matos_wifi_init();
    heap_mark("wifi_init");
    // True On-Demand Wi-Fi: on battery keep Wi-Fi OFF at boot (BLE handles Companion/PTT/Proxy);
    // only connect Wi-Fi at boot when plugged into USB-C (or in emulator where usb_connected defaults true).
    {
        bsp_power_data_t boot_pwr;
        bsp_read_power(&boot_pwr);
        if (!boot_pwr.ok || boot_pwr.usb_connected) {
            matos_wifi_request();
        }
    }
    heap_mark("wifi_req");
    matos_mic_ptt_start();
    heap_mark("ble");
    matos_walkie_init();
    matos_pomodoro_init();
    matos_matty_init();
    matos_ruler_init();
    matos_games_init();
    heap_mark("init_done");
    run_boot_splash();
    show_update_notice_if_needed();

    screen_t screen = SCREEN_HOME;
    screen_t pre_overheat_screen = SCREEN_HOME;
    int home_sel = 0;
    float carousel_pos = 0.0f;
    int settings_sel = 0;
    int studio_sel = 0;
    uint8_t upd_ch_sel = 0;
    uint8_t pair_sel = 0; // paired Pairing screen: 0 = Pair, 1 = Unpair all
    bool unpair_confirm = false;
    int boot_chk = 0; // update check on the first Wi-Fi connection: 0 = waiting, 1 = running, 2 = ask when possible, 3 = done
    screen_t prompt_return = SCREEN_HOME;
    int radio_sel = 0;
    int display_sel = 0;
    int autooff_sel = 0;
    int clk_settings_sel = 0;
    int games_sel = 0;
    int imu_mode = 0; // 0=Summary, 1=Compass, 2=Gyro, 3=Accel
    int64_t last_game_us = esp_timer_get_time();

    bsp_set_charging(true); // Always start with charging enabled; the limit policy below may pause it again
    int64_t last_telemetry_us = 0;
    bool light_sleep_on = false;
    bool prev_usb_valid = false;
    bool prev_usb_connected = false;

    orient_t clk_or = {.stable = -1, .cand = 0, .ticks = 0, .prev = -1};
    orient_t wx_or = {.stable = 0, .cand = 0, .ticks = 0, .prev = -1};
    orient_t pomo_or = {.stable = 0, .cand = 0, .ticks = 0, .prev = -1};
    bool mic_wait_release = false;
    bool wt_wait_release = false;
    bool sleep_wait_release = false;
    int64_t sleep_cd_end_us = 0;
    int64_t overheat_cd_end_us = 0;
    int64_t last_temp_us = 0;
    bsp_read_temp(&s_temp);

    // Restore last UI state (screen + menu selections) from before the previous power-off
    bsp_imu_data_t imu_boot;
    bsp_read_imu(&imu_boot);
    uint32_t last_saved_ui = matos_config_nv_get_u32("ui_state", 0);
    uint32_t pending_ui = last_saved_ui;
    int64_t pending_ui_since_us = 0;
    if (last_saved_ui & UI_STATE_VALID) {
        screen_t rs = (screen_t)(last_saved_ui & 0x3F);
        home_sel = (last_saved_ui >> 6) & 0xF;
        settings_sel = (last_saved_ui >> 10) & 0xF;
        studio_sel = (last_saved_ui >> 14) & 0x7;
        radio_sel = (last_saved_ui >> 17) & 0x3;
        games_sel = (last_saved_ui >> 19) & 0xF;
        imu_mode = (last_saved_ui >> 23) & 0x3;
        if (home_sel >= HOME_APP_COUNT) home_sel = 0;
        if (settings_sel >= SETTINGS_COUNT) settings_sel = 0;
        if (studio_sel >= STUDIO_MENU_COUNT) studio_sel = 0;
        if (radio_sel >= RADIO_MENU_COUNT) radio_sel = 0;
        if (games_sel >= GAME_COUNT) games_sel = 0;
        carousel_pos = (float)home_sel;
        switch (rs) {
            case SCREEN_CLOCKIFY:
                screen = rs;
                if (!matos_ble_proxy_ready()) matos_wifi_request();
                matos_clockify_refresh_if_stale();
                break;
            case SCREEN_WEATHER:
                screen = rs;
                orient_reset(&wx_or, &imu_boot, true);
                if (!matos_ble_proxy_ready()) matos_wifi_request();
                matos_weather_refresh();
                break;
            case SCREEN_MIC_PTT:
                screen = rs;
                mic_wait_release = true;
                break;
            case SCREEN_IMU:
            case SCREEN_RULER:
                screen = rs;
                matos_ruler_set_enabled(true);
                break;
            case SCREEN_GAMES:
            case SCREEN_MATTY:
                screen = rs;
                matty_open();
                last_game_us = esp_timer_get_time();
                break;
            case SCREEN_SETTINGS:
            case SCREEN_SET_STUDIO:
            case SCREEN_SET_RADIOS:
            case SCREEN_SET_DISPLAY:
            case SCREEN_SET_AUTOOFF:
            case SCREEN_SET_POWER:
            case SCREEN_SET_SYSTEM:
                screen = rs;
                break;
            default:
                break;
        }
    }

    // Power management: configurable sleep (default 1 min), configurable auto-off (default 5 min), dirty-flag rendering
    int64_t last_activity_us = esp_timer_get_time(); // last BUTTON activity (drives Auto-Off)
    int64_t last_wake_us = last_activity_us;         // last button OR shake wake (drives Display Off only)
    bool screen_sleeping = false;
    bool pre_dimmed = false; // display is dimmed to 10% in the last 10 s before Display Off
    uint32_t last_render_hash = 0xFFFFFFFFu;
    int64_t last_render_us = 0;

    while (true) {
        bsp_buttons_t btn;
        bsp_imu_data_t imu;
        bsp_power_data_t pwr;
        matos_net_state_t net;
        matos_pair_state_t pair;
        matos_mic_state_t mic;
        matos_clockify_state_t clk;
        matos_ruler_state_t ruler;
        matos_weather_state_t wx;

        bsp_poll_buttons(&btn);
        {
            // The press that wakes the display must not trigger an action: swallow its events until all buttons are released
            static bool s_wake_swallow = false;
            if (s_wake_swallow) {
                btn.a_short_press = btn.a_long_press = btn.b_short_press = btn.b_long_press = false;
                if (!btn.a_down && !btn.b_down && !btn.pwr_down) s_wake_swallow = false;
            }
            if (screen_sleeping && (btn.a_down || btn.b_down || btn.pwr_down)) s_wake_swallow = true;
            if (pre_dimmed && (btn.a_down || btn.b_down || btn.pwr_down || btn.a_short_press || btn.a_long_press ||
                               btn.b_short_press || btn.b_long_press)) {
                // First touch while dimmed only brightens the display and resets the idle timers: no button action
                s_wake_swallow = true;
                btn.a_short_press = btn.a_long_press = btn.b_short_press = btn.b_long_press = false;
                last_activity_us = esp_timer_get_time();
                last_wake_us = last_activity_us;
                pre_dimmed = false;
            }
        }
        matos_power_cfg_t pcfg;
        matos_config_get_power(&pcfg);
        bool shake_wake_en = pcfg.shake_wake;
        // Pomodoro keeps reading the IMU while the display sleeps (auto mode follows the stick's orientation)
        if (screen_sleeping && !shake_wake_en && screen != SCREEN_POMODORO) memset(&imu, 0, sizeof(imu)); else bsp_read_imu(&imu);
        bsp_read_power(&pwr);
        matos_sim_poll();
        matos_wifi_poll_pending();
        matos_wifi_get_state(&net);
        matos_pair_get_state(&pair);
        matos_mic_get_state(&mic);
        matos_clockify_get_state(&clk);
        matos_ruler_get_state(&ruler);
        matos_weather_get_state(&wx);

        // When Companion triggers an OTA update remotely, immediately wake display & show the OTA progress screen!
        if (net.ota_running) {
            last_activity_us = esp_timer_get_time();
            last_wake_us = last_activity_us;
            if (screen_sleeping) {
                screen_sleeping = false;
                bsp_lcd_set_brightness(pcfg.display_brightness_pct);
                bsp_lcd_sleep(false);
            }
            if (screen != SCREEN_SET_SW_UPDATE) {
                screen = SCREEN_SET_SW_UPDATE;
                last_render_hash = 0xFFFFFFFFu;
            }
        }

        int64_t now_us = esp_timer_get_time();

        // Poll Dual Temperature Sensors once per second (BMI270 PCB + ESP32-S3 SoC)
        if (now_us - last_temp_us >= 1000000LL) {
            last_temp_us = now_us;
            bsp_read_temp(&s_temp);
            if (s_temp.critical && screen != SCREEN_OVERHEAT_SHUTDOWN) {
                ESP_LOGW(TAG, "CRITICAL OVERHEAT! Board=%.1fC SoC=%.1fC -> 10s automatic shutdown!",
                         s_temp.board_c, s_temp.soc_c);
                if (screen_sleeping) {
                    screen_sleeping = false;
                    bsp_lcd_sleep(false);
                }
                pre_overheat_screen = screen;
                screen = SCREEN_OVERHEAT_SHUTDOWN;
                overheat_cd_end_us = now_us + 10000000LL;
                last_render_hash = 0xFFFFFFFFu;
            }
        }

        // UI event log (visible in Studio -> Connect -> Advanced -> USB-C Device Logs)
        {
            static int s_logged_screen = -1;
            if ((int)screen != s_logged_screen) {
                ESP_LOGI(TAG, "UI screen -> %d", (int)screen);
                s_logged_screen = (int)screen;
            }
            if (btn.a_short_press) ESP_LOGI(TAG, "UI btn A short (screen %d)", (int)screen);
            if (btn.a_long_press) ESP_LOGI(TAG, "UI btn A long (screen %d)", (int)screen);
            if (btn.b_short_press) ESP_LOGI(TAG, "UI btn B short (screen %d)", (int)screen);
            if (btn.b_long_press) ESP_LOGI(TAG, "UI btn B long (screen %d)", (int)screen);
        }

        // Detect user activity: BUTTONS ONLY (motion never keeps awake or wakes the device)
        // Special ultra-low-power Mic PTT feature: holding M5 while Display Off in Mic PTT streams PTT
        // directly over BLE without wasting 25 mA lighting up the display! Press B/PWR to wake display.
        bool sleeping_ptt = screen_sleeping && (screen == SCREEN_MIC_PTT) && btn.a_down && !btn.b_down && !btn.pwr_down;
        bool wake_btn = btn.b_down || btn.pwr_down || btn.b_short_press || btn.b_long_press ||
                        (!sleeping_ptt && (btn.a_down || btn.a_short_press || btn.a_long_press));
        if (sleeping_ptt) {
            last_activity_us = now_us;
        }
        if (wake_btn) {
            last_activity_us = now_us;
            last_wake_us = now_us;
            if (screen_sleeping) {
                screen_sleeping = false;
                bsp_lcd_set_brightness(pcfg.display_brightness_pct);
                bsp_lcd_sleep(false);
                if (pwr.usb_connected) matos_wifi_request(); // On battery: Wi-Fi stays truly on-demand!
                last_render_hash = 0xFFFFFFFFu;
                vTaskDelay(pdMS_TO_TICKS(150));
                continue;
            }
        }

        // Shake to Wake: wakes the display only; never counts as button activity, so Auto-Off is unaffected
        if (screen_sleeping && shake_wake_en && imu.ok && imu.shaking) {
            last_wake_us = now_us;
            screen_sleeping = false;
            bsp_lcd_set_brightness(pcfg.display_brightness_pct);
            bsp_lcd_sleep(false);
            if (pwr.usb_connected) matos_wifi_request();
            last_render_hash = 0xFFFFFFFFu;
            ESP_LOGI(TAG, "Shake to Wake");
            vTaskDelay(pdMS_TO_TICKS(150));
            continue;
        }

        // Clockify: send due (debounced) requests from anywhere; leaving the app sends a pending one right away
        matos_clockify_tick();
        if (screen != SCREEN_CLOCKIFY && screen != SCREEN_CLOCKIFY_SETTINGS) matos_clockify_flush();

        // Emulator: Studio wakes the virtual stick before pushing/pulling config (display + Wi-Fi back on)
        if (matos_sim_take_wake()) {
            last_wake_us = now_us;
            if (screen_sleeping) {
                screen_sleeping = false;
                bsp_lcd_set_brightness(pcfg.display_brightness_pct);
                bsp_lcd_sleep(false);
                matos_wifi_request();
                last_render_hash = 0xFFFFFFFFu;
                ESP_LOGI(TAG, "Wake requested by Studio");
            }
        }

        // BLE-First Studio Connection + On-Demand Wi-Fi + Master Radio Control:
        //  1. BLE stays connected even while Display Off (in ultra-low-power 400-500ms/lat3 standby ~1-2 mA!)
        //     so PTT Microphone, Wispr Flow, Live Settings & Companion HTTP Proxy (Clockify/Weather) work all day!
        //  2. Wi-Fi stays OFF on battery until Clockify/Weather (without BLE), Wi-Fi PTT, Pairing or OTA needs it,
        //     and automatically powers back down after 20s idle.
        bool radio_wifi_en = true, radio_ble_en = true;
        matos_config_get_radios(&radio_wifi_en, &radio_ble_en);

        bool usb_data_host = matos_config_usb_connected();
        bool stu_wifi_ok = matos_studio_wifi_reachable();

        matos_walkie_state_t wt;
        matos_walkie_get_state(&wt);
        if (matos_walkie_consume_wake_request()) {
            last_activity_us = now_us;
            if (screen_sleeping) {
                screen_sleeping = false;
                bsp_lcd_sleep(false);
                last_render_hash = 0xFFFFFFFFu;
            }
        }
        matos_walkie_set_screen_open(screen == SCREEN_WALKIE);
        {
            // On the OTA screen keep Wi-Fi up (connect on entry, no 20 s idle power-down) so a Wi-Fi download is
            // ready when the user confirms the update instead of reconnecting (and failing) at that moment.
            static bool s_ota_screen_prev = false;
            // With a Companion on Bluetooth no Wi-Fi is needed (and a Wi-Fi out of range would only stall the update).
            bool ota_screen = (screen == SCREEN_SET_SW_UPDATE || screen == SCREEN_SET_UPDATE_CHANNEL);
            if (ota_screen) {
                if (!s_ota_screen_prev && radio_wifi_en && !matos_ble_proxy_ready()) matos_wifi_request();
                matos_wifi_touch_demand();
            }
            s_ota_screen_prev = ota_screen;
        }

        bool mic_active = (screen == SCREEN_MIC_PTT) && (!screen_sleeping || sleeping_ptt);
        // Keep BLE available whenever BLE Radio is enabled (including on USB-C so Walkie-Talkie Relay & BLE Mic always work!)
        bool ble_needed = radio_ble_en;
        matos_mic_set_enabled(mic_active, ble_needed);
        matos_mic_set_ble_standby(screen_sleeping && !sleeping_ptt);
        if (screen_sleeping) {
            matos_mic_set_ptt(sleeping_ptt);
        }
        // True On-Demand Wi-Fi idle auto-shutdown on battery (20s after last demand)
        bool wifi_can_auto_sleep = !pwr.usb_connected && !usb_data_host &&
                                   !matos_clockify_pending() &&
                                   !(screen == SCREEN_MIC_PTT && mic.mode == MIC_MODE_WIFI);
        matos_wifi_tick_idle(wifi_can_auto_sleep);
        // On-Demand 200Hz 6-DOF IMU Fusion & Ruler engine (active in Horizon OR Ruler)
        matos_ruler_set_enabled(!screen_sleeping && (screen == SCREEN_RULER || screen == SCREEN_IMU));

        // Power-source transition (USB-C plugged/unplugged): reset idle timers so unplugging never causes instant shutdown
        if (pwr.ok) {
            if (!prev_usb_valid) {
                prev_usb_valid = true;
                prev_usb_connected = pwr.usb_connected;
            } else if (pwr.usb_connected != prev_usb_connected) {
                prev_usb_connected = pwr.usb_connected;
                last_activity_us = now_us;
                last_wake_us = now_us;
                ESP_LOGI(TAG, "Power source -> %s (idle timers reset)", pwr.usb_connected ? "USB-C" : "BATTERY");
            }
        }

        // Charge limit (USB-C only): pause charging at the limit, resume 10% below it. Never held on battery.
        {
            int limit = (int)pcfg.charge_limit_pct;
            bool want_hold = s_charge_held;
            if (!pwr.ok || !pwr.usb_connected || limit >= 100) {
                want_hold = false;
            } else if (!s_charge_held && pwr.battery_pct >= limit - 2) {
                want_hold = true;
            } else if (s_charge_held && pwr.battery_pct <= limit - 10) {
                want_hold = false;
            }
            if (want_hold != s_charge_held || (pwr.ok && pwr.charge_enabled == want_hold)) {
                s_charge_held = want_hold;
                bsp_set_charging(!s_charge_held);
            }
        }

        // Light sleep only while the display sleeps on battery (USB-Serial-JTAG would drop off the host in light sleep)
        {
            static bool s_is_emu = false;
            if (strncmp(net.ip, "10.0.2.", 7) == 0) s_is_emu = true;
            // Never during Walkie-Talkie: ESP-NOW needs the radio receiving continuously and would miss packets in light sleep
            bool want_ls = screen_sleeping && !sleeping_ptt && !usb_data_host && !pwr.usb_connected && !s_is_emu &&
                           !matos_walkie_is_active();
            if (want_ls != light_sleep_on) {
                light_sleep_on = want_ls;
                esp_pm_config_t pm = {.max_freq_mhz = 240, .min_freq_mhz = 40, .light_sleep_enable = want_ls};
                esp_pm_configure(&pm);
                ESP_LOGI(TAG, "Light sleep %s (DFS 40..240 MHz)", want_ls ? "ENABLED" : "disabled");
            }
        }

        uint16_t active_display_off_s = pwr.usb_connected ? pcfg.display_off_usb_s : pcfg.display_off_bat_s;
        uint16_t active_auto_off_s    = pwr.usb_connected ? pcfg.auto_off_usb_s    : pcfg.auto_off_bat_s;

        // Apply configured PWM brightness + gentle auto-dim (15%) in final 10s before Display Off
        if (!screen_sleeping) {
            int64_t idle_ref_us = last_activity_us > last_wake_us ? last_activity_us : last_wake_us;
            int64_t idle_s = (now_us - idle_ref_us) / 1000000LL;
            bool dim_blocked = screen == SCREEN_GAME_PLAY || net.ota_running;
            bool want_pre_dim = !dim_blocked && active_display_off_s >= 20 &&
                                idle_s >= (int64_t)(active_display_off_s - 10);
            pre_dimmed = want_pre_dim;
            uint8_t target_bri = want_pre_dim ? (pcfg.display_brightness_pct > 10 ? 10 : pcfg.display_brightness_pct)
                                              : pcfg.display_brightness_pct;
            bsp_lcd_set_brightness(target_bri);
        }

        // USB-C debug telemetry (picked up by Studio Connect -> Advanced -> Device Logs)
        if (usb_data_host && (now_us - last_telemetry_us) >= 5000000LL) {
            last_telemetry_us = now_us;
            char dlbl[10], olbl[10];
            format_dur_short(active_display_off_s, dlbl, sizeof(dlbl));
            format_dur_short(active_auto_off_s, olbl, sizeof(olbl));
            ESP_LOGI(TAG, "PWR mv=%u pct=%d usb=%d chg_en=%d charging=%d hold=%d limit=%u%% screen=%d sleeping=%d idle=%llds display_off=%s autooff=%s heap=%u int_free=%u int_max=%u",
                     pwr.battery_mv, pwr.battery_pct, pwr.usb_connected, pwr.charge_enabled, pwr.charging,
                     s_charge_held, (unsigned)pcfg.charge_limit_pct, (int)screen, screen_sleeping,
                     (long long)((now_us - last_activity_us) / 1000000LL),
                     dlbl, olbl,
                     (unsigned)esp_get_free_heap_size(),
                     (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                     (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
        }

        // Configurable Auto-Off (separate Battery vs. Plugged In USB-C timers)
        if (active_auto_off_s > 0 && !net.ota_running && !matos_clockify_pending() &&
            screen != SCREEN_POWEROFF_COUNTDOWN && screen != SCREEN_OVERHEAT_SHUTDOWN &&
            (now_us - last_activity_us) > ((int64_t)active_auto_off_s * 1000000LL)) {
            ui_state_save(screen, home_sel, settings_sel, studio_sel, radio_sel, games_sel, imu_mode, &last_saved_ui);
            if (!screen_sleeping) run_curtain_close_animation(true);
            matos_wifi_sleep();
            ESP_LOGI(TAG, "Auto-Off (%s) after %us without button activity",
                     pwr.usb_connected ? "USB-C" : "Battery", (unsigned)active_auto_off_s);
            bsp_power_off();
        }

        // Configurable Display Off (separate Battery vs. Plugged In USB-C timers): Display OFF + Wi-Fi OFF
        int64_t display_idle_ref_us = last_activity_us > last_wake_us ? last_activity_us : last_wake_us;
        bool display_blocked = matos_clockify_pending() || net.ota_running;
        if (active_display_off_s > 0 && !screen_sleeping && !display_blocked &&
            screen != SCREEN_POWEROFF_COUNTDOWN && screen != SCREEN_OVERHEAT_SHUTDOWN && screen != SCREEN_GAME_PLAY &&
            (now_us - display_idle_ref_us) > ((int64_t)active_display_off_s * 1000000LL)) {
            run_curtain_close_animation(false);
            screen_sleeping = true;
            pre_dimmed = false;
            bsp_lcd_sleep(true);
            matos_wifi_sleep();
            ESP_LOGI(TAG, "Display Off (%s) after %us idle (Wi-Fi/IMU paused; press any button to wake)",
                     pwr.usb_connected ? "USB-C" : "Battery", (unsigned)active_display_off_s);
        }

        // Dynamic per-stick enabled apps list (Settings is always last)
        uint16_t enabled_apps = matos_config_get_enabled_apps();
        int visible_apps[HOME_APP_COUNT];
        int visible_count = build_visible_home_apps(enabled_apps, visible_apps);
        if (home_sel >= visible_count) {
            home_sel = 0;
            carousel_pos = 0.0f;
            last_render_hash = 0xFFFFFFFFu;
        }
        // If the currently open app was disabled remotely via Companion, return cleanly to Home
        if ((screen == SCREEN_CLOCKIFY || screen == SCREEN_CLOCKIFY_SETTINGS) && !(enabled_apps & MATOS_APP_CLOCKIFY)) {
            screen = SCREEN_HOME;
            last_render_hash = 0xFFFFFFFFu;
        } else if (screen == SCREEN_POMODORO && !(enabled_apps & MATOS_APP_POMODORO)) {
            gfx_set_rotation(0);
            matos_pomodoro_suspend();
            screen = SCREEN_HOME;
            last_render_hash = 0xFFFFFFFFu;
        } else if (screen == SCREEN_MATTY && !(enabled_apps & MATOS_APP_MATTY)) {
            matos_matty_leave();
            screen = SCREEN_HOME;
            last_render_hash = 0xFFFFFFFFu;
        } else if (screen == SCREEN_WEATHER && !(enabled_apps & MATOS_APP_WEATHER)) {
            screen = SCREEN_HOME;
            last_render_hash = 0xFFFFFFFFu;
        } else if (screen == SCREEN_MIC_PTT && !(enabled_apps & MATOS_APP_MIC_PTT)) {
            matos_mic_set_ptt(false);
            screen = SCREEN_HOME;
            last_render_hash = 0xFFFFFFFFu;
        } else if (screen == SCREEN_IMU && !(enabled_apps & MATOS_APP_IMU)) {
            matos_ruler_set_enabled(false);
            screen = SCREEN_HOME;
            last_render_hash = 0xFFFFFFFFu;
        } else if (screen == SCREEN_RULER) {
            matos_ruler_set_enabled(false);
            screen = SCREEN_HOME;
            last_render_hash = 0xFFFFFFFFu;
        } else if ((screen == SCREEN_GAMES || screen == SCREEN_GAME_PLAY) && !(enabled_apps & MATOS_APP_GAMES)) {
            screen = SCREEN_HOME;
            last_render_hash = 0xFFFFFFFFu;
        }

        // Update check once per start, as soon as Wi-Fi is connected for whatever reason (USB-C power, Clockify,
        // Weather, ...): straight from GitHub, or the paired Studio in local development. Without Wi-Fi it never runs;
        // a newer version for the selected channel is offered once.
        if (boot_chk == 0 && net.connected && !net.ota_running && !net.sw_checking) {
            matos_sw_check(MATOS_VERSION);
            boot_chk = 1;
        } else if (boot_chk == 1 && !net.sw_checking) {
            boot_chk = (net.sw_checked && net.sw_update_avail) ? 2 : 3;
        }
        if (boot_chk == 2 && (!net.sw_update_avail || net.ota_running)) boot_chk = 3;
        if (boot_chk == 2) {
            // Never interrupt talking, the walkie-talkie, a game, pairing or the update screens themselves
            bool busy = screen == SCREEN_MIC_PTT || screen == SCREEN_WALKIE || screen == SCREEN_GAME_PLAY ||
                        screen == SCREEN_SET_PAIR || screen == SCREEN_SET_SW_UPDATE || screen == SCREEN_SET_UPDATE_CHANNEL ||
                        screen == SCREEN_POWEROFF_COUNTDOWN || screen == SCREEN_OVERHEAT_SHUTDOWN;
            if (!busy) {
                boot_chk = 3;
                prompt_return = screen;
                screen = SCREEN_UPDATE_PROMPT;
                if (screen_sleeping) {
                    screen_sleeping = false;
                    bsp_lcd_set_brightness(pcfg.display_brightness_pct);
                    bsp_lcd_sleep(false);
                }
                last_wake_us = now_us;
                last_render_hash = 0xFFFFFFFFu;
                ESP_LOGI(TAG, "Startup check: v%s available, asking", net.sw_latest_ver);
            }
        }

        // MatOS 2-Button Navigation Standard:
        //   M5 (BtnA):   Short = Next      | Long = Enter / Confirm (Hold = Talk in Mic PTT)
        //   Side (BtnB): Short = Previous  | Long = Back / Escape (up one menu layer)
        switch (screen) {
            case SCREEN_HOME:
                matos_mic_set_ptt(false);
                if (btn.a_short_press) {
                    home_sel = (home_sel + 1) % visible_count;
                }
                if (btn.b_short_press) {
                    home_sel = (home_sel + visible_count - 1) % visible_count;
                }
                if (btn.a_long_press) {
                    last_render_hash = 0xFFFFFFFFu;
                    int app_idx = visible_apps[home_sel];
                    if (app_idx == 0) {
                        screen = SCREEN_CLOCKIFY;
                        orient_reset(&clk_or, &imu, false);
                        if (!matos_ble_proxy_ready()) matos_wifi_request();
                        matos_clockify_refresh_if_stale();
                    } else if (app_idx == 1) {
                        screen = SCREEN_WEATHER;
                        orient_reset(&wx_or, &imu, true);
                        if (!matos_ble_proxy_ready()) matos_wifi_request();
                        matos_weather_refresh();
                    } else if (app_idx == 2) {
                        screen = SCREEN_MIC_PTT;
                        mic_wait_release = true; // Require M5 release before first PTT recording
                    } else if (app_idx == 3) {
                        screen = SCREEN_IMU;
                        imu_mode = 0; // Always open on Summary mode
                        matos_ruler_set_enabled(true);
                    } else if (app_idx == 4) {
                        screen = SCREEN_WALKIE;
                        s_wt_settings = false;
                        wt_wait_release = true; // Wait for M5 release before first Beep/PTT
                    } else if (app_idx == 5) {
                        screen = SCREEN_GAMES;
                    } else if (app_idx == 8) {
                        screen = SCREEN_MATTY;
                        matty_open();
                        last_game_us = now_us;
                    } else if (app_idx == 6) {
                        screen = SCREEN_POMODORO;
                        s_pomo_settings = false;
                        orient_reset(&pomo_or, &imu, true);
                        matos_pomodoro_suspend();
                    } else {
                        screen = SCREEN_SETTINGS;
                        settings_sel = 0;
                    }
                }
                if (btn.b_long_press) {
                    // Long-press Side (B) in Home Menu -> 5-second Full Power-Off Countdown!
                    screen = SCREEN_POWEROFF_COUNTDOWN;
                    sleep_wait_release = true;
                    sleep_cd_end_us = now_us + 5000000LL;
                    last_render_hash = 0xFFFFFFFFu;
                }
                break;

            case SCREEN_POWEROFF_COUNTDOWN:
                if (sleep_wait_release) {
                    if (!btn.b_down) sleep_wait_release = false;
                } else if (btn.a_short_press || btn.a_long_press || btn.b_short_press || btn.b_long_press || btn.pwr_down) {
                    // Any button press cancels the shutdown countdown cleanly
                    screen = SCREEN_HOME;
                    last_render_hash = 0xFFFFFFFFu;
                    break;
                }
                if (now_us >= sleep_cd_end_us) {
                    run_curtain_close_animation(true);
                    matos_wifi_sleep();
                    ui_state_save(SCREEN_HOME, home_sel, settings_sel, studio_sel, radio_sel, games_sel, imu_mode, &last_saved_ui);
                    ESP_LOGI(TAG, "Manual Full Power-Off activated after 5s countdown");
                    bsp_power_off();
                }
                break;

            case SCREEN_OVERHEAT_SHUTDOWN: {
                // Auto-cancel ONLY if temperature genuinely drops safely below critical hysteresis
                bool board_safe = !s_temp.board_ok || (s_temp.board_c < (BSP_TEMP_BOARD_CRIT_C - 3.0f));
                bool soc_safe   = !s_temp.soc_ok   || (s_temp.soc_c   < (BSP_TEMP_SOC_CRIT_C - 4.0f));
                if (board_safe && soc_safe) {
                    ESP_LOGI(TAG, "Temperature cooled down (Board=%.1fC) -> canceling thermal shutdown", s_temp.board_c);
                    screen = pre_overheat_screen;
                    last_render_hash = 0xFFFFFFFFu;
                    break;
                }
                if (now_us >= overheat_cd_end_us) {
                    run_curtain_close_animation(true);
                    matos_wifi_sleep();
                    ESP_LOGE(TAG, "OVERHEAT SHUTDOWN EXECUTED (Board=%.1fC SoC=%.1fC)", s_temp.board_c, s_temp.soc_c);
                    bsp_power_off();
                }
                break;
            }

            case SCREEN_GAMES:
                if (btn.a_short_press) {
                    games_sel = (games_sel + 1) % GAME_COUNT;
                }
                if (btn.b_short_press) {
                    games_sel = (games_sel + GAME_COUNT - 1) % GAME_COUNT;
                }
                if (btn.a_long_press) {
                    matos_games_start((matos_game_id_t)games_sel);
                    last_game_us = now_us;
                    screen = SCREEN_GAME_PLAY;
                    last_render_hash = 0xFFFFFFFFu;
                }
                if (btn.b_long_press) {
                    screen = SCREEN_HOME;
                    last_render_hash = 0xFFFFFFFFu;
                }
                break;

            case SCREEN_GAME_PLAY: {
                float dt_s = (float)(now_us - last_game_us) * 1e-6f;
                last_game_us = now_us;
                matos_games_step(&imu, &btn, dt_s);
                if (btn.b_long_press) {
                    screen = SCREEN_GAMES;
                    last_render_hash = 0xFFFFFFFFu;
                }
                break;
            }

            case SCREEN_MATTY: {
                float dt_s = (float)(now_us - last_game_us) * 1e-6f;
                last_game_us = now_us;
                if (screen_sleeping) {
                    matos_matty_pause(); // display off: no animation, no sound
                    break;
                }
                if (time(NULL) < 1700000000 && now_us - s_matty_clock_try_us > 90000000) matty_kick_clock(); // still no Wi-Fi / companion: try again
                if (matos_matty_step(&imu, &btn, dt_s)) {
                    matos_matty_leave();
                    screen = SCREEN_HOME;
                    last_render_hash = 0xFFFFFFFFu;
                }
                break;
            }

            case SCREEN_SETTINGS:
                if (btn.a_short_press) {
                    settings_sel = (settings_sel + 1) % SETTINGS_COUNT;
                }
                if (btn.b_short_press) {
                    settings_sel = (settings_sel + SETTINGS_COUNT - 1) % SETTINGS_COUNT;
                }
                if (btn.a_long_press) {
                    last_render_hash = 0xFFFFFFFFu;
                    if (settings_sel == 0) {
                        studio_sel = 0;
                        screen = SCREEN_SET_STUDIO;
                    } else if (settings_sel == 1) {
                        radio_sel = 0;
                        screen = SCREEN_SET_RADIOS;
                    } else if (settings_sel == 2) {
                        display_sel = 0;
                        screen = SCREEN_SET_DISPLAY;
                    } else if (settings_sel == 3) {
                        autooff_sel = 0;
                        screen = SCREEN_SET_AUTOOFF;
                    } else if (settings_sel == 4) {
                        screen = SCREEN_SET_POWER;
                    } else {
                        screen = SCREEN_SET_SYSTEM;
                    }
                }
                if (btn.b_long_press) {
                    screen = SCREEN_HOME;
                    last_render_hash = 0xFFFFFFFFu;
                }
                break;

            case SCREEN_SET_STUDIO:
                if (btn.a_short_press) {
                    studio_sel = (studio_sel + 1) % STUDIO_MENU_COUNT;
                    last_render_hash = 0xFFFFFFFFu;
                }
                if (btn.b_short_press) {
                    studio_sel = (studio_sel + STUDIO_MENU_COUNT - 1) % STUDIO_MENU_COUNT;
                    last_render_hash = 0xFFFFFFFFu;
                }
                if (btn.a_long_press) {
                    last_render_hash = 0xFFFFFFFFu;
                    if (studio_sel == 0) {
                        screen = SCREEN_SET_PAIR;
                        pair_sel = 0;
                        unpair_confirm = false;
                    } else {
                        screen = SCREEN_SET_SW_UPDATE;
                        matos_sw_check(MATOS_VERSION);
                    }
                }
                if (btn.b_long_press) {
                    screen = SCREEN_SETTINGS;
                    last_render_hash = 0xFFFFFFFFu;
                }
                break;

            case SCREEN_SET_RADIOS:
                if (btn.a_short_press) {
                    radio_sel = (radio_sel + 1) % RADIO_MENU_COUNT;
                    last_render_hash = 0xFFFFFFFFu;
                }
                if (btn.b_short_press) {
                    radio_sel = (radio_sel + RADIO_MENU_COUNT - 1) % RADIO_MENU_COUNT;
                    last_render_hash = 0xFFFFFFFFu;
                }
                if (btn.a_long_press) {
                    last_render_hash = 0xFFFFFFFFu;
                    if (radio_sel == 0) {
                        bool next_w = !radio_wifi_en;
                        matos_config_set_radios(next_w, radio_ble_en);
                        matos_wifi_set_user_enabled(next_w);
                    } else {
                        bool next_b = !radio_ble_en;
                        matos_config_set_radios(radio_wifi_en, next_b);
                    }
                }
                if (btn.b_long_press) {
                    screen = SCREEN_SETTINGS;
                    last_render_hash = 0xFFFFFFFFu;
                }
                break;

            case SCREEN_SET_DISPLAY: {
                if (btn.a_short_press) {
                    display_sel = (display_sel + 1) % DISPLAY_MENU_COUNT;
                    last_render_hash = 0xFFFFFFFFu;
                }
                if (btn.b_short_press) {
                    display_sel = (display_sel + DISPLAY_MENU_COUNT - 1) % DISPLAY_MENU_COUNT;
                    last_render_hash = 0xFFFFFFFFu;
                }
                if (btn.a_long_press) {
                    last_render_hash = 0xFFFFFFFFu;
                    matos_power_cfg_t next = pcfg;
                    if (display_sel == 0) {
                        next.display_brightness_pct = cycle_brightness(pcfg.display_brightness_pct);
                        bsp_lcd_set_brightness(next.display_brightness_pct);
                    } else if (display_sel == 1) {
                        next.display_off_bat_s = cycle_u16_preset(pcfg.display_off_bat_s, DISP_OFF_PRESETS_S, DISP_OFF_PRESET_COUNT);
                    } else if (display_sel == 2) {
                        next.display_off_usb_s = cycle_u16_preset(pcfg.display_off_usb_s, DISP_OFF_PRESETS_S, DISP_OFF_PRESET_COUNT);
                    } else {
                        next.shake_wake = !pcfg.shake_wake;
                    }
                    matos_config_set_power(&next);
                }
                if (btn.b_long_press) {
                    screen = SCREEN_SETTINGS;
                    last_render_hash = 0xFFFFFFFFu;
                }
                break;
            }

            case SCREEN_SET_AUTOOFF: {
                if (btn.a_short_press) {
                    autooff_sel = (autooff_sel + 1) % AUTOOFF_MENU_COUNT;
                    last_render_hash = 0xFFFFFFFFu;
                }
                if (btn.b_short_press) {
                    autooff_sel = (autooff_sel + AUTOOFF_MENU_COUNT - 1) % AUTOOFF_MENU_COUNT;
                    last_render_hash = 0xFFFFFFFFu;
                }
                if (btn.a_long_press) {
                    last_render_hash = 0xFFFFFFFFu;
                    matos_power_cfg_t next = pcfg;
                    if (autooff_sel == 0) {
                        next.auto_off_bat_s = cycle_u16_preset(pcfg.auto_off_bat_s, AUTO_OFF_PRESETS_S, AUTO_OFF_PRESET_COUNT);
                    } else {
                        next.auto_off_usb_s = cycle_u16_preset(pcfg.auto_off_usb_s, AUTO_OFF_PRESETS_S, AUTO_OFF_PRESET_COUNT);
                    }
                    matos_config_set_power(&next);
                }
                if (btn.b_long_press) {
                    screen = SCREEN_SETTINGS;
                    last_render_hash = 0xFFFFFFFFu;
                }
                break;
            }

            case SCREEN_CLOCKIFY_SETTINGS: {
                if (btn.a_short_press) {
                    clk_settings_sel = (clk_settings_sel + 1) % CLOCKIFY_MENU_COUNT;
                    last_render_hash = 0xFFFFFFFFu;
                }
                if (btn.b_short_press) {
                    clk_settings_sel = (clk_settings_sel + CLOCKIFY_MENU_COUNT - 1) % CLOCKIFY_MENU_COUNT;
                    last_render_hash = 0xFFFFFFFFu;
                }
                if (btn.a_long_press) {
                    last_render_hash = 0xFFFFFFFFu;
                    {
                        matos_config_t *c = calloc(1, sizeof(matos_config_t));
                        if (c) {
                            matos_config_get(c);
                            if (clk_settings_sel == 0) {
                                int idx = 0;
                                for (int i = 0; i < CLK_MERGE_COUNT; i++) {
                                    if (CLK_MERGE_PRESETS[i] == c->clockify_merge_min) idx = i;
                                }
                                c->clockify_merge_min = (uint8_t)CLK_MERGE_PRESETS[(idx + 1) % CLK_MERGE_COUNT];
                            } else {
                                c->clockify_rotate = !c->clockify_rotate;
                            }
                            matos_config_save(c);
                            free(c);
                        }
                    }
                }
                if (btn.b_long_press) {
                    orient_reset(&clk_or, &imu, false);
                    screen = SCREEN_CLOCKIFY;
                    last_render_hash = 0xFFFFFFFFu;
                }
                break;
            }

            case SCREEN_SET_PAIR:
                if (pair.pairing) {
                    if (btn.a_short_press) {
                        matos_pair_start(); // Generate a fresh 4-digit code
                        last_render_hash = 0xFFFFFFFFu;
                    }
                    if (btn.b_long_press) {
                        matos_pair_cancel();
                        screen = SCREEN_SET_STUDIO;
                        last_render_hash = 0xFFFFFFFFu;
                    }
                } else if (unpair_confirm) {
                    if (btn.a_long_press) {
                        matos_pair_unpair();
                        unpair_confirm = false;
                        pair_sel = 0;
                        last_render_hash = 0xFFFFFFFFu;
                    }
                    if (btn.b_long_press || btn.a_short_press || btn.b_short_press || !pair.paired) {
                        unpair_confirm = false;
                        last_render_hash = 0xFFFFFFFFu;
                    }
                } else {
                    if (pair.paired && (btn.a_short_press || btn.b_short_press)) {
                        pair_sel ^= 1;
                        last_render_hash = 0xFFFFFFFFu;
                    }
                    if (btn.a_long_press) {
                        if (pair.paired && pair_sel == 1) {
                            unpair_confirm = true;
                        } else {
                            matos_pair_start(); // a new pairing keeps the earlier ones valid
                            pair_sel = 0;
                        }
                        last_render_hash = 0xFFFFFFFFu;
                    }
                    if (btn.b_long_press) {
                        screen = SCREEN_SET_STUDIO;
                        last_render_hash = 0xFFFFFFFFu;
                    }
                }
                break;

            case SCREEN_UPDATE_PROMPT:
                if (btn.a_long_press && !net.ota_running) {
                    matos_sw_install();
                    screen = SCREEN_SET_SW_UPDATE; // shows the download progress
                    last_render_hash = 0xFFFFFFFFu;
                } else if (btn.b_short_press || btn.b_long_press) {
                    screen = prompt_return; // asks again after the next start
                    last_render_hash = 0xFFFFFFFFu;
                }
                break;

            case SCREEN_SET_SW_UPDATE:
                if (btn.a_short_press && !net.ota_running) {
                    matos_sw_check(MATOS_VERSION);
                    last_render_hash = 0xFFFFFFFFu;
                }
                if (btn.a_long_press && !net.ota_running && net.sw_checked && net.sw_update_avail) {
                    matos_sw_install();
                    last_render_hash = 0xFFFFFFFFu;
                }
                if (btn.b_short_press && !net.ota_running) {
                    upd_ch_sel = matos_config_get_update_channel();
                    screen = SCREEN_SET_UPDATE_CHANNEL;
                    last_render_hash = 0xFFFFFFFFu;
                }
                if (btn.b_long_press && !net.ota_running) {
                    screen = SCREEN_SET_STUDIO;
                    last_render_hash = 0xFFFFFFFFu;
                }
                break;

            case SCREEN_SET_UPDATE_CHANNEL:
                // The Companion may change the channel while this screen is open: always show the stored one
                if (matos_config_get_update_channel() != upd_ch_sel) {
                    upd_ch_sel = matos_config_get_update_channel();
                    last_render_hash = 0xFFFFFFFFu;
                }
                if (btn.a_short_press || btn.b_short_press) {
                    upd_ch_sel = (uint8_t)((upd_ch_sel + (btn.a_short_press ? 1 : 2)) % 3);
                    matos_config_set_update_channel(upd_ch_sel);
                    // A different channel may need a different build: check it right away (restarts a running check)
                    matos_sw_check(MATOS_VERSION);
                    last_render_hash = 0xFFFFFFFFu;
                }
                if (btn.b_long_press) {
                    screen = SCREEN_SET_SW_UPDATE;
                    last_render_hash = 0xFFFFFFFFu;
                }
                break;

            case SCREEN_SET_POWER:
            case SCREEN_SET_SYSTEM:
                if (screen == SCREEN_SET_POWER && btn.a_long_press) {
                    matos_power_cfg_t next = pcfg;
                    next.charge_limit_pct = cycle_charge_limit(pcfg.charge_limit_pct);
                    matos_config_set_power(&next);
                    last_render_hash = 0xFFFFFFFFu;
                }
                if (btn.b_long_press) {
                    screen = SCREEN_SETTINGS;
                    last_render_hash = 0xFFFFFFFFu;
                }
                break;

            case SCREEN_CLOCKIFY: {
                if (btn.a_short_press) matos_clockify_refresh();
                if (btn.a_long_press) matos_clockify_toggle();
                if (btn.b_short_press) {
                    clk_settings_sel = 0;
                    gfx_set_rotation(0);
                    screen = SCREEN_CLOCKIFY_SETTINGS;
                    last_render_hash = 0xFFFFFFFFu;
                    break;
                }
                if (btn.b_long_press) {
                    gfx_set_rotation(0);
                    screen = SCREEN_HOME;
                    last_render_hash = 0xFFFFFFFFu;
                    break;
                }

                if (orient_update(&clk_or, &imu)) {
                    last_render_hash = 0xFFFFFFFFu;
                    // Tilt = start, upright = stop; optimistic now, request sent 3 s later (flipping back cancels it)
                    bool rot_start_stop = false;
                    matos_config_t *rc = calloc(1, sizeof(matos_config_t));
                    if (rc) {
                        matos_config_get(rc);
                        rot_start_stop = rc->clockify_rotate;
                        free(rc);
                    }
                    if (rot_start_stop) {
                        if (ORIENT_IS_LANDSCAPE(clk_or)) {
                            matos_clockify_set_running(true, 3000);
                        } else if (clk_or.prev == 90 || clk_or.prev == 270) {
                            matos_clockify_set_running(false, 3000);
                        }
                    }
                }
                break;
            }

            case SCREEN_POMODORO: {
                if (orient_update(&pomo_or, &imu) && !s_pomo_settings) last_render_hash = 0xFFFFFFFFu;
                if (s_pomo_settings) {
                    if (btn.a_short_press) s_pomo_row = (s_pomo_row + 1) % POMO_ROWS;
                    if (btn.b_short_press) s_pomo_row = (s_pomo_row + POMO_ROWS - 1) % POMO_ROWS;
                    if (btn.a_long_press) {
                        if (s_pomo_row == 0) {
                            matos_pomodoro_toggle_auto();
                        } else if (s_pomo_row == 1) {
                            matos_pomodoro_cycle_sound();
                            matos_pomo_state_t ps_s;
                            matos_pomodoro_get_state(&ps_s);
                            if (ps_s.sound) bsp_spk_play_tone(1760, 80, pomo_beep_vol(ps_s.sound, false)); // preview at the chosen volume
                        } else if (s_pomo_row == 2) {
                            matos_pomodoro_step_work();
                        } else if (s_pomo_row == 3) {
                            matos_pomodoro_step_break();
                        } else {
                            matos_pomodoro_step_long();
                        }
                    }
                    if (btn.b_long_press) s_pomo_settings = false;
                    if (btn.a_short_press || btn.b_short_press || btn.a_long_press || btn.b_long_press) last_render_hash = 0xFFFFFFFFu;
                } else {
                    if (btn.a_short_press) {
                        matos_pomodoro_click();
                        last_render_hash = 0xFFFFFFFFu;
                    }
                    if (btn.a_long_press) {
                        matos_pomodoro_reset();
                        last_render_hash = 0xFFFFFFFFu;
                    }
                    if (btn.b_short_press) {
                        s_pomo_settings = true;
                        s_pomo_row = 0;
                        gfx_set_rotation(0);
                        last_render_hash = 0xFFFFFFFFu;
                    }
                    if (btn.b_long_press) {
                        gfx_set_rotation(0);
                        matos_pomodoro_suspend();
                        if (s_pomo_spk_hold) {
                            bsp_spk_set_active(false);
                            s_pomo_spk_hold = false;
                        }
                        screen = SCREEN_HOME;
                        last_render_hash = 0xFFFFFFFFu;
                        break;
                    }
                }
                int alert = matos_pomodoro_tick(ORIENT_IS_LANDSCAPE(pomo_or), now_us);
                static int64_t s_pomo_last_beep_us = 0;
                if (alert != MATOS_POMO_ALERT_NONE) {
                    last_render_hash = 0xFFFFFFFFu;
                    last_activity_us = now_us;
                    last_wake_us = now_us;
                    if (screen_sleeping) { // Countdown / phase end while the display was off: wake it
                        screen_sleeping = false;
                        pre_dimmed = false;
                        bsp_lcd_set_brightness(pcfg.display_brightness_pct);
                        bsp_lcd_sleep(false);
                    }
                }
                if (alert == MATOS_POMO_ALERT_TICK || alert == MATOS_POMO_ALERT_TICK_LAST) {
                    // Keep the amplifier on for the whole countdown: powering it up for every beep (soft start +
                    // volume ramp) swallowed short beeps, leaving only a faint hiss.
                    if (!s_pomo_spk_hold) {
                        bsp_spk_set_active(true);
                        s_pomo_spk_hold = true;
                    }
                    s_pomo_last_beep_us = now_us;
                    matos_pomo_state_t ps_v;
                    matos_pomodoro_get_state(&ps_v);
                    if (alert == MATOS_POMO_ALERT_TICK) bsp_spk_play_tone(1760, 80, pomo_beep_vol(ps_v.sound, false));
                    else bsp_spk_play_tone(1760, 320, pomo_beep_vol(ps_v.sound, true)); // final countdown beep, longer
                } else if (alert != MATOS_POMO_ALERT_NONE) {
                    if (alert == MATOS_POMO_ALERT_WORK_DONE) {
                        bsp_spk_play_tone(880, 120, 60);
                        bsp_spk_play_tone(1175, 220, 60);
                    } else {
                        bsp_spk_play_tone(1175, 120, 60);
                        bsp_spk_play_tone(880, 220, 60);
                    }
                    if (s_pomo_spk_hold) {
                        bsp_spk_set_active(false);
                        s_pomo_spk_hold = false;
                    }
                } else if (s_pomo_spk_hold && (now_us - s_pomo_last_beep_us) > 2500000LL) {
                    // Countdown interrupted (phase switched / reset): release the amplifier
                    bsp_spk_set_active(false);
                    s_pomo_spk_hold = false;
                }
                break;
            }

            case SCREEN_WEATHER: {
                if (btn.a_short_press || btn.a_long_press) {
                    matos_weather_refresh();
                    last_render_hash = 0xFFFFFFFFu;
                }
                if (btn.b_long_press) {
                    gfx_set_rotation(0);
                    screen = SCREEN_HOME;
                    last_render_hash = 0xFFFFFFFFu;
                    break;
                }
                // Auto-rotate Portrait (0°) <-> Landscape (90°/270°)
                if (orient_update(&wx_or, &imu)) {
                    last_render_hash = 0xFFFFFFFFu;
                }
                break;
            }

            case SCREEN_MIC_PTT:
                if (btn.b_short_press) {
                    matos_mic_toggle_mode();
                    last_render_hash = 0xFFFFFFFFu;
                }
                if (mic_wait_release) {
                    if (!btn.a_down) mic_wait_release = false;
                    matos_mic_set_ptt(false);
                } else {
                    matos_mic_set_ptt(btn.a_down);
                }
                matos_mic_get_state(&mic);
                if (btn.b_long_press) {
                    matos_mic_set_ptt(false);
                    screen = SCREEN_HOME;
                    last_render_hash = 0xFFFFFFFFu;
                }
                break;

            case SCREEN_WALKIE:
                if (s_wt_settings) {
                    matos_walkie_set_ptt(false);
                    if (btn.a_short_press) s_wt_row = (s_wt_row + 1) % 2;
                    if (btn.b_short_press) s_wt_row = (s_wt_row + 1) % 2; // 2 rows: previous == next
                    if (btn.a_long_press) {
                        if (s_wt_row == 0) matos_walkie_next_channel();
                        else matos_walkie_volume_step();
                    }
                    if (btn.b_long_press) s_wt_settings = false;
                    if (btn.a_short_press || btn.b_short_press || btn.a_long_press || btn.b_long_press) last_render_hash = 0xFFFFFFFFu;
                    matos_walkie_get_state(&wt);
                    break;
                }
                if (btn.b_short_press) {
                    s_wt_settings = true;
                    s_wt_row = 0;
                    wt_wait_release = true;
                    last_render_hash = 0xFFFFFFFFu;
                }
                if (wt_wait_release) {
                    if (!btn.a_down) wt_wait_release = false;
                    matos_walkie_set_ptt(false);
                } else {
                    if (btn.a_short_press) {
                        matos_walkie_send_beep();
                    }
                    // Hold M5 (~160ms+) -> PTT voice transmit
                    matos_walkie_set_ptt(btn.a_down && btn.a_hold_pct >= 35);
                }
                matos_walkie_get_state(&wt);
                if (btn.b_long_press) {
                    s_wt_settings = false;
                    matos_walkie_set_ptt(false);
                    matos_walkie_set_screen_open(false);
                    screen = SCREEN_HOME;
                    last_render_hash = 0xFFFFFFFFu;
                }
                break;

            case SCREEN_IMU:
                if (btn.a_short_press) {
                    imu_mode = (imu_mode + 1) % 4;
                    last_render_hash = 0xFFFFFFFFu;
                }
                if (btn.a_long_press) {
                    matos_ruler_zero(); // Re-zero North (0 deg) + gyro bias
                    last_render_hash = 0xFFFFFFFFu;
                }
                if (btn.b_long_press) {
                    matos_ruler_set_enabled(false);
                    screen = SCREEN_HOME;
                    last_render_hash = 0xFFFFFFFFu;
                }
                break;

            case SCREEN_RULER:
                if (ruler.mode == RULER_MODE_MEASURE) {
                    if (btn.a_short_press) {
                        matos_ruler_zero();
                        last_render_hash = 0xFFFFFFFFu;
                    }
                    if (btn.a_long_press) {
                        matos_ruler_cal_enter();
                        last_render_hash = 0xFFFFFFFFu;
                    }
                    if (btn.b_long_press) {
                        matos_ruler_set_enabled(false);
                        screen = SCREEN_HOME;
                        last_render_hash = 0xFFFFFFFFu;
                    }
                } else {
                    if (btn.a_short_press) {
                        matos_ruler_cal_action();
                        last_render_hash = 0xFFFFFFFFu;
                    }
                    if (btn.b_short_press) {
                        matos_ruler_cal_reset_default();
                        last_render_hash = 0xFFFFFFFFu;
                    }
                    if (btn.b_long_press) {
                        matos_ruler_cal_cancel();
                        last_render_hash = 0xFFFFFFFFu;
                    }
                }
                break;
        }

        // IMU power mode: OFF while the display sleeps, FULL 200 Hz only for Horizon / Ruler, otherwise LOW 50 Hz
        bsp_imu_set_mode(screen_sleeping ? (screen == SCREEN_POMODORO ? BSP_IMU_LOW : (shake_wake_en ? BSP_IMU_WAKE : BSP_IMU_OFF))
                         : ((screen == SCREEN_RULER || screen == SCREEN_IMU) ? BSP_IMU_FULL : BSP_IMU_LOW));

        // Persist UI state once it has been stable for 1.5 s (limits flash writes)
        {
            uint32_t cur;
            if (ui_state_pack(screen, home_sel, settings_sel, studio_sel, radio_sel, games_sel, imu_mode, &cur)) {
                if (cur != pending_ui) {
                    pending_ui = cur;
                    pending_ui_since_us = now_us;
                } else if (cur != last_saved_ui && (now_us - pending_ui_since_us) > 1500000LL) {
                    ui_state_save(screen, home_sel, settings_sel, studio_sel, radio_sel, games_sel, imu_mode, &last_saved_ui);
                }
            }
        }

        // Smooth circular easing for Home Carousel
        bool animating = false;
        if (screen == SCREEN_HOME) {
            float target = (float)home_sel;
            float diff = target - carousel_pos;
            if (visible_count >= 3) {
                if (diff > visible_count / 2.0f) diff -= visible_count;
                if (diff < -visible_count / 2.0f) diff += visible_count;
            }
            if (fabsf(diff) > 0.015f) {
                carousel_pos += diff * 0.34f;
                if (visible_count >= 3) {
                    if (carousel_pos < 0.0f) carousel_pos += visible_count;
                    if (carousel_pos >= visible_count) carousel_pos -= visible_count;
                }
                animating = true;
            } else {
                carousel_pos = target;
            }
        }

        if (!screen_sleeping) {
            uint32_t h = (uint32_t)screen * 31u + (uint32_t)home_sel * 17u + (uint32_t)settings_sel * 13u
                       + (uint32_t)games_sel * 59u + (uint32_t)pcfg.display_off_bat_s * 43u + (uint32_t)pcfg.auto_off_bat_s * 47u
                       + (uint32_t)pcfg.display_off_usb_s * 29u + (uint32_t)pcfg.auto_off_usb_s * 37u
                       + (uint32_t)pcfg.charge_limit_pct * 61u + (uint32_t)s_charge_held * 67u
                       + ((uint32_t)btn.a_hold_pct << 8) + ((uint32_t)btn.b_hold_pct << 16)
                       + (uint32_t)(net.connected ? 1 : (net.connecting ? 2 : 0)) * 97u
                       + (uint32_t)pwr.battery_pct * 7u + (uint32_t)(pwr.usb_connected ? 13 : 0)
                       + (uint32_t)(s_temp.high_warn ? 1 : 0) * 193u + (uint32_t)((int)roundf(s_temp.max_display_c)) * 23u;

            if (screen == SCREEN_HOME) {
                h ^= (uint32_t)((int)(carousel_pos * 100.0f)) * 53u ^ ((uint32_t)enabled_apps * 197u);
            } else if (screen == SCREEN_CLOCKIFY) {
                h ^= clk.elapsed_seconds * 131u + (uint32_t)clk.paused * 3u + (uint32_t)clk.running * 19u
                   + (uint32_t)clk.busy * 23u + (uint32_t)clk_or.stable * 53u
                   + (uint32_t)clk.status_msg[0] * 11u + (uint32_t)clk.status_msg[4] * 29u
                   + (uint32_t)clk.status_msg[12] * 3u + (uint32_t)clk.status_msg[13] * 5u
                   + (uint32_t)clk.status_msg[14] * 7u + (uint32_t)clk.status_msg[15] * 13u;
            } else if (screen == SCREEN_POMODORO) {
                matos_pomo_state_t ps_h;
                matos_pomodoro_get_state(&ps_h);
                h ^= (ps_h.work_phase ? ps_h.work_s : ps_h.break_s) * 131u + (uint32_t)ps_h.work_phase * 7u
                   + (uint32_t)ps_h.completed * 29u + (uint32_t)ps_h.work_min * 11u + (uint32_t)ps_h.break_min * 17u
                   + (uint32_t)ps_h.long_break_min * 19u + (uint32_t)ps_h.awaiting_break * 3u
                   + (uint32_t)ps_h.break_done * 5u + (uint32_t)ps_h.running * 23u + (uint32_t)ps_h.auto_mode * 31u
                   + (uint32_t)pomo_or.stable * 53u + (uint32_t)s_pomo_settings * 211u + (uint32_t)s_pomo_row * 37u + (uint32_t)ps_h.sound * 61u;
            } else if (screen == SCREEN_WEATHER) {
                h ^= (uint32_t)wx.valid * 19u + (uint32_t)wx.busy * 23u
                   + (uint32_t)((int)(wx.temp_c * 10)) * 37u + (uint32_t)wx.rain_prob_pct * 41u
                   + (uint32_t)wx_or.stable * 53u + (uint32_t)wx.status_msg[0] * 13u;
            } else if (screen == SCREEN_MIC_PTT) {
                h ^= (uint32_t)mic.vu_percent * 41u + (uint32_t)mic.wave_seq * 7u + (uint32_t)mic.ptt_active * 59u + mic.packets_sent
                   + (uint32_t)mic.mode * 97u + (uint32_t)mic.ble_connected * 131u + (uint32_t)mic.ble_subscribed * 17u;
            } else if (screen == SCREEN_WALKIE) {
                h ^= (uint32_t)wt.channel * 131u + (uint32_t)wt.tx_active * 59u + (uint32_t)wt.rx_active * 71u
                   + (uint32_t)wt.relay_listen * 83u + (uint32_t)wt.volume * 29u + (uint32_t)s_wt_settings * 211u + (uint32_t)s_wt_row * 37u + (uint32_t)wt.vu_percent * 19u + (uint32_t)wt.wave_seq * 7u;
            } else if (screen == SCREEN_IMU) {
                h ^= (uint32_t)(imu_mode * 131u)
                   ^ (uint32_t)((int)ruler.fused_pitch_deg * 37)
                   ^ (uint32_t)((int)ruler.fused_roll_deg * 73)
                   ^ (uint32_t)((int)ruler.heading_deg * 17)
                   ^ (uint32_t)((int)(ruler.lin_mag_g * 50.0f) * 19)
                   ^ (uint32_t)((int)(ruler.gyro_mag_dps * 0.5f) * 29)
                   ^ ((uint32_t)ruler.motion * 97u)
                   ^ ((uint32_t)ruler.zeroing * 41u)
                   ^ (uint32_t)imu.shaking;
            } else if (screen == SCREEN_RULER) {
                h ^= (uint32_t)((int)(ruler.dist_cm * 10.0f) * 37)
                   ^ (uint32_t)((int)(ruler.raw_cm * 10.0f) * 19)
                   ^ (uint32_t)((int)ruler.vel_cm_s * 13)
                   ^ (uint32_t)((int)(ruler.accel_g * 50.0f) * 11)
                   ^ (uint32_t)((int)(ruler.gyro_mag_dps * 0.5f) * 31)
                   ^ ((uint32_t)ruler.motion * 67u)
                   ^ ((uint32_t)ruler.mode * 97u)
                   ^ ((uint32_t)ruler.zeroing * 41u)
                   ^ ((uint32_t)ruler.zupt_locked * 23u);
            } else if (screen == SCREEN_SET_STUDIO) {
                h ^= (uint32_t)studio_sel * 41u + (uint32_t)radio_wifi_en * 19u + (uint32_t)radio_ble_en * 37u
                   + (uint32_t)radio_wifi_en * 11u + (uint32_t)radio_ble_en * 13u
                   + (uint32_t)stu_wifi_ok * 53u + (uint32_t)usb_data_host * 71u
                   + (uint32_t)mic.ble_connected * 83u + (uint32_t)pair.paired * 29u
                   + (uint32_t)net.sw_checked * 43u + (uint32_t)net.sw_update_avail * 61u
                   + (uint32_t)matos_config_get_update_channel() * 97u;
            } else if (screen == SCREEN_CLOCKIFY_SETTINGS) {
                h ^= (uint32_t)clk_settings_sel * 41u;
            } else if (screen == SCREEN_SET_DISPLAY) {
                h ^= (uint32_t)display_sel * 41u + (uint32_t)shake_wake_en * 19u + (uint32_t)pcfg.display_brightness_pct * 7u;
            } else if (screen == SCREEN_SET_AUTOOFF) {
                h ^= (uint32_t)autooff_sel * 41u;
            } else if (screen == SCREEN_SET_RADIOS) {
                h ^= (uint32_t)radio_sel * 41u + (uint32_t)radio_wifi_en * 19u + (uint32_t)radio_ble_en * 37u
                   + (uint32_t)mic.ble_connected * 71u + (uint32_t)net.connected * 53u;
            } else if (screen == SCREEN_SET_PAIR) {
                h ^= (uint32_t)pair.paired * 19u + (uint32_t)pair.pairing * 37u + (uint32_t)pair.studio_seen * 53u
                   + (uint32_t)pair.code[0] * 11u + (uint32_t)pair.code[3] * 29u + (uint32_t)pair.studio_host[0] * 17u
                   + (uint32_t)mic.ble_connected * 71u + (uint32_t)mic.last_ble_msg[0] * 13u + (uint32_t)pair_sel * 97u + (uint32_t)unpair_confirm * 89u;
            } else if (screen == SCREEN_SET_SW_UPDATE || screen == SCREEN_SET_UPDATE_CHANNEL) {
                h ^= (uint32_t)upd_ch_sel * 41u + (uint32_t)screen * 7u;
                for (const char *p = net.wifi_err; *p; p++) h = (h ^ (uint8_t)*p) * 16777619u;
                uint32_t sh = 2166136261u;
                for (const char *p = net.ota_status; *p; p++) sh = (sh ^ (uint8_t)*p) * 16777619u;
                for (const char *p = net.ota_detail; *p; p++) sh = (sh ^ (uint8_t)*p) * 16777619u;
                for (const char *p = net.sw_status; *p; p++) sh = (sh ^ (uint8_t)*p) * 16777619u;
                for (const char *p = net.sw_latest_ver; *p; p++) sh = (sh ^ (uint8_t)*p) * 16777619u;
                sh ^= ((uint32_t)net.sw_checking * 89u) ^ ((uint32_t)net.sw_checked * 97u) ^ ((uint32_t)net.sw_update_avail * 101u)
                    ^ ((uint32_t)net.sw_source * 47u) ^ ((uint32_t)matos_ble_proxy_ready() * 31u)
                    ^ ((uint32_t)matos_config_get_update_channel() * 67u);
                h ^= sh ^ ((uint32_t)net.ota_running * 83u)
                   ^ ((uint32_t)net.ota_mode * 131u) ^ ((uint32_t)(net.ota_progress_pct + 2) * 193u)
                   ^ ((uint32_t)net.connected * 53u) ^ ((uint32_t)net.connecting * 59u)
                   ^ ((uint32_t)mic.ble_connected * 71u) ^ ((uint32_t)net.ip[0] * 17u);
            } else if (screen == SCREEN_SET_SYSTEM) {
                h ^= (uint32_t)(now_us / 1000000LL);
            } else if (screen == SCREEN_POWEROFF_COUNTDOWN) {
                h ^= (uint32_t)((sleep_cd_end_us - now_us) / 50000LL);
                animating = true;
            } else if (screen == SCREEN_OVERHEAT_SHUTDOWN) {
                h ^= (uint32_t)((overheat_cd_end_us - now_us) / 50000LL);
                animating = true;
            } else if (screen == SCREEN_GAME_PLAY || screen == SCREEN_MATTY) {
                animating = true;
            }

            bool dirty = animating || (h != last_render_hash) ||
                         (net.connecting && (now_us - last_render_us) > 500000LL);

            if (dirty) {
                last_render_hash = h;
                last_render_us = now_us;
                switch (screen) {
                    case SCREEN_HOME:
                        render_home_carousel(carousel_pos, home_sel, visible_apps, visible_count, &btn, &pwr, &net, &mic, &clk, &ruler, &wx);
                        break;
                    case SCREEN_SETTINGS:
                        render_settings_menu(settings_sel, &btn, &pwr, &net, &mic, &pair);
                        break;
                    case SCREEN_SET_STUDIO:
                        render_settings_studio(studio_sel, &btn, &pwr, &net, &mic, &pair);
                        break;
                    case SCREEN_CLOCKIFY_SETTINGS:
                        render_clockify_settings(clk_settings_sel, &btn, &pwr, &net, &mic);
                        break;
                    case SCREEN_SET_DISPLAY:
                        render_settings_display(display_sel, &btn, &pwr, &net, &mic);
                        break;
                    case SCREEN_SET_AUTOOFF:
                        render_settings_autooff(autooff_sel, &btn, &pwr, &net, &mic);
                        break;
                    case SCREEN_SET_RADIOS:
                        render_settings_radios(radio_sel, &btn, &pwr, &net, &mic);
                        break;
                    case SCREEN_SET_PAIR:
                        render_settings_pair(&btn, &pwr, &net, &mic, &pair, pair_sel, unpair_confirm);
                        break;
                    case SCREEN_SET_SW_UPDATE:
                        render_sw_update(&btn, &pwr, &net, &mic);
                        break;
                    case SCREEN_UPDATE_PROMPT:
                        render_update_prompt(&btn, &pwr, &net, &mic);
                        break;
                    case SCREEN_SET_UPDATE_CHANNEL:
                        render_update_channel(upd_ch_sel, &btn, &pwr, &net, &mic);
                        break;
                    case SCREEN_SET_POWER:
                        render_settings_power(&btn, &pwr, &net, &mic);
                        break;
                    case SCREEN_SET_SYSTEM:
                        render_system(&btn, &pwr, &net, &mic);
                        break;
                    case SCREEN_CLOCKIFY:
                        if (ORIENT_IS_LANDSCAPE(clk_or)) {
                            render_clockify_landscape(clk_or.stable, &clk, &pwr, &net);
                        } else {
                            render_clockify(&btn, &clk, &pwr, &net, &mic);
                        }
                        break;
                    case SCREEN_WEATHER:
                        if (ORIENT_IS_LANDSCAPE(wx_or)) {
                            render_weather_landscape(wx_or.stable, &wx, &pwr, &net);
                        } else {
                            render_weather_portrait(&btn, &wx, &pwr, &net, &mic);
                        }
                        break;
                    case SCREEN_MIC_PTT:
                        render_mic_ptt(&btn, &mic, &pwr, &net, &pair);
                        break;
                    case SCREEN_POMODORO: {
                        matos_pomo_state_t ps_r;
                        matos_pomodoro_get_state(&ps_r);
                        if (s_pomo_settings) render_pomodoro_settings(&ps_r, &btn, &pwr, &net);
                        else render_pomodoro(ORIENT_IS_LANDSCAPE(pomo_or) ? pomo_or.stable : 0, &ps_r, &btn, &pwr, &net);
                        break;
                    }
                    case SCREEN_WALKIE:
                        render_walkie(&btn, &wt, &pwr, &net, &mic);
                        break;
                    case SCREEN_IMU:
                        render_imu(imu_mode, &btn, &imu, &ruler, &pwr, &net, &mic);
                        break;
                    case SCREEN_RULER:
                        render_ruler(&btn, &ruler, &pwr, &net, &mic);
                        break;
                    case SCREEN_GAMES:
                        render_games_menu(games_sel, &btn, &pwr, &net, &mic);
                        break;
                    case SCREEN_GAME_PLAY:
                        matos_games_render(&btn);
                        break;
                    case SCREEN_MATTY:
                        matos_matty_render();
                        break;
                    case SCREEN_POWEROFF_COUNTDOWN:
                        render_poweroff_countdown((sleep_cd_end_us - now_us) / 1000LL, &btn, &pwr, &net, &mic);
                        break;
                    case SCREEN_OVERHEAT_SHUTDOWN:
                        render_overheat_shutdown((overheat_cd_end_us - now_us) / 1000LL, &btn, &pwr, &net, &mic);
                        break;
                }
            }
        }

        if (screen_sleeping) {
            // Interrupt-driven Light Sleep: wakes in <1 ms on button GPIO ISR, zero 200 ms polling waste!
            bsp_wait_wake_ms(sleeping_ptt ? 25 : (screen == SCREEN_POMODORO ? 250 : (shake_wake_en ? 200 : 4000)));
        } else {
            vTaskDelay(pdMS_TO_TICKS(animating ? 28 : 60));
        }
    }
}
