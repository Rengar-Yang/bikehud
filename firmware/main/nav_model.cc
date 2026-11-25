#include "nav_model.h"

#include <string.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "wifi_map.h"

static const char *TAG = "nav";

static struct {
    SemaphoreHandle_t mu;
    bool connected;
    bool has_nav;
    TickType_t nav_tick;
    float speed_kmh;
    float bearing_deg;
    uint32_t dist_turn_m;
    uint32_t remain_m;
    uint16_t eta_min;
    uint8_t maneuver;
    uint8_t local_hour;
    bool hour_valid;
    double lat;
    double lng;
    char name[32];

    bool have_meta;
    double meta_lat;
    double meta_lng;
    uint32_t meta_len;
    uint8_t *buf;
    uint32_t filled;
    bool corrupt;
    vec_geom_t *live;
    uint32_t geom_epoch;
} s;

static vec_geom_t *scratch;

static vec_geom_t *alloc_geom(void)
{
    vec_geom_t *g = (vec_geom_t *)heap_caps_calloc(1, sizeof(vec_geom_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (g == NULL) {
        g = (vec_geom_t *)heap_caps_calloc(1, sizeof(vec_geom_t), MALLOC_CAP_8BIT);
    }
    return g;
}

static uint16_t rd_u16(const uint8_t *p)
{
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static int16_t rd_i16(const uint8_t *p)
{
    return (int16_t)rd_u16(p);
}

static uint32_t rd_u32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

void nav_model_init(void)
{
    memset(&s, 0, sizeof(s));
    s.mu = xSemaphoreCreateMutex();
    s.buf = (uint8_t *)heap_caps_malloc(VEC_MAX_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (s.buf == NULL) {
        s.buf = (uint8_t *)heap_caps_malloc(VEC_MAX_BYTES, MALLOC_CAP_8BIT);
    }
    if (s.buf == NULL) {
        ESP_LOGE(TAG, "vector buffer alloc failed");
    }
    scratch = alloc_geom();
    s.live = alloc_geom();
    if (scratch == NULL || s.live == NULL) {
        ESP_LOGE(TAG, "geom alloc failed");
    }
}

void nav_on_link(bool connected)
{
    xSemaphoreTake(s.mu, portMAX_DELAY);
    s.connected = connected;
    if (!connected) {
        s.filled = 0;
        s.corrupt = false;
        s.have_meta = false;
    }
    xSemaphoreGive(s.mu);
}

static void on_nav(const uint8_t *data, uint16_t len)
{
    if (len < 57) {
        return;
    }
    s.has_nav = true;
    s.nav_tick = xTaskGetTickCount();
    s.speed_kmh = rd_u16(data + 1) / 10.0f;
    s.bearing_deg = rd_u16(data + 3) / 10.0f;
    s.dist_turn_m = rd_u32(data + 5);
    s.remain_m = rd_u32(data + 9);
    s.eta_min = rd_u16(data + 13);
    s.maneuver = data[15];
    s.lat = (int32_t)rd_u32(data + 16) / 1e7;
    s.lng = (int32_t)rd_u32(data + 20) / 1e7;
    if (data[24] <= 23) {
        s.local_hour = data[24];
        s.hour_valid = true;
    }
    memcpy(s.name, data + 25, 31);
    s.name[31] = 0;
}

static bool parse_geom(const uint8_t *buf, uint32_t len)
{
    if (scratch == NULL || s.live == NULL) {
        return false;
    }
    vec_geom_t *g = scratch;
    int npt = 0;
    int nroad = 0;
    int nlabel = 0;
    uint32_t i = 0;
    while (i + 2 <= len && nroad < VEC_MAX_ROADS) {
        uint8_t cls = buf[i++];
        uint8_t n = buf[i++];
        if (cls == CLS_LABEL || (cls >= CLS_ICON_LIGHT && cls <= CLS_ICON_SHOP)) {
            if (n != 1 || i + 5 > len) {
                return false;
            }
            int16_t e = rd_i16(buf + i);
            int16_t north = rd_i16(buf + i + 2);
            i += 4;
            uint8_t nlen = buf[i++];
            if (nlen >= VEC_LABEL_CHARS || i + nlen > len) {
                return false;
            }
            /* 地图只保留红绿灯/地铁/超市；地名标签不进标签表，省名额给图标 */
            bool keep_icon = (cls == CLS_ICON_LIGHT || cls == CLS_ICON_SUBWAY || cls == CLS_ICON_SHOP);
            if (keep_icon && nlabel < VEC_MAX_LABELS) {
                vec_label_t *lab = &g->labels[nlabel++];
                lab->e = e;
                lab->n = north;
                lab->kind = cls;
                lab->name[0] = 0;
            }
            i += nlen;
            continue;
        }
        if (n < 2 || n > 40 || i + (uint32_t)n * 4 > len || npt + n > VEC_MAX_PTS) {
            return false;
        }
        uint16_t begin = (uint16_t)npt;
        for (uint8_t k = 0; k < n; k++) {
            g->pts[npt].e = rd_i16(buf + i);
            g->pts[npt].n = rd_i16(buf + i + 2);
            i += 4;
            npt++;
        }
        g->roads[nroad].cls = cls;
        g->roads[nroad].n = n;
        g->roads[nroad].begin = begin;
        nroad++;
    }
    if (i != len || (nroad == 0 && nlabel == 0)) {
        return false;
    }
    g->npt = npt;
    g->nroad = nroad;
    g->nlabel = nlabel;
    g->lat = s.meta_lat;
    g->lng = s.meta_lng;
    g->ok = true;
    vec_geom_t *tmp = s.live;
    s.live = scratch;
    scratch = tmp;
    s.geom_epoch++;
    ESP_LOGI(TAG, "map roads %d points %d icons %d epoch %u", nroad, npt, nlabel, (unsigned)s.geom_epoch);
    return true;
}

static void on_meta(const uint8_t *data, uint16_t len)
{
    if (len < 16 || data[1] != 2 || s.buf == NULL) {
        return;
    }
    uint16_t nbytes = rd_u16(data + 10);
    if (nbytes < 4 || nbytes > VEC_MAX_BYTES) {
        ESP_LOGW(TAG, "reject roads %u", nbytes);
        s.have_meta = false;
        return;
    }
    s.have_meta = true;
    s.meta_lat = (int32_t)rd_u32(data + 2) / 1e7;
    s.meta_lng = (int32_t)rd_u32(data + 6) / 1e7;
    s.meta_len = nbytes;
    s.filled = 0;
    s.corrupt = false;
    ESP_LOGI(TAG, "road meta %u bytes", nbytes);
}

static void on_chunk(const uint8_t *data, uint16_t len)
{
    if (len < 5 || s.buf == NULL || !s.have_meta) {
        return;
    }
    uint16_t offset = rd_u16(data + 1);
    uint16_t total = rd_u16(data + 3);
    const uint8_t *payload = data + 5;
    uint16_t n = (uint16_t)(len - 5);
    if (total != s.meta_len || total > VEC_MAX_BYTES) {
        return;
    }
    if (offset == 0) {
        s.filled = 0;
        s.corrupt = false;
    }
    if (s.corrupt || offset != s.filled) {
        s.corrupt = true;
        return;
    }
    if ((uint32_t)offset + n > total) {
        s.corrupt = true;
        return;
    }
    memcpy(s.buf + offset, payload, n);
    s.filled += n;
    if (s.filled >= total) {
        if (!parse_geom(s.buf, total)) {
            ESP_LOGW(TAG, "road parse failed");
            s.have_meta = false;
        }
    }
}

void nav_on_packet(const uint8_t *data, uint16_t len)
{
    if (data == NULL || len == 0) {
        return;
    }
    /* WiFi 启停在锁外，避免阻塞 BLE 回调 */
    if (data[0] == 0x10) {
        ESP_LOGI(TAG, "BLE cmd SoftAP ON (0x10)");
        wifi_map_start();
        return;
    }
    if (data[0] == 0x11) {
        ESP_LOGI(TAG, "BLE cmd SoftAP OFF (0x11)");
        wifi_map_stop();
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
    default:
        break;
    }
    xSemaphoreGive(s.mu);
}

void nav_copy_view(nav_view_t *out)
{
    xSemaphoreTake(s.mu, portMAX_DELAY);
    memset(out, 0, sizeof(*out));
    out->connected = s.connected;
    out->has_nav = s.has_nav;
    out->fresh = s.has_nav && (xTaskGetTickCount() - s.nav_tick) < pdMS_TO_TICKS(3000);
    out->speed_kmh = s.speed_kmh;
    out->bearing_deg = s.bearing_deg;
    out->dist_turn_m = s.dist_turn_m;
    out->remain_m = s.remain_m;
    out->eta_min = s.eta_min;
    out->maneuver = s.maneuver;
    out->local_hour = s.local_hour;
    out->hour_valid = s.hour_valid;
    out->lat = s.lat;
    out->lng = s.lng;
    memcpy(out->name, s.name, sizeof(out->name));
    xSemaphoreGive(s.mu);
}

bool nav_copy_geom(vec_geom_t *out)
{
    bool ok = false;
    xSemaphoreTake(s.mu, portMAX_DELAY);
    if (out != NULL && s.live != NULL && s.live->ok) {
        memcpy(out, s.live, sizeof(*out));
        ok = true;
    }
    xSemaphoreGive(s.mu);
    return ok;
}

uint32_t nav_geom_epoch(void)
{
    xSemaphoreTake(s.mu, portMAX_DELAY);
    uint32_t e = s.geom_epoch;
    xSemaphoreGive(s.mu);
    return e;
}

bool nav_install_vector(const uint8_t *data, uint32_t len, double lat, double lng)
{
    if (data == NULL || len < 4 || len > VEC_MAX_BYTES) {
        return false;
    }
    bool ok = false;
    xSemaphoreTake(s.mu, portMAX_DELAY);
    s.meta_lat = lat;
    s.meta_lng = lng;
    s.have_meta = true;
    ok = parse_geom(data, len);
    if (!ok) {
        ESP_LOGW(TAG, "wifi map parse failed");
    }
    xSemaphoreGive(s.mu);
    return ok;
}
