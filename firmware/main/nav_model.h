#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "board.h"
#include "terrain.h"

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
    /* 真正转弯的路口：界面在中间路口显示直行时，第三人称牌子仍画这个方向 */
    uint8_t sign_mnv;
    uint16_t sign_dist_m; /* NAV_NONE16 表示没有 */
    int64_t nav_us;
    uint32_t nav_seq;
    /* 正在接收的地图帧，-1 表示空闲 */
    int map_rx_pct;
    int dl_pct; /* 手机下载周边地图进度，-1 表示没有在下载 */
    uint32_t map_frames;
    uint32_t map_bytes;
    uint32_t map_ms;
    /* 天气，手机每 20 分钟左右发一次；超过 3 小时没更新就不显示 */
    bool wx_ok;
    int8_t wx_temp;
    uint8_t wx_kind;    /* WX_* */
    uint8_t wx_rain_in; /* 0 正在下，1..12 小时后有雨，0xFF 12 小时内无雨 */
    uint8_t wx_pop;     /* 未来 3 小时最大降水概率 % */
    int8_t wx_tmin;
    int8_t wx_tmax;
    uint8_t wx_wind;    /* 风力等级 */
    uint8_t wx_hours[6][2]; /* 之后 6 小时：天气种类、气温（+128 偏移） */
    /* 坡度。grade_pct 127 表示未知，正数上坡；ahead_kind 1 上坡 2 下坡 */
    int8_t grade_pct;
    uint8_t ahead_kind;
    uint16_t ahead_dist;
    uint8_t ahead_rise;
    uint16_t ascent_m, descent_m;
} nav_view_t;

enum {
    WX_NONE = 0,
    WX_SUN = 1,
    WX_CLOUD = 2,
    WX_OVERCAST = 3,
    WX_FOG = 4,
    WX_RAIN_S = 5,
    WX_RAIN_M = 6,
    WX_RAIN_L = 7,
    WX_STORM = 8,
    WX_SNOW = 9,
};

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
    terrain_t terrain;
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
    uint32_t seq; /* 第几版地图，绘制端据此判断要不要重建缓存 */
    bool ok;
} vec_geom_t;

void nav_model_init(void);
void nav_on_link(bool connected);
void nav_on_subscribed(void);
void nav_on_packet(const uint8_t *data, uint16_t len);
void nav_copy_view(nav_view_t *out);
/* 借用当前地图直接绘制，不再整份拷贝；借用期间解析线程不会替换它，用完必须 nav_geom_release。
 * 没有地图时返回 NULL（仍需 release）。version 用来判断地图是否换代。 */
const vec_geom_t *nav_geom_acquire(uint32_t *version);
void nav_geom_release(void);
/* 需要把设置或状态发给手机时由主循环调用 */
void nav_send_settings(void);
void nav_send_status(int battery, bool charging);

#ifdef __cplusplus
}
#endif
