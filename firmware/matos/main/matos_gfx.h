#pragma once

#include <stdint.h>
#include "bsp_m5sticks3.h"

// RGB565 helpers (byte-swapped for SPI ST7789 big-endian wire order)
static inline uint16_t gfx_rgb(uint8_t r, uint8_t g, uint8_t b) {
    uint16_t c = ((uint16_t)(r & 0xF8) << 8) | ((uint16_t)(g & 0xFC) << 3) | (b >> 3);
    return (uint16_t)((c >> 8) | (c << 8));
}

// Blend two byte-swapped RGB565 colors (t = 0..255)
uint16_t gfx_blend(uint16_t c0, uint16_t c1, uint8_t t);

// Modern Dark OLED-inspired MatOS Palette
#define COL_BG         gfx_rgb(8, 11, 18)
#define COL_SURFACE    gfx_rgb(16, 22, 34)
#define COL_CARD       gfx_rgb(22, 30, 46)
#define COL_CARD_HI    gfx_rgb(30, 42, 64)
#define COL_BORDER     gfx_rgb(46, 60, 88)
#define COL_BORDER_HI  gfx_rgb(72, 92, 130)

#define COL_TEXT       gfx_rgb(242, 246, 252)
#define COL_MUTED      gfx_rgb(134, 152, 180)
#define COL_DIM        gfx_rgb(76, 90, 114)

#define COL_ORANGE     gfx_rgb(255, 114, 32)
#define COL_ORANGE_DK  gfx_rgb(92, 38, 12)
#define COL_GREEN      gfx_rgb(52, 211, 153)
#define COL_GREEN_DK   gfx_rgb(16, 74, 56)
#define COL_SKY        gfx_rgb(56, 189, 248)
#define COL_SKY_DK     gfx_rgb(18, 62, 92)
#define COL_ROSE       gfx_rgb(251, 113, 133)
#define COL_ROSE_DK    gfx_rgb(92, 24, 38)
#define COL_VIOLET     gfx_rgb(167, 139, 250)
#define COL_VIOLET_DK  gfx_rgb(56, 42, 96)
#define COL_TEAL       gfx_rgb(45, 212, 191)
#define COL_TEAL_DK    gfx_rgb(16, 68, 66)
#define COL_RED        gfx_rgb(248, 113, 113)

void gfx_init(void);
void gfx_set_rotation(int deg); // 0, 90, or 270
int gfx_width(void);
int gfx_height(void);
void gfx_clear(uint16_t color);
void gfx_pixel(int x, int y, uint16_t color);
void gfx_fill_rect(int x, int y, int w, int h, uint16_t color);
void gfx_draw_rect(int x, int y, int w, int h, uint16_t color);
void gfx_fill_round_rect(int x, int y, int w, int h, int r, uint16_t color);
void gfx_draw_round_rect(int x, int y, int w, int h, int r, uint16_t color);
void gfx_fill_grad_v(int x, int y, int w, int h, uint16_t top, uint16_t bot);
void gfx_hline(int x, int y, int w, uint16_t color);
void gfx_vline(int x, int y, int h, uint16_t color);
void gfx_line(int x0, int y0, int x1, int y1, uint16_t color);
void gfx_fill_circle(int cx, int cy, int r, uint16_t color);
void gfx_draw_circle(int cx, int cy, int r, uint16_t color);
void gfx_draw_ring(int cx, int cy, int r, int thickness, int pct, uint16_t fg, uint16_t bg);
void gfx_text(int x, int y, const char *str, uint16_t fg, int scale);
// Scale-1 text in a turned frame. o = screen position of the text's top-left corner, r = screen direction of the reading
// direction, d = screen direction of "down" (axis-aligned unit vectors, e.g. r=(0,1) d=(-1,0) for text running downward).
void gfx_text_rot(int ox, int oy, int rx, int ry, int dx, int dy, const char *str, uint16_t fg);
void gfx_text_centered(int y, const char *str, uint16_t fg, int scale);
void gfx_text_centered_in(int x, int w, int y, const char *str, uint16_t fg, int scale);
void gfx_flush(void);
