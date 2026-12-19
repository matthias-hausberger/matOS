#include "matos_ruler.h"

#include <math.h>
#include <stdio.h>
#include <string.h>
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs.h"

#include "bsp_m5sticks3.h"

static const char *TAG = "matos_ruler";
static const char *NVS_NS = "matos_cfg";
static const char *NVS_KEY_CAL = "ruler_cal_x1k"; // int32: cal_scale * 1000

static volatile bool s_enabled = false;
static volatile bool s_zero_req = false;
static bool s_started = false;

static matos_ruler_state_t s_st = {
    .mode = RULER_MODE_MEASURE,
    .zeroing = false,
    .zupt_locked = true,
    .dist_cm = 0.0f,
    .raw_cm = 0.0f,
    .peak_cm = 0.0f,
    .vel_cm_s = 0.0f,
    .accel_g = 0.0f,
    .cal_scale = 1.0f,
    .status_msg = "Ready",
    .motion = MOTION_STILL,
};

static int64_t s_cal_done_until_us = 0;

static void load_cal_from_nvs(void) {
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) == ESP_OK) {
        int32_t v = 1000;
        if (nvs_get_i32(h, NVS_KEY_CAL, &v) == ESP_OK && v >= 150 && v <= 6000) {
            s_st.cal_scale = v / 1000.0f;
            ESP_LOGI(TAG, "Loaded ruler calibration scale: %.3fx", s_st.cal_scale);
        }
        nvs_close(h);
    }
}

static void save_cal_to_nvs(float scale) {
    if (scale < 0.15f) scale = 0.15f;
    if (scale > 6.0f) scale = 6.0f;
    s_st.cal_scale = scale;
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_i32(h, NVS_KEY_CAL, (int32_t)lroundf(scale * 1000.0f));
        nvs_commit(h);
        nvs_close(h);
        ESP_LOGI(TAG, "Saved ruler calibration scale to NVS: %.3fx", scale);
    }
}

static void ruler_task(void *arg) {
    // 6-DOF body-frame unit gravity vector estimate + true resting gravity magnitude
    float grav_x = 0.0f, grav_y = 0.0f, grav_z = 1.0f;
    float g_mag = 1.0f;
    float base_gx = 0.0f, base_gy = 0.0f, base_gz = 0.0f;
    float heading_deg = 0.0f;

    // 2D horizontal plane integration (works whether sliding lengthwise X OR sideways Y!)
    float vx_mps = 0.0f, vy_mps = 0.0f;
    float prev_ax_mps2 = 0.0f, prev_ay_mps2 = 0.0f;
    float pos_x_cm = 0.0f, pos_y_cm = 0.0f;
    float slide_ux = 0.0f, slide_uy = 0.0f;
    bool slide_axis_locked = false;

    int still_ticks = 20;
    int64_t last_us = esp_timer_get_time();

    while (true) {
        if (!s_enabled) {
            vTaskDelay(pdMS_TO_TICKS(100));
            last_us = esp_timer_get_time();
            continue;
        }

        // Auto-return from CAL_DONE banner after 2.2s
        if (s_st.mode == RULER_MODE_CAL_DONE && esp_timer_get_time() > s_cal_done_until_us) {
            s_st.mode = RULER_MODE_MEASURE;
            snprintf(s_st.status_msg, sizeof(s_st.status_msg), "Ready");
        }

        // Stationary 150ms baseline capture on Zero/Reset (captures resting gravity vector + gyro bias)
        if (s_zero_req) {
            s_zero_req = false;
            s_st.zeroing = true;
            snprintf(s_st.status_msg, sizeof(s_st.status_msg), "Zeroing...");
            double sum_ax = 0, sum_ay = 0, sum_az = 0;
            double sum_gx = 0, sum_gy = 0, sum_gz = 0;
            int count = 0;
            for (int i = 0; i < 30; i++) {
                bsp_imu_data_t sample;
                bsp_read_imu(&sample);
                if (sample.ok) {
                    sum_ax += sample.ax_g;
                    sum_ay += sample.ay_g;
                    sum_az += sample.az_g;
                    sum_gx += sample.gx_dps;
                    sum_gy += sample.gy_dps;
                    sum_gz += sample.gz_dps;
                    count++;
                }
                vTaskDelay(pdMS_TO_TICKS(5));
            }
            if (count > 0) {
                float ax0 = (float)(sum_ax / count);
                float ay0 = (float)(sum_ay / count);
                float az0 = (float)(sum_az / count);
                float nrm = sqrtf(ax0 * ax0 + ay0 * ay0 + az0 * az0);
                if (nrm > 0.5f) {
                    g_mag = nrm;
                    grav_x = ax0 / nrm;
                    grav_y = ay0 / nrm;
                    grav_z = az0 / nrm;
                }
                base_gx = (float)(sum_gx / count);
                base_gy = (float)(sum_gy / count);
                base_gz = (float)(sum_gz / count);
            }
            vx_mps = 0.0f;
            vy_mps = 0.0f;
            prev_ax_mps2 = 0.0f;
            prev_ay_mps2 = 0.0f;
            pos_x_cm = 0.0f;
            pos_y_cm = 0.0f;
            heading_deg = 0.0f;
            slide_ux = 0.0f;
            slide_uy = 0.0f;
            slide_axis_locked = false;
            still_ticks = 20;

            s_st.dist_cm = 0.0f;
            s_st.raw_cm = 0.0f;
            s_st.peak_cm = 0.0f;
            s_st.vel_cm_s = 0.0f;
            s_st.accel_g = 0.0f;
            s_st.zupt_locked = true;
            s_st.zeroing = false;
            s_st.motion = MOTION_STILL;
            if (s_st.mode == RULER_MODE_CAL_RUNNING) {
                snprintf(s_st.status_msg, sizeof(s_st.status_msg), "Slide 100cm!");
            } else if (s_st.mode == RULER_MODE_MEASURE) {
                snprintf(s_st.status_msg, sizeof(s_st.status_msg), "Slide stick");
            }
            last_us = esp_timer_get_time();
            continue;
        }

        // High-rate 200 Hz BMI270 6-DOF Gyro+Accel Complementary Filter
        bsp_imu_data_t imu;
        bsp_read_imu(&imu);
        int64_t now_us = esp_timer_get_time();
        float dt = (float)(now_us - last_us) * 1e-6f;
        last_us = now_us;
        if (dt <= 0.0f || dt > 0.05f) dt = 0.005f;

        if (imu.ok) {
            // 1. Bias-corrected gyroscope angular rates (deg/s & rad/s)
            float gx_dps = imu.gx_dps - base_gx;
            float gy_dps = imu.gy_dps - base_gy;
            float gz_dps = imu.gz_dps - base_gz;
            float gyro_mag = sqrtf(gx_dps * gx_dps + gy_dps * gy_dps + gz_dps * gz_dps);

            const float DEG2RAD = 0.0174532925f;
            float wx = gx_dps * DEG2RAD;
            float wy = gy_dps * DEG2RAD;
            float wz = gz_dps * DEG2RAD;

            // 2. Exact rigid-body gravity rotation via Gyro: dg/dt = -omega x g
            float dgx = (wz * grav_y - wy * grav_z) * dt;
            float dgy = (wx * grav_z - wz * grav_x) * dt;
            float dgz = (wy * grav_x - wx * grav_y) * dt;
            grav_x += dgx;
            grav_y += dgy;
            grav_z += dgz;

            // 3. Conditional Accelerometer correction (strong when near 1g, near-zero during lateral acceleration!)
            float acc_norm = sqrtf(imu.ax_g * imu.ax_g + imu.ay_g * imu.ay_g + imu.az_g * imu.az_g);
            if (acc_norm > 0.5f) {
                float dev_g = fabsf(acc_norm - g_mag);
                // Trust accelerometer to kill gyro drift when near 1g; trust gyro during rapid lateral moves!
                float alpha = (dev_g < 0.06f && gyro_mag < 25.0f) ? 0.035f
                            : (dev_g < 0.14f) ? 0.012f
                            : 0.0015f;
                float ax_u = imu.ax_g / acc_norm;
                float ay_u = imu.ay_g / acc_norm;
                float az_u = imu.az_g / acc_norm;
                grav_x = grav_x * (1.0f - alpha) + ax_u * alpha;
                grav_y = grav_y * (1.0f - alpha) + ay_u * alpha;
                grav_z = grav_z * (1.0f - alpha) + az_u * alpha;
            }

            // Re-normalize gravity unit vector
            float gn = sqrtf(grav_x * grav_x + grav_y * grav_y + grav_z * grav_z);
            if (gn > 0.1f) {
                grav_x /= gn;
                grav_y /= gn;
                grav_z /= gn;
            }

            // 4. True 3D Gravity-Free Linear Acceleration: a_lin = a_raw - g_mag * g_est
            float lin_x = imu.ax_g - g_mag * grav_x;
            float lin_y = imu.ay_g - g_mag * grav_y;
            float lin_z = imu.az_g - g_mag * grav_z;
            float lin_mag = sqrtf(lin_x * lin_x + lin_y * lin_y + lin_z * lin_z);

            // Project linear acceleration onto the horizontal plane perpendicular to gravity (kills vertical bump leakage!)
            float lin_dot_g = lin_x * grav_x + lin_y * grav_y + lin_z * grav_z;
            float hx = lin_x - lin_dot_g * grav_x;
            float hy = lin_y - lin_dot_g * grav_y;
            float horiz_mag = sqrtf(hx * hx + hy * hy);

            // Fused Pitch & Roll (using screen-aligned M5StickS3 axes: +Y left -> negate for roll)
            float fused_pitch = atan2f(-grav_x, sqrtf(grav_y * grav_y + grav_z * grav_z)) * 57.29578f;
            float fused_roll  = atan2f(-grav_y, grav_z) * 57.29578f;

            // 5. Clear 4-Way Motion Classifier (Lateral vs Rotation vs Mixed vs Still)
            matos_motion_kind_t motion = MOTION_STILL;
            bool high_lin = (lin_mag >= 0.045f);
            bool high_rot = (gyro_mag >= 22.0f);
            if (high_lin && high_rot) {
                // Distinguish mostly-rotating from mostly-sliding
                if (gyro_mag >= 35.0f && horiz_mag < 0.085f) {
                    motion = MOTION_ROTATING;
                } else {
                    motion = MOTION_MIXED;
                }
            } else if (high_lin) {
                motion = MOTION_LATERAL;
            } else if (high_rot) {
                motion = MOTION_ROTATING;
            } else {
                motion = MOTION_STILL;
            }

            // Tilt-compensated Gyro Compass Heading (project omega onto world-vertical gravity vector!)
            // Negate so clockwise turn looking from above increases compass heading 0 -> 90 (E) -> 180 (S) -> 270 (W)
            float yaw_dps = -(gx_dps * grav_x + gy_dps * grav_y + gz_dps * grav_z);
            if (fabsf(yaw_dps) > 1.2f) {
                heading_deg += yaw_dps * dt;
                while (heading_deg >= 360.0f) heading_deg -= 360.0f;
                while (heading_deg < 0.0f) heading_deg += 360.0f;
            }

            // Publish 6-DOF fusion telemetry for Horizon & Ruler UI
            s_st.motion = motion;
            s_st.fused_pitch_deg = fused_pitch;
            s_st.fused_roll_deg = fused_roll;
            s_st.heading_deg = heading_deg;
            s_st.lin_ax_g = lin_x;
            s_st.lin_ay_g = lin_y;
            s_st.lin_az_g = lin_z;
            s_st.lin_mag_g = lin_mag;
            s_st.gyro_mag_dps = gyro_mag;
            s_st.gx_dps = gx_dps;
            s_st.gy_dps = gy_dps;
            s_st.gz_dps = gz_dps;
            s_st.accel_g = horiz_mag;

            // 6. Ruler Distance Integration (2D Auto-Axis Horizontal Integration + Clean ZUPT)
            bool pure_rotation = (motion == MOTION_ROTATING);
            bool is_still = (horiz_mag < 0.024f) && (gyro_mag < 16.0f);

            if (pure_rotation) {
                // Pure tilting/spinning in place: suppress velocity so rotating never invents phantom centimeters!
                vx_mps = 0.0f;
                vy_mps = 0.0f;
                prev_ax_mps2 = 0.0f;
                prev_ay_mps2 = 0.0f;
                still_ticks = 12;
                s_st.zupt_locked = true;
                if (s_st.mode == RULER_MODE_MEASURE) {
                    snprintf(s_st.status_msg, sizeof(s_st.status_msg), "Rotating");
                }
            } else if (is_still) {
                if (still_ticks < 40) still_ticks++;
                // ZUPT: lock velocity to 0 after ~60ms stationary to eliminate integration drift
                if (still_ticks >= 12) {
                    vx_mps = 0.0f;
                    vy_mps = 0.0f;
                    prev_ax_mps2 = 0.0f;
                    prev_ay_mps2 = 0.0f;
                    s_st.zupt_locked = true;
                    // Gently adapt residual gyro bias & resting g_mag while completely stationary
                    base_gx = base_gx * 0.996f + imu.gx_dps * 0.004f;
                    base_gy = base_gy * 0.996f + imu.gy_dps * 0.004f;
                    base_gz = base_gz * 0.996f + imu.gz_dps * 0.004f;
                    if (acc_norm > 0.85f && acc_norm < 1.15f) {
                        g_mag = g_mag * 0.996f + acc_norm * 0.004f;
                    }
                    if (s_st.mode == RULER_MODE_MEASURE) {
                        snprintf(s_st.status_msg, sizeof(s_st.status_msg), "Still");
                    }
                }
            } else {
                still_ticks = 0;
                s_st.zupt_locked = false;
                if (s_st.mode == RULER_MODE_MEASURE) {
                    snprintf(s_st.status_msg, sizeof(s_st.status_msg), "Sliding");
                }

                // Soft deadband around noise floor (keeps real hand motion responsive!)
                float ax_clean = (fabsf(hx) < 0.016f) ? 0.0f : hx;
                float ay_clean = (fabsf(hy) < 0.016f) ? 0.0f : hy;

                float ax_mps2 = ax_clean * 9.80665f;
                float ay_mps2 = ay_clean * 9.80665f;

                // Trapezoidal double integration in 2D horizontal plane
                float vx_next = vx_mps + 0.5f * (prev_ax_mps2 + ax_mps2) * dt;
                float vy_next = vy_mps + 0.5f * (prev_ay_mps2 + ay_mps2) * dt;
                pos_x_cm += 0.5f * (vx_mps + vx_next) * dt * 100.0f;
                pos_y_cm += 0.5f * (vy_mps + vy_next) * dt * 100.0f;
                vx_mps = vx_next;
                vy_mps = vy_next;
                prev_ax_mps2 = ax_mps2;
                prev_ay_mps2 = ay_mps2;
            }

            // Project 2D displacement onto primary slide direction for clean bidirectional (+/-) cm readout
            float disp_2d = sqrtf(pos_x_cm * pos_x_cm + pos_y_cm * pos_y_cm);
            if (!slide_axis_locked && disp_2d >= 0.8f) {
                slide_ux = pos_x_cm / disp_2d;
                slide_uy = pos_y_cm / disp_2d;
                slide_axis_locked = true;
            }
            float raw_cm = slide_axis_locked ? (pos_x_cm * slide_ux + pos_y_cm * slide_uy) : disp_2d;
            float speed_cm_s = slide_axis_locked
                                   ? ((vx_mps * slide_ux + vy_mps * slide_uy) * 100.0f)
                                   : (sqrtf(vx_mps * vx_mps + vy_mps * vy_mps) * 100.0f);

            s_st.raw_cm = raw_cm;
            s_st.dist_cm = raw_cm * s_st.cal_scale;
            s_st.vel_cm_s = speed_cm_s * s_st.cal_scale;
            float abs_d = fabsf(s_st.dist_cm);
            if (abs_d > s_st.peak_cm) s_st.peak_cm = abs_d;
        }

        vTaskDelay(pdMS_TO_TICKS(5)); // 200 Hz
    }
}

void matos_ruler_init(void) {
    load_cal_from_nvs();
    if (!s_started) {
        s_started = true;
        xTaskCreate(ruler_task, "matos_ruler", 4096, NULL, 6, NULL);
    }
}

void matos_ruler_set_enabled(bool enabled) {
    if (enabled && !s_enabled) {
        s_st.mode = RULER_MODE_MEASURE;
        s_zero_req = true;
    }
    s_enabled = enabled;
}

void matos_ruler_zero(void) {
    s_zero_req = true;
}

void matos_ruler_cal_enter(void) {
    s_st.mode = RULER_MODE_CAL_READY;
    s_zero_req = true;
    snprintf(s_st.status_msg, sizeof(s_st.status_msg), "Put at 0cm");
}

void matos_ruler_cal_action(void) {
    if (s_st.mode == RULER_MODE_CAL_READY) {
        s_st.mode = RULER_MODE_CAL_RUNNING;
        s_zero_req = true;
        snprintf(s_st.status_msg, sizeof(s_st.status_msg), "Slide 100cm!");
    } else if (s_st.mode == RULER_MODE_CAL_RUNNING) {
        float measured_raw = fabsf(s_st.raw_cm);
        if (measured_raw < 5.0f) {
            s_st.mode = RULER_MODE_CAL_READY;
            snprintf(s_st.status_msg, sizeof(s_st.status_msg), "Too short (<5cm)");
        } else {
            float new_scale = 100.0f / measured_raw;
            save_cal_to_nvs(new_scale);
            s_st.mode = RULER_MODE_CAL_DONE;
            s_cal_done_until_us = esp_timer_get_time() + 2200000LL;
            snprintf(s_st.status_msg, sizeof(s_st.status_msg), "Saved x%.2f!", s_st.cal_scale);
        }
    } else if (s_st.mode == RULER_MODE_CAL_DONE) {
        s_st.mode = RULER_MODE_MEASURE;
        snprintf(s_st.status_msg, sizeof(s_st.status_msg), "Ready");
    }
}

void matos_ruler_cal_reset_default(void) {
    save_cal_to_nvs(1.0f);
    s_st.mode = RULER_MODE_CAL_DONE;
    s_cal_done_until_us = esp_timer_get_time() + 1800000LL;
    snprintf(s_st.status_msg, sizeof(s_st.status_msg), "Reset x1.00");
}

void matos_ruler_cal_cancel(void) {
    s_st.mode = RULER_MODE_MEASURE;
    snprintf(s_st.status_msg, sizeof(s_st.status_msg), "Ready");
}

void matos_ruler_get_state(matos_ruler_state_t *out) {
    *out = s_st;
}
