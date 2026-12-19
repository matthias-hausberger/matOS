#include "matos_games.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_random.h"
#include "nvs.h"

#include "matos_gfx.h"

static const char *NVS_NS = "matos_cfg";
static const char *HI_KEYS[GAME_COUNT] = {"hi_marble", "hi_dodge", "hi_brick"};

static matos_game_id_t s_game = GAME_TILT_MARBLE;
static int s_highscores[GAME_COUNT] = {0, 0, 0};
static int s_score = 0;
static bool s_game_over = false;
static uint32_t s_frame = 0;

// Arena bounds (leaves room for compact HUD top bar & bottom hint pill)
#define ARENA_X 6
#define ARENA_Y 26
#define ARENA_W (BSP_LCD_W - 12)  // 123
#define ARENA_H 186               // y = 26..212

// --- Game 1: Tilt Marble (2D Roll + Pitch Labyrinth Coin Collector) ---
typedef struct {
    float x, y;
    float vx, vy;
    float coin_x, coin_y;
    float time_left;
    float hz_x, hz_y, hz_vx;
} marble_state_t;

// --- Game 2: Gyro Dodge (Space Asteroid Runner) ---
#define MAX_ROCKS 8
typedef struct {
    float x, y, vy;
    int r;
    bool is_star;
    bool active;
} rock_t;

typedef struct {
    float ship_x;
    float spawn_timer;
    float speed_mult;
    float survive_acc;
    rock_t rocks[MAX_ROCKS];
} dodge_state_t;

// --- Game 3: Brick Tilt (Gyro Breakout / Solo Pong) ---
#define BRICK_ROWS 4
#define BRICK_COLS 5
typedef struct {
    float pad_x;
    float bx, by, bvx, bvy;
    int lives;
    int wave;
    uint8_t bricks[BRICK_ROWS][BRICK_COLS];
} brick_state_t;

static marble_state_t s_marble;
static dodge_state_t s_dodge;
static brick_state_t s_brick;

static float rand_range(float lo, float hi) {
    return lo + ((float)(esp_random() & 0xFFFF) / 65535.0f) * (hi - lo);
}

static void save_highscore(matos_game_id_t id, int val) {
    if (val <= s_highscores[id]) return;
    s_highscores[id] = val;
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_i32(h, HI_KEYS[id], val);
        nvs_commit(h);
        nvs_close(h);
    }
}

void matos_games_init(void) {
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) == ESP_OK) {
        for (int i = 0; i < GAME_COUNT; i++) {
            int32_t v = 0;
            if (nvs_get_i32(h, HI_KEYS[i], &v) == ESP_OK && v >= 0) {
                s_highscores[i] = (int)v;
            }
        }
        nvs_close(h);
    }
}

int matos_games_get_highscore(matos_game_id_t id) {
    if (id >= GAME_COUNT) return 0;
    return s_highscores[id];
}

const char *matos_games_name(matos_game_id_t id) {
    switch (id) {
        case GAME_TILT_MARBLE: return "Tilt Marble";
        case GAME_GYRO_DODGE:  return "Gyro Dodge";
        case GAME_BRICK_TILT:  return "Brick Tilt";
        default:               return "Game";
    }
}

const char *matos_games_subtitle(matos_game_id_t id) {
    switch (id) {
        case GAME_TILT_MARBLE: return "Roll+Pitch Coins";
        case GAME_GYRO_DODGE:  return "Space Tilt";
        case GAME_BRICK_TILT:  return "Gyro Breaker";
        default:               return "";
    }
}

static void spawn_marble_coin(void) {
    for (int tries = 0; tries < 10; tries++) {
        float cx = rand_range(ARENA_X + 14, ARENA_X + ARENA_W - 14);
        float cy = rand_range(ARENA_Y + 14, ARENA_Y + ARENA_H - 14);
        // Avoid spawning inside center obstacle bar
        if (fabsf(cy - (ARENA_Y + ARENA_H * 0.5f)) < 16.0f && fabsf(cx - (ARENA_X + ARENA_W * 0.5f)) < 36.0f) {
            continue;
        }
        s_marble.coin_x = cx;
        s_marble.coin_y = cy;
        return;
    }
    s_marble.coin_x = ARENA_X + 24;
    s_marble.coin_y = ARENA_Y + 24;
}

static void reset_bricks_wave(int wave) {
    s_brick.wave = wave;
    for (int r = 0; r < BRICK_ROWS; r++) {
        for (int c = 0; c < BRICK_COLS; c++) {
            s_brick.bricks[r][c] = 1;
        }
    }
    s_brick.bx = ARENA_X + ARENA_W * 0.5f;
    s_brick.by = ARENA_Y + ARENA_H - 36.0f;
    float spd = 88.0f + (wave - 1) * 14.0f;
    s_brick.bvx = (esp_random() & 1) ? spd * 0.65f : -spd * 0.65f;
    s_brick.bvy = -spd;
}

void matos_games_start(matos_game_id_t id) {
    s_game = id;
    s_score = 0;
    s_game_over = false;
    s_frame = 0;

    if (id == GAME_TILT_MARBLE) {
        s_marble.x = ARENA_X + ARENA_W * 0.5f;
        s_marble.y = ARENA_Y + 32.0f;
        s_marble.vx = 0.0f;
        s_marble.vy = 0.0f;
        s_marble.time_left = 30.0f;
        s_marble.hz_x = ARENA_X + ARENA_W * 0.5f;
        s_marble.hz_y = ARENA_Y + ARENA_H * 0.72f;
        s_marble.hz_vx = 52.0f;
        spawn_marble_coin();
    } else if (id == GAME_GYRO_DODGE) {
        s_dodge.ship_x = ARENA_X + ARENA_W * 0.5f;
        s_dodge.spawn_timer = 0.35f;
        s_dodge.speed_mult = 1.0f;
        s_dodge.survive_acc = 0.0f;
        for (int i = 0; i < MAX_ROCKS; i++) s_dodge.rocks[i].active = false;
    } else if (id == GAME_BRICK_TILT) {
        s_brick.pad_x = ARENA_X + ARENA_W * 0.5f;
        s_brick.lives = 3;
        reset_bricks_wave(1);
    }
}

// --- Per-Game Physics Step ---

static void step_marble(const bsp_imu_data_t *imu, float dt) {
    float roll = imu->ok ? imu->roll_deg : 0.0f;
    float pitch = imu->ok ? imu->pitch_deg : 0.0f;
    // Clamp tilt input cleanly
    if (roll > 45.0f) roll = 45.0f;
    if (roll < -45.0f) roll = -45.0f;
    if (pitch > 45.0f) pitch = 45.0f;
    if (pitch < -45.0f) pitch = -45.0f;

    s_marble.vx += roll * 9.5f * dt;
    s_marble.vy += pitch * 9.5f * dt;
    // Gentle rolling drag
    s_marble.vx *= (1.0f - 1.6f * dt);
    s_marble.vy *= (1.0f - 1.6f * dt);

    s_marble.x += s_marble.vx * dt;
    s_marble.y += s_marble.vy * dt;

    // Arena wall bounces
    const float rad = 6.0f;
    if (s_marble.x < ARENA_X + rad) { s_marble.x = ARENA_X + rad; s_marble.vx = -s_marble.vx * 0.55f; }
    if (s_marble.x > ARENA_X + ARENA_W - rad) { s_marble.x = ARENA_X + ARENA_W - rad; s_marble.vx = -s_marble.vx * 0.55f; }
    if (s_marble.y < ARENA_Y + rad) { s_marble.y = ARENA_Y + rad; s_marble.vy = -s_marble.vy * 0.55f; }
    if (s_marble.y > ARENA_Y + ARENA_H - rad) { s_marble.y = ARENA_Y + ARENA_H - rad; s_marble.vy = -s_marble.vy * 0.55f; }

    // Center bumper wall collision
    float bx0 = ARENA_X + ARENA_W * 0.5f - 28.0f;
    float bx1 = ARENA_X + ARENA_W * 0.5f + 28.0f;
    float by0 = ARENA_Y + ARENA_H * 0.5f - 4.0f;
    float by1 = ARENA_Y + ARENA_H * 0.5f + 4.0f;
    if (s_marble.x + rad > bx0 && s_marble.x - rad < bx1 &&
        s_marble.y + rad > by0 && s_marble.y - rad < by1) {
        if (s_marble.y < (by0 + by1) * 0.5f) {
            s_marble.y = by0 - rad;
            s_marble.vy = -fabsf(s_marble.vy) * 0.7f - 15.0f;
        } else {
            s_marble.y = by1 + rad;
            s_marble.vy = fabsf(s_marble.vy) * 0.7f + 15.0f;
        }
    }

    // Moving red hazard orb patrols horizontally
    s_marble.hz_x += s_marble.hz_vx * dt;
    if (s_marble.hz_x < ARENA_X + 12) { s_marble.hz_x = ARENA_X + 12; s_marble.hz_vx = fabsf(s_marble.hz_vx); }
    if (s_marble.hz_x > ARENA_X + ARENA_W - 12) { s_marble.hz_x = ARENA_X + ARENA_W - 12; s_marble.hz_vx = -fabsf(s_marble.hz_vx); }

    float dhx = s_marble.x - s_marble.hz_x;
    float dhy = s_marble.y - s_marble.hz_y;
    if (dhx * dhx + dhy * dhy < 12.0f * 12.0f) {
        // Knockback + time penalty
        s_marble.vx = (dhx >= 0 ? 90.0f : -90.0f);
        s_marble.vy = (dhy >= 0 ? 90.0f : -90.0f);
        s_marble.time_left -= 3.0f;
    }

    // Coin pickup (+1 score, +2.5s bonus time!)
    float dcx = s_marble.x - s_marble.coin_x;
    float dcy = s_marble.y - s_marble.coin_y;
    if (dcx * dcx + dcy * dcy < 12.0f * 12.0f) {
        s_score += 1;
        s_marble.time_left += 2.5f;
        if (s_marble.time_left > 35.0f) s_marble.time_left = 35.0f;
        save_highscore(GAME_TILT_MARBLE, s_score);
        spawn_marble_coin();
    }

    s_marble.time_left -= dt;
    if (s_marble.time_left <= 0.0f) {
        s_marble.time_left = 0.0f;
        s_game_over = true;
        save_highscore(GAME_TILT_MARBLE, s_score);
    }
}

static void step_dodge(const bsp_imu_data_t *imu, float dt) {
    float roll = imu->ok ? imu->roll_deg : 0.0f;
    if (roll > 45.0f) roll = 45.0f;
    if (roll < -45.0f) roll = -45.0f;

    s_dodge.ship_x += roll * 4.4f * dt;
    // No side walls: leaving one edge re-enters at the other
    if (s_dodge.ship_x < ARENA_X) s_dodge.ship_x += ARENA_W;
    if (s_dodge.ship_x > ARENA_X + ARENA_W) s_dodge.ship_x -= ARENA_W;

    s_dodge.speed_mult += dt * 0.035f;
    if (s_dodge.speed_mult > 2.6f) s_dodge.speed_mult = 2.6f;

    s_dodge.survive_acc += dt;
    if (s_dodge.survive_acc >= 0.5f) {
        s_dodge.survive_acc -= 0.5f;
        s_score += 1;
        save_highscore(GAME_GYRO_DODGE, s_score);
    }

    s_dodge.spawn_timer -= dt;
    if (s_dodge.spawn_timer <= 0.0f) {
        s_dodge.spawn_timer = fmaxf(0.26f, 0.72f / s_dodge.speed_mult);
        for (int i = 0; i < MAX_ROCKS; i++) {
            if (!s_dodge.rocks[i].active) {
                s_dodge.rocks[i].active = true;
                s_dodge.rocks[i].x = rand_range(ARENA_X + 10, ARENA_X + ARENA_W - 10);
                s_dodge.rocks[i].y = ARENA_Y + 6.0f;
                s_dodge.rocks[i].is_star = (esp_random() % 5 == 0);
                s_dodge.rocks[i].r = s_dodge.rocks[i].is_star ? 4 : (5 + (esp_random() % 4));
                s_dodge.rocks[i].vy = rand_range(68.0f, 108.0f) * s_dodge.speed_mult;
                break;
            }
        }
    }

    const float ship_y = ARENA_Y + ARENA_H - 18.0f;
    for (int i = 0; i < MAX_ROCKS; i++) {
        rock_t *rk = &s_dodge.rocks[i];
        if (!rk->active) continue;
        rk->y += rk->vy * dt;
        if (rk->y > ARENA_Y + ARENA_H + 10) {
            rk->active = false;
            continue;
        }
        float dx = rk->x - s_dodge.ship_x;
        float dy = rk->y - ship_y;
        float hit_r = rk->r + 6.5f;
        if (dx * dx + dy * dy < hit_r * hit_r) {
            if (rk->is_star) {
                rk->active = false;
                s_score += 5;
                save_highscore(GAME_GYRO_DODGE, s_score);
            } else {
                s_game_over = true;
                save_highscore(GAME_GYRO_DODGE, s_score);
                return;
            }
        }
    }
}

static void step_brick(const bsp_imu_data_t *imu, float dt) {
    float roll = imu->ok ? imu->roll_deg : 0.0f;
    if (roll > 45.0f) roll = 45.0f;
    if (roll < -45.0f) roll = -45.0f;

    const float pad_w = 34.0f;
    const float pad_y = ARENA_Y + ARENA_H - 14.0f;
    s_brick.pad_x += roll * 4.8f * dt;
    if (s_brick.pad_x < ARENA_X + pad_w * 0.5f + 2) s_brick.pad_x = ARENA_X + pad_w * 0.5f + 2;
    if (s_brick.pad_x > ARENA_X + ARENA_W - pad_w * 0.5f - 2) s_brick.pad_x = ARENA_X + ARENA_W - pad_w * 0.5f - 2;

    s_brick.bx += s_brick.bvx * dt;
    s_brick.by += s_brick.bvy * dt;

    // Wall bounces
    if (s_brick.bx < ARENA_X + 4) { s_brick.bx = ARENA_X + 4; s_brick.bvx = fabsf(s_brick.bvx); }
    if (s_brick.bx > ARENA_X + ARENA_W - 4) { s_brick.bx = ARENA_X + ARENA_W - 4; s_brick.bvx = -fabsf(s_brick.bvx); }
    if (s_brick.by < ARENA_Y + 4) { s_brick.by = ARENA_Y + 4; s_brick.bvy = fabsf(s_brick.bvy); }

    // Paddle bounce
    if (s_brick.bvy > 0 && s_brick.by >= pad_y - 5 && s_brick.by <= pad_y + 5 &&
        fabsf(s_brick.bx - s_brick.pad_x) <= pad_w * 0.5f + 4.0f) {
        float offset = (s_brick.bx - s_brick.pad_x) / (pad_w * 0.5f);
        s_brick.bvy = -fabsf(s_brick.bvy) * 1.02f;
        if (s_brick.bvy < -170.0f) s_brick.bvy = -170.0f;
        s_brick.bvx = offset * 105.0f;
        s_brick.by = pad_y - 6.0f;
    }

    // Brick collisions
    int remaining = 0;
    const int bw = 21, bh = 10, gap = 3;
    const int start_x = ARENA_X + 4;
    const int start_y = ARENA_Y + 14;
    for (int r = 0; r < BRICK_ROWS; r++) {
        for (int c = 0; c < BRICK_COLS; c++) {
            if (!s_brick.bricks[r][c]) continue;
            remaining++;
            int rx = start_x + c * (bw + gap);
            int ry = start_y + r * (bh + gap);
            if (s_brick.bx + 4 >= rx && s_brick.bx - 4 <= rx + bw &&
                s_brick.by + 4 >= ry && s_brick.by - 4 <= ry + bh) {
                s_brick.bricks[r][c] = 0;
                remaining--;
                s_brick.bvy = -s_brick.bvy;
                s_score += (BRICK_ROWS - r) * 2;
                save_highscore(GAME_BRICK_TILT, s_score);
                goto bricks_done;
            }
        }
    }
bricks_done:
    if (remaining == 0) {
        reset_bricks_wave(s_brick.wave + 1);
        return;
    }

    // Ball missed bottom
    if (s_brick.by > ARENA_Y + ARENA_H + 6) {
        s_brick.lives--;
        if (s_brick.lives <= 0) {
            s_game_over = true;
            save_highscore(GAME_BRICK_TILT, s_score);
        } else {
            s_brick.bx = s_brick.pad_x;
            s_brick.by = pad_y - 16.0f;
            s_brick.bvy = -95.0f;
            s_brick.bvx = (esp_random() & 1) ? 55.0f : -55.0f;
        }
    }
}

void matos_games_step(const bsp_imu_data_t *imu, const bsp_buttons_t *btn, float dt_s) {
    s_frame++;
    if (s_game_over) {
        if (btn->a_short_press || btn->a_long_press) {
            matos_games_start(s_game);
        }
        return;
    }
    if (dt_s <= 0.0f || dt_s > 0.1f) dt_s = 0.03f;

    switch (s_game) {
        case GAME_TILT_MARBLE: step_marble(imu, dt_s); break;
        case GAME_GYRO_DODGE:  step_dodge(imu, dt_s); break;
        case GAME_BRICK_TILT:  step_brick(imu, dt_s); break;
        default: break;
    }
}

// --- Per-Game Rendering ---

static void draw_game_hud(const char *label, const char *right_info, const bsp_buttons_t *btn) {
    gfx_fill_rect(0, 0, BSP_LCD_W, 22, COL_BG);
    gfx_fill_circle(11, 11, 3, COL_VIOLET);
    gfx_text(18, 7, label, COL_TEXT, 1);

    int rw = (int)strlen(right_info) * 6;
    gfx_text(BSP_LCD_W - 8 - rw, 7, right_info, COL_ORANGE, 1);

    // Arena frame
    gfx_fill_round_rect(ARENA_X, ARENA_Y, ARENA_W, ARENA_H, 10, COL_SURFACE);
    gfx_draw_round_rect(ARENA_X, ARENA_Y, ARENA_W, ARENA_H, 10, COL_BORDER);

    // Compact footer pill
    int fy = BSP_LCD_H - 22;
    gfx_fill_round_rect(6, fy, BSP_LCD_W - 12, 18, 6, COL_SURFACE);
    gfx_draw_round_rect(6, fy, BSP_LCD_W - 12, 18, 6, COL_BORDER);
    if (btn && btn->b_hold_pct > 5) {
        int w = (btn->b_hold_pct * (BSP_LCD_W / 2 - 10)) / 100;
        gfx_fill_round_rect(BSP_LCD_W - 8 - w, fy + 14, w, 3, 1, COL_ORANGE);
    }
    if (s_game_over) {
        gfx_text(12, fy + 5, "Retry", COL_SKY, 1);
    }
    gfx_text(BSP_LCD_W - 42, fy + 5, "Games", COL_ORANGE, 1);
}

static void draw_game_over_overlay(void) {
    gfx_fill_round_rect(14, 72, BSP_LCD_W - 28, 86, 10, COL_CARD);
    gfx_draw_round_rect(14, 72, BSP_LCD_W - 28, 86, 10, COL_ROSE);
    gfx_text_centered(82, "GAME OVER", COL_ROSE, 1);

    char sbuf[20];
    snprintf(sbuf, sizeof(sbuf), "SCORE: %d", s_score);
    gfx_text_centered(102, sbuf, COL_TEXT, 1);
    snprintf(sbuf, sizeof(sbuf), "BEST : %d", s_highscores[s_game]);
    gfx_text_centered(118, sbuf, COL_ORANGE, 1);
    gfx_text_centered(138, "Press to Retry", COL_SKY, 1);
}

void matos_games_render(const bsp_buttons_t *btn) {
    gfx_clear(COL_BG);
    char hud[24];

    if (s_game == GAME_TILT_MARBLE) {
        snprintf(hud, sizeof(hud), "%dpt %ds", s_score, (int)ceilf(s_marble.time_left));
        draw_game_hud("MARBLE", hud, btn);

        // Center obstacle bar
        int bx = ARENA_X + ARENA_W / 2 - 28;
        int by = ARENA_Y + ARENA_H / 2 - 4;
        gfx_fill_round_rect(bx, by, 56, 8, 3, COL_CARD_HI);
        gfx_draw_round_rect(bx, by, 56, 8, 3, COL_BORDER_HI);

        // Pulsing gold coin
        int cr = ((s_frame / 6) & 1) ? 6 : 5;
        gfx_fill_circle((int)s_marble.coin_x, (int)s_marble.coin_y, cr, COL_ORANGE);
        gfx_fill_circle((int)s_marble.coin_x - 1, (int)s_marble.coin_y - 1, 2, COL_TEXT);

        // Moving red hazard orb
        gfx_fill_circle((int)s_marble.hz_x, (int)s_marble.hz_y, 6, COL_RED);
        gfx_draw_circle((int)s_marble.hz_x, (int)s_marble.hz_y, 7, COL_ROSE);

        // Player steel/cyan marble
        gfx_fill_circle((int)s_marble.x, (int)s_marble.y, 6, COL_SKY);
        gfx_fill_circle((int)s_marble.x - 2, (int)s_marble.y - 2, 2, COL_TEXT);
    } else if (s_game == GAME_GYRO_DODGE) {
        snprintf(hud, sizeof(hud), "PTS %d", s_score);
        draw_game_hud("DODGE", hud, btn);

        // Subtle scrolling starfield background
        for (int i = 0; i < 8; i++) {
            int sx = ARENA_X + 10 + ((i * 37) % (ARENA_W - 20));
            int sy = ARENA_Y + 6 + (((i * 29) + (int)(s_frame * 3)) % (ARENA_H - 12));
            gfx_pixel(sx, sy, COL_DIM);
        }

        // Falling asteroids & bonus stars
        for (int i = 0; i < MAX_ROCKS; i++) {
            const rock_t *rk = &s_dodge.rocks[i];
            if (!rk->active) continue;
            if (rk->is_star) {
                gfx_fill_circle((int)rk->x, (int)rk->y, rk->r, COL_GREEN);
                gfx_pixel((int)rk->x, (int)rk->y, COL_TEXT);
            } else {
                gfx_fill_circle((int)rk->x, (int)rk->y, rk->r, COL_ROSE);
                gfx_draw_circle((int)rk->x, (int)rk->y, rk->r, COL_RED);
            }
        }

        // Player spaceship triangle
        int sx = (int)s_dodge.ship_x;
        int sy = ARENA_Y + ARENA_H - 18;
        gfx_line(sx, sy - 8, sx - 8, sy + 6, COL_SKY);
        gfx_line(sx, sy - 8, sx + 8, sy + 6, COL_SKY);
        gfx_hline(sx - 8, sy + 6, 17, COL_SKY);
        gfx_fill_circle(sx, sy, 3, COL_TEXT);
        // Thruster flame flicker
        gfx_fill_circle(sx, sy + 8, ((s_frame & 1) ? 2 : 1), COL_ORANGE);
    } else if (s_game == GAME_BRICK_TILT) {
        snprintf(hud, sizeof(hud), "%d L:%d", s_score, s_brick.lives);
        draw_game_hud("BRICK", hud, btn);

        // Colored brick rows
        uint16_t row_cols[BRICK_ROWS] = {COL_ROSE, COL_ORANGE, COL_SKY, COL_GREEN};
        const int bw = 21, bh = 10, gap = 3;
        const int start_x = ARENA_X + 4;
        const int start_y = ARENA_Y + 14;
        for (int r = 0; r < BRICK_ROWS; r++) {
            for (int c = 0; c < BRICK_COLS; c++) {
                if (!s_brick.bricks[r][c]) continue;
                int rx = start_x + c * (bw + gap);
                int ry = start_y + r * (bh + gap);
                gfx_fill_round_rect(rx, ry, bw, bh, 3, row_cols[r]);
            }
        }

        // Neon paddle
        int px = (int)(s_brick.pad_x - 17.0f);
        int py = ARENA_Y + ARENA_H - 14;
        gfx_fill_round_rect(px, py, 34, 6, 3, COL_TEAL);
        gfx_hline(px + 4, py + 1, 26, COL_TEXT);

        // Glowing ball
        gfx_fill_circle((int)s_brick.bx, (int)s_brick.by, 4, COL_TEXT);
        gfx_draw_circle((int)s_brick.bx, (int)s_brick.by, 4, COL_ORANGE);
    }

    if (s_game_over) {
        draw_game_over_overlay();
    }

    gfx_flush();
}
