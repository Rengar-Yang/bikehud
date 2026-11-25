#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "board.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    bool connected;
    bool has_nav;
    bool fresh;
    float speed_kmh;
    float bearing_deg;
    uint32_t dist_turn_m;
    uint32_t remain_m;
    uint16_t eta_min;
    uint8_t maneuver;
    uint8_t local_hour; /* 0..23，来自手机本地时间 */
    bool hour_valid;
    double lat;
    double lng;
    char name[32];
} nav_view_t;

typedef struct {
    int16_t e;
    int16_t n;
} vec_pt_t;

typedef struct {
    uint8_t cls;
    uint8_t n;
    uint16_t begin;
} vec_road_t;

typedef struct {
    int16_t e;
    int16_t n;
    uint8_t kind; /* CLS_LABEL 或 CLS_ICON_* */
    char name[VEC_LABEL_CHARS];
} vec_label_t;

typedef struct {
    vec_pt_t pts[VEC_MAX_PTS];
    vec_road_t roads[VEC_MAX_ROADS];
    vec_label_t labels[VEC_MAX_LABELS];
    int nroad;
    int npt;
    int nlabel;
    double lat;
    double lng;
    bool ok;
} vec_geom_t;

void nav_model_init(void);
void nav_on_link(bool connected);
void nav_on_packet(const uint8_t *data, uint16_t len);
void nav_copy_view(nav_view_t *out);
bool nav_copy_geom(vec_geom_t *out);
uint32_t nav_geom_epoch(void);
/* WiFi/HTTP 整包安装矢量图 */
bool nav_install_vector(const uint8_t *data, uint32_t len, double lat, double lng);

#ifdef __cplusplus
}
#endif
