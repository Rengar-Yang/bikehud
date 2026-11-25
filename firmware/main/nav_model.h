#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "board.h"

#ifdef __cplusplus
extern "C" {
#endif

#define NAV_FLAG_NIGHT 0x01
#define NAV_FLAG_OFFROUTE 0x02
#define NAV_FLAG_SIM 0x04
#define NAV_FLAG_ROUTE 0x08
#define NAV_FLAG_REROUTE 0x10

#define NAV_NONE16 0xFFFF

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
    double lat;
    double lng;
    char name[32];
    /* v2 扩展，旧手机发 57 字节时保持默认 */
    uint8_t speed_limit;
    uint8_t flags;
    uint16_t light_dist;
    uint8_t lights_left;
    uint16_t cam_dist;
    uint16_t progress_pm;
    uint16_t clock_min;
    uint8_t next_maneuver;
    int64_t nav_us;
    uint32_t nav_seq;
    /* 正在接收的地图帧，-1 表示空闲 */
    int map_rx_pct;
    int dl_pct; /* 手机下载周边地图进度，-1 表示没有在下载 */
    uint32_t map_frames;
    uint32_t map_bytes;
    uint32_t map_ms;
} nav_view_t;

typedef struct {
    int16_t e;
    int16_t n;
} vec_pt_t;

typedef struct {
    uint8_t cls;
    uint8_t n;
    uint16_t begin;
    uint8_t h; /* 建筑高度，米；0 未知 */
} vec_road_t;

typedef struct {
    int16_t e;
    int16_t n;
    char name[VEC_LABEL_CHARS];
} vec_label_t;

typedef struct {
    int16_t e;
    int16_t n;
    uint8_t type;
    uint8_t value;
    uint8_t flags; /* bit0 在路线上 */
    char name[VEC_LABEL_CHARS];
} vec_poi_t;

typedef struct {
    vec_pt_t pts[VEC_MAX_PTS];
    vec_road_t roads[VEC_MAX_ROADS];
    vec_label_t labels[VEC_MAX_LABELS];
    vec_poi_t pois[VEC_MAX_POIS];
    int nroad;
    int npt;
    int nlabel;
    int npoi;
    double lat;
    double lng;
    bool ok;
} vec_geom_t;

void nav_model_init(void);
void nav_on_link(bool connected);
void nav_on_subscribed(void);
void nav_on_packet(const uint8_t *data, uint16_t len);
void nav_copy_view(nav_view_t *out);
/* 只有地图换代时才拷贝，返回是否拷贝了 */
bool nav_copy_geom(vec_geom_t *out, uint32_t *version);
/* 需要把设置或状态发给手机时由主循环调用 */
void nav_send_settings(void);
void nav_send_status(int battery, bool charging);

#ifdef __cplusplus
}
#endif
