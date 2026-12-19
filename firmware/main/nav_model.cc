#include "nav_model.h"

#include <string.h>

#include "ble_nav.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_rom_crc.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "miniz.h"
#include "settings.h"
#include "speak.h"

static const char *TAG = "nav";

enum {
    FRAME_OK = 0,
    FRAME_CRC = 1,
    FRAME_INFLATE = 2,
    FRAME_PARSE = 3,
    FRAME_SIZE = 4,
    FRAME_GAP = 5,
    FRAME_BUSY = 6,
};

static struct {
    SemaphoreHandle_t mu;
    bool connected;
    bool has_nav;
    int64_t nav_us;
    uint32_t nav_seq;
    float speed_kmh;
    float bearing_deg;
    uint32_t dist_turn_m;
    uint32_t remain_m;
    uint16_t eta_min;
    uint8_t maneuver;
    double lat;
    double lng;
    char name[32];
    uint8_t speed_limit;
    uint8_t flags;
    uint16_t light_dist;
    uint8_t lights_left;
    uint16_t cam_dist;
    uint16_t progress_pm;
    uint16_t clock_min;
    int64_t clock_us;
    uint8_t next_maneuver;
    uint8_t sign_mnv;
    uint16_t sign_dist_m;
    uint8_t dl_pct;
    uint8_t wx[20];
    int64_t wx_us;
    int8_t grade_pct;
    uint8_t ahead_kind;
    uint16_t ahead_dist;
    uint8_t ahead_rise;
    uint16_t ascent_m, descent_m;

    /* 正在接收的压缩帧 */
    bool have_meta;
    uint16_t frame_id;
    double meta_lat;
    double meta_lng;
    uint32_t raw_len;
    uint32_t z_len;
    uint32_t crc;
    uint32_t filled;
    bool corrupt;
    int64_t meta_us;
    uint8_t *zbuf;
    uint8_t *raw;

    /* 交给解压任务的帧 */
    volatile bool busy;
    uint16_t job_id;
    double job_lat;
    double job_lng;
    uint32_t job_raw;
    uint32_t job_z;
    int64_t job_us;

    vec_geom_t *live;
    uint32_t version;
    uint32_t frames;
    uint32_t last_bytes;
    uint32_t last_ms;
} s;

static vec_geom_t *scratch;
static SemaphoreHandle_t job_sem;
/* 主循环绘制时借用 s.live，解析线程换代前要等它画完；这样只需两份地图而不是三份 */
static SemaphoreHandle_t draw_mu;

static void *big_alloc(size_t n)
{
    void *p = heap_caps_calloc(1, n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (p == NULL) {
        p = heap_caps_calloc(1, n, MALLOC_CAP_8BIT);
    }
    return p;
}

static uint16_t rd_u16(const uint8_t *p)
{
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static uint32_t rd_u24(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16);
}

static uint32_t rd_u32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void frame_result(uint16_t id, uint8_t status, int roads, int pois)
{
    uint8_t out[8];
    out[0] = 0x83;
    out[1] = (uint8_t)(id & 0xff);
    out[2] = (uint8_t)(id >> 8);
    out[3] = status;
    out[4] = (uint8_t)(roads & 0xff);
    out[5] = (uint8_t)(roads >> 8);
    out[6] = (uint8_t)(pois & 0xff);
    out[7] = (uint8_t)(pois >> 8);
    ble_nav_notify(out, sizeof(out));
}

/* ---------- 解析 ---------- */

typedef struct {
    const uint8_t *p;
    uint32_t len;
    uint32_t i;
    bool bad;
} reader_t;

static uint8_t rd_byte(reader_t *r)
{
    if (r->i >= r->len) {
        r->bad = true;
        return 0;
    }
    return r->p[r->i++];
}

static int32_t rd_zz(reader_t *r)
{
    uint32_t v = 0;
    int shift = 0;
    while (true) {
        if (r->i >= r->len || shift > 28) {
            r->bad = true;
            return 0;
        }
        uint8_t b = r->p[r->i++];
        v |= (uint32_t)(b & 0x7f) << shift;
        if ((b & 0x80) == 0) {
            break;
        }
        shift += 7;
    }
    return (int32_t)(v >> 1) ^ -(int32_t)(v & 1);
}

static int16_t clamp16(int32_t v)
{
    if (v > 32767) {
        return 32767;
    }
    if (v < -32767) {
        return -32767;
    }
    return (int16_t)v;
}

static void rd_name(reader_t *r, char *out)
{
    uint8_t n = rd_byte(r);
    if (r->bad || r->i + n > r->len) {
        r->bad = true;
        out[0] = 0;
        return;
    }
    uint8_t keep = n < VEC_LABEL_CHARS - 1 ? n : VEC_LABEL_CHARS - 1;
    while (keep > 0 && keep < n && (r->p[r->i + keep] & 0xC0) == 0x80) {
        keep--;
    }
    memcpy(out, r->p + r->i, keep);
    out[keep] = 0;
    r->i += n;
}

static bool parse_geom(vec_geom_t *g, const uint8_t *buf, uint32_t len)
{
    reader_t r = {buf, len, 0, false};
    g->terrain.valid = false;
    int npt = 0;
    int nroad = 0;
    int nlabel = 0;
    int npoi = 0;
    while (r.i < r.len && !r.bad) {
        uint8_t cls = rd_byte(&r);
        if (cls == CLS_TERRAIN) {
            if (r.len - r.i != terrain_t::bytes) return false;
            // Invalid DEM values should not discard valid streets and route data.
            g->terrain.decode(buf + r.i, r.len - r.i);
            r.i += terrain_t::bytes;
            continue;
        }
        if (cls == CLS_LABEL) {
            int32_t e = rd_zz(&r);
            int32_t n = rd_zz(&r);
            char name[VEC_LABEL_CHARS];
            rd_name(&r, name);
            if (!r.bad && nlabel < VEC_MAX_LABELS && name[0] != 0) {
                vec_label_t *lab = &g->labels[nlabel++];
                lab->e = clamp16(e);
                lab->n = clamp16(n);
                memcpy(lab->name, name, sizeof(name));
            }
            continue;
        }
        if (cls == CLS_POI) {
            uint8_t type = rd_byte(&r);
            int32_t e = rd_zz(&r);
            int32_t n = rd_zz(&r);
            uint8_t value = rd_byte(&r);
            uint8_t flags = rd_byte(&r);
            char name[VEC_LABEL_CHARS];
            rd_name(&r, name);
            if (!r.bad && npoi < VEC_MAX_POIS && type > 0 && type < POI_TYPES) {
                vec_poi_t *poi = &g->pois[npoi++];
                poi->e = clamp16(e);
                poi->n = clamp16(n);
                poi->type = type;
                poi->value = value;
                poi->flags = flags;
                memcpy(poi->name, name, sizeof(name));
            }
            continue;
        }
        uint8_t h = 0;
        if (cls == CLS_BUILDING_H) {
            h = rd_byte(&r);
            cls = CLS_BUILDING;
        } else if (cls >= CLS_LABEL) {
            return false;
        }
        uint8_t n = rd_byte(&r);
        if (r.bad || n < 2) {
            return false;
        }
        bool keep = npt + n <= VEC_MAX_PTS && nroad < VEC_MAX_ROADS;
        int32_t x = 0;
        int32_t y = 0;
        uint16_t begin = (uint16_t)npt;
        for (int k = 0; k < n; k++) {
            x += rd_zz(&r);
            y += rd_zz(&r);
            if (keep) {
                g->pts[npt].e = clamp16(x);
                g->pts[npt].n = clamp16(y);
                npt++;
            }
        }
        if (r.bad) {
            return false;
        }
        if (keep) {
            g->roads[nroad].cls = cls;
            g->roads[nroad].n = n;
            g->roads[nroad].begin = begin;
            g->roads[nroad].h = h;
            nroad++;
        }
    }
    if (r.bad || (nroad == 0 && nlabel == 0 && npoi == 0)) {
        return false;
    }
    g->npt = npt;
    g->nroad = nroad;
    g->nlabel = nlabel;
    g->npoi = npoi;
    g->ok = true;
    return true;
}

static void map_worker(void *arg)
{
    (void)arg;
    while (true) {
        xSemaphoreTake(job_sem, portMAX_DELAY);
        int64_t t0 = esp_timer_get_time();
        uint8_t status = FRAME_OK;
        size_t out = tinfl_decompress_mem_to_mem(s.raw, VEC_MAX_RAW, s.zbuf, s.job_z, TINFL_FLAG_PARSE_ZLIB_HEADER);
        if (out == TINFL_DECOMPRESS_MEM_TO_MEM_FAILED || out != s.job_raw) {
            ESP_LOGW(TAG, "inflate failed %u/%lu", (unsigned)out, (unsigned long)s.job_raw);
            status = FRAME_INFLATE;
        }
        if (status == FRAME_OK) {
            memset(scratch, 0, sizeof(*scratch));
            scratch->lat = s.job_lat;
            scratch->lng = s.job_lng;
            if (!parse_geom(scratch, s.raw, (uint32_t)out)) {
                ESP_LOGW(TAG, "parse failed");
                status = FRAME_PARSE;
            }
        }
        int roads = 0;
        int pois = 0;
        if (status == FRAME_OK) {
            xSemaphoreTake(draw_mu, portMAX_DELAY);
            xSemaphoreTake(s.mu, portMAX_DELAY);
            vec_geom_t *tmp = s.live;
            s.live = scratch;
            scratch = tmp;
            s.version++;
            s.live->seq = s.version;
            s.frames++;
            s.last_bytes = s.job_z;
            s.last_ms = (uint32_t)((esp_timer_get_time() - s.job_us) / 1000);
            roads = s.live->nroad;
            pois = s.live->npoi;
            xSemaphoreGive(s.mu);
            xSemaphoreGive(draw_mu);
            ESP_LOGI(TAG, "map #%u %lu->%lu bytes roads %d pts %d pois %d labels %d, rx %lums parse %lldms",
                     s.job_id, (unsigned long)s.job_z, (unsigned long)s.job_raw, roads, s.live->npt, pois,
                     s.live->nlabel, (unsigned long)s.last_ms, (esp_timer_get_time() - t0) / 1000);
        }
        s.busy = false;
        frame_result(s.job_id, status, roads, pois);
    }
}

void nav_model_init(void)
{
    memset(&s, 0, sizeof(s));
    s.mu = xSemaphoreCreateMutex();
    draw_mu = xSemaphoreCreateMutex();
    job_sem = xSemaphoreCreateBinary();
    s.zbuf = (uint8_t *)big_alloc(VEC_MAX_Z);
    s.raw = (uint8_t *)big_alloc(VEC_MAX_RAW);
    scratch = (vec_geom_t *)big_alloc(sizeof(vec_geom_t));
    s.live = (vec_geom_t *)big_alloc(sizeof(vec_geom_t));
    s.light_dist = NAV_NONE16;
    s.dl_pct = 0xFF;
    s.cam_dist = NAV_NONE16;
    s.progress_pm = NAV_NONE16;
    s.clock_min = NAV_NONE16;
    s.sign_dist_m = NAV_NONE16;
    if (s.zbuf == NULL || s.raw == NULL || scratch == NULL || s.live == NULL) {
        ESP_LOGE(TAG, "map buffer alloc failed");
        return;
    }
    xTaskCreatePinnedToCore(map_worker, "map", 20480, NULL, 3, NULL, 0);
}

void nav_on_link(bool connected)
{
    xSemaphoreTake(s.mu, portMAX_DELAY);
    s.connected = connected;
    if (!connected) {
        s.filled = 0;
        s.corrupt = false;
        s.have_meta = false;
        speak_stop();
    }
    xSemaphoreGive(s.mu);
}

void nav_on_subscribed(void)
{
    nav_send_settings();
}

static void on_nav(const uint8_t *data, uint16_t len)
{
    if (len < 57) {
        return;
    }
    s.ascent_m = len >= 81 ? rd_u16(data + 77) : NAV_NONE16;
    s.descent_m = len >= 81 ? rd_u16(data + 79) : NAV_NONE16;
    s.has_nav = true;
    s.nav_us = esp_timer_get_time();
    s.nav_seq++;
    s.speed_kmh = rd_u16(data + 1) / 10.0f;
    s.bearing_deg = rd_u16(data + 3) / 10.0f;
    s.dist_turn_m = rd_u32(data + 5);
    s.remain_m = rd_u32(data + 9);
    s.eta_min = rd_u16(data + 13);
    s.maneuver = data[15];
    s.lat = (int32_t)rd_u32(data + 16) / 1e7;
    s.lng = (int32_t)rd_u32(data + 20) / 1e7;
    memcpy(s.name, data + 25, 31);
    s.name[31] = 0;
    if (len >= 68) {
        s.speed_limit = data[24];
        s.flags = data[57];
        s.light_dist = rd_u16(data + 58);
        s.lights_left = data[60];
        s.cam_dist = rd_u16(data + 61);
        s.progress_pm = rd_u16(data + 63);
        s.clock_min = rd_u16(data + 65);
        s.clock_us = s.nav_us;
        s.next_maneuver = data[67];
        s.dl_pct = len >= 69 ? data[68] : 0xFF;
        s.sign_mnv = 0;
        s.sign_dist_m = NAV_NONE16;
        if (len >= 72) {
            s.sign_mnv = data[69];
            s.sign_dist_m = rd_u16(data + 70);
        }
        s.grade_pct = 127;
        s.ahead_kind = 0;
        s.ahead_dist = NAV_NONE16;
        s.ahead_rise = 0;
        if (len >= 77) {
            s.grade_pct = (int8_t)data[72];
            s.ahead_kind = data[73];
            s.ahead_dist = rd_u16(data + 74);
            s.ahead_rise = data[76];
        }
    }
}

static void on_meta(const uint8_t *data, uint16_t len)
{
    if (len < 24 || data[1] != 3 || s.zbuf == NULL) {
        return;
    }
    uint16_t id = rd_u16(data + 22);
    if (s.busy) {
        frame_result(id, FRAME_BUSY, 0, 0);
        s.have_meta = false;
        return;
    }
    uint32_t raw_len = rd_u32(data + 10);
    uint32_t z_len = rd_u32(data + 14);
    if (z_len < 8 || z_len > VEC_MAX_Z || raw_len < 4 || raw_len > VEC_MAX_RAW) {
        ESP_LOGW(TAG, "reject frame %lu/%lu", (unsigned long)z_len, (unsigned long)raw_len);
        frame_result(id, FRAME_SIZE, 0, 0);
        s.have_meta = false;
        return;
    }
    s.have_meta = true;
    s.frame_id = id;
    s.meta_lat = (int32_t)rd_u32(data + 2) / 1e7;
    s.meta_lng = (int32_t)rd_u32(data + 6) / 1e7;
    s.raw_len = raw_len;
    s.z_len = z_len;
    s.crc = rd_u32(data + 18);
    s.filled = 0;
    s.corrupt = false;
    s.meta_us = esp_timer_get_time();
}

static void on_chunk(const uint8_t *data, uint16_t len)
{
    if (len < 5 || !s.have_meta || s.busy) {
        return;
    }
    uint32_t offset = rd_u24(data + 1);
    uint16_t n = (uint16_t)(len - 4);
    if (s.corrupt) {
        return;
    }
    if (offset != s.filled || offset + n > s.z_len) {
        ESP_LOGW(TAG, "chunk gap at %lu, want %lu", (unsigned long)offset, (unsigned long)s.filled);
        s.corrupt = true;
        return;
    }
    memcpy(s.zbuf + offset, data + 4, n);
    s.filled += n;
}

static void on_commit(const uint8_t *data, uint16_t len)
{
    if (len < 3) {
        return;
    }
    uint16_t id = rd_u16(data + 1);
    if (!s.have_meta || id != s.frame_id) {
        frame_result(id, FRAME_GAP, 0, 0);
        return;
    }
    s.have_meta = false;
    if (s.corrupt || s.filled != s.z_len) {
        frame_result(id, FRAME_GAP, 0, 0);
        return;
    }
    if (esp_rom_crc32_le(0, s.zbuf, s.z_len) != s.crc) {
        ESP_LOGW(TAG, "frame crc mismatch");
        frame_result(id, FRAME_CRC, 0, 0);
        return;
    }
    s.busy = true;
    s.job_id = id;
    s.job_lat = s.meta_lat;
    s.job_lng = s.meta_lng;
    s.job_raw = s.raw_len;
    s.job_z = s.z_len;
    s.job_us = s.meta_us;
    xSemaphoreGive(job_sem);
}

static void on_settings(const uint8_t *data, uint16_t len)
{
    for (uint16_t i = 1; i + 1 < len; i += 2) {
        settings_set(data[i], data[i + 1]);
    }
}

void nav_on_packet(const uint8_t *data, uint16_t len)
{
    if (data == NULL || len == 0) {
        return;
    }
    if (data[0] == 0x07) {
        on_settings(data, len);
        return;
    }
    if (data[0] == 0x08) {
        nav_send_settings();
        return;
    }
    if (data[0] == 0x0A) {
        speak_on_packet(data, len);
        return;
    }
    xSemaphoreTake(s.mu, portMAX_DELAY);
    switch (data[0]) {
    case 0x01:
        on_nav(data, len);
        break;
    case 0x05:
        on_meta(data, len);
        break;
    case 0x02:
        on_chunk(data, len);
        break;
    case 0x06:
        on_commit(data, len);
        break;
    case 0x09:
        if (len >= 20) {
            memcpy(s.wx, data, 20);
            s.wx_us = esp_timer_get_time();
        }
        break;
    default:
        break;
    }
    xSemaphoreGive(s.mu);
}

void nav_send_settings(void)
{
    uint8_t out[2 + SET_COUNT * 2];
    out[0] = 0x81;
    int n = settings_pack(out + 2, sizeof(out) - 2);
    out[1] = (uint8_t)(n / 2);
    ble_nav_notify(out, (uint16_t)(n + 2));
}

void nav_send_status(int battery, bool charging)
{
    uint8_t out[10];
    out[0] = 0x82;
    out[1] = (uint8_t)(battery < 0 ? 0xFF : battery);
    out[2] = charging ? 1 : 0;
    out[3] = FW_VER_MAJOR;
    out[4] = FW_VER_MINOR;
    xSemaphoreTake(s.mu, portMAX_DELAY);
    uint32_t frames = s.frames;
    xSemaphoreGive(s.mu);
    out[5] = (uint8_t)(frames & 0xff);
    out[6] = (uint8_t)(frames >> 8);
    out[7] = 0;
    out[8] = 0;
    out[9] = 0;
    ble_nav_notify(out, sizeof(out));
}

void nav_copy_view(nav_view_t *out)
{
    xSemaphoreTake(s.mu, portMAX_DELAY);
    memset(out, 0, sizeof(*out));
    int64_t now = esp_timer_get_time();
    out->connected = s.connected;
    out->has_nav = s.has_nav;
    out->fresh = s.has_nav && now - s.nav_us < 3000000;
    out->speed_kmh = s.speed_kmh;
    out->bearing_deg = s.bearing_deg;
    out->dist_turn_m = s.dist_turn_m;
    out->remain_m = s.remain_m;
    out->eta_min = s.eta_min;
    out->maneuver = s.maneuver;
    out->lat = s.lat;
    out->lng = s.lng;
    memcpy(out->name, s.name, sizeof(out->name));
    out->speed_limit = s.speed_limit;
    out->flags = s.flags;
    out->light_dist = s.light_dist;
    out->lights_left = s.lights_left;
    out->cam_dist = s.cam_dist;
    out->progress_pm = s.progress_pm;
    if (s.clock_min != NAV_NONE16) {
        uint32_t mins = s.clock_min + (uint32_t)((now - s.clock_us) / 60000000);
        out->clock_min = (uint16_t)(mins % 1440);
    } else {
        out->clock_min = NAV_NONE16;
    }
    out->next_maneuver = s.next_maneuver;
    out->sign_mnv = s.sign_mnv;
    out->sign_dist_m = s.sign_dist_m;
    out->dl_pct = s.dl_pct <= 100 ? s.dl_pct : -1;
    out->nav_us = s.nav_us;
    out->nav_seq = s.nav_seq;
    if (s.busy) {
        out->map_rx_pct = 100;
    } else if (s.have_meta && s.z_len > 0) {
        out->map_rx_pct = (int)((uint64_t)s.filled * 100 / s.z_len);
    } else {
        out->map_rx_pct = -1;
    }
    out->map_frames = s.frames;
    out->map_bytes = s.last_bytes;
    out->map_ms = s.last_ms;
    out->wx_ok = s.wx_us != 0 && now - s.wx_us < 3LL * 3600 * 1000000;
    if (out->wx_ok) {
        out->wx_temp = (int8_t)s.wx[1];
        out->wx_kind = s.wx[2];
        out->wx_rain_in = s.wx[3];
        out->wx_pop = s.wx[4];
        out->wx_tmin = (int8_t)s.wx[5];
        out->wx_tmax = (int8_t)s.wx[6];
        out->wx_wind = s.wx[7];
        memcpy(out->wx_hours, s.wx + 8, 12);
    }
    out->grade_pct = s.grade_pct;
    out->ahead_kind = s.ahead_kind;
    out->ahead_dist = s.ahead_dist;
    out->ahead_rise = s.ahead_rise;
    out->ascent_m = s.ascent_m;
    out->descent_m = s.descent_m;
    xSemaphoreGive(s.mu);
}

const vec_geom_t *nav_geom_acquire(uint32_t *version)
{
    xSemaphoreTake(draw_mu, portMAX_DELAY);
    if (s.live == NULL || !s.live->ok) {
        return NULL;
    }
    if (version != NULL) {
        *version = s.version;
    }
    return s.live;
}

void nav_geom_release(void)
{
    xSemaphoreGive(draw_mu);
}
