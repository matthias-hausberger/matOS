#include "matos_gfx.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>
#include "esp_heap_caps.h"

static uint16_t *s_fb = NULL;
static int s_rot = 0; // 0 = Portrait (135x240), 90 / 270 = Landscape (240x135)

uint16_t gfx_blend(uint16_t c0, uint16_t c1, uint8_t t) {
    uint16_t a = (uint16_t)((c0 >> 8) | (c0 << 8));
    uint16_t b = (uint16_t)((c1 >> 8) | (c1 << 8));
    int r0 = (a >> 11) & 0x1F, g0 = (a >> 5) & 0x3F, b0 = a & 0x1F;
    int r1 = (b >> 11) & 0x1F, g1 = (b >> 5) & 0x3F, b1 = b & 0x1F;
    int r = r0 + (((r1 - r0) * t) >> 8);
    int g = g0 + (((g1 - g0) * t) >> 8);
    int bl = b0 + (((b1 - b0) * t) >> 8);
    uint16_t out = (uint16_t)((r << 11) | (g << 5) | bl);
    return (uint16_t)((out >> 8) | (out << 8));
}

// Compact 5x7 ASCII bitmap font (32..126)
static const uint8_t FONT5X7[][5] = {
    {0x00,0x00,0x00,0x00,0x00}, // ' '
    {0x00,0x00,0x5F,0x00,0x00}, // '!'
    {0x00,0x07,0x00,0x07,0x00}, // '"'
    {0x14,0x7F,0x14,0x7F,0x14}, // '#'
    {0x24,0x2A,0x7F,0x2A,0x12}, // '$'
    {0x23,0x13,0x08,0x64,0x62}, // '%'
    {0x36,0x49,0x55,0x22,0x50}, // '&'
    {0x00,0x05,0x03,0x00,0x00}, // '''
    {0x00,0x1C,0x22,0x41,0x00}, // '('
    {0x00,0x41,0x22,0x1C,0x00}, // ')'
    {0x14,0x08,0x3E,0x08,0x14}, // '*'
    {0x08,0x08,0x3E,0x08,0x08}, // '+'
    {0x00,0x50,0x30,0x00,0x00}, // ','
    {0x08,0x08,0x08,0x08,0x08}, // '-'
    {0x00,0x60,0x60,0x00,0x00}, // '.'
    {0x20,0x10,0x08,0x04,0x02}, // '/'
    {0x3E,0x51,0x49,0x45,0x3E}, // '0'
    {0x00,0x42,0x7F,0x40,0x00}, // '1'
    {0x42,0x61,0x51,0x49,0x46}, // '2'
    {0x21,0x41,0x45,0x4B,0x31}, // '3'
    {0x18,0x14,0x12,0x7F,0x10}, // '4'
    {0x27,0x45,0x45,0x45,0x39}, // '5'
    {0x3C,0x4A,0x49,0x49,0x30}, // '6'
    {0x01,0x71,0x09,0x05,0x03}, // '7'
    {0x36,0x49,0x49,0x49,0x36}, // '8'
    {0x06,0x49,0x49,0x29,0x1E}, // '9'
    {0x00,0x36,0x36,0x00,0x00}, // ':'
    {0x00,0x56,0x36,0x00,0x00}, // ';'
    {0x08,0x14,0x22,0x41,0x00}, // '<'
    {0x14,0x14,0x14,0x14,0x14}, // '='
    {0x00,0x41,0x22,0x14,0x08}, // '>'
    {0x02,0x01,0x51,0x09,0x06}, // '?'
    {0x32,0x49,0x79,0x41,0x3E}, // '@'
    {0x7E,0x11,0x11,0x11,0x7E}, // 'A'
    {0x7F,0x49,0x49,0x49,0x36}, // 'B'
    {0x3E,0x41,0x41,0x41,0x22}, // 'C'
    {0x7F,0x41,0x41,0x22,0x1C}, // 'D'
    {0x7F,0x49,0x49,0x49,0x41}, // 'E'
    {0x7F,0x09,0x09,0x09,0x01}, // 'F'
    {0x3E,0x41,0x49,0x49,0x7A}, // 'G'
    {0x7F,0x08,0x08,0x08,0x7F}, // 'H'
    {0x00,0x41,0x7F,0x41,0x00}, // 'I'
    {0x20,0x40,0x41,0x3F,0x01}, // 'J'
    {0x7F,0x08,0x14,0x22,0x41}, // 'K'
    {0x7F,0x40,0x40,0x40,0x40}, // 'L'
    {0x7F,0x02,0x0C,0x02,0x7F}, // 'M'
    {0x7F,0x04,0x08,0x10,0x7F}, // 'N'
    {0x3E,0x41,0x41,0x41,0x3E}, // 'O'
    {0x7F,0x09,0x09,0x09,0x06}, // 'P'
    {0x3E,0x41,0x51,0x21,0x5E}, // 'Q'
    {0x7F,0x09,0x19,0x29,0x46}, // 'R'
    {0x46,0x49,0x49,0x49,0x31}, // 'S'
    {0x01,0x01,0x7F,0x01,0x01}, // 'T'
    {0x3F,0x40,0x40,0x40,0x3F}, // 'U'
    {0x1F,0x20,0x40,0x20,0x1F}, // 'V'
    {0x3F,0x40,0x38,0x40,0x3F}, // 'W'
    {0x63,0x14,0x08,0x14,0x63}, // 'X'
    {0x07,0x08,0x70,0x08,0x07}, // 'Y'
    {0x61,0x51,0x49,0x45,0x43}, // 'Z'
    {0x00,0x7F,0x41,0x41,0x00}, // '['
    {0x02,0x04,0x08,0x10,0x20}, // '\'
    {0x00,0x41,0x41,0x7F,0x00}, // ']'
    {0x04,0x02,0x01,0x02,0x04}, // '^'
    {0x40,0x40,0x40,0x40,0x40}, // '_'
    {0x00,0x01,0x02,0x04,0x00}, // '`'
    {0x20,0x54,0x54,0x54,0x78}, // 'a'
    {0x7F,0x48,0x44,0x44,0x38}, // 'b'
    {0x38,0x44,0x44,0x44,0x20}, // 'c'
    {0x38,0x44,0x44,0x48,0x7F}, // 'd'
    {0x38,0x54,0x54,0x54,0x18}, // 'e'
    {0x08,0x7E,0x09,0x01,0x02}, // 'f'
    {0x0C,0x52,0x52,0x52,0x3E}, // 'g'
    {0x7F,0x08,0x04,0x04,0x78}, // 'h'
    {0x00,0x44,0x7D,0x40,0x00}, // 'i'
    {0x20,0x40,0x44,0x3D,0x00}, // 'j'
    {0x7F,0x10,0x28,0x44,0x00}, // 'k'
    {0x00,0x41,0x7F,0x40,0x00}, // 'l'
    {0x7C,0x04,0x18,0x04,0x78}, // 'm'
    {0x7C,0x08,0x04,0x04,0x78}, // 'n'
    {0x38,0x44,0x44,0x44,0x38}, // 'o'
    {0x7C,0x14,0x14,0x14,0x08}, // 'p'
    {0x08,0x14,0x14,0x18,0x7C}, // 'q'
    {0x7C,0x08,0x04,0x04,0x08}, // 'r'
    {0x48,0x54,0x54,0x54,0x20}, // 's'
    {0x04,0x3F,0x44,0x40,0x20}, // 't'
    {0x3C,0x40,0x40,0x20,0x7C}, // 'u'
    {0x1C,0x20,0x40,0x20,0x1C}, // 'v'
    {0x3C,0x40,0x30,0x40,0x3C}, // 'w'
    {0x44,0x28,0x10,0x28,0x44}, // 'x'
    {0x0C,0x50,0x50,0x50,0x3C}, // 'y'
    {0x44,0x64,0x54,0x4C,0x44}, // 'z'
    {0x00,0x08,0x36,0x41,0x00}, // '{'
    {0x00,0x00,0x7F,0x00,0x00}, // '|'
    {0x00,0x41,0x36,0x08,0x00}, // '}'
    {0x08,0x04,0x08,0x10,0x08}, // '~'
};

void gfx_init(void) {
    if (!s_fb) {
        // Must stay in internal DMA memory: a PSRAM framebuffer made the SPI transfer update only the upper half of the screen.
        s_fb = heap_caps_malloc(BSP_LCD_W * BSP_LCD_H * sizeof(uint16_t), MALLOC_CAP_DMA);
    }
    gfx_clear(COL_BG);
}

void gfx_set_rotation(int deg) {
    if (deg == 90 || deg == 270) {
        s_rot = deg;
    } else {
        s_rot = 0;
    }
}

int gfx_width(void) {
    return (s_rot == 90 || s_rot == 270) ? BSP_LCD_H : BSP_LCD_W;
}

int gfx_height(void) {
    return (s_rot == 90 || s_rot == 270) ? BSP_LCD_W : BSP_LCD_H;
}

void gfx_clear(uint16_t color) {
    if (!s_fb) return;
    for (int i = 0; i < BSP_LCD_W * BSP_LCD_H; i++) {
        s_fb[i] = color;
    }
}

void gfx_pixel(int x, int y, uint16_t color) {
    if (!s_fb) return;
    int px, py;
    if (s_rot == 90) {
        if (x < 0 || x >= BSP_LCD_H || y < 0 || y >= BSP_LCD_W) return;
        px = BSP_LCD_W - 1 - y;
        py = x;
    } else if (s_rot == 270) {
        if (x < 0 || x >= BSP_LCD_H || y < 0 || y >= BSP_LCD_W) return;
        px = y;
        py = BSP_LCD_H - 1 - x;
    } else {
        if (x < 0 || x >= BSP_LCD_W || y < 0 || y >= BSP_LCD_H) return;
        px = x;
        py = y;
    }
    s_fb[py * BSP_LCD_W + px] = color;
}

void gfx_fill_rect(int x, int y, int w, int h, uint16_t color) {
    if (!s_fb || w <= 0 || h <= 0) return;
    if (s_rot == 0) {
        int x0 = x < 0 ? 0 : x;
        int y0 = y < 0 ? 0 : y;
        int x1 = (x + w) > BSP_LCD_W ? BSP_LCD_W : (x + w);
        int y1 = (y + h) > BSP_LCD_H ? BSP_LCD_H : (y + h);
        for (int py = y0; py < y1; py++) {
            uint16_t *row = &s_fb[py * BSP_LCD_W];
            for (int px = x0; px < x1; px++) {
                row[px] = color;
            }
        }
    } else {
        for (int dy = 0; dy < h; dy++) {
            for (int dx = 0; dx < w; dx++) {
                gfx_pixel(x + dx, y + dy, color);
            }
        }
    }
}

void gfx_draw_rect(int x, int y, int w, int h, uint16_t color) {
    gfx_fill_rect(x, y, w, 1, color);
    gfx_fill_rect(x, y + h - 1, w, 1, color);
    gfx_fill_rect(x, y, 1, h, color);
    gfx_fill_rect(x + w - 1, y, 1, h, color);
}

void gfx_hline(int x, int y, int w, uint16_t color) {
    gfx_fill_rect(x, y, w, 1, color);
}

void gfx_vline(int x, int y, int h, uint16_t color) {
    gfx_fill_rect(x, y, 1, h, color);
}

void gfx_line(int x0, int y0, int x1, int y1, uint16_t color) {
    int dx = abs(x1 - x0), sx = x0 < x1 ? 1 : -1;
    int dy = -abs(y1 - y0), sy = y0 < y1 ? 1 : -1;
    int err = dx + dy;
    while (1) {
        gfx_pixel(x0, y0, color);
        if (x0 == x1 && y0 == y1) break;
        int e2 = 2 * err;
        if (e2 >= dy) { err += dy; x0 += sx; }
        if (e2 <= dx) { err += dx; y0 += sy; }
    }
}

void gfx_fill_grad_v(int x, int y, int w, int h, uint16_t top, uint16_t bot) {
    if (w <= 0 || h <= 0) return;
    int r = 10;
    for (int row = 0; row < h; row++) {
        uint8_t t = (h > 1) ? (uint8_t)((row * 255) / (h - 1)) : 0;
        int inset = 0;
        if (row < r) {
            int cy = r - 1 - row;
            int dx = (int)sqrtf((float)(r * r - cy * cy));
            inset = r - dx;
        }
        gfx_hline(x + inset, y + row, w - 2 * inset, gfx_blend(top, bot, t));
    }
}

void gfx_fill_round_rect(int x, int y, int w, int h, int r, uint16_t color) {
    if (w <= 0 || h <= 0) return;
    if (r < 0) r = 0;
    if (r * 2 > w) r = w / 2;
    if (r * 2 > h) r = h / 2;
    if (r == 0) {
        gfx_fill_rect(x, y, w, h, color);
        return;
    }
    // Center body
    gfx_fill_rect(x, y + r, w, h - 2 * r, color);
    // Top and bottom rounded caps
    for (int dy = 0; dy < r; dy++) {
        int cy = r - 1 - dy;
        int dx = (int)sqrtf((float)(r * r - cy * cy));
        int inset = r - dx;
        gfx_hline(x + inset, y + dy, w - 2 * inset, color);
        gfx_hline(x + inset, y + h - 1 - dy, w - 2 * inset, color);
    }
}

void gfx_draw_round_rect(int x, int y, int w, int h, int r, uint16_t color) {
    if (w <= 0 || h <= 0) return;
    if (r < 0) r = 0;
    if (r * 2 > w) r = w / 2;
    if (r * 2 > h) r = h / 2;
    gfx_hline(x + r, y, w - 2 * r, color);
    gfx_hline(x + r, y + h - 1, w - 2 * r, color);
    gfx_vline(x, y + r, h - 2 * r, color);
    gfx_vline(x + w - 1, y + r, h - 2 * r, color);
    for (int dy = 0; dy < r; dy++) {
        int cy = r - 1 - dy;
        int dx = (int)sqrtf((float)(r * r - cy * cy));
        int inset = r - dx;
        gfx_pixel(x + inset, y + dy, color);
        gfx_pixel(x + w - 1 - inset, y + dy, color);
        gfx_pixel(x + inset, y + h - 1 - dy, color);
        gfx_pixel(x + w - 1 - inset, y + h - 1 - dy, color);
    }
}

void gfx_fill_circle(int cx, int cy, int r, uint16_t color) {
    for (int dy = -r; dy <= r; dy++) {
        for (int dx = -r; dx <= r; dx++) {
            if (dx * dx + dy * dy <= r * r) {
                gfx_pixel(cx + dx, cy + dy, color);
            }
        }
    }
}

void gfx_draw_circle(int cx, int cy, int r, uint16_t color) {
    int x = r, y = 0, err = 1 - r;
    while (x >= y) {
        gfx_pixel(cx + x, cy + y, color);
        gfx_pixel(cx + y, cy + x, color);
        gfx_pixel(cx - y, cy + x, color);
        gfx_pixel(cx - x, cy + y, color);
        gfx_pixel(cx - x, cy - y, color);
        gfx_pixel(cx - y, cy - x, color);
        gfx_pixel(cx + y, cy - x, color);
        gfx_pixel(cx + x, cy - y, color);
        y++;
        if (err < 0) {
            err += 2 * y + 1;
        } else {
            x--;
            err += 2 * (y - x + 1);
        }
    }
}

void gfx_draw_ring(int cx, int cy, int r, int thickness, int pct, uint16_t fg, uint16_t bg) {
    if (pct < 0) pct = 0;
    if (pct > 100) pct = 100;
    int r_in = r - thickness;
    if (r_in < 0) r_in = 0;
    int r_out2 = r * r;
    int r_in2 = r_in * r_in;
    float cutoff = (pct / 100.0f) * 6.2831853f;
    for (int dy = -r; dy <= r; dy++) {
        for (int dx = -r; dx <= r; dx++) {
            int d2 = dx * dx + dy * dy;
            if (d2 <= r_out2 && d2 >= r_in2) {
                // Angle starting from 12 o'clock clockwise (0 .. 2*PI)
                float ang = atan2f((float)dx, (float)(-dy));
                if (ang < 0.0f) ang += 6.2831853f;
                gfx_pixel(cx + dx, cy + dy, (ang <= cutoff && pct > 0) ? fg : bg);
            }
        }
    }
}

static void draw_char(int x, int y, char c, uint16_t fg, int scale) {
    if (c < 32 || c > 126) c = '?';
    const uint8_t *glyph = FONT5X7[c - 32];
    for (int col = 0; col < 5; col++) {
        uint8_t bits = glyph[col];
        for (int row = 0; row < 7; row++) {
            if (bits & (1 << row)) {
                gfx_fill_rect(x + col * scale, y + row * scale, scale, scale, fg);
            }
        }
    }
}

void gfx_text(int x, int y, const char *str, uint16_t fg, int scale) {
    if (!str) return;
    int cx = x;
    while (*str) {
        draw_char(cx, y, *str, fg, scale);
        cx += 6 * scale;
        str++;
    }
}

void gfx_text_rot(int ox, int oy, int rx, int ry, int dx, int dy, const char *str, uint16_t fg) {
    if (!str) return;
    int adj_x = (rx + dx) < 0 ? -1 : 0, adj_y = (ry + dy) < 0 ? -1 : 0; // a pixel cell covers the corner and its neighbour
    for (int u0 = 0; *str; str++, u0 += 6) {
        char c = *str;
        if (c < 32 || c > 126) c = '?';
        const uint8_t *glyph = FONT5X7[c - 32];
        for (int col = 0; col < 5; col++) {
            for (int row = 0; row < 7; row++) {
                if (!(glyph[col] & (1 << row))) continue;
                int du = u0 + col;
                gfx_pixel(ox + du * rx + row * dx + adj_x, oy + du * ry + row * dy + adj_y, fg);
            }
        }
    }
}

void gfx_text_centered_in(int x, int w, int y, const char *str, uint16_t fg, int scale) {
    if (!str) return;
    int len = (int)strlen(str);
    int tw = len * 6 * scale - scale;
    gfx_text(x + (w - tw) / 2, y, str, fg, scale);
}

void gfx_text_centered(int y, const char *str, uint16_t fg, int scale) {
    gfx_text_centered_in(0, gfx_width(), y, str, fg, scale);
}

void gfx_flush(void) {
    if (s_fb) {
        bsp_lcd_flush(s_fb);
    }
}
