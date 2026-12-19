#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "bsp_m5sticks3.h"

// "Matty on a Stick": offline virtual pet. Gravity from the IMU, shaking, treats, time of day, small random events.
void matos_matty_init(void);   // Load the saved pet (call once at boot)
void matos_matty_enter(void);  // App opened (applies offline hunger/mood decay, greets)
void matos_matty_leave(void);  // App closed (saves the pet)
void matos_matty_pause(void);  // Display off: silence the speaker (cheap, safe to call every loop)
// Advances the simulation and handles the buttons. Returns true when the user wants to leave the app.
bool matos_matty_step(const bsp_imu_data_t *imu, const bsp_buttons_t *btn, float dt_s);
void matos_matty_render(void);
const char *matos_matty_mood_label(void); // Short mood for the home card ("HAPPY", "HUNGRY", "SLEEPING" ...)
