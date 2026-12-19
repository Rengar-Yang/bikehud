#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "nav_model.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint16_t ground, block, park, tree, water, stream, building, building_edge;
    uint16_t path, minor, minor_case, street, street_case, major, major_case, highway, highway_case;
    uint16_t cycle, rail, route, route_case, walked, walked_case, climb, descend;
    uint16_t panel, panel_hi, text, text_dim, label_bg, label_text;
    uint16_t sky, horizon; /* 2.5D 时的天空：顶部和地平线 */
    uint8_t panel_alpha;
    bool dark;
} palette_t;

typedef struct {
    float east;    /* 观察点相对本帧地图中心，米 */
    float north;
    float rot_deg; /* 地图旋转：车头朝上时等于朝向 */
    float arrow_deg;
    float mpp;     /* 米/像素，指观察点处 */
    float tilt;    /* 0 俯视，1 完全倾斜的 2.5D；中间值用于过渡动画 */
    float chase;   /* 0 普通 2.5D，1 第三人称（相机离地约 2 米）；只在 tilt=1 时生效 */
    float turn_m;  /* 沿路线到当前提示点（直行或转弯），米；<0 没有 */
    float sign_m;  /* 沿路线到真正转弯的路口，米；<0 不画转向牌 */
    uint8_t sign_mnv;
    float anim;    /* 秒，给路线箭头做流动动画 */
    int cx;
    int cy;
    bool lane_view; /* 仅用于有导航且未偏航的跟车视角 */
    bool clean;
    bool erase_walked;
    bool show_names;
} map_view_t;

typedef struct {
    int x0, y0, x1, y1;
} rect_t;

#define MAP_MAX_LABELS 6

typedef struct {
    int x;
    int y;
    int w;
    uint8_t kind; /* 0 兴趣点名字 1 地名 */
    char text[VEC_LABEL_CHARS];
} map_label_t;

void rd_bind(uint16_t *fb);
const palette_t *rd_palette(bool night);
void rd_set_palette(const palette_t *p);
uint16_t rd_rgb(int r, int g, int b);

void rd_fill(uint16_t c);
void rd_rect(int x, int y, int w, int h, uint16_t c);
void rd_panel(int x, int y, int w, int h, int r, uint16_t c, uint8_t alpha);
void rd_disk(int x, int y, int r, uint16_t c);
void rd_line(int x0, int y0, int x1, int y1, int w, uint16_t c);

/* 地图；avoid 是浮层占用的区域，兴趣点和名字会避开 */
void rd_map(const vec_geom_t *g, const map_view_t *v, const rect_t *avoid, int navoid, map_label_t *labels,
            int *nlabels);
void rd_turn_icon(int cx, int cy, int size, uint8_t maneuver, uint16_t color);
void rd_battery(int x, int y, int pct, bool charging, uint16_t fg);
/* progress 0..1 已走比例；turn_pm 0..1000 转弯倒计时，<0 不显示 */
void rd_ring(float progress, bool alert);
void rd_compass(int cx, int cy, float north_deg);
void rd_poi_icon(int x, int y, uint8_t type, uint8_t value, bool big);
void rd_my_arrow(int cx, int cy, float deg);
/* 第三人称的立体车标，要在同一帧的 rd_map 之后调用 */
void rd_player(const map_view_t *v);
void rd_arrow_25d(const map_view_t *v);
void rd_wx_icon(int cx, int cy, uint8_t kind);
/* 本帧 rd_map 找到的下一个路口位置（相对帧中心的米） */
bool rd_turn_point(float *east, float *north);
/* 第三人称时的米/像素（观察点处），由相机高度决定 */
float rd_chase_mpp(void);
/* 小号大写字母，只支持 N E S W */
void rd_letter(int x, int y, char ch, int scale, uint16_t c);
void rd_tri(int x0, int y0, int x1, int y1, int x2, int y2, uint16_t c);
void rd_limit_sign(int cx, int cy, int r);

#ifdef __cplusplus
}
#endif
