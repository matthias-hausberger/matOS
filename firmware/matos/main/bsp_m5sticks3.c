#include "bsp_m5sticks3.h"
#include "bmi270_config.h"

#include <math.h>
#include <string.h>
#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "driver/i2s_std.h"
#include "driver/ledc.h"
#include "driver/spi_master.h"
#include "driver/temperature_sensor.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_panel_vendor.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_rom_sys.h"
#include "esp_sleep.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

static const char *TAG = "bsp_sticks3";

static esp_lcd_panel_handle_t s_panel = NULL;
static i2c_master_bus_handle_t s_i2c_bus = NULL;
static i2c_master_dev_handle_t s_dev_pm1 = NULL;
static i2c_master_dev_handle_t s_dev_imu = NULL;
static i2c_master_dev_handle_t s_dev_es8311 = NULL;
static SemaphoreHandle_t s_i2c_mu = NULL;
static i2s_chan_handle_t s_i2s_rx = NULL;
static i2s_chan_handle_t s_i2s_tx = NULL;
static SemaphoreHandle_t s_i2s_mu = NULL; // Guards on-demand creation/deletion of the I2S channels vs. read/write
static void sync_es8311_power(void);
static void sync_i2s_channels(void);
static void init_mic_i2s(void);
static void init_es8311_codec(void);
static temperature_sensor_handle_t s_tsens = NULL;
static SemaphoreHandle_t s_btn_wake_sem = NULL;
static bool s_bl_pwm_ready = false;
static bool s_bl_on = true;
static uint8_t s_bl_brightness_pct = 80;
static bool s_es8311_ok = false;
static bool s_mic_active = false;
static bool s_spk_active = false;
static bool s_spk_on_battery = false;
static bool s_i2s_enabled = false;
static bool s_i2s_tx_enabled = false;

static void IRAM_ATTR btn_wake_isr(void *arg) {
    int pin = (int)(intptr_t)arg;
    // Immediately mask this pin's interrupt so a level-triggered wake can NEVER storm the CPU!
    gpio_intr_disable((gpio_num_t)pin);
    BaseType_t hp = pdFALSE;
    if (s_btn_wake_sem) {
        xSemaphoreGiveFromISR(s_btn_wake_sem, &hp);
        if (hp) portYIELD_FROM_ISR();
    }
}

typedef struct {
    bool prev_down;
    bool long_fired;
    int64_t down_us;
} btn_tracker_t;

static btn_tracker_t s_btn_a = {0};
static btn_tracker_t s_btn_b = {0};

static esp_err_t i2c_write_reg(i2c_master_dev_handle_t dev, uint8_t reg, uint8_t val) {
    uint8_t buf[2] = {reg, val};
    if (s_i2c_mu) xSemaphoreTake(s_i2c_mu, portMAX_DELAY);
    esp_err_t err = i2c_master_transmit(dev, buf, sizeof(buf), 50);
    if (s_i2c_mu) xSemaphoreGive(s_i2c_mu);
    return err;
}

static esp_err_t i2c_read_regs(i2c_master_dev_handle_t dev, uint8_t reg, uint8_t *out, size_t len) {
    if (s_i2c_mu) xSemaphoreTake(s_i2c_mu, portMAX_DELAY);
    esp_err_t err = i2c_master_transmit_receive(dev, &reg, 1, out, len, 50);
    if (s_i2c_mu) xSemaphoreGive(s_i2c_mu);
    return err;
}

static esp_err_t i2c_write_burst(i2c_master_dev_handle_t dev, uint8_t reg, const uint8_t *data, size_t len) {
    uint8_t buf[33];
    if (len > 32) return ESP_ERR_INVALID_SIZE;
    buf[0] = reg;
    memcpy(&buf[1], data, len);
    if (s_i2c_mu) xSemaphoreTake(s_i2c_mu, portMAX_DELAY);
    esp_err_t err = i2c_master_transmit(dev, buf, len + 1, 100);
    if (s_i2c_mu) xSemaphoreGive(s_i2c_mu);
    return err;
}

static bool init_bmi270_microcode(void) {
    uint8_t status = 0;
    if (i2c_read_regs(s_dev_imu, 0x21, &status, 1) == ESP_OK && (status & 0x0F) == 0x01) {
        ESP_LOGI(TAG, "BMI270 already initialized (INTERNAL_STATUS=0x%02X)", status);
        return true;
    }

    // Bosch BMI270 official initialization sequence:
    // 1. Soft reset + disable adv_power_save
    i2c_write_reg(s_dev_imu, 0x7E, 0xB6);
    vTaskDelay(pdMS_TO_TICKS(10));
    i2c_write_reg(s_dev_imu, 0x7C, 0x00); // PWR_CONF: adv_power_save = 0
    esp_rom_delay_us(600);                // Datasheet requires >= 450 us

    // 2. Prepare config load
    i2c_write_reg(s_dev_imu, 0x59, 0x00); // INIT_CTRL = 0

    // 3. Upload 8192-byte Bosch microcode in 32-byte chunks
    for (size_t offset = 0; offset < sizeof(BMI270_CONFIG_FILE); offset += 32) {
        uint16_t word_addr = (uint16_t)(offset / 2);
        uint8_t addr_regs[2] = {
            (uint8_t)(word_addr & 0x0F),
            (uint8_t)((word_addr >> 4) & 0xFF),
        };
        if (i2c_write_burst(s_dev_imu, 0x5B, addr_regs, 2) != ESP_OK ||
            i2c_write_burst(s_dev_imu, 0x5E, &BMI270_CONFIG_FILE[offset], 32) != ESP_OK) {
            ESP_LOGE(TAG, "BMI270 config upload failed at offset %u", (unsigned)offset);
            return false;
        }
    }

    // 4. Complete config load & wait for INTERNAL_STATUS == 0x01 (init_ok)
    i2c_write_reg(s_dev_imu, 0x59, 0x01); // INIT_CTRL = 1
    for (int i = 0; i < 20; i++) {
        vTaskDelay(pdMS_TO_TICKS(10));
        if (i2c_read_regs(s_dev_imu, 0x21, &status, 1) == ESP_OK && (status & 0x0F) == 0x01) {
            ESP_LOGI(TAG, "BMI270 8KB microcode loaded OK! (INTERNAL_STATUS=0x%02X)", status);
            return true;
        }
    }
    ESP_LOGE(TAG, "BMI270 microcode init timeout (INTERNAL_STATUS=0x%02X)", status);
    return false;
}

static void init_i2c_devices(void) {
    if (!s_i2c_mu) {
        s_i2c_mu = xSemaphoreCreateMutex();
    }
    i2c_master_bus_config_t bus_cfg = {
        .i2c_port = BSP_I2C_PORT,
        .sda_io_num = BSP_I2C_SDA,
        .scl_io_num = BSP_I2C_SCL,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };
    if (i2c_new_master_bus(&bus_cfg, &s_i2c_bus) != ESP_OK) {
        ESP_LOGW(TAG, "Internal I2C bus init failed");
        return;
    }

    // M5PM1 Power Management IC (0x6E)
    i2c_device_config_t pm1_cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = BSP_ADDR_M5PM1,
        .scl_speed_hz = 100000,
    };
    if (i2c_master_bus_add_device(s_i2c_bus, &pm1_cfg, &s_dev_pm1) == ESP_OK) {
        uint8_t id[2] = {0};
        if (i2c_read_regs(s_dev_pm1, 0x00, id, 2) == ESP_OK) {
            ESP_LOGI(TAG, "M5PM1 detected (ID=0x%02X%02X)", id[1], id[0]);
            // Enable LCD power rail (PM1 GPIO2) & configure Speaker Amp enable pin (PM1 GPIO3, Push-Pull, initially LOW)
            i2c_write_reg(s_dev_pm1, 0x09, 0x00);
            uint8_t func0 = 0, drv = 0, mode = 0, out = 0;
            if (i2c_read_regs(s_dev_pm1, 0x16, &func0, 1) == ESP_OK) {
                // GPIO2 (bits 5:4) & GPIO3 (bits 7:6) = 00 (standard GPIO)
                i2c_write_reg(s_dev_pm1, 0x16, func0 & 0x0F);
            }
            if (i2c_read_regs(s_dev_pm1, 0x13, &drv, 1) == ESP_OK) {
                // GPIO2 (bit 2) & GPIO3 (bit 3) = 0 (Push-Pull output!)
                i2c_write_reg(s_dev_pm1, 0x13, drv & ~0x0C);
            }
            if (i2c_read_regs(s_dev_pm1, 0x10, &mode, 1) == ESP_OK) {
                i2c_write_reg(s_dev_pm1, 0x10, mode | 0x0C);
            } else {
                i2c_write_reg(s_dev_pm1, 0x10, 0x0C);
            }
            if (i2c_read_regs(s_dev_pm1, 0x11, &out, 1) == ESP_OK) {
                i2c_write_reg(s_dev_pm1, 0x11, (out | 0x04) & ~0x08);
            } else {
                i2c_write_reg(s_dev_pm1, 0x11, 0x04);
            }
        }
    }

    // BMI270 6-axis IMU (0x68)
    i2c_device_config_t imu_cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = BSP_ADDR_BMI270,
        .scl_speed_hz = 400000,
    };
    if (i2c_master_bus_add_device(s_i2c_bus, &imu_cfg, &s_dev_imu) == ESP_OK) {
        uint8_t chip_id = 0;
        if (i2c_read_regs(s_dev_imu, 0x00, &chip_id, 1) == ESP_OK) {
            ESP_LOGI(TAG, "BMI270 detected (CHIP_ID=0x%02X)", chip_id);
            init_bmi270_microcode();
            // Enable accelerometer (200Hz, +/-4g for crisp Ruler precision) & gyroscope (200Hz, +/-2000dps) + temp
            i2c_write_reg(s_dev_imu, 0x7D, 0x0E); // PWR_CTRL: acc + gyr + temp ON
            i2c_write_reg(s_dev_imu, 0x40, 0xA9); // ACC_CONF: 200Hz normal filter perf mode
            i2c_write_reg(s_dev_imu, 0x41, 0x01); // ACC_RANGE: +/-4g (8192 LSB/g)
            i2c_write_reg(s_dev_imu, 0x42, 0xA9); // GYR_CONF: 200Hz perf mode
            i2c_write_reg(s_dev_imu, 0x43, 0x00); // GYR_RANGE: +/-2000 dps (16.384 LSB/dps)
            i2c_write_reg(s_dev_imu, 0x7C, 0x02); // PWR_CONF: fast_up=1, adv_power_save=0
        }
    }

    // ES8311 Mono Audio Codec (0x18) — register handle here; full init runs after I2S MCLK starts!
    i2c_device_config_t es_cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = BSP_ADDR_ES8311,
        .scl_speed_hz = 100000,
    };
    i2c_master_bus_add_device(s_i2c_bus, &es_cfg, &s_dev_es8311);
}

static void init_es8311_codec(void) {
    if (!s_dev_es8311) return;
    uint8_t id[2] = {0};
    if (i2c_read_regs(s_dev_es8311, 0xFD, id, 2) != ESP_OK) {
        ESP_LOGW(TAG, "ES8311 not responding on I2C 0x18");
        return;
    }
    ESP_LOGI(TAG, "ES8311 detected (ID=0x%02X%02X) — configuring 16kHz 16-bit MEMS mic...", id[0], id[1]);

    // Official Espressif esp-bsp ES8311 sequence for MCLK=4.096MHz (256*16kHz), 16kHz, 16-bit I2S Slave
    i2c_write_reg(s_dev_es8311, 0x00, 0x1F); // Reset codec
    vTaskDelay(pdMS_TO_TICKS(20));
    i2c_write_reg(s_dev_es8311, 0x00, 0x00);
    i2c_write_reg(s_dev_es8311, 0x00, 0x80); // CSM power on (I2S Slave)

    i2c_write_reg(s_dev_es8311, 0x01, 0x3F); // All clocks ON, MCLK from MCLK pin (GPIO 18)
    i2c_write_reg(s_dev_es8311, 0x02, 0x00); // pre_div=1, pre_multi=1x
    i2c_write_reg(s_dev_es8311, 0x03, 0x10); // fs_mode=0, adc_osr=0x10
    i2c_write_reg(s_dev_es8311, 0x04, 0x10); // dac_osr=0x10
    i2c_write_reg(s_dev_es8311, 0x05, 0x00); // adc_div=1, dac_div=1
    i2c_write_reg(s_dev_es8311, 0x06, 0x03); // bclk_div=4
    i2c_write_reg(s_dev_es8311, 0x07, 0x00); // lrck_h=0x00
    i2c_write_reg(s_dev_es8311, 0x08, 0xFF); // lrck_l=0xFF (256 ratio)

    i2c_write_reg(s_dev_es8311, 0x09, 0x0C); // SDP_IN: 16-bit I2S
    i2c_write_reg(s_dev_es8311, 0x0A, 0x0C); // SDP_OUT: 16-bit I2S (unmutes ADC data out!)

    i2c_write_reg(s_dev_es8311, 0x0D, 0x01); // Power up analog circuitry
    i2c_write_reg(s_dev_es8311, 0x0E, 0x02); // Enable analog PGA & ADC modulator
    i2c_write_reg(s_dev_es8311, 0x12, 0x00); // Power up DAC
    i2c_write_reg(s_dev_es8311, 0x13, 0x10); // Enable output drive
    i2c_write_reg(s_dev_es8311, 0x14, 0x18); // Analog MIC1P + +24dB PGA gain (high sensitivity, low noise)
    i2c_write_reg(s_dev_es8311, 0x16, 0x04); // ADC scale gain +24dB (reserved bits clean = 0)
    i2c_write_reg(s_dev_es8311, 0x17, 0xD3); // ADC digital volume +10dB (0xBF=0dB, 0.5dB steps; loud & clear speech)
    i2c_write_reg(s_dev_es8311, 0x1C, 0x6A); // ADC EQ bypass + digital DC offset cancellation
    i2c_write_reg(s_dev_es8311, 0x31, 0x00); // DAC unmute
    i2c_write_reg(s_dev_es8311, 0x32, 0xBF); // DAC volume 0dB (crisp & audible on AW8737)
    i2c_write_reg(s_dev_es8311, 0x37, 0x08); // DAC EQ bypass
    s_es8311_ok = true;
    ESP_LOGI(TAG, "ES8311 16kHz audio codec ready (ADC + DAC)");
}

static void init_mic_i2s(void) {
    i2s_chan_config_t chan_cfg = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_1, I2S_ROLE_MASTER);
    chan_cfg.dma_desc_num = 4; // 4 x 240 frames (60 ms) per direction: halves the internal-RAM DMA buffers
    chan_cfg.dma_frame_num = 240;
    chan_cfg.auto_clear = true; // On TX underrun output silence instead of repeating the last DMA buffer (buzz + current spikes)
    if (i2s_new_channel(&chan_cfg, &s_i2s_tx, &s_i2s_rx) != ESP_OK) {
        ESP_LOGW(TAG, "I2S full-duplex channel init failed");
        return;
    }

    i2s_std_config_t std_cfg = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(BSP_MIC_RATE_HZ),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_MONO),
        .gpio_cfg = {
            .mclk = BSP_I2S_MCK,
            .bclk = BSP_I2S_BCK,
            .ws = BSP_I2S_WS,
            .dout = BSP_I2S_DOUT,
            .din = BSP_I2S_DIN,
            .invert_flags = {false, false, false},
        },
    };
    // CRITICAL on ESP32-S3 (SOC_I2S_HW_VERSION_2): force LEFT-only mono slot so RX/TX run at exact 16kHz mono.
    std_cfg.slot_cfg.slot_mask = I2S_STD_SLOT_LEFT;
    if (i2s_channel_init_std_mode(s_i2s_tx, &std_cfg) == ESP_OK &&
        i2s_channel_init_std_mode(s_i2s_rx, &std_cfg) == ESP_OK &&
        i2s_channel_enable(s_i2s_tx) == ESP_OK &&
        i2s_channel_enable(s_i2s_rx) == ESP_OK) {
        s_i2s_enabled = true;
        s_i2s_tx_enabled = true;
        ESP_LOGI(TAG, "I2S Full-Duplex Audio ready (Mic + Speaker @ %d Hz 16-bit mono)", BSP_MIC_RATE_HZ);
    } else {
        ESP_LOGW(TAG, "I2S std enable failed");
        if (s_i2s_rx) i2s_del_channel(s_i2s_rx);
        if (s_i2s_tx) i2s_del_channel(s_i2s_tx);
        s_i2s_rx = NULL;
        s_i2s_tx = NULL;
        s_i2s_enabled = false;
        s_i2s_tx_enabled = false;
    }
}

static uint32_t brightness_pct_to_duty(uint8_t pct) {
    if (pct >= 100) return 256; // 100% solid high
    if (pct < 5) pct = 5;
    float norm = (float)pct / 100.0f;
    // Perceptual gamma (~1.8) so 20% / 50% / 80% / 100% feel evenly spaced
    uint32_t duty = (uint32_t)(8.0f + 247.0f * powf(norm, 1.8f) + 0.5f);
    if (duty > 255) duty = 255;
    return duty;
}

static void apply_backlight_pwm(void) {
    if (!s_bl_pwm_ready) {
        gpio_set_level(BSP_LCD_BL, s_bl_on ? 1 : 0);
        return;
    }
    if (!s_bl_on) {
        ledc_stop(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0, 0);
        ledc_timer_pause(LEDC_LOW_SPEED_MODE, LEDC_TIMER_0);
        return;
    }
    ledc_timer_resume(LEDC_LOW_SPEED_MODE, LEDC_TIMER_0);
    ledc_set_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0, brightness_pct_to_duty(s_bl_brightness_pct));
    ledc_update_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0);
}

static esp_err_t init_display(void) {
    // XTAL-clocked 10 kHz LEDC PWM stays flicker-free across 10..240 MHz DFS scaling
    ledc_timer_config_t ltimer = {
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .duty_resolution = LEDC_TIMER_8_BIT,
        .timer_num = LEDC_TIMER_0,
        .freq_hz = 10000,
        .clk_cfg = LEDC_USE_XTAL_CLK,
    };
    ledc_channel_config_t lchan = {
        .gpio_num = BSP_LCD_BL,
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .channel = LEDC_CHANNEL_0,
        .intr_type = LEDC_INTR_DISABLE,
        .timer_sel = LEDC_TIMER_0,
        .duty = brightness_pct_to_duty(s_bl_brightness_pct),
        .hpoint = 0,
    };
    if (ledc_timer_config(&ltimer) == ESP_OK && ledc_channel_config(&lchan) == ESP_OK) {
        s_bl_pwm_ready = true;
    } else {
        gpio_config_t bl_cfg = {
            .pin_bit_mask = 1ULL << BSP_LCD_BL,
            .mode = GPIO_MODE_OUTPUT,
        };
        gpio_config(&bl_cfg);
        gpio_set_level(BSP_LCD_BL, 1);
    }

    spi_bus_config_t buscfg = {
        .sclk_io_num = BSP_LCD_SCLK,
        .mosi_io_num = BSP_LCD_MOSI,
        .miso_io_num = -1,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .max_transfer_sz = BSP_LCD_W * BSP_LCD_H * 2 + 16,
    };
    ESP_ERROR_CHECK(spi_bus_initialize(SPI2_HOST, &buscfg, SPI_DMA_CH_AUTO));

    esp_lcd_panel_io_handle_t io_handle = NULL;
    esp_lcd_panel_io_spi_config_t io_config = {
        .dc_gpio_num = BSP_LCD_DC,
        .cs_gpio_num = BSP_LCD_CS,
        .pclk_hz = 40 * 1000 * 1000,
        .lcd_cmd_bits = 8,
        .lcd_param_bits = 8,
        .spi_mode = 0,
        .trans_queue_depth = 8,
    };
    ESP_ERROR_CHECK(esp_lcd_new_panel_io_spi((esp_lcd_spi_bus_handle_t)SPI2_HOST, &io_config, &io_handle));

    esp_lcd_panel_dev_config_t panel_config = {
        .reset_gpio_num = BSP_LCD_RST,
        .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB,
        .bits_per_pixel = 16,
    };
    ESP_ERROR_CHECK(esp_lcd_new_panel_st7789(io_handle, &panel_config, &s_panel));
    ESP_ERROR_CHECK(esp_lcd_panel_reset(s_panel));
    ESP_ERROR_CHECK(esp_lcd_panel_init(s_panel));
    ESP_ERROR_CHECK(esp_lcd_panel_invert_color(s_panel, true));
    ESP_ERROR_CHECK(esp_lcd_panel_set_gap(s_panel, BSP_LCD_GAP_X, BSP_LCD_GAP_Y));
    ESP_ERROR_CHECK(esp_lcd_panel_disp_on_off(s_panel, true));

    ESP_LOGI(TAG, "ST7789P3 display ready (%dx%d)", BSP_LCD_W, BSP_LCD_H);
    return ESP_OK;
}

static void init_buttons(void) {
    if (!s_btn_wake_sem) s_btn_wake_sem = xSemaphoreCreateBinary();
    gpio_config_t btn_cfg = {
        .pin_bit_mask = (1ULL << BSP_BTN_A) | (1ULL << BSP_BTN_B),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    gpio_config(&btn_cfg);
    esp_err_t isr_err = gpio_install_isr_service(0);
    if (isr_err == ESP_OK || isr_err == ESP_ERR_INVALID_STATE) {
        gpio_isr_handler_add(BSP_BTN_A, btn_wake_isr, (void *)(intptr_t)BSP_BTN_A);
        gpio_isr_handler_add(BSP_BTN_B, btn_wake_isr, (void *)(intptr_t)BSP_BTN_B);
    }
    // Keep CPU interrupts OFF while awake; bsp_wait_wake_ms() arms them ONLY during Display-Off sleep!
    gpio_intr_disable(BSP_BTN_A);
    gpio_intr_disable(BSP_BTN_B);
    esp_sleep_enable_gpio_wakeup();
}

void bsp_wait_wake_ms(uint32_t max_ms) {
    if (gpio_get_level(BSP_BTN_A) == 0 || gpio_get_level(BSP_BTN_B) == 0) return;
    if (s_btn_wake_sem) {
        xSemaphoreTake(s_btn_wake_sem, 0); // drain any stale wake token
        gpio_wakeup_enable(BSP_BTN_A, GPIO_INTR_LOW_LEVEL);
        gpio_wakeup_enable(BSP_BTN_B, GPIO_INTR_LOW_LEVEL);
        gpio_intr_enable(BSP_BTN_A);
        gpio_intr_enable(BSP_BTN_B);
        xSemaphoreTake(s_btn_wake_sem, pdMS_TO_TICKS(max_ms));
        gpio_intr_disable(BSP_BTN_A);
        gpio_intr_disable(BSP_BTN_B);
        gpio_wakeup_disable(BSP_BTN_A);
        gpio_wakeup_disable(BSP_BTN_B);
    } else {
        vTaskDelay(pdMS_TO_TICKS(max_ms));
    }
}

static void init_temp_sensor(void) {
    temperature_sensor_config_t cfg = TEMPERATURE_SENSOR_CONFIG_DEFAULT(20, 100);
    if (temperature_sensor_install(&cfg, &s_tsens) == ESP_OK) {
        if (temperature_sensor_enable(s_tsens) == ESP_OK) {
            ESP_LOGI(TAG, "ESP32-S3 internal temperature sensor ready (20..100 C)");
        } else {
            temperature_sensor_uninstall(s_tsens);
            s_tsens = NULL;
        }
    }
}

esp_err_t bsp_init(void) {
    init_i2c_devices();
    init_temp_sensor();
    init_buttons();
    s_i2s_mu = xSemaphoreCreateMutex();
    init_mic_i2s();
    // Configure ES8311 AFTER I2S MCLK (GPIO 18) is running so slave clock locks cleanly
    init_es8311_codec();
    // Probe done: power down the codec and stop the I2S clocks until Mic PTT or Walkie-Talkie needs audio
    sync_es8311_power();
    sync_i2s_channels();
    return init_display();
}

void bsp_get_device_id(char *out, size_t out_sz) {
    uint8_t mac[6] = {0};
    esp_efuse_mac_get_default(mac);
    snprintf(out, out_sz, "MatOS-%02X%02X", mac[4], mac[5]);
}

void bsp_lcd_flush(const uint16_t *rgb565_be) {
    if (s_panel) {
        esp_lcd_panel_draw_bitmap(s_panel, 0, 0, BSP_LCD_W, BSP_LCD_H, rgb565_be);
    }
}

void bsp_lcd_set_backlight(bool on) {
    s_bl_on = on;
    apply_backlight_pwm();
}

void bsp_lcd_set_brightness(uint8_t pct) {
    if (pct < 10) pct = 10;
    if (pct > 100) pct = 100;
    if (s_bl_brightness_pct == pct) return;
    s_bl_brightness_pct = pct;
    if (s_bl_on) apply_backlight_pwm();
}

static void update_btn(btn_tracker_t *tr, bool down, int64_t now_us,
                       bool *out_down, bool *out_short, bool *out_long, uint8_t *out_pct) {
    *out_down = down;
    *out_short = false;
    *out_long = false;
    *out_pct = 0;

    if (down && !tr->prev_down) {
        tr->down_us = now_us;
        tr->long_fired = false;
    } else if (down && tr->prev_down) {
        int64_t held_ms = (now_us - tr->down_us) / 1000;
        if (held_ms >= BSP_BTN_LONG_MS) {
            *out_pct = 100;
            if (!tr->long_fired) {
                tr->long_fired = true;
                *out_long = true;
            }
        } else if (held_ms > 0) {
            *out_pct = (uint8_t)((held_ms * 100) / BSP_BTN_LONG_MS);
        }
    } else if (!down && tr->prev_down) {
        if (!tr->long_fired) {
            *out_short = true;
        }
        tr->long_fired = false;
    }
    tr->prev_down = down;
}

void bsp_poll_buttons(bsp_buttons_t *out) {
    int64_t now_us = esp_timer_get_time();
    bool a = (gpio_get_level(BSP_BTN_A) == 0);
    bool b = (gpio_get_level(BSP_BTN_B) == 0);
    update_btn(&s_btn_a, a, now_us, &out->a_down, &out->a_short_press, &out->a_long_press, &out->a_hold_pct);
    update_btn(&s_btn_b, b, now_us, &out->b_down, &out->b_short_press, &out->b_long_press, &out->b_hold_pct);
    out->pwr_down = false;
    if (s_dev_pm1) {
        uint8_t irq = 0;
        if (i2c_read_regs(s_dev_pm1, 0x40, &irq, 1) == ESP_OK && (irq & 0x01)) {
            out->pwr_down = true;
            i2c_write_reg(s_dev_pm1, 0x40, 0x01); // Clear latched click bit
        }
    }
}

void bsp_read_imu(bsp_imu_data_t *out) {
    memset(out, 0, sizeof(*out));
    if (!s_dev_imu) return;

    // Read 12 bytes in one I2C burst: Accel (0x0C..0x11) + Gyro (0x12..0x17)
    uint8_t raw[12] = {0};
    if (i2c_read_regs(s_dev_imu, 0x0C, raw, 12) != ESP_OK) return;

    int16_t rx = (int16_t)(raw[0] | (raw[1] << 8));
    int16_t ry = (int16_t)(raw[2] | (raw[3] << 8));
    int16_t rz = (int16_t)(raw[4] | (raw[5] << 8));
    int16_t gx = (int16_t)(raw[6] | (raw[7] << 8));
    int16_t gy = (int16_t)(raw[8] | (raw[9] << 8));
    int16_t gz = (int16_t)(raw[10] | (raw[11] << 8));

    // +/-4g accel = 8192 LSB/g; +/-2000 dps gyro = 16.384 LSB/dps
    out->ax_g = rx / 8192.0f;
    out->ay_g = ry / 8192.0f;
    out->az_g = rz / 8192.0f;
    out->gx_dps = gx / 16.384f;
    out->gy_dps = gy / 16.384f;
    out->gz_dps = gz / 16.384f;
    out->total_g = sqrtf(out->ax_g * out->ax_g + out->ay_g * out->ay_g + out->az_g * out->az_g);
    out->pitch_deg = atan2f(-out->ax_g, sqrtf(out->ay_g * out->ay_g + out->az_g * out->az_g)) * 57.29578f;
    // Real M5StickS3 BMI270 +Y points left, so negate ay_g for screen-aligned roll (+ = tilt right, - = tilt left)
    out->roll_deg = atan2f(-out->ay_g, out->az_g) * 57.29578f;
    out->shaking = (out->total_g > 1.75f);
    out->ok = true;
}

void bsp_imu_set_mode(bsp_imu_mode_t mode) {
    static int s_mode = -1;
    if (!s_dev_imu || (int)mode == s_mode) return;
    s_mode = (int)mode;
    switch (mode) {
        case BSP_IMU_OFF:
            i2c_write_reg(s_dev_imu, 0x7D, 0x08); // temperature only (overheat protection stays active)
            break;
        case BSP_IMU_LOW:
            i2c_write_reg(s_dev_imu, 0x40, 0x27); // ACC_CONF: 50Hz, power-optimised
            i2c_write_reg(s_dev_imu, 0x42, 0x27); // GYR_CONF: 50Hz, power-optimised
            i2c_write_reg(s_dev_imu, 0x7D, 0x0E);
            break;
        case BSP_IMU_WAKE:
            i2c_write_reg(s_dev_imu, 0x40, 0x27); // ACC_CONF: 50Hz, power-optimised
            i2c_write_reg(s_dev_imu, 0x7D, 0x0C); // accelerometer + temperature only
            break;
        case BSP_IMU_FULL:
            i2c_write_reg(s_dev_imu, 0x40, 0xA9); // ACC_CONF: 200Hz performance
            i2c_write_reg(s_dev_imu, 0x42, 0xA9); // GYR_CONF: 200Hz performance
            i2c_write_reg(s_dev_imu, 0x7D, 0x0E);
            break;
    }
    ESP_LOGI(TAG, "IMU mode -> %s", mode == BSP_IMU_OFF ? "OFF" : (mode == BSP_IMU_LOW ? "LOW 50Hz" : (mode == BSP_IMU_WAKE ? "WAKE acc 50Hz" : "FULL 200Hz")));
}

void bsp_set_charging(bool enable) {
    if (!s_dev_pm1) return;
    uint8_t v = 0;
    if (i2c_read_regs(s_dev_pm1, 0x06, &v, 1) != ESP_OK) return;
    uint8_t nv = enable ? (v | 0x01) : (v & (uint8_t)~0x01);
    if (nv == v) return;
    i2c_write_reg(s_dev_pm1, 0x06, nv);
    ESP_LOGI(TAG, "Battery charging %s (PM1 reg0x06: 0x%02X -> 0x%02X)", enable ? "ENABLED" : "DISABLED", v, nv);
}

void bsp_read_power(bsp_power_data_t *out) {
    memset(out, 0, sizeof(*out));
    if (!s_dev_pm1) return;

    uint8_t src = 0;
    uint8_t vbat[2] = {0};
    if (i2c_read_regs(s_dev_pm1, 0x04, &src, 1) != ESP_OK) return;

    out->usb_connected = (src & 0x01) != 0;
    uint8_t chg_en = 1, chg_st = 1;
    if (i2c_read_regs(s_dev_pm1, 0x06, &chg_en, 1) == ESP_OK) out->charge_enabled = (chg_en & 0x01) != 0;
    if (i2c_read_regs(s_dev_pm1, 0x12, &chg_st, 1) == ESP_OK) out->charging = (chg_st & 0x01) == 0;
    // Battery smoothing: sample the (noisy) voltage at most every 30 s, low-pass it (EMA), and only move the
    // displayed percentage when the filtered value is clearly past the next step (hysteresis -> no flicker).
    static float s_vbat_f = 0.0f;
    static int64_t s_vbat_us = 0;
    static int s_pct_shown = -1;
    static bool s_prev_usb = false;
    int64_t now = esp_timer_get_time();
    bool due = (s_pct_shown < 0) || (out->usb_connected != s_prev_usb) || (now - s_vbat_us >= 30000000LL);
    uint16_t raw_mv = (uint16_t)s_vbat_f;
    if (due) {
        if (i2c_read_regs(s_dev_pm1, 0x22, vbat, 2) != ESP_OK) return;
        raw_mv = (uint16_t)(vbat[0] | (vbat[1] << 8));
    }
    if (s_pct_shown < 0 || out->usb_connected != s_prev_usb) {
        s_vbat_f = raw_mv; // first reading / plug change: voltage jumps legitimately, restart the filter
        s_vbat_us = now;
        s_pct_shown = -1;
        s_prev_usb = out->usb_connected;
    } else if (due) {
        s_vbat_us = now;
        s_vbat_f += (raw_mv - s_vbat_f) * 0.4f;
    }
    out->battery_mv = (uint16_t)(s_vbat_f + 0.5f);
    float pct_f = (s_vbat_f - 3300.0f) * 100.0f / 900.0f;
    if (pct_f < 0.0f) pct_f = 0.0f;
    if (pct_f > 100.0f) pct_f = 100.0f;
    if (s_pct_shown < 0 || fabsf(pct_f - (float)s_pct_shown) > 1.2f) {
        s_pct_shown = (int)(pct_f + 0.5f);
    }
    out->battery_pct = s_pct_shown;
    out->ok = true;
}

void bsp_read_temp(bsp_temp_data_t *out) {
    memset(out, 0, sizeof(*out));

    // 1. BMI270 on-board temperature (PCB / battery-side): reg 0x22..0x23, 23.0 + raw / 512.0
    if (s_dev_imu) {
        uint8_t traw[2] = {0};
        if (i2c_read_regs(s_dev_imu, 0x22, traw, 2) == ESP_OK) {
            int16_t raw = (int16_t)(traw[0] | (traw[1] << 8));
            if (raw != (int16_t)0x8000) {
                float c = 23.0f + ((float)raw / 512.0f);
                if (c > -40.0f && c < 125.0f) {
                    out->board_c = c;
                    out->board_ok = true;
                }
            }
        }
    }

    // 2. ESP32-S3 internal CPU/die temperature sensor
    if (s_tsens) {
        float soc = 0.0f;
        if (temperature_sensor_get_celsius(s_tsens, &soc) == ESP_OK) {
            // Filter out unemulated zeroed register values in esp-emu (< -15C)
            if (soc > -15.0f && soc < 125.0f) {
                out->soc_c = soc;
                out->soc_ok = true;
            }
        }
    }

    bool board_warn = out->board_ok && (out->board_c >= BSP_TEMP_BOARD_WARN_C);
    bool board_crit = out->board_ok && (out->board_c >= BSP_TEMP_BOARD_CRIT_C);
    bool soc_warn   = out->soc_ok   && (out->soc_c   >= BSP_TEMP_SOC_WARN_C);
    bool soc_crit   = out->soc_ok   && (out->soc_c   >= BSP_TEMP_SOC_CRIT_C);

    out->high_warn = board_warn || soc_warn;
    out->critical  = board_crit || soc_crit;

    // Show whichever sensor triggered (preferring board temp if board triggered, else higher)
    if (board_crit || (board_warn && !soc_crit)) {
        out->max_display_c = out->board_c;
    } else if (soc_crit || soc_warn) {
        out->max_display_c = out->soc_c;
    } else if (out->board_ok) {
        out->max_display_c = out->board_c;
    } else if (out->soc_ok) {
        out->max_display_c = out->soc_c;
    }
}

static void sync_es8311_power(void) {
    if (!s_es8311_ok || !s_dev_es8311) return;
    if (s_mic_active || s_spk_active) {
        i2c_write_reg(s_dev_es8311, 0x00, 0x80); // CSM power on
        i2c_write_reg(s_dev_es8311, 0x01, 0x3F); // Clocks ON
        i2c_write_reg(s_dev_es8311, 0x0D, 0x01); // Analog power ON
        i2c_write_reg(s_dev_es8311, 0x0E, s_mic_active ? 0x02 : 0xFF); // PGA & ADC ON only when mic active
        i2c_write_reg(s_dev_es8311, 0x12, s_spk_active ? 0x00 : 0x02); // DAC ON when speaker active
        i2c_write_reg(s_dev_es8311, 0x13, s_spk_active ? 0x10 : 0x00); // Output drive ON when speaker active
        i2c_write_reg(s_dev_es8311, 0x31, s_spk_active ? 0x00 : 0x60); // Unmute/mute DAC
    } else {
        i2c_write_reg(s_dev_es8311, 0x31, 0x60); // Mute DAC
        i2c_write_reg(s_dev_es8311, 0x13, 0x00); // Output drive OFF
        i2c_write_reg(s_dev_es8311, 0x12, 0x02); // Power down DAC
        i2c_write_reg(s_dev_es8311, 0x0E, 0xFF); // Power down PGA & ADC
        i2c_write_reg(s_dev_es8311, 0x0D, 0xFC); // Power down analog bias
        i2c_write_reg(s_dev_es8311, 0x01, 0x00); // Stop internal clocks
        i2c_write_reg(s_dev_es8311, 0x00, 0x00); // CSM standby
    }
}

static void sync_i2s_channels(void) {
    // CRITICAL on ESP32-S3 full-duplex I2S_NUM_1: TX owns the shared BCLK/WS/MCLK clock tree!
    // The channels stay allocated for the whole uptime (re-allocating the DMA buffers at runtime fails because
    // internal RAM is fragmented); only the clocks are stopped while idle. TX and RX are always switched together.
    if (s_i2s_mu) xSemaphoreTake(s_i2s_mu, portMAX_DELAY);
    bool running = s_mic_active || s_spk_active;
    if (s_i2s_tx && s_i2s_rx) {
        if (running) {
            if (!s_i2s_tx_enabled && i2s_channel_enable(s_i2s_tx) == ESP_OK) s_i2s_tx_enabled = true;
            if (!s_i2s_enabled && i2s_channel_enable(s_i2s_rx) == ESP_OK) s_i2s_enabled = true;
        } else {
            if (s_i2s_enabled && i2s_channel_disable(s_i2s_rx) == ESP_OK) s_i2s_enabled = false;
            if (s_i2s_tx_enabled && i2s_channel_disable(s_i2s_tx) == ESP_OK) s_i2s_tx_enabled = false;
        }
    }
    if (s_i2s_mu) xSemaphoreGive(s_i2s_mu);
}

void bsp_mic_set_active(bool enable) {
    if (enable == s_mic_active) return;
    s_mic_active = enable;
    if (enable) {
        sync_i2s_channels();
        sync_es8311_power();
        ESP_LOGI(TAG, "Mic hardware ON (I2S full-duplex + ES8311)");
    } else {
        sync_es8311_power();
        sync_i2s_channels();
        ESP_LOGI(TAG, "Mic hardware OFF");
    }
}

void bsp_spk_set_active(bool enable) {
    if (enable == s_spk_active) return;
    s_spk_active = enable;
    if (enable) {
        bsp_power_data_t pwr;
        bsp_read_power(&pwr);
        s_spk_on_battery = pwr.ok && !pwr.usb_connected;
        sync_i2s_channels(); // starts the I2S clocks
        if (s_es8311_ok && s_dev_es8311) i2c_write_reg(s_dev_es8311, 0x32, 0x00); // DAC volume minimum before amp turns on
        sync_es8311_power();
        if (s_dev_pm1) {
            uint8_t out = 0x04;
            i2c_read_regs(s_dev_pm1, 0x11, &out, 1);
            // Enable AW8737 speaker amplifier (PM1 GPIO3 HIGH, keeping LCD GPIO2 HIGH)
            i2c_write_reg(s_dev_pm1, 0x11, out | 0x0C);
        }
        // Let AW8737 inrush settle, then ramp the DAC volume up gradually (no current step -> no brownout)
        vTaskDelay(pdMS_TO_TICKS(30));
        if (s_es8311_ok && s_dev_es8311) {
            const uint8_t target = s_spk_on_battery ? 0xAC : 0xB4;
            for (int v = 0x60; v < target; v += 6) {
                i2c_write_reg(s_dev_es8311, 0x32, (uint8_t)v);
                vTaskDelay(pdMS_TO_TICKS(5));
            }
            i2c_write_reg(s_dev_es8311, 0x32, target);
        }
        ESP_LOGI(TAG, "Speaker hardware ON (ES8311 DAC + AW8737 amp, %s)", s_spk_on_battery ? "battery-safe" : "usb");
    } else {
        if (s_dev_pm1) {
            uint8_t out = 0x04;
            i2c_read_regs(s_dev_pm1, 0x11, &out, 1);
            // Disable AW8737 speaker amplifier first (zero pop; keep LCD GPIO2 HIGH)
            i2c_write_reg(s_dev_pm1, 0x11, (out | 0x04) & ~0x08);
        }
        sync_es8311_power();
        sync_i2s_channels();
        ESP_LOGI(TAG, "Speaker hardware OFF");
    }
}

static volatile uint8_t s_spk_vol_pct = 60;

void bsp_spk_set_volume(uint8_t pct) {
    if (pct < 10) pct = 10;
    if (pct > 100) pct = 100;
    s_spk_vol_pct = pct;
}

int bsp_spk_write(const int16_t *src, size_t samples, uint32_t timeout_ms) {
    if (!s_i2s_tx || !s_i2s_tx_enabled || !src || samples == 0) return 0;
    if (s_i2s_mu) xSemaphoreTake(s_i2s_mu, portMAX_DELAY);
    if (!s_i2s_tx || !s_i2s_tx_enabled) {
        if (s_i2s_mu) xSemaphoreGive(s_i2s_mu);
        return 0;
    }
    // Hard peak ceiling (~55% FS) on every path: limits Class-D current peaks that trip the brownout detector
    const int16_t peak = s_spk_on_battery ? 14000 : 18000;
    int16_t scaled[160];
    size_t sent = 0;
    while (sent < samples) {
        size_t n = samples - sent;
        if (n > 160) n = 160;
        for (size_t i = 0; i < n; i++) {
            int32_t v = ((int32_t)src[sent + i] * (int32_t)s_spk_vol_pct) / 60;
            scaled[i] = v > peak ? peak : (v < -peak ? -peak : v);
        }
        size_t bytes_written = 0;
        esp_err_t err = i2s_channel_write(s_i2s_tx, scaled, n * sizeof(int16_t), &bytes_written, pdMS_TO_TICKS(timeout_ms));
        if (err != ESP_OK) break;
        sent += bytes_written / sizeof(int16_t);
    }
    if (s_i2s_mu) xSemaphoreGive(s_i2s_mu);
    return (int)sent;
}

void bsp_spk_play_tone(uint16_t freq_hz, uint16_t duration_ms, uint8_t vol_pct) {
    if (freq_hz == 0 || duration_ms == 0) return;
    if (vol_pct > 100) vol_pct = 100;
    bool was_active = s_spk_active;
    if (!was_active) {
        bsp_spk_set_active(true);
    }
    const int total = (int)((uint32_t)BSP_MIC_RATE_HZ * duration_ms / 1000U);
    int fade = (BSP_MIC_RATE_HZ * 12) / 1000; // 12ms smooth fade-in/out (zero click / inrush spike)
    if (fade > total / 4) fade = total / 4;      // short blips keep most of their length at full level
    const float amp = (float)vol_pct * (s_spk_on_battery ? 170.0f : 200.0f);
    const float step = 2.0f * 3.14159265f * (float)freq_hz / (float)BSP_MIC_RATE_HZ;
    int16_t buf[160];
    int pos = 0;
    while (pos < total) {
        int n = total - pos;
        if (n > 160) n = 160;
        for (int i = 0; i < n; i++) {
            int idx = pos + i;
            float env = 1.0f;
            if (idx < fade) env = (float)idx / (float)fade;
            else if (idx > total - fade) env = (float)(total - idx) / (float)fade;
            if (env < 0.0f) env = 0.0f;
            buf[i] = (int16_t)(sinf(step * (float)idx) * amp * env);
        }
        bsp_spk_write(buf, (size_t)n, 100);
        pos += n;
    }
    // Brief silence tail so DMA drains cleanly
    memset(buf, 0, sizeof(buf));
    bsp_spk_write(buf, 160, 50);
    if (!was_active) {
        bsp_spk_set_active(false);
    }
}

int bsp_mic_read(int16_t *dst, size_t max_samples, uint32_t timeout_ms) {
    if (!s_i2s_rx || !s_i2s_enabled || !dst || max_samples == 0) return 0;
    if (s_i2s_mu) xSemaphoreTake(s_i2s_mu, portMAX_DELAY);
    if (!s_i2s_rx || !s_i2s_enabled) {
        if (s_i2s_mu) xSemaphoreGive(s_i2s_mu);
        return 0;
    }
    size_t bytes_read = 0;
    esp_err_t err = i2s_channel_read(s_i2s_rx, dst, max_samples * sizeof(int16_t), &bytes_read, pdMS_TO_TICKS(timeout_ms));
    if (s_i2s_mu) xSemaphoreGive(s_i2s_mu);
    if (err != ESP_OK) return 0;
    return (int)(bytes_read / sizeof(int16_t));
}

void bsp_lcd_sleep(bool sleep) {
    if (sleep) {
        bsp_lcd_set_backlight(false);
        if (s_panel) {
            esp_lcd_panel_disp_on_off(s_panel, false);
            esp_lcd_panel_disp_sleep(s_panel, true);
        }
    } else {
        if (s_panel) {
            esp_lcd_panel_disp_sleep(s_panel, false);
            vTaskDelay(pdMS_TO_TICKS(10));
            esp_lcd_panel_disp_on_off(s_panel, true);
        }
        bsp_lcd_set_backlight(true);
    }
}

void bsp_power_off(void) {
    ESP_LOGI(TAG, "Power-Off triggered — cutting display & sending M5PM1 SYS_CMD 0xA1 (shutdown)");
    bsp_lcd_sleep(true);
    // Official M5PM1 (0x6E) SYS_CMD register (0x0C): KEY=0xA (bits 7:4) | CMD=0x1 Power-Off (bits 1:0) => 0xA1
    if (s_dev_pm1) {
        i2c_write_reg(s_dev_pm1, 0x0C, 0xA1);
        vTaskDelay(pdMS_TO_TICKS(150));
    }
    // Fallback (when USB-C keeps 5V rail alive or inside emulator): deep sleep (wake on M5 button GPIO 11 low)
    esp_sleep_enable_ext0_wakeup(BSP_BTN_A, 0);
    esp_deep_sleep_start();
}
