#pragma once

#include <stdint.h>

#include "board.h"

#ifdef __cplusplus
extern "C" {
#endif

void hud_put(uint16_t *fb, int x, int y, uint16_t color);
void hud_fill_rect(uint16_t *fb, int x, int y, int w, int h, uint16_t color);
void hud_stamp(uint16_t *fb, int x, int y, int rad, uint16_t color);

/* scale: 1 正常，放大地图时 2/3 更清晰。仅红绿灯/地铁/超市。 */
void hud_draw_poi(uint16_t *fb, int x, int y, uint8_t kind, bool night, int scale);

/* 转向大箭头图案（无文字）。dir: 0左 1右 2上 3掉头 */
void hud_draw_turn_arrow(uint16_t *dst, int w, int h, int dir, uint16_t fg, uint16_t bg);

/* 电池内闪电图案 */
void hud_draw_bolt(uint16_t *dst, int w, int h, uint16_t fg, uint16_t bg);

#ifdef __cplusplus
}
#endif
