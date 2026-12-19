#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef enum {
    RULER_MODE_MEASURE = 0,
    RULER_MODE_CAL_READY,
    RULER_MODE_CAL_RUNNING,
    RULER_MODE_CAL_DONE,
} ruler_mode_t;

typedef enum {
    MOTION_STILL = 0,
    MOTION_LATERAL,   // Pure translation / sliding (linear accel high, gyro low)
    MOTION_ROTATING,  // Pure rotation / tilting (gyro high, gravity-free linear accel low)
    MOTION_MIXED,     // Combined lateral movement + rotation
} matos_motion_kind_t;

typedef struct {
    ruler_mode_t mode;
    bool zeroing;             // True during 150ms stationary bias & gravity capture
    bool zupt_locked;         // True when stick is stationary (velocity clamped to 0)
    float dist_cm;            // Calibrated signed distance (+ forward, - backward)
    float raw_cm;             // Uncalibrated integrated distance
    float peak_cm;            // Max |dist_cm| since last reset
    float vel_cm_s;           // Instantaneous horizontal speed (cm/s)
    float accel_g;            // Gravity-subtracted horizontal linear accel (g)
    float cal_scale;          // Empirical 100cm calibration multiplier (stored in NVS)
    char status_msg[32];

    // 6-DOF Gyro + Accel Sensor Fusion outputs (shared with Horizon & Ruler debug)
    matos_motion_kind_t motion;
    float fused_pitch_deg;    // Gyro+Accel fused pitch (immune to lateral acceleration)
    float fused_roll_deg;     // Gyro+Accel fused roll (immune to lateral acceleration)
    float heading_deg;        // Tilt-compensated Gyro Compass heading (0..359.9 deg, 0=North/Zero)
    float lin_ax_g;           // Gravity-free linear accel X (lengthwise along stick)
    float lin_ay_g;           // Gravity-free linear accel Y (sideways across stick)
    float lin_az_g;           // Gravity-free linear accel Z (normal to screen)
    float lin_mag_g;          // |a_lin| total gravity-free linear acceleration (g)
    float gyro_mag_dps;       // |omega| bias-corrected total rotational speed (deg/s)
    float gx_dps;
    float gy_dps;
    float gz_dps;
} matos_ruler_state_t;

void matos_ruler_init(void);
void matos_ruler_set_enabled(bool enabled);
void matos_ruler_zero(void);
void matos_ruler_cal_enter(void);
void matos_ruler_cal_action(void);        // M5 short inside calibration (Start -> Stop -> Save)
void matos_ruler_cal_reset_default(void); // Side short inside calibration (Reset to 1.00x)
void matos_ruler_cal_cancel(void);        // Back to measure mode
void matos_ruler_get_state(matos_ruler_state_t *out);
