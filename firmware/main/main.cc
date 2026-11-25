#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "board.h"
#include "ble_nav.h"
#include "driver/ledc.h"
#include "driver/rtc_io.h"
#include "driver/spi_master.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_heap_caps.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_panel_vendor.h"
#include "esp_log.h"
#include "esp_lvgl_port.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "hud_gfx.h"
#include "nav_model.h"
#include "nvs_flash.h"
#include "wifi_map.h"

extern "C" {
extern const lv_font_t font_puhui_20_4;
}

static const char *TAG = "hud";

static lv_obj_t *view;
static lv_obj_t *map_img;
static lv_obj_t *hint;
static lv_obj_t *battery_box;
static lv_obj_t *battery_body;
static lv_obj_t *battery_fill;
static lv_obj_t *battery_cap;
static lv_obj_t *battery_bolt;
static lv_obj_t *speed_label;
static lv_obj_t *unit_label;
static lv_obj_t *zoom_label;
static lv_obj_t *turn_left;
static lv_obj_t *turn_right;
static lv_obj_t *turn_down;
static lv_obj_t *arrow_img_left;
static lv_obj_t *arrow_img_right;
static lv_obj_t *arrow_img_down;
static lv_obj_t *dist_left;
static lv_obj_t *dist_right;
static lv_obj_t *dist_down;
static lv_obj_t *bolt_img;
#define ARROW_W 36
#define ARROW_H 30
#define BOLT_W 10
#define BOLT_H 12
static uint16_t arrow_px_l[ARROW_W * ARROW_H];
static uint16_t arrow_px_r[ARROW_W * ARROW_H];
static uint16_t arrow_px_u[ARROW_W * ARROW_H];
static uint16_t bolt_px[BOLT_W * BOLT_H];
static lv_image_dsc_t arrow_dsc_l;
static lv_image_dsc_t arrow_dsc_r;
static lv_image_dsc_t arrow_dsc_u;
static lv_image_dsc_t bolt_dsc;
static bool night_theme = true;
static lv_obj_t *info_label;
static lv_obj_t *settings;
static lv_obj_t *settings_label;

static lv_image_dsc_t map_dsc;
static bool have_map = false;
static volatile int map_scale = 256;
static vec_geom_t *geom;
#define POI_N 4
static lv_obj_t *poi_lab[POI_N];
static char poi_text[POI_N][VEC_LABEL_CHARS];
static int poi_x[POI_N];
static int poi_y[POI_N];
static int poi_n;
static volatile int brightness = 80;
static volatile bool settings_on = false;
static int battery_pct = -1;
static volatile bool charging = false;
static float batt_smooth = -1.0f;
static int batt_shown = -1;
static bool charge_candidate = false;
static int charge_count = 0;
static adc_oneshot_unit_handle_t adc;
static uint8_t *view_px = NULL;

static uint16_t rgb565(int r, int g, int b);

static void battery_read(void)
{
    if (adc == NULL) {
        return;
    }
    int sum = 0;
    int n = 0;
    for (int i = 0; i < 8; i++) {
        int raw = 0;
        if (adc_oneshot_read(adc, ADC_CHANNEL_7, &raw) == ESP_OK) {
            sum += raw;
            n++;
        }
    }
    if (n == 0) {
        return;
    }
    int value = sum / n + 80;
    const int adc_tab[] = {2030, 2134, 2252, 2370, 2488, 2606};
    const int pct_tab[] = {0, 20, 40, 60, 80, 100};
    int pct = 0;
    if (value >= adc_tab[5]) {
        pct = 100;
    } else if (value > adc_tab[0]) {
        for (int i = 0; i < 5; i++) {
            if (value >= adc_tab[i] && value < adc_tab[i + 1]) {
                pct = pct_tab[i] + (value - adc_tab[i]) * (pct_tab[i + 1] - pct_tab[i]) / (adc_tab[i + 1] - adc_tab[i]);
                break;
            }
        }
    }
    if (batt_smooth < 0.0f) {
        batt_smooth = (float)pct;
    } else {
        batt_smooth = batt_smooth * 0.9f + (float)pct * 0.1f;
    }
    int rounded = ((int)(batt_smooth + 2.5f) / 5) * 5;
    if (rounded > 100) {
        rounded = 100;
    }
    if (batt_shown < 0 || rounded != batt_shown) {
        batt_shown = rounded;
        battery_pct = rounded;
    }
}

static void apply_brightness(void)
{
    ledc_set_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0, 1023 * brightness / 100);
    ledc_update_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0);
}

static void input_task(void *arg)
{
    (void)arg;
    bool boot_was = false;
    bool boot_long = false;
    int64_t boot_down = 0;
    int64_t last_batt = 0;
    while (true) {
        int64_t now = esp_timer_get_time();
        bool boot = gpio_get_level(PIN_BOOT) == 0;
        bool zin = gpio_get_level(PIN_ZOOM_IN) == 0;
        bool zout = gpio_get_level(PIN_ZOOM_OUT) == 0;
        if (zin && !zout) {
            int next = map_scale + 10;
            map_scale = next > 768 ? 768 : next;
        } else if (zout && !zin) {
            int next = map_scale - 10;
            map_scale = next < 96 ? 96 : next;
        }
        if (boot && !boot_was) {
            boot_down = now;
            boot_long = false;
        } else if (boot && !boot_long && now - boot_down > 600000) {
            if (brightness < 60) {
                brightness = 80;
            } else if (brightness < 90) {
                brightness = 100;
            } else {
                brightness = 40;
            }
            apply_brightness();
            boot_long = true;
            settings_on = true;
        } else if (!boot && boot_was && !boot_long && now - boot_down > 40000) {
            settings_on = !settings_on;
        }
        boot_was = boot;
        bool charge_now = gpio_get_level(PIN_CHARGE) == 1;
        if (charge_now == charge_candidate) {
            if (charge_count < 30) {
                charge_count++;
            }
        } else {
            charge_candidate = charge_now;
            charge_count = 0;
        }
        if (charge_count >= 20) {
            charging = charge_candidate;
        }
        if (now - last_batt > 1000000) {
            battery_read();
            last_batt = now;
        }
        vTaskDelay(pdMS_TO_TICKS(40));
    }
}

static void init_inputs(void)
{
    gpio_config_t io = {};
    io.mode = GPIO_MODE_INPUT;
    io.pull_up_en = GPIO_PULLUP_ENABLE;
    io.pull_down_en = GPIO_PULLDOWN_DISABLE;
    io.pin_bit_mask = (1ULL << PIN_BOOT) | (1ULL << PIN_ZOOM_IN) | (1ULL << PIN_ZOOM_OUT);
    gpio_config(&io);

    gpio_config_t charge = {};
    charge.mode = GPIO_MODE_INPUT;
    charge.pull_up_en = GPIO_PULLUP_DISABLE;
    charge.pull_down_en = GPIO_PULLDOWN_DISABLE;
    charge.pin_bit_mask = 1ULL << PIN_CHARGE;
    gpio_config(&charge);

    adc_oneshot_unit_init_cfg_t unit = {};
    unit.unit_id = ADC_UNIT_1;
    unit.ulp_mode = ADC_ULP_MODE_DISABLE;
    if (adc_oneshot_new_unit(&unit, &adc) == ESP_OK) {
        adc_oneshot_chan_cfg_t chan = {};
        chan.atten = ADC_ATTEN_DB_12;
        chan.bitwidth = ADC_BITWIDTH_12;
        adc_oneshot_config_channel(adc, ADC_CHANNEL_7, &chan);
    }
    battery_read();
}

static void fmt_m(char *out, size_t n, uint32_t meters)
{
    if (meters >= 10000) {
        snprintf(out, n, "%.0fkm", meters / 1000.0);
    } else if (meters >= 1000) {
        snprintf(out, n, "%.1fkm", meters / 1000.0);
    } else {
        snprintf(out, n, "%lum", (unsigned long)meters);
    }
}

static void hold_power(void)
{
    rtc_gpio_init(PIN_POWER_HOLD);
    rtc_gpio_set_direction(PIN_POWER_HOLD, RTC_GPIO_MODE_OUTPUT_ONLY);
    rtc_gpio_set_level(PIN_POWER_HOLD, 1);
}

static void backlight_on(void)
{
    ledc_timer_config_t timer = {};
    timer.speed_mode = LEDC_LOW_SPEED_MODE;
    timer.duty_resolution = LEDC_TIMER_10_BIT;
    timer.timer_num = LEDC_TIMER_0;
    timer.freq_hz = 25000;
    timer.clk_cfg = LEDC_AUTO_CLK;
    ESP_ERROR_CHECK(ledc_timer_config(&timer));

    ledc_channel_config_t ch = {};
    ch.gpio_num = PIN_BL;
    ch.speed_mode = LEDC_LOW_SPEED_MODE;
    ch.channel = LEDC_CHANNEL_0;
    ch.timer_sel = LEDC_TIMER_0;
    ch.duty = 1023 * 80 / 100;
    ch.hpoint = 0;
    ESP_ERROR_CHECK(ledc_channel_config(&ch));
}

static void init_lcd(void)
{
    spi_bus_config_t bus = {};
    bus.mosi_io_num = PIN_MOSI;
    bus.miso_io_num = GPIO_NUM_NC;
    bus.sclk_io_num = PIN_SCLK;
    bus.quadwp_io_num = GPIO_NUM_NC;
    bus.quadhd_io_num = GPIO_NUM_NC;
    bus.max_transfer_sz = LCD_W * LCD_H * (int)sizeof(uint16_t);
    ESP_ERROR_CHECK(spi_bus_initialize(LCD_HOST, &bus, SPI_DMA_CH_AUTO));

    esp_lcd_panel_io_handle_t io = NULL;
    esp_lcd_panel_io_spi_config_t io_cfg = {};
    io_cfg.cs_gpio_num = PIN_CS;
    io_cfg.dc_gpio_num = PIN_DC;
    io_cfg.spi_mode = 3;
    io_cfg.pclk_hz = 80 * 1000 * 1000;
    io_cfg.trans_queue_depth = 10;
    io_cfg.lcd_cmd_bits = 8;
    io_cfg.lcd_param_bits = 8;
    ESP_ERROR_CHECK(esp_lcd_new_panel_io_spi(LCD_HOST, &io_cfg, &io));

    esp_lcd_panel_handle_t panel = NULL;
    esp_lcd_panel_dev_config_t panel_cfg = {};
    panel_cfg.reset_gpio_num = PIN_RST;
    panel_cfg.rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB;
    panel_cfg.bits_per_pixel = 16;
    ESP_ERROR_CHECK(esp_lcd_new_panel_st7789(io, &panel_cfg, &panel));
    ESP_ERROR_CHECK(esp_lcd_panel_reset(panel));
    ESP_ERROR_CHECK(esp_lcd_panel_init(panel));
    ESP_ERROR_CHECK(esp_lcd_panel_invert_color(panel, true));
    ESP_ERROR_CHECK(esp_lcd_panel_disp_on_off(panel, true));

    lvgl_port_cfg_t port_cfg = ESP_LVGL_PORT_INIT_CONFIG();
    port_cfg.task_priority = 2;
    port_cfg.timer_period_ms = 30;
    ESP_ERROR_CHECK(lvgl_port_init(&port_cfg));

    const lvgl_port_display_cfg_t disp = {
        .io_handle = io,
        .panel_handle = panel,
        .control_handle = nullptr,
        .buffer_size = (uint32_t)LCD_W * 20,
        .double_buffer = false,
        .trans_size = 0,
        .hres = LCD_W,
        .vres = LCD_H,
        .monochrome = false,
        .rotation = {.swap_xy = false, .mirror_x = false, .mirror_y = false},
        .color_format = LV_COLOR_FORMAT_RGB565,
        .flags = {.buff_dma = 1, .buff_spiram = 0, .sw_rotate = 0, .swap_bytes = 1, .full_refresh = 0, .direct_mode = 0},
    };
    if (lvgl_port_add_disp(&disp) == NULL) {
        ESP_LOGE(TAG, "lvgl display failed");
    }
}

static lv_obj_t *make_label(lv_obj_t *parent)
{
    lv_obj_t *label = lv_label_create(parent);
    lv_obj_set_style_text_font(label, &font_puhui_20_4, 0);
    lv_obj_set_style_text_color(label, lv_color_hex(0xF7F8FA), 0);
    return label;
}

static lv_obj_t *make_chip(lv_obj_t *parent, int x, int y, int w, int h)
{
    lv_obj_t *chip = lv_obj_create(parent);
    lv_obj_set_pos(chip, x, y);
    lv_obj_set_size(chip, w, h);
    lv_obj_set_style_pad_all(chip, 0, 0);
    lv_obj_set_style_radius(chip, 12, 0);
    lv_obj_set_style_border_width(chip, 0, 0);
    lv_obj_set_style_bg_color(chip, lv_color_hex(0x07090D), 0);
    lv_obj_set_style_bg_opa(chip, 186, 0);
    lv_obj_clear_flag(chip, LV_OBJ_FLAG_SCROLLABLE);
    return chip;
}

static void bind_rgb_image(lv_image_dsc_t *dsc, const uint16_t *px, int w, int h)
{
    memset(dsc, 0, sizeof(*dsc));
    dsc->header.magic = LV_IMAGE_HEADER_MAGIC;
    dsc->header.cf = LV_COLOR_FORMAT_RGB565;
    dsc->header.flags = LV_IMAGE_FLAGS_MODIFIABLE;
    dsc->header.w = w;
    dsc->header.h = h;
    dsc->header.stride = w * 2;
    dsc->data_size = (uint32_t)w * h * 2;
    dsc->data = (const uint8_t *)px;
}

static lv_obj_t *make_turn_panel(lv_obj_t *parent, int x, int y, int w, int h, lv_obj_t **img_out, lv_obj_t **dist_out,
                                 lv_image_dsc_t *dsc)
{
    /* 箭头位图底色与框同色不透明，避免半透明框里嵌深色块 */
    lv_obj_t *panel = make_chip(parent, x, y, w, h);
    lv_obj_set_style_radius(panel, 12, 0);
    lv_obj_set_style_bg_color(panel, lv_color_hex(0x0A0C10), 0);
    lv_obj_set_style_bg_opa(panel, LV_OPA_COVER, 0);
    lv_obj_t *img = lv_image_create(panel);
    lv_image_set_src(img, dsc);
    lv_obj_align(img, LV_ALIGN_TOP_MID, 0, 4);
    lv_obj_t *dist = make_label(panel);
    lv_obj_set_width(dist, w - 6);
    lv_obj_set_style_text_align(dist, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_text(dist, "");
    lv_obj_align(dist, LV_ALIGN_BOTTOM_MID, 0, -6);
    lv_obj_add_flag(panel, LV_OBJ_FLAG_HIDDEN);
    *img_out = img;
    *dist_out = dist;
    return panel;
}

static void build_battery(lv_obj_t *parent)
{
    /* 参考图：电池在顶部中央、速度上方 */
    battery_box = lv_obj_create(parent);
    lv_obj_set_pos(battery_box, 103, 2);
    lv_obj_set_size(battery_box, 34, 16);
    lv_obj_set_style_pad_all(battery_box, 0, 0);
    lv_obj_set_style_bg_opa(battery_box, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(battery_box, 0, 0);
    lv_obj_clear_flag(battery_box, LV_OBJ_FLAG_SCROLLABLE);

    battery_body = lv_obj_create(battery_box);
    lv_obj_set_pos(battery_body, 0, 1);
    lv_obj_set_size(battery_body, 28, 14);
    lv_obj_set_style_pad_all(battery_body, 0, 0);
    lv_obj_set_style_radius(battery_body, 3, 0);
    lv_obj_set_style_border_width(battery_body, 2, 0);
    lv_obj_set_style_border_color(battery_body, lv_color_hex(0x2ECC71), 0);
    lv_obj_set_style_bg_opa(battery_body, LV_OPA_TRANSP, 0);
    lv_obj_clear_flag(battery_body, LV_OBJ_FLAG_SCROLLABLE);

    battery_fill = lv_obj_create(battery_body);
    lv_obj_set_pos(battery_fill, 2, 2);
    lv_obj_set_size(battery_fill, 20, 6);
    lv_obj_set_style_pad_all(battery_fill, 0, 0);
    lv_obj_set_style_radius(battery_fill, 1, 0);
    lv_obj_set_style_border_width(battery_fill, 0, 0);
    lv_obj_set_style_bg_color(battery_fill, lv_color_hex(0x3DDC84), 0);
    lv_obj_clear_flag(battery_fill, LV_OBJ_FLAG_SCROLLABLE);

    battery_cap = lv_obj_create(battery_box);
    lv_obj_set_pos(battery_cap, 28, 4);
    lv_obj_set_size(battery_cap, 3, 8);
    lv_obj_set_style_pad_all(battery_cap, 0, 0);
    lv_obj_set_style_radius(battery_cap, 1, 0);
    lv_obj_set_style_border_width(battery_cap, 0, 0);
    lv_obj_set_style_bg_color(battery_cap, lv_color_hex(0x2ECC71), 0);
    lv_obj_clear_flag(battery_cap, LV_OBJ_FLAG_SCROLLABLE);

    /* 闪电挂在电量条上，背景随电量色更新，避免盖住电池外框 */
    bolt_img = lv_image_create(battery_body);
    lv_obj_align(bolt_img, LV_ALIGN_CENTER, 0, 0);
    lv_obj_add_flag(bolt_img, LV_OBJ_FLAG_HIDDEN);
    battery_bolt = bolt_img;
}

static void update_battery_icon(void)
{
    int pct = battery_pct < 0 ? 0 : (battery_pct > 100 ? 100 : battery_pct);
    int inner_w = 22;
    int fill_w = (inner_w * pct + 50) / 100;
    if (pct > 0 && fill_w < 2) {
        fill_w = 2;
    }
    if (fill_w > inner_w) {
        fill_w = inner_w;
    }
    lv_obj_set_width(battery_fill, fill_w);
    int fr = 61, fg = 220, fb = 132;
    if (pct <= 20) {
        fr = 255;
        fg = 59;
        fb = 48;
    } else if (pct <= 50) {
        fr = 255;
        fg = 204;
        fb = 0;
    }
    lv_obj_set_style_bg_color(battery_fill, lv_color_hex((fr << 16) | (fg << 8) | fb), 0);
    if (charging) {
        hud_draw_bolt(bolt_px, BOLT_W, BOLT_H, rgb565(255, 255, 255), rgb565(fr, fg, fb));
        bind_rgb_image(&bolt_dsc, bolt_px, BOLT_W, BOLT_H);
        lv_image_cache_drop(&bolt_dsc);
        lv_image_set_src(bolt_img, &bolt_dsc);
        lv_obj_clear_flag(bolt_img, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(bolt_img, LV_OBJ_FLAG_HIDDEN);
    }
}

static void build_ui(void)
{
    lv_obj_t *scr = lv_screen_active();
    lv_obj_set_style_bg_color(scr, lv_color_hex(0x0B0E14), 0);
    lv_obj_clear_flag(scr, LV_OBJ_FLAG_SCROLLABLE);

    view = lv_obj_create(scr);
    lv_obj_set_pos(view, 0, 0);
    lv_obj_set_size(view, VIEW_W, VIEW_H);
    lv_obj_set_style_pad_all(view, 0, 0);
    lv_obj_set_style_radius(view, 0, 0);
    lv_obj_set_style_border_width(view, 0, 0);
    lv_obj_set_style_bg_color(view, lv_color_hex(0x1A1F28), 0);
    lv_obj_set_style_bg_opa(view, LV_OPA_COVER, 0);
    lv_obj_clear_flag(view, LV_OBJ_FLAG_SCROLLABLE);

    map_img = lv_image_create(view);
    lv_obj_add_flag(map_img, LV_OBJ_FLAG_HIDDEN);

    hint = make_label(view);
    lv_label_set_text(hint, "...");
    lv_obj_set_style_text_color(hint, lv_color_hex(0x9AA3B2), 0);
    lv_obj_center(hint);
    for (int i = 0; i < POI_N; i++) {
        poi_lab[i] = make_label(view);
        lv_obj_set_style_text_color(poi_lab[i], lv_color_hex(0x243040), 0);
        lv_obj_set_style_bg_color(poi_lab[i], lv_color_hex(0xF7F3E8), 0);
        lv_obj_set_style_bg_opa(poi_lab[i], 210, 0);
        lv_obj_set_style_radius(poi_lab[i], 4, 0);
        lv_obj_set_style_pad_left(poi_lab[i], 3, 0);
        lv_obj_set_style_pad_right(poi_lab[i], 3, 0);
        lv_obj_set_style_pad_top(poi_lab[i], 1, 0);
        lv_obj_set_style_pad_bottom(poi_lab[i], 1, 0);
        lv_obj_add_flag(poi_lab[i], LV_OBJ_FLAG_HIDDEN);
    }

    build_battery(scr);

    /* 速度在电池下方；底色略透以免挡太多地图 */
    lv_obj_t *speed_chip = make_chip(scr, 78, 18, 84, 40);
    lv_obj_set_style_bg_opa(speed_chip, 150, 0);
    speed_label = make_label(speed_chip);
    lv_obj_set_style_text_color(speed_label, lv_color_hex(0xFFFFFF), 0);
    lv_obj_align(speed_label, LV_ALIGN_TOP_MID, 0, 1);
    lv_label_set_text(speed_label, "0");

    unit_label = make_label(speed_chip);
    lv_obj_set_style_text_color(unit_label, lv_color_hex(0xD7DDE6), 0);
    lv_obj_align(unit_label, LV_ALIGN_BOTTOM_MID, 0, -1);
    lv_label_set_text(unit_label, "km/h");

    zoom_label = make_label(scr);
    lv_obj_set_style_text_color(zoom_label, lv_color_hex(0xA8B0BD), 0);
    lv_obj_align(zoom_label, LV_ALIGN_TOP_RIGHT, -8, 8);
    lv_label_set_text(zoom_label, "1.0×");

    uint16_t arrow_bg = rgb565(10, 12, 16); /* 与转向框 0x0A0C10 一致 */
    uint16_t arrow_fg = rgb565(255, 255, 255);
    hud_draw_turn_arrow(arrow_px_l, ARROW_W, ARROW_H, 0, arrow_fg, arrow_bg);
    hud_draw_turn_arrow(arrow_px_r, ARROW_W, ARROW_H, 1, arrow_fg, arrow_bg);
    hud_draw_turn_arrow(arrow_px_u, ARROW_W, ARROW_H, 2, arrow_fg, arrow_bg);
    bind_rgb_image(&arrow_dsc_l, arrow_px_l, ARROW_W, ARROW_H);
    bind_rgb_image(&arrow_dsc_r, arrow_px_r, ARROW_W, ARROW_H);
    bind_rgb_image(&arrow_dsc_u, arrow_px_u, ARROW_W, ARROW_H);

    /* 加大转向框，三位数距离（如 900m）不再顶进箭头 */
    turn_left = make_turn_panel(scr, 2, 68, 72, 92, &arrow_img_left, &dist_left, &arrow_dsc_l);
    turn_right = make_turn_panel(scr, 166, 68, 72, 92, &arrow_img_right, &dist_right, &arrow_dsc_r);
    turn_down = make_turn_panel(scr, 78, 140, 84, 72, &arrow_img_down, &dist_down, &arrow_dsc_u);

    info_label = make_label(scr);
    lv_obj_set_width(info_label, 220);
    lv_obj_set_style_text_align(info_label, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_color(info_label, lv_color_hex(0xE8EDF5), 0);
    lv_obj_set_style_bg_color(info_label, lv_color_hex(0x0A0C10), 0);
    lv_obj_set_style_bg_opa(info_label, 180, 0);
    lv_obj_set_style_pad_left(info_label, 4, 0);
    lv_obj_set_style_pad_right(info_label, 4, 0);
    lv_obj_set_style_pad_top(info_label, 2, 0);
    lv_obj_set_style_pad_bottom(info_label, 2, 0);
    lv_obj_set_style_radius(info_label, 6, 0);
    lv_label_set_long_mode(info_label, LV_LABEL_LONG_SCROLL_CIRCULAR);
    lv_obj_align(info_label, LV_ALIGN_BOTTOM_MID, 0, -4);
    lv_label_set_text(info_label, "等待导航");

    settings = make_chip(scr, 18, 58, 204, 136);
    lv_obj_set_style_bg_opa(settings, 230, 0);
    settings_label = make_label(settings);
    lv_obj_set_width(settings_label, 192);
    lv_obj_set_pos(settings_label, 8, 8);
    lv_label_set_text(settings_label, "设置");
    lv_obj_add_flag(settings, LV_OBJ_FLAG_HIDDEN);
}

static void bind_view(void)
{
    memset(&map_dsc, 0, sizeof(map_dsc));
    map_dsc.header.magic = LV_IMAGE_HEADER_MAGIC;
    map_dsc.header.cf = LV_COLOR_FORMAT_RGB565;
    map_dsc.header.flags = LV_IMAGE_FLAGS_MODIFIABLE;
    map_dsc.header.w = VIEW_W;
    map_dsc.header.h = VIEW_H;
    map_dsc.header.stride = VIEW_W * 2;
    map_dsc.data_size = VIEW_W * VIEW_H * 2;
    map_dsc.data = view_px;
    lv_image_cache_drop(&map_dsc);
    lv_image_set_src(map_img, &map_dsc);
    lv_obj_set_pos(map_img, 0, 0);
}

static uint16_t rgb565(int r, int g, int b)
{
    return (uint16_t)(((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3));
}

static void fill_view(uint16_t color)
{
    uint16_t *px = (uint16_t *)view_px;
    int n = VIEW_W * VIEW_H;
    for (int i = 0; i < n; i++) {
        px[i] = color;
    }
}

static void stamp(int x, int y, int rad, uint16_t color)
{
    int r2 = rad * rad + rad;
    for (int dy = -rad; dy <= rad; dy++) {
        int yy = y + dy;
        if ((unsigned)yy >= VIEW_H) {
            continue;
        }
        uint16_t *row = ((uint16_t *)view_px) + yy * VIEW_W;
        for (int dx = -rad; dx <= rad; dx++) {
            if (dx * dx + dy * dy > r2) {
                continue;
            }
            int xx = x + dx;
            if ((unsigned)xx >= VIEW_W) {
                continue;
            }
            row[xx] = color;
        }
    }
}

static void stroke(int x0, int y0, int x1, int y1, int rad, uint16_t color)
{
    int dx = x1 - x0;
    int sx = x0 < x1 ? 1 : -1;
    if (dx < 0) {
        dx = -dx;
    }
    int dy = y1 - y0;
    int sy = y0 < y1 ? 1 : -1;
    if (dy < 0) {
        dy = -dy;
    }
    dy = -dy;
    int err = dx + dy;
    for (;;) {
        stamp(x0, y0, rad, color);
        if (x0 == x1 && y0 == y1) {
            break;
        }
        int e2 = err << 1;
        if (e2 >= dy) {
            err += dy;
            x0 += sx;
        }
        if (e2 <= dx) {
            err += dx;
            y0 += sy;
        }
    }
}

static int outcode(int x, int y)
{
    int c = 0;
    if (x < -8) {
        c |= 1;
    }
    if (x >= VIEW_W + 8) {
        c |= 2;
    }
    if (y < -8) {
        c |= 4;
    }
    if (y >= VIEW_H + 8) {
        c |= 8;
    }
    return c;
}

static int clamp_xy(int v)
{
    if (v > 6000) {
        return 6000;
    }
    if (v < -6000) {
        return -6000;
    }
    return v;
}

static bool clip_seg(int *x0, int *y0, int *x1, int *y1)
{
    int c0 = outcode(*x0, *y0);
    int c1 = outcode(*x1, *y1);
    for (int n = 0; n < 8; n++) {
        if ((c0 | c1) == 0) {
            return true;
        }
        if (c0 & c1) {
            return false;
        }
        int c = c0 != 0 ? c0 : c1;
        int x = *x0;
        int y = *y0;
        if ((c & 12) && *y1 == *y0) {
            return false;
        }
        if ((c & 3) && *x1 == *x0) {
            return false;
        }
        if (c & 4) {
            y = -8;
            x = *x0 + (int)(((int32_t)(*x1 - *x0) * (y - *y0)) / (*y1 - *y0));
        } else if (c & 8) {
            y = VIEW_H + 7;
            x = *x0 + (int)(((int32_t)(*x1 - *x0) * (y - *y0)) / (*y1 - *y0));
        } else if (c & 1) {
            x = -8;
            y = *y0 + (int)(((int32_t)(*y1 - *y0) * (x - *x0)) / (*x1 - *x0));
        } else {
            x = VIEW_W + 7;
            y = *y0 + (int)(((int32_t)(*y1 - *y0) * (x - *x0)) / (*x1 - *x0));
        }
        if (c == c0) {
            *x0 = x;
            *y0 = y;
            c0 = outcode(x, y);
        } else {
            *x1 = x;
            *y1 = y;
            c1 = outcode(x, y);
        }
    }
    return false;
}

static void fill_tri(int x0, int y0, int x1, int y1, int x2, int y2, uint16_t color)
{
    if (y0 > y1) {
        int tx = x0, ty = y0;
        x0 = x1;
        y0 = y1;
        x1 = tx;
        y1 = ty;
    }
    if (y1 > y2) {
        int tx = x1, ty = y1;
        x1 = x2;
        y1 = y2;
        x2 = tx;
        y2 = ty;
    }
    if (y0 > y1) {
        int tx = x0, ty = y0;
        x0 = x1;
        y0 = y1;
        x1 = tx;
        y1 = ty;
    }
    if (y0 == y2) {
        return;
    }
    for (int y = y0; y <= y2; y++) {
        if ((unsigned)y >= VIEW_H) {
            continue;
        }
        int xa;
        int xb;
        if (y < y1 || y1 == y0) {
            xa = x0 + (int)(((int32_t)(x2 - x0) * (y - y0)) / (y2 - y0));
            xb = y1 == y0 ? x1 : x0 + (int)(((int32_t)(x1 - x0) * (y - y0)) / (y1 - y0));
        } else {
            xa = x0 + (int)(((int32_t)(x2 - x0) * (y - y0)) / (y2 - y0));
            xb = y2 == y1 ? x1 : x1 + (int)(((int32_t)(x2 - x1) * (y - y1)) / (y2 - y1));
        }
        if (xa > xb) {
            int t = xa;
            xa = xb;
            xb = t;
        }
        if (xb < 0 || xa >= VIEW_W) {
            continue;
        }
        if (xa < 0) {
            xa = 0;
        }
        if (xb >= VIEW_W) {
            xb = VIEW_W - 1;
        }
        uint16_t *row = ((uint16_t *)view_px) + y * VIEW_W;
        for (int x = xa; x <= xb; x++) {
            row[x] = color;
        }
    }
}

static void draw_arrow(void)
{
    fill_tri(120, 96, 100, 136, 140, 136, rgb565(30, 36, 28));
    fill_tri(120, 104, 108, 128, 132, 128, rgb565(255, 255, 255));
}

static void project_point(const vec_pt_t *p, float be, float bn, float c, float s, float mpp, int *ox, int *oy)
{
    float east = (float)p->e - be;
    float north = (float)p->n - bn;
    float south = -north;
    float sx = (c * east + s * south) / mpp;
    float sy = (-s * east + c * south) / mpp;
    *ox = clamp_xy((int)lroundf(VIEW_W * 0.5f + sx));
    *oy = clamp_xy((int)lroundf(VIEW_H * 0.5f + sy));
}

static void fill_span(int y, int x0, int x1, uint16_t color)
{
    if ((unsigned)y >= VIEW_H) {
        return;
    }
    if (x0 > x1) {
        int t = x0;
        x0 = x1;
        x1 = t;
    }
    if (x1 < 0 || x0 >= VIEW_W) {
        return;
    }
    if (x0 < 0) {
        x0 = 0;
    }
    if (x1 >= VIEW_W) {
        x1 = VIEW_W - 1;
    }
    uint16_t *row = ((uint16_t *)view_px) + y * VIEW_W;
    for (int x = x0; x <= x1; x++) {
        row[x] = color;
    }
}

static void fill_poly(const int *xs, const int *ys, int n, uint16_t color)
{
    if (n < 3 || n > 40) {
        return;
    }
    int ymin = ys[0];
    int ymax = ys[0];
    for (int i = 1; i < n; i++) {
        if (ys[i] < ymin) {
            ymin = ys[i];
        }
        if (ys[i] > ymax) {
            ymax = ys[i];
        }
    }
    if (ymax < 0 || ymin >= VIEW_H) {
        return;
    }
    if (ymin < 0) {
        ymin = 0;
    }
    if (ymax >= VIEW_H) {
        ymax = VIEW_H - 1;
    }
    for (int y = ymin; y <= ymax; y++) {
        int cross[40];
        int count = 0;
        for (int i = 0, j = n - 1; i < n; j = i++) {
            int y0 = ys[j];
            int y1 = ys[i];
            if ((y0 <= y && y1 > y) || (y1 <= y && y0 > y)) {
                if (count < 40 && y1 != y0) {
                    cross[count++] = xs[j] + (int)(((int32_t)(xs[i] - xs[j]) * (y - y0)) / (y1 - y0));
                }
            }
        }
        for (int a = 0; a < count; a++) {
            for (int b = a + 1; b < count; b++) {
                if (cross[b] < cross[a]) {
                    int t = cross[a];
                    cross[a] = cross[b];
                    cross[b] = t;
                }
            }
        }
        for (int a = 0; a + 1 < count; a += 2) {
            fill_span(y, cross[a], cross[a + 1], color);
        }
    }
}

static bool load_shape(const vec_road_t *road, float be, float bn, float c, float s, float mpp, int *xs, int *ys)
{
    if (road->n < 2 || road->n > 40 || (int)road->begin + road->n > geom->npt) {
        return false;
    }
    for (int i = 0; i < road->n; i++) {
        project_point(&geom->pts[road->begin + i], be, bn, c, s, mpp, &xs[i], &ys[i]);
    }
    return true;
}

static void draw_area(int cls, uint16_t color, float be, float bn, float c, float s, float mpp, bool trees)
{
    for (int r = 0; r < geom->nroad; r++) {
        const vec_road_t *road = &geom->roads[r];
        if (road->cls != cls) {
            continue;
        }
        int xs[40];
        int ys[40];
        if (!load_shape(road, be, bn, c, s, mpp, xs, ys)) {
            continue;
        }
        int shared = 0x0f;
        for (int i = 0; i < road->n; i++) {
            shared &= outcode(xs[i], ys[i]);
        }
        if (shared) {
            continue;
        }
        fill_poly(xs, ys, road->n, color);
        if (!trees) {
            continue;
        }
        int sx = 0;
        int sy = 0;
        for (int i = 0; i < road->n; i++) {
            sx += xs[i];
            sy += ys[i];
        }
        sx /= road->n;
        sy /= road->n;
        if ((unsigned)sx < VIEW_W && (unsigned)sy < VIEW_H) {
            stamp(sx, sy, 3, rgb565(42, 128, 54));
            stamp(sx + 9, sy - 6, 2, rgb565(42, 128, 54));
        }
    }
}

static void draw_class(int cls, int rad, uint16_t color, float be, float bn, float c, float s, float mpp)
{
    for (int r = 0; r < geom->nroad; r++) {
        const vec_road_t *road = &geom->roads[r];
        if (road->cls != cls) {
            continue;
        }
        int xs[40];
        int ys[40];
        int code[40];
        if (!load_shape(road, be, bn, c, s, mpp, xs, ys)) {
            continue;
        }
        for (int i = 0; i < road->n; i++) {
            code[i] = outcode(xs[i], ys[i]);
        }
        for (int i = 1; i < road->n; i++) {
            if (code[i - 1] & code[i]) {
                continue;
            }
            int x0 = xs[i - 1];
            int y0 = ys[i - 1];
            int x1 = xs[i];
            int y1 = ys[i];
            if (!clip_seg(&x0, &y0, &x1, &y1)) {
                continue;
            }
            stroke(x0, y0, x1, y1, rad, color);
        }
    }
}

static void place_names(float be, float bn, float c, float s, float mpp)
{
    poi_n = 0;
    if (geom == NULL) {
        return;
    }
    for (int i = 0; i < geom->nlabel && poi_n < POI_N; i++) {
        if (geom->labels[i].kind != CLS_LABEL || geom->labels[i].name[0] == 0) {
            continue;
        }
        vec_pt_t p;
        p.e = geom->labels[i].e;
        p.n = geom->labels[i].n;
        int x;
        int y;
        project_point(&p, be, bn, c, s, mpp, &x, &y);
        if (x < 8 || x > VIEW_W - 8 || y < 54 || y > 184) {
            continue;
        }
        int dx = x - VIEW_W / 2;
        int dy = y - VIEW_H / 2;
        if (dx * dx + dy * dy < 36 * 36) {
            continue;
        }
        bool crowded = false;
        for (int k = 0; k < poi_n; k++) {
            int cx = x - poi_x[k];
            int cy = y - poi_y[k];
            if (cx * cx + cy * cy < 54 * 54) {
                crowded = true;
                break;
            }
        }
        if (crowded) {
            continue;
        }
        poi_x[poi_n] = x;
        poi_y[poi_n] = y;
        memcpy(poi_text[poi_n], geom->labels[i].name, VEC_LABEL_CHARS);
        poi_n++;
    }
}

static void draw_icons(float be, float bn, float c, float s, float mpp, int icon_scale)
{
    if (geom == NULL || view_px == NULL) {
        return;
    }
    uint16_t *fb = (uint16_t *)view_px;
    for (int i = 0; i < geom->nlabel; i++) {
        uint8_t kind = geom->labels[i].kind;
        if (kind != CLS_ICON_LIGHT && kind != CLS_ICON_SUBWAY && kind != CLS_ICON_SHOP) {
            continue;
        }
        vec_pt_t p;
        p.e = geom->labels[i].e;
        p.n = geom->labels[i].n;
        int x;
        int y;
        project_point(&p, be, bn, c, s, mpp, &x, &y);
        if (x < 10 || x > VIEW_W - 10 || y < 10 || y > VIEW_H - 10) {
            continue;
        }
        hud_draw_poi(fb, x, y, kind, night_theme, icon_scale);
    }
}

static uint32_t drawn_epoch;
static int drawn_scale = -1;
static float drawn_bearing = -999.0f;
static float drawn_be = 1e9f;
static float drawn_bn = 1e9f;
static bool drawn_night = false;
static bool map_dirty = true;

static bool render_map(const nav_view_t *nav)
{
    if (view_px == NULL) {
        return false;
    }
    if (nav->hour_valid) {
        night_theme = !(nav->local_hour >= 6 && nav->local_hour < 19);
    }

    uint32_t epoch = nav_geom_epoch();
    if (epoch != drawn_epoch) {
        have_map = geom != NULL && nav_copy_geom(geom);
        drawn_epoch = epoch;
        map_dirty = true;
    } else if (!have_map && geom != NULL) {
        have_map = nav_copy_geom(geom);
        if (have_map) {
            map_dirty = true;
        }
    }

    float bearing = nav->has_nav ? nav->bearing_deg : 0.0f;
    float be = 0.0f;
    float bn = 0.0f;
    if (have_map && nav->has_nav) {
        double coslat = cos(geom->lat * M_PI / 180.0);
        be = (float)((nav->lng - geom->lng) * 111320.0 * coslat);
        bn = (float)((nav->lat - geom->lat) * 110540.0);
    }
    float db = bearing - drawn_bearing;
    if (db < 0) {
        db = -db;
    }
    if (db > 180.0f) {
        db = 360.0f - db;
    }
    float de = be - drawn_be;
    float dn = bn - drawn_bn;
    bool moved = (de * de + dn * dn) > 0.25f || db > 0.8f;
    if (!map_dirty && !moved && drawn_scale == map_scale && drawn_night == night_theme) {
        return false;
    }

    uint16_t ground = night_theme ? rgb565(42, 48, 58) : rgb565(210, 214, 218);
    uint16_t block = night_theme ? rgb565(70, 74, 82) : rgb565(230, 230, 228);
    uint16_t park = night_theme ? rgb565(56, 120, 70) : rgb565(150, 190, 120);
    uint16_t water = night_theme ? rgb565(50, 120, 160) : rgb565(140, 190, 210);
    uint16_t building = night_theme ? rgb565(88, 90, 96) : rgb565(200, 198, 192);
    uint16_t stream = night_theme ? rgb565(70, 150, 190) : rgb565(120, 170, 200);
    uint16_t minor = night_theme ? rgb565(120, 126, 136) : rgb565(160, 190, 210);
    uint16_t street = night_theme ? rgb565(170, 176, 186) : rgb565(40, 42, 48);
    uint16_t major = night_theme ? rgb565(140, 190, 220) : rgb565(20, 22, 28);
    uint16_t route_edge = rgb565(255, 255, 255);
    uint16_t route = night_theme ? rgb565(255, 90, 160) : rgb565(230, 50, 140);

    fill_view(ground);
    poi_n = 0;
    if (have_map && geom->nroad + geom->nlabel > 0) {
        float rad = bearing * (float)M_PI / 180.0f;
        float c = cosf(rad);
        float s = sinf(rad);
        float mpp = 1.55f * 256.0f / (float)map_scale;
        if (mpp < 0.45f) {
            mpp = 0.45f;
        }
        int icon_scale = 1;
        if (map_scale >= 480) {
            icon_scale = 3;
        } else if (map_scale >= 320) {
            icon_scale = 2;
        }
        draw_area(13, block, be, bn, c, s, mpp, false);
        draw_area(11, park, be, bn, c, s, mpp, true);
        draw_area(12, water, be, bn, c, s, mpp, false);
        draw_area(10, building, be, bn, c, s, mpp, false);
        draw_class(15, 2, stream, be, bn, c, s, mpp);
        draw_class(0, 1, minor, be, bn, c, s, mpp);
        draw_class(1, night_theme ? 2 : 3, street, be, bn, c, s, mpp);
        draw_class(2, night_theme ? 3 : 4, major, be, bn, c, s, mpp);
        draw_class(3, 4, route_edge, be, bn, c, s, mpp);
        draw_class(3, 2, route, be, bn, c, s, mpp);
        draw_icons(be, bn, c, s, mpp, icon_scale);
        poi_n = 0;
    }
    draw_arrow();
    drawn_scale = map_scale;
    drawn_bearing = bearing;
    drawn_be = be;
    drawn_bn = bn;
    drawn_night = night_theme;
    map_dirty = false;
    return true;
}

static bool map_img_bound;
static int last_left_dir = -1;

static void refresh_ui(void)
{
    nav_view_t nav;
    nav_copy_view(&nav);
    /* 持锁重绘，避免 LVGL 刷新读到半幅地图导致闪屏 */
    if (!lvgl_port_lock(80)) {
        return;
    }
    bool map_changed = render_map(&nav);
    if (map_changed && view_px != NULL) {
        if (!map_img_bound) {
            bind_view();
            map_img_bound = true;
        } else {
            lv_image_cache_drop(&map_dsc);
        }
        lv_obj_clear_flag(map_img, LV_OBJ_FLAG_HIDDEN);
        lv_obj_invalidate(map_img);
    }
    for (int i = 0; i < POI_N; i++) {
        if (poi_lab[i] != NULL) {
            lv_obj_add_flag(poi_lab[i], LV_OBJ_FLAG_HIDDEN);
        }
    }
    if (have_map) {
        lv_obj_add_flag(hint, LV_OBJ_FLAG_HIDDEN);
    } else if (!nav.connected) {
        lv_label_set_text(hint, "等待蓝牙");
        lv_obj_clear_flag(hint, LV_OBJ_FLAG_HIDDEN);
    } else if (!nav.fresh) {
        lv_label_set_text(hint, "等待定位");
        lv_obj_clear_flag(hint, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_label_set_text(hint, "等待地图");
        lv_obj_clear_flag(hint, LV_OBJ_FLAG_HIDDEN);
    }

    char dist[16];
    char remain[32];
    char info[96];
    char zoom[16];
    char bat[16];
    update_battery_icon();
    if (battery_pct < 0) {
        snprintf(bat, sizeof(bat), "--");
    } else {
        snprintf(bat, sizeof(bat), "%d%%", battery_pct);
    }
    snprintf(zoom, sizeof(zoom), "%.1fx", map_scale / 256.0);
    lv_label_set_text(zoom_label, zoom);

    int left_dir = (nav.fresh && nav.maneuver == 6) ? 3 : 0;
    if (left_dir != last_left_dir) {
        uint16_t arrow_bg = rgb565(10, 12, 16);
        uint16_t arrow_fg = rgb565(255, 255, 255);
        hud_draw_turn_arrow(arrow_px_l, ARROW_W, ARROW_H, left_dir, arrow_fg, arrow_bg);
        lv_image_cache_drop(&arrow_dsc_l);
        lv_image_set_src(arrow_img_left, &arrow_dsc_l);
        last_left_dir = left_dir;
    }

    lv_obj_add_flag(turn_left, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(turn_right, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(turn_down, LV_OBJ_FLAG_HIDDEN);

    if (!nav.connected) {
        lv_label_set_text(info_label, "蓝牙未连接");
    } else if (!nav.has_nav) {
        lv_label_set_text(info_label, "已连接，等待导航数据");
    } else if (!nav.fresh) {
        lv_label_set_text(info_label, "导航数据超时");
    } else {
        fmt_m(dist, sizeof(dist), nav.dist_turn_m);
        uint8_t m = nav.maneuver;
        if (m == 2 || m == 4 || m == 6) {
            lv_obj_clear_flag(turn_left, LV_OBJ_FLAG_HIDDEN);
            lv_label_set_text(dist_left, dist);
        } else if (m == 3 || m == 5) {
            lv_obj_clear_flag(turn_right, LV_OBJ_FLAG_HIDDEN);
            lv_label_set_text(dist_right, dist);
        } else {
            lv_obj_clear_flag(turn_down, LV_OBJ_FLAG_HIDDEN);
            lv_label_set_text(dist_down, dist);
        }
        fmt_m(remain, sizeof(remain), nav.remain_m);
        if (nav.name[0] != 0) {
            if (nav.eta_min > 0) {
                snprintf(info, sizeof(info), "%s  %s  %u分", nav.name, remain, nav.eta_min);
            } else {
                snprintf(info, sizeof(info), "%s  %s", nav.name, remain);
            }
        } else if (nav.eta_min > 0) {
            snprintf(info, sizeof(info), "剩余 %s  %u分", remain, nav.eta_min);
        } else {
            snprintf(info, sizeof(info), "剩余 %s", remain);
        }
        lv_label_set_text(info_label, info);
        lv_obj_align(info_label, LV_ALIGN_BOTTOM_MID, 0, -4);
    }

    char speed[16];
    char panel[160];
    snprintf(speed, sizeof(speed), "%.0f", nav.fresh ? nav.speed_kmh : 0.0f);
    lv_label_set_text(speed_label, speed);

    lv_obj_set_style_text_color(speed_label, lv_color_hex(night_theme ? 0xFFFFFF : 0x1A66FF), 0);
    lv_obj_set_style_text_color(unit_label, lv_color_hex(night_theme ? 0xD7DDE6 : 0x3A5068), 0);
    lv_obj_set_style_text_color(info_label, lv_color_hex(night_theme ? 0xE8EDF5 : 0xF4F6F8), 0);
    lv_obj_set_style_bg_color(view, lv_color_hex(night_theme ? 0x1A1F28 : 0xD2D6DA), 0);

    if (settings_on) {
        snprintf(panel, sizeof(panel), "设置\n电量 %s\n缩放 %.1fx  亮度 %d%%\n上键放大\n下键缩小", bat, map_scale / 256.0,
                 brightness);
        lv_label_set_text(settings_label, panel);
        lv_obj_clear_flag(settings, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(settings, LV_OBJ_FLAG_HIDDEN);
    }
    lvgl_port_unlock();
}

static void ui_task(void *arg)
{
    (void)arg;
    while (true) {
        refresh_ui();
        vTaskDelay(pdMS_TO_TICKS(50));
    }
}

static void alloc_fb(void)
{
    geom = (vec_geom_t *)heap_caps_calloc(1, sizeof(vec_geom_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (geom == NULL) {
        geom = (vec_geom_t *)heap_caps_calloc(1, sizeof(vec_geom_t), MALLOC_CAP_8BIT);
    }
    view_px = (uint8_t *)heap_caps_malloc(VIEW_W * VIEW_H * 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (view_px == NULL) {
        view_px = (uint8_t *)heap_caps_malloc(VIEW_W * VIEW_H * 2, MALLOC_CAP_8BIT);
    }
    if (view_px != NULL) {
        memset(view_px, 0, VIEW_W * VIEW_H * 2);
    }
}

extern "C" void app_main(void)
{
    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ESP_ERROR_CHECK(nvs_flash_init());
    }

    hold_power();
    nav_model_init();
    /* 尽早 init WiFi 驱动（不开 AP），避免发图时内部 DMA 已碎导致 OOM */
    wifi_map_init();
    alloc_fb();
    init_lcd();
    backlight_on();
    init_inputs();

    if (lvgl_port_lock(1000)) {
        build_ui();
        lvgl_port_unlock();
    }

    ble_nav_start();
    /* SoftAP 默认关；手机发图前 BLE 0x10 临时开，传完关，避免抢 BLE 导航 */
    xTaskCreate(input_task, "input", 4096, NULL, 3, NULL);
    xTaskCreate(ui_task, "ui", 24576, NULL, 4, NULL);
    ESP_LOGI(TAG, "bike hud ready (SoftAP on-demand via BLE 0x10)");
}
