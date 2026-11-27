#include "settings.h"

#include <string.h>

#include "esp_log.h"
#include "esp_timer.h"
#include "nvs.h"

static const char *TAG = "set";

static const uint8_t kDefault[SET_COUNT] = {0, 80, 0, 0, 1, 1, 0, 0, 3, 64, 1, 1, 70};
static const uint8_t kMin[SET_COUNT] = {0, 10, 0, 0, 0, 0, 0, 0, 0, 24, 0, 0, 0};
static const uint8_t kMax[SET_COUNT] = {0, 100, 2, 1, 1, 1, 1, 1, 6, 192, 1, 1, 100};

static volatile uint8_t vals[SET_COUNT];
static volatile bool dirty;
static volatile bool changed;
static int64_t dirty_at;

static uint8_t clamp_val(int key, int v)
{
    if (v < kMin[key]) {
        v = kMin[key];
    }
    if (v > kMax[key]) {
        v = kMax[key];
    }
    if (key == SET_LEAD) {
        v = v < 2 ? 0 : (v < 5 ? 3 : 6);
    }
    return (uint8_t)v;
}

void settings_init(void)
{
    for (int k = 0; k < SET_COUNT; k++) {
        vals[k] = kDefault[k];
    }
    nvs_handle_t h;
    if (nvs_open("hud", NVS_READONLY, &h) == ESP_OK) {
        uint8_t blob[SET_COUNT];
        size_t len = sizeof(blob);
        if (nvs_get_blob(h, "set", blob, &len) == ESP_OK) {
            for (int k = 1; k < SET_COUNT && k < (int)len; k++) {
                vals[k] = clamp_val(k, blob[k]);
            }
        }
        nvs_close(h);
    }
    dirty = false;
    changed = true;
}

uint8_t settings_get(int key)
{
    if (key <= 0 || key >= SET_COUNT) {
        return 0;
    }
    return vals[key];
}

bool settings_set(int key, uint8_t value)
{
    if (key <= 0 || key >= SET_COUNT) {
        return false;
    }
    uint8_t v = clamp_val(key, value);
    if (vals[key] == v) {
        return false;
    }
    vals[key] = v;
    dirty = true;
    changed = true;
    dirty_at = esp_timer_get_time();
    return true;
}

void settings_reset(void)
{
    for (int k = 1; k < SET_COUNT; k++) {
        vals[k] = kDefault[k];
    }
    dirty = true;
    changed = true;
    dirty_at = 0;
}

void settings_flush(bool force)
{
    if (!dirty) {
        return;
    }
    if (!force && esp_timer_get_time() - dirty_at < 3000000) {
        return;
    }
    uint8_t blob[SET_COUNT];
    for (int k = 0; k < SET_COUNT; k++) {
        blob[k] = vals[k];
    }
    nvs_handle_t h;
    if (nvs_open("hud", NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_blob(h, "set", blob, sizeof(blob));
        nvs_commit(h);
        nvs_close(h);
        dirty = false;
    } else {
        ESP_LOGW(TAG, "nvs open failed");
    }
}

int settings_pack(uint8_t *out, int cap)
{
    int n = 0;
    for (int k = 1; k < SET_COUNT && n + 2 <= cap; k++) {
        out[n++] = (uint8_t)k;
        out[n++] = vals[k];
    }
    return n;
}

bool settings_take_changed(void)
{
    bool c = changed;
    changed = false;
    return c;
}
