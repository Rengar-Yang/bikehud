#include "hud_gfx.h"

#include <string.h>

static uint16_t rgb(int r, int g, int b)
{
    return (uint16_t)(((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3));
}

void hud_put(uint16_t *fb, int x, int y, uint16_t color)
{
    if (fb == NULL || (unsigned)x >= VIEW_W || (unsigned)y >= VIEW_H) {
        return;
    }
    fb[y * VIEW_W + x] = color;
}

void hud_fill_rect(uint16_t *fb, int x, int y, int w, int h, uint16_t color)
{
    for (int j = 0; j < h; j++) {
        for (int i = 0; i < w; i++) {
            hud_put(fb, x + i, y + j, color);
        }
    }
}

void hud_stamp(uint16_t *fb, int x, int y, int rad, uint16_t color)
{
    int r2 = rad * rad + rad;
    for (int dy = -rad; dy <= rad; dy++) {
        for (int dx = -rad; dx <= rad; dx++) {
            if (dx * dx + dy * dy <= r2) {
                hud_put(fb, x + dx, y + dy, color);
            }
        }
    }
}

static void put_buf(uint16_t *dst, int w, int h, int x, int y, uint16_t color)
{
    if (dst == NULL || (unsigned)x >= (unsigned)w || (unsigned)y >= (unsigned)h) {
        return;
    }
    dst[y * w + x] = color;
}

static void fill_buf(uint16_t *dst, int w, int h, int x, int y, int bw, int bh, uint16_t color)
{
    for (int j = 0; j < bh; j++) {
        for (int i = 0; i < bw; i++) {
            put_buf(dst, w, h, x + i, y + j, color);
        }
    }
}

void hud_draw_poi(uint16_t *fb, int x, int y, uint8_t kind, bool night, int scale)
{
    (void)night;
    if (scale < 1) {
        scale = 1;
    }
    if (scale > 3) {
        scale = 3;
    }
    uint16_t black = rgb(10, 12, 14);
    uint16_t white = rgb(255, 255, 255);
    switch (kind) {
    case CLS_ICON_LIGHT: {
        /* 大红圆 + 竖排三色灯，一眼区别于蓝地铁 */
        int r = 7 + scale * 2;
        hud_stamp(fb, x, y, r + 1, black);
        hud_stamp(fb, x, y, r, rgb(240, 30, 30));
        hud_fill_rect(fb, x - (1 + scale), y - (4 + scale * 2), 2 + scale * 2, 9 + scale * 4, black);
        int lamp = 1 + (scale > 1 ? 1 : 0);
        hud_stamp(fb, x, y - (3 + scale), lamp, rgb(255, 80, 80));
        hud_stamp(fb, x, y, lamp, rgb(255, 220, 50));
        hud_stamp(fb, x, y + (3 + scale), lamp, rgb(40, 230, 80));
        break;
    }
    case CLS_ICON_SUBWAY: {
        /* 纯蓝方块 + 小白窗，少白边 */
        int hw = 7 + scale * 2;
        int hh = 6 + scale * 2;
        hud_fill_rect(fb, x - hw - 1, y - hh - 1, hw * 2 + 2, hh * 2 + 2, black);
        hud_fill_rect(fb, x - hw, y - hh, hw * 2, hh * 2, rgb(20, 80, 230));
        hud_fill_rect(fb, x - (3 + scale), y - (2 + scale), 2, 3 + scale, white);
        hud_fill_rect(fb, x + (1 + scale), y - (2 + scale), 2, 3 + scale, white);
        break;
    }
    case CLS_ICON_SHOP: {
        /* 橙绿圆，与红灯/蓝地铁对比强 */
        int r = 7 + scale * 2;
        hud_stamp(fb, x, y, r + 1, black);
        hud_stamp(fb, x, y, r, rgb(255, 140, 20));
        hud_stamp(fb, x, y, r - 3, rgb(30, 160, 70));
        hud_fill_rect(fb, x - (3 + scale), y - 1, 6 + scale * 2, 2 + scale, white);
        break;
    }
    default:
        break;
    }
}

void hud_draw_turn_arrow(uint16_t *dst, int w, int h, int dir, uint16_t fg, uint16_t bg)
{
    if (dst == NULL || w <= 0 || h <= 0) {
        return;
    }
    for (int i = 0; i < w * h; i++) {
        dst[i] = bg;
    }
    uint16_t outline = rgb(10, 10, 12);
    int cx = w / 2;
    int cy = h / 2;

    auto tri = [&](int x0, int y0, int x1, int y1, int x2, int y2, uint16_t col) {
        int ymin = y0 < y1 ? y0 : y1;
        if (y2 < ymin) {
            ymin = y2;
        }
        int ymax = y0 > y1 ? y0 : y1;
        if (y2 > ymax) {
            ymax = y2;
        }
        for (int y = ymin; y <= ymax; y++) {
            int xs[3];
            int n = 0;
            int edges[3][4] = {{x0, y0, x1, y1}, {x1, y1, x2, y2}, {x2, y2, x0, y0}};
            for (int e = 0; e < 3; e++) {
                int ax = edges[e][0], ay = edges[e][1], bx = edges[e][2], by = edges[e][3];
                if ((ay <= y && by > y) || (by <= y && ay > y)) {
                    xs[n++] = ax + (int)(((int32_t)(bx - ax) * (y - ay)) / (by - ay));
                }
            }
            if (n >= 2) {
                int a = xs[0] < xs[1] ? xs[0] : xs[1];
                int b = xs[0] > xs[1] ? xs[0] : xs[1];
                for (int x = a; x <= b; x++) {
                    put_buf(dst, w, h, x, y, col);
                }
            }
        }
    };

    if (dir == 0) {
        tri(3, cy, 18, cy - 11, 18, cy + 11, outline);
        tri(5, cy, 16, cy - 8, 16, cy + 8, fg);
        fill_buf(dst, w, h, 16, cy - 3, 14, 7, outline);
        fill_buf(dst, w, h, 16, cy - 2, 13, 5, fg);
    } else if (dir == 1) {
        tri(w - 4, cy, w - 19, cy - 11, w - 19, cy + 11, outline);
        tri(w - 6, cy, w - 17, cy - 8, w - 17, cy + 8, fg);
        fill_buf(dst, w, h, 6, cy - 3, 14, 7, outline);
        fill_buf(dst, w, h, 7, cy - 2, 13, 5, fg);
    } else if (dir == 2) {
        tri(cx, 2, cx - 12, 18, cx + 12, 18, outline);
        tri(cx, 4, cx - 9, 16, cx + 9, 16, fg);
        fill_buf(dst, w, h, cx - 4, 15, 8, 12, outline);
        fill_buf(dst, w, h, cx - 3, 15, 6, 11, fg);
    } else {
        fill_buf(dst, w, h, cx - 9, cy - 9, 4, 16, outline);
        fill_buf(dst, w, h, cx - 8, cy - 8, 2, 14, fg);
        fill_buf(dst, w, h, cx - 9, cy - 9, 14, 4, outline);
        fill_buf(dst, w, h, cx - 8, cy - 8, 12, 2, fg);
        fill_buf(dst, w, h, cx + 4, cy - 9, 4, 10, outline);
        fill_buf(dst, w, h, cx + 5, cy - 8, 2, 8, fg);
        tri(cx + 2, cy + 6, cx + 12, cy + 1, cx + 12, cy + 11, outline);
        tri(cx + 4, cy + 6, cx + 10, cy + 3, cx + 10, cy + 9, fg);
    }
}

void hud_draw_bolt(uint16_t *dst, int w, int h, uint16_t fg, uint16_t bg)
{
    if (dst == NULL) {
        return;
    }
    for (int i = 0; i < w * h; i++) {
        dst[i] = bg;
    }
    const int pts[][2] = {{5, 1}, {2, 5}, {4, 5}, {1, 11}, {6, 4}, {4, 4}, {7, 1}};
    for (int i = 0; i < 6; i++) {
        int x0 = pts[i][0];
        int y0 = pts[i][1];
        int x1 = pts[i + 1][0];
        int y1 = pts[i + 1][1];
        for (int s = 0; s <= 10; s++) {
            int x = x0 + (x1 - x0) * s / 10;
            int y = y0 + (y1 - y0) * s / 10;
            put_buf(dst, w, h, x, y, fg);
            put_buf(dst, w, h, x + 1, y, fg);
        }
    }
}
