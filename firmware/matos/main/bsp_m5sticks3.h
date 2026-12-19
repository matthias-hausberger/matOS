#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

// Official M5Stack M5StickS3 (K150) Pinout
#define BSP_LCD_MOSI    39
#define BSP_LCD_SCLK    40
#define BSP_LCD_CS      41
#define BSP_LCD_DC      45
#define BSP_LCD_RST     21
#define BSP_LCD_BL      38

#define BSP_LCD_W       135
#define BSP_LCD_H       240
#define BSP_LCD_GAP_X   52
#define BSP_LCD_GAP_Y   40

#define BSP_BTN_A       11  // Front M5 button (active-low)
#define BSP_BTN_B       12  // Side button (active-low)

#define BSP_I2C_SDA     47
#define BSP_I2C_SCL     48
#define BSP_I2C_PORT    1

#define BSP_ADDR_ES8311 0x18
#define BSP_ADDR_BMI270 0x68
#define BSP_ADDR_M5PM1  0x6E

#define BSP_I2S_DOUT    14
#define BSP_I2S_WS      15
#define BSP_I2S_DIN     16
#define BSP_I2S_BCK     17
#define BSP_I2S_MCK     18
#define BSP_MIC_RATE_HZ 16000

typedef struct {
    float ax_g;
    float ay_g;
    float az_g;
    float gx_dps;
    float gy_dps;
    float gz_dps;
    float pitch_deg;
    float roll_deg;
    float total_g;
    bool shaking;
    bool ok;
} bsp_imu_data_t;

typedef struct {
    uint16_t battery_mv;
    int battery_pct;
    bool usb_connected;
    bool charging;       // PM1 charge status (reg 0x12 bit0 low = charging)
    bool charge_enabled; // PM1 charge enable (reg 0x06 bit0)
    bool ok;
} bsp_power_data_t;

typedef enum {
    BSP_IMU_OFF = 0,  // Sensors off (temperature only) - display asleep
    BSP_IMU_LOW,      // 50 Hz power-optimised (tilt detection, games)
    BSP_IMU_FULL,     // 200 Hz performance mode (Horizon / Ruler)
    BSP_IMU_WAKE,     // accelerometer only, 50 Hz (shake-to-wake while the display sleeps)
} bsp_imu_mode_t;

// Thermal safety thresholds for M5StickS3 (LiPo battery limit = 60C, ESP32-S3 die limit ~85C)
#define BSP_TEMP_BOARD_WARN_C  50.0f
#define BSP_TEMP_BOARD_CRIT_C  60.0f
#define BSP_TEMP_SOC_WARN_C    70.0f
#define BSP_TEMP_SOC_CRIT_C    82.0f

typedef struct {
    float board_c;     // BMI270 on-board PCB/battery-side sensor (I2C 0x68 reg 0x22..0x23)
    float soc_c;       // ESP32-S3 internal CPU/die temperature sensor
    float max_display_c; // Highest relevant temperature to display in warning banner
    bool board_ok;
    bool soc_ok;
    bool high_warn;    // Board >= 50C OR SoC >= 70C -> red HIGH TEMP top bar
    bool critical;     // Board >= 60C OR SoC >= 82C -> automatic 10s thermal shutdown
} bsp_temp_data_t;

#define BSP_BTN_LONG_MS 450

typedef struct {
    bool a_down;
    bool b_down;
    bool pwr_down;       // Power button (M5PM1 reg 0x40)
    bool a_short_press;  // Short press (<450ms): Next
    bool a_long_press;   // Long press (>=450ms): Enter / Select
    bool b_short_press;  // Short press (<450ms): Previous
    bool b_long_press;   // Long press (>=450ms): Back / Escape
    uint8_t a_hold_pct;  // 0..100 progress toward long press
    uint8_t b_hold_pct;  // 0..100 progress toward long press
} bsp_buttons_t;

esp_err_t bsp_init(void);
void bsp_get_device_id(char *out, size_t out_sz);
void bsp_lcd_flush(const uint16_t *rgb565_be);
void bsp_lcd_set_backlight(bool on);
void bsp_lcd_set_brightness(uint8_t pct); // 10..100% LEDC PWM brightness
void bsp_lcd_sleep(bool sleep);
void bsp_power_off(void);
void bsp_poll_buttons(bsp_buttons_t *out);
void bsp_wait_wake_ms(uint32_t max_ms);   // Interrupt-driven sleep wait (wakes immediately on button press)
void bsp_read_imu(bsp_imu_data_t *out);
void bsp_read_power(bsp_power_data_t *out);
void bsp_imu_set_mode(bsp_imu_mode_t mode);
void bsp_set_charging(bool enable);
void bsp_read_temp(bsp_temp_data_t *out);
void bsp_mic_set_active(bool enable);     // On-demand ES8311 + I2S RX power gating (0 mA when idle!)
int bsp_mic_read(int16_t *dst, size_t max_samples, uint32_t timeout_ms);
void bsp_spk_set_active(bool enable);     // On-demand ES8311 DAC + AW8737 amp (M5PM1 GPIO3) + I2S TX
void bsp_spk_set_volume(uint8_t pct);   // 10..100, 60 = reference level (digital gain pct/60, peak-limited)
int bsp_spk_write(const int16_t *src, size_t samples, uint32_t timeout_ms);
void bsp_spk_play_tone(uint16_t freq_hz, uint16_t duration_ms, uint8_t vol_pct);
