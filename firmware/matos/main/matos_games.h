#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "bsp_m5sticks3.h"

typedef enum {
    GAME_TILT_MARBLE = 0,
    GAME_GYRO_DODGE,
    GAME_BRICK_TILT,
    GAME_COUNT,
} matos_game_id_t;

void matos_games_init(void);
void matos_games_start(matos_game_id_t id);
void matos_games_step(const bsp_imu_data_t *imu, const bsp_buttons_t *btn, float dt_s);
void matos_games_render(const bsp_buttons_t *btn);
int matos_games_get_highscore(matos_game_id_t id);
const char *matos_games_name(matos_game_id_t id);
const char *matos_games_subtitle(matos_game_id_t id);
