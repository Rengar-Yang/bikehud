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
#include "freertos/idf_additions.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "nav_model.h"
#include "nvs_flash.h"
#include "render.h"
#include "settings.h"
#include "speak.h"

extern "C" {
extern const lv_font_t font_puhui_20_4;
extern const lv_font_t font_puhui_16_4;
}

static const char *TAG = "hud";

/* ---------- 按键事件 ---------- */

enum {
    EV_UP_SHORT = 1,
    EV_DOWN_SHORT,
    EV_UP_HOLD,
    EV_DOWN_HOLD,
    EV_BOOT_SHORT,
    EV_BOOT_LONG,
    EV_BOTH_LONG,
};

static QueueHandle_t ev_queue;

enum { PAGE_MAP = 0, PAGE_DASH = 1 };

static int page = PAGE_MAP;
static bool menu_on = false;
static int menu_sel = 0;
static int64_t menu_touch = 0;

/* ---------- 电池 ---------- */

static int battery_pct = -1;
static volatile bool charging = false;
static float batt_smooth = -1.0f;
static bool charge_candidate = false;
static int charge_count = 0;
static adc_oneshot_unit_handle_t adc;

/* ---------- 画面 ---------- */

static uint16_t *fbs[2];
static lv_image_dsc_t dscs[2];
static int back = 0;
static const vec_geom_t *geom;
static uint32_t geom_ver = 0;
static bool have_geom = false;

static lv_obj_t *map_img;
static lv_obj_t *map_layer;
static lv_obj_t *lbl_speed;
static lv_obj_t *lbl_unit;
static lv_obj_t *lbl_batt;
static lv_obj_t *lbl_wx;
static lv_obj_t *lbl_limit;
static lv_obj_t *lbl_turn;
static lv_obj_t *lbl_line1;
static lv_obj_t *lbl_line2;
static lv_obj_t *lbl_light;
static lv_obj_t *lbl_cam;
static lv_obj_t *lbl_hint;
static lv_obj_t *lbl_toast;
static lv_obj_t *lbl_poi[MAP_MAX_LABELS];

static lv_obj_t *dash;
static lv_obj_t *dash_arc;
static lv_obj_t *dash_speed;
static lv_obj_t *dash_max;
static lv_obj_t *dash_nav;
static lv_obj_t *dash_wx;
static lv_obj_t *dash_clock;
static lv_obj_t *dash_batt;
static lv_obj_t *dash_val[3];

static lv_obj_t *menu;
static lv_obj_t *menu_rows[7];
static lv_obj_t *menu_name[7];
static lv_obj_t *menu_value[7];

static char toast_text[48];
static int64_t toast_until = 0;

/* 平滑后的位置、朝向和缩放 */
static float disp_e = 0.0f;
static float disp_n = 0.0f;
static float disp_b = 0.0f;
static float disp_scale = 1.0f;
static bool pose_snap = true;
/* 第三人称的进度，只在完全倾斜后推进；退出时先收回第三人称再放平 */
static float chase_lin = 0.0f;

/* 里程统计 */
static double trip_m = 0.0;
static double moving_s = 0.0;
static float max_kmh = 0.0f;

static void toast(const char *text)
{
    snprintf(toast_text, sizeof(toast_text), "%s", text);
    toast_until = esp_timer_get_time() + 1300000;
}

static const char *wx_name(uint8_t kind)
{
    static const char *const names[] = {"", "晴", "多云", "阴", "雾", "小雨", "中雨", "大雨", "雷阵雨", "雪"};
    return kind < sizeof(names) / sizeof(names[0]) ? names[kind] : "";
}

/* 骑车最关心的是会不会淋雨：正在下、几小时后下、还是半天都不下 */
static void wx_outlook(const nav_view_t *nav, char *buf, size_t n)
{
    if (nav->wx_rain_in == 0) {
        snprintf(buf, n, "%s中 注意路滑", nav->wx_kind >= WX_RAIN_S ? wx_name(nav->wx_kind) : "下雨");
    } else if (nav->wx_rain_in == 0xFE) {
        snprintf(buf, n, "今天有雨 %d~%d°", nav->wx_tmin, nav->wx_tmax);
    } else if (nav->wx_rain_in <= 12) {
        if (nav->wx_rain_in <= 3 && nav->wx_pop > 0) {
            snprintf(buf, n, "约%u小时后有雨 %u%%", nav->wx_rain_in, nav->wx_pop);
        } else {
            snprintf(buf, n, "约%u小时后有雨", nav->wx_rain_in);
        }
    } else {
        snprintf(buf, n, "12小时无雨 %d~%d°", nav->wx_tmin, nav->wx_tmax);
    }
}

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
    /* 满电实测只到旧表的 70–80（大约 2460）。旧表把 2030 记成 0，之后还能骑约半小时。
     * 锂电池开头电压掉得快、中间很平，线性换算就会前快后慢。
     * 2460 记满电，1880 才记空，中间把百分比摊开。 */
    const int adc_tab[] = {1880, 1960, 2040, 2120, 2200, 2280, 2360, 2460};
    const int pct_tab[] = {0, 8, 16, 32, 50, 70, 88, 100};
    int pct = 0;
    if (value >= adc_tab[7]) {
        pct = 100;
    } else if (value > adc_tab[0]) {
        for (int i = 0; i < 7; i++) {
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
    battery_pct = rounded > 100 ? 100 : rounded;
}

static void apply_brightness(void)
{
    int b = settings_get(SET_BRIGHT);
    ledc_set_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0, 1023 * b / 100);
    ledc_update_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0);
}

static void post(int ev)
{
    xQueueSend(ev_queue, &ev, 0);
}

typedef struct {
    bool down;
    int64_t at;
    int64_t last_hold;
    bool held;
} key_t_;

static void input_task(void *arg)
{
    (void)arg;
    key_t_ up = {};
    key_t_ dn = {};
    key_t_ boot = {};
    bool both_fired = false;
    int64_t both_at = 0;
    int64_t last_batt = 0;
    while (true) {
        int64_t now = esp_timer_get_time();
        bool b = gpio_get_level(PIN_BOOT) == 0;
        bool u = gpio_get_level(PIN_ZOOM_IN) == 0;
        bool d = gpio_get_level(PIN_ZOOM_OUT) == 0;

        if (u && d) {
            if (both_at == 0) {
                both_at = now;
            }
            if (!both_fired && now - both_at > 1000000) {
                both_fired = true;
                post(EV_BOTH_LONG);
            }
            up.held = true;
            dn.held = true;
            } else {
            both_at = 0;
            if (!u && !d) {
                both_fired = false;
            }
        }

        key_t_ *keys[2] = {&up, &dn};
        bool lv[2] = {u, d};
        int ev_short[2] = {EV_UP_SHORT, EV_DOWN_SHORT};
        int ev_hold[2] = {EV_UP_HOLD, EV_DOWN_HOLD};
        for (int i = 0; i < 2; i++) {
            key_t_ *k = keys[i];
            if (lv[i] && !k->down) {
                k->down = true;
                k->at = now;
                k->held = both_at != 0;
                k->last_hold = now;
            } else if (lv[i] && k->down) {
                if (!both_fired && both_at == 0 && now - k->at > 400000 && now - k->last_hold >= 50000) {
                    k->held = true;
                    k->last_hold = now;
                    post(ev_hold[i]);
                }
            } else if (!lv[i] && k->down) {
                k->down = false;
                if (!k->held && now - k->at > 30000) {
                    post(ev_short[i]);
                }
            }
        }

        if (b && !boot.down) {
            boot.down = true;
            boot.at = now;
            boot.held = false;
        } else if (b && boot.down && !boot.held && now - boot.at > 700000) {
            boot.held = true;
            post(EV_BOOT_LONG);
        } else if (!b && boot.down) {
            boot.down = false;
            if (!boot.held && now - boot.at > 30000) {
                post(EV_BOOT_SHORT);
            }
        }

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
        vTaskDelay(pdMS_TO_TICKS(20));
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
    ch.duty = 1023 * settings_get(SET_BRIGHT) / 100;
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
    bus.max_transfer_sz = LCD_W * 40 * (int)sizeof(uint16_t);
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
    port_cfg.task_priority = 4;
    port_cfg.task_affinity = 1;
    port_cfg.timer_period_ms = 10;
    ESP_ERROR_CHECK(lvgl_port_init(&port_cfg));

    const lvgl_port_display_cfg_t disp = {
        .io_handle = io,
        .panel_handle = panel,
        .control_handle = nullptr,
        .buffer_size = (uint32_t)LCD_W * 40,
        .double_buffer = true,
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

/* ---------- 界面 ---------- */

static lv_obj_t *make_label(lv_obj_t *parent, const lv_font_t *font, uint32_t color)
{
    lv_obj_t *label = lv_label_create(parent);
    lv_obj_set_style_text_font(label, font, 0);
    lv_obj_set_style_text_color(label, lv_color_hex(color), 0);
    lv_label_set_text(label, "");
    return label;
}

static void set_text(lv_obj_t *label, const char *text)
{
    const char *cur = lv_label_get_text(label);
    if (cur == NULL || strcmp(cur, text) != 0) {
        lv_label_set_text(label, text);
    }
}

static void show(lv_obj_t *obj, bool on)
{
    if (on) {
        lv_obj_clear_flag(obj, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(obj, LV_OBJ_FLAG_HIDDEN);
    }
}

static lv_obj_t *make_box(lv_obj_t *parent, int x, int y, int w, int h, uint32_t bg, lv_opa_t opa, int radius)
{
    lv_obj_t *o = lv_obj_create(parent);
    lv_obj_set_pos(o, x, y);
    lv_obj_set_size(o, w, h);
    lv_obj_set_style_pad_all(o, 0, 0);
    lv_obj_set_style_radius(o, radius, 0);
    lv_obj_set_style_border_width(o, 0, 0);
    lv_obj_set_style_bg_color(o, lv_color_hex(bg), 0);
    lv_obj_set_style_bg_opa(o, opa, 0);
    lv_obj_clear_flag(o, LV_OBJ_FLAG_SCROLLABLE);
    return o;
}

/* 菜单、仪表盘、提示框的配色；地图本身用 render 的 palette */
typedef struct {
    uint32_t bg;
    uint32_t card;
    uint32_t text;
    uint32_t sub;
    uint32_t accent;
    uint32_t accent2;
    uint32_t value;
    uint32_t sel_text;
    uint32_t track;
    lv_opa_t menu_opa;
} ui_theme_t;

static const ui_theme_t kUiDay = {
    0xF2F6FB, 0xFFFFFF, 0x18212E, 0x6A7687, 0x2F7BFF, 0x5AB0FF, 0x2F7BFF, 0xFFFFFF, 0xD5DEEA, 250,
};
static const ui_theme_t kUiNight = {
    0x0E0F12, 0x1D1F24, 0xE8EAEE, 0x8C929C, 0xF29A3E, 0xFFC27A, 0xFFB466, 0x1A1208, 0x2C2F36, 245,
};
static const ui_theme_t *ui = &kUiNight;
static int ui_night_applied = -1;

static lv_obj_t *dash_unit;
static lv_obj_t *dash_cell[3];
static lv_obj_t *dash_cap[3];
static lv_obj_t *menu_title;
static lv_obj_t *menu_tip;

static void text_color(lv_obj_t *o, uint32_t c)
{
    lv_obj_set_style_text_color(o, lv_color_hex(c), 0);
}

static void bg_color(lv_obj_t *o, uint32_t c)
{
    lv_obj_set_style_bg_color(o, lv_color_hex(c), 0);
}

/* 需要持有 LVGL 锁 */
static void apply_ui_theme(bool night)
{
    if (ui_night_applied == (int)night) {
        return;
    }
    ui_night_applied = night;
    ui = night ? &kUiNight : &kUiDay;

    bg_color(dash, ui->bg);
    text_color(dash_clock, ui->text);
    text_color(dash_batt, ui->sub);
    text_color(dash_wx, ui->sub);
    lv_obj_set_style_arc_color(dash_arc, lv_color_hex(ui->track), LV_PART_MAIN);
    text_color(dash_speed, ui->text);
    text_color(dash_unit, ui->sub);
    text_color(dash_max, ui->sub);
    text_color(dash_nav, night ? ui->value : ui->accent);
    for (int i = 0; i < 3; i++) {
        bg_color(dash_cell[i], ui->card);
        text_color(dash_val[i], ui->text);
        text_color(dash_cap[i], ui->sub);
    }

    bg_color(menu, ui->bg);
    lv_obj_set_style_bg_opa(menu, ui->menu_opa, 0);
    text_color(menu_title, ui->text);
    text_color(menu_tip, ui->sub);
    for (int i = 0; i < 7; i++) {
        lv_obj_set_style_bg_grad_color(menu_rows[i], lv_color_hex(ui->accent2), 0);
        text_color(menu_name[i], ui->text);
    }

    bg_color(lbl_toast, ui->accent);
    bg_color(lbl_hint, night ? 0x0B0D12 : 0xFFFFFF);
    text_color(lbl_hint, night ? 0xFFFFFF : ui->text);
}

static void build_dash(lv_obj_t *scr)
{
    dash = make_box(scr, 0, 0, LCD_W, LCD_H, 0x0B0D12, LV_OPA_COVER, 0);

    dash_clock = make_label(dash, &lv_font_montserrat_20, 0xF2F4F8);
    lv_obj_set_pos(dash_clock, 12, 8);
    dash_batt = make_label(dash, &lv_font_montserrat_14, 0xC8CED8);
    lv_obj_align(dash_batt, LV_ALIGN_TOP_RIGHT, -12, 12);
    dash_wx = make_label(dash, &font_puhui_16_4, 0xC8CED8);
    /* 速度圆弧顶端在 y=22，天气要贴着屏幕上沿放，不然被圆弧压住 */
    lv_obj_align(dash_wx, LV_ALIGN_TOP_MID, 0, 0);

    dash_arc = lv_arc_create(dash);
    lv_obj_set_size(dash_arc, 176, 176);
    lv_obj_align(dash_arc, LV_ALIGN_TOP_MID, 0, 22);
    lv_arc_set_bg_angles(dash_arc, 135, 45);
    lv_arc_set_range(dash_arc, 0, 50);
    lv_arc_set_value(dash_arc, 0);
    lv_obj_remove_style(dash_arc, NULL, LV_PART_KNOB);
    lv_obj_clear_flag(dash_arc, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_arc_width(dash_arc, 12, LV_PART_MAIN);
    lv_obj_set_style_arc_width(dash_arc, 12, LV_PART_INDICATOR);
    lv_obj_set_style_arc_color(dash_arc, lv_color_hex(0x262B36), LV_PART_MAIN);
    lv_obj_set_style_arc_color(dash_arc, lv_color_hex(0x38D874), LV_PART_INDICATOR);

    dash_speed = make_label(dash, &lv_font_montserrat_48, 0xFFFFFF);
    lv_obj_align(dash_speed, LV_ALIGN_TOP_MID, 0, 72);
    dash_unit = make_label(dash, &lv_font_montserrat_14, 0x9AA3B2);
    lv_label_set_text(dash_unit, "km/h");
    lv_obj_align(dash_unit, LV_ALIGN_TOP_MID, 0, 126);
    dash_max = make_label(dash, &font_puhui_16_4, 0x9AA3B2);
    lv_obj_set_width(dash_max, 150);
    lv_obj_set_style_text_align(dash_max, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_long_mode(dash_max, LV_LABEL_LONG_SCROLL_CIRCULAR);
    lv_obj_align(dash_max, LV_ALIGN_TOP_MID, 0, 146);
    dash_nav = make_label(dash, &font_puhui_16_4, 0xFF6FB5);
    lv_obj_set_width(dash_nav, 150);
    lv_obj_set_style_text_align(dash_nav, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_long_mode(dash_nav, LV_LABEL_LONG_SCROLL_CIRCULAR);
    lv_obj_align(dash_nav, LV_ALIGN_TOP_MID, 0, 166);

    static const char *const caps[3] = {"里程", "用时", "均速"};
    for (int i = 0; i < 3; i++) {
        lv_obj_t *cell = make_box(dash, 6 + i * 77, 192, 74, 44, 0x161A22, LV_OPA_COVER, 10);
        dash_cell[i] = cell;
        dash_val[i] = make_label(cell, &lv_font_montserrat_20, 0xFFFFFF);
        lv_obj_align(dash_val[i], LV_ALIGN_TOP_MID, 0, 1);
        dash_cap[i] = make_label(cell, &font_puhui_16_4, 0x8A93A3);
        lv_label_set_text(dash_cap[i], caps[i]);
        lv_obj_align(dash_cap[i], LV_ALIGN_BOTTOM_MID, 0, -1);
    }
    show(dash, false);
}

static void build_menu(lv_obj_t *scr)
{
    menu = make_box(scr, 0, 0, LCD_W, LCD_H, 0x0E1016, 245, 0);
    menu_title = make_label(menu, &font_puhui_20_4, 0xFFFFFF);
    lv_label_set_text(menu_title, "设置");
    lv_obj_set_pos(menu_title, 14, 6);
    menu_tip = make_label(menu, &font_puhui_16_4, 0x7D8696);
    lv_label_set_text(menu_tip, "BOOT改 长按退出");
    lv_obj_align(menu_tip, LV_ALIGN_TOP_RIGHT, -10, 10);
    for (int i = 0; i < 7; i++) {
        lv_obj_t *row = make_box(menu, 8, 36 + i * 29, 224, 27, 0x1A1D26, LV_OPA_COVER, 9);
        lv_obj_set_style_bg_grad_color(row, lv_color_hex(0x8A4DFF), 0);
        lv_obj_set_style_bg_grad_dir(row, LV_GRAD_DIR_NONE, 0);
        menu_rows[i] = row;
        menu_name[i] = make_label(row, &font_puhui_16_4, 0xE8EBF0);
        lv_obj_align(menu_name[i], LV_ALIGN_LEFT_MID, 10, 0);
        menu_value[i] = make_label(row, &font_puhui_16_4, 0xFFB3D9);
        lv_obj_align(menu_value[i], LV_ALIGN_RIGHT_MID, -10, 0);
    }
    show(menu, false);
}

static void build_ui(void)
{
    lv_obj_t *scr = lv_screen_active();
    lv_obj_set_style_bg_color(scr, lv_color_hex(0x000000), 0);
    lv_obj_clear_flag(scr, LV_OBJ_FLAG_SCROLLABLE);

    map_img = lv_image_create(scr);
    lv_obj_set_pos(map_img, 0, 0);

    map_layer = make_box(scr, 0, 0, LCD_W, LCD_H, 0, LV_OPA_TRANSP, 0);

    for (int i = 0; i < MAP_MAX_LABELS; i++) {
        lbl_poi[i] = make_label(map_layer, &font_puhui_16_4, 0x283040);
        lv_obj_set_style_radius(lbl_poi[i], 5, 0);
        lv_obj_set_style_pad_hor(lbl_poi[i], 3, 0);
        lv_obj_set_style_pad_ver(lbl_poi[i], 0, 0);
        lv_obj_set_style_bg_opa(lbl_poi[i], 215, 0);
        show(lbl_poi[i], false);
    }

    lbl_speed = make_label(map_layer, &lv_font_montserrat_40, 0xFFFFFF);
    lv_obj_set_width(lbl_speed, 84);
    lv_obj_set_style_text_align(lbl_speed, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_pos(lbl_speed, 78, 5);
    lbl_unit = make_label(map_layer, &lv_font_montserrat_12, 0xC8CED8);
    lv_label_set_text(lbl_unit, "km/h");
    lv_obj_set_width(lbl_unit, 84);
    lv_obj_set_style_text_align(lbl_unit, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_pos(lbl_unit, 78, 46);

    lbl_batt = make_label(map_layer, &lv_font_montserrat_14, 0xFFFFFF);
    lv_obj_set_pos(lbl_batt, 36, 11);

    lbl_wx = make_label(map_layer, &font_puhui_16_4, 0xE8EBF0);
    lv_obj_set_width(lbl_wx, 68);
    lv_label_set_long_mode(lbl_wx, LV_LABEL_LONG_CLIP);

    lbl_limit = make_label(map_layer, &lv_font_montserrat_20, 0x141414);
    lv_obj_set_width(lbl_limit, 40);
    lv_obj_set_style_text_align(lbl_limit, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_pos(lbl_limit, 192, 20);

    lbl_turn = make_label(map_layer, &lv_font_montserrat_20, 0xFFFFFF);
    lv_obj_set_width(lbl_turn, 64);
    lv_obj_set_style_text_align(lbl_turn, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_pos(lbl_turn, 170, 124);

    lbl_light = make_label(map_layer, &font_puhui_16_4, 0xFFFFFF);
    lv_obj_set_pos(lbl_light, 26, 166);
    lbl_cam = make_label(map_layer, &font_puhui_16_4, 0xFFFFFF);
    lv_obj_set_pos(lbl_cam, 28, 140);

    lbl_line1 = make_label(map_layer, &font_puhui_16_4, 0xFFFFFF);
    lv_obj_set_width(lbl_line1, 212);
    lv_label_set_long_mode(lbl_line1, LV_LABEL_LONG_CLIP);
    lv_obj_set_pos(lbl_line1, 14, 195);
    lbl_line2 = make_label(map_layer, &font_puhui_16_4, 0xC8CED8);
    lv_obj_set_width(lbl_line2, 212);
    lv_label_set_long_mode(lbl_line2, LV_LABEL_LONG_SCROLL_CIRCULAR);
    lv_obj_set_pos(lbl_line2, 14, 214);

    lbl_hint = make_label(map_layer, &font_puhui_20_4, 0xFFFFFF);
    lv_obj_set_style_bg_color(lbl_hint, lv_color_hex(0x0B0D12), 0);
    lv_obj_set_style_bg_opa(lbl_hint, 220, 0);
    lv_obj_set_style_radius(lbl_hint, 10, 0);
    lv_obj_set_style_pad_hor(lbl_hint, 10, 0);
    lv_obj_set_style_pad_ver(lbl_hint, 4, 0);
    lv_obj_align(lbl_hint, LV_ALIGN_CENTER, 0, -20);

    lbl_toast = make_label(scr, &font_puhui_20_4, 0xFFFFFF);
    lv_obj_set_style_bg_color(lbl_toast, lv_color_hex(0x8A4DFF), 0);
    lv_obj_set_style_bg_opa(lbl_toast, 235, 0);
    lv_obj_set_style_radius(lbl_toast, 10, 0);
    lv_obj_set_style_pad_hor(lbl_toast, 10, 0);
    lv_obj_set_style_pad_ver(lbl_toast, 3, 0);
    lv_obj_align(lbl_toast, LV_ALIGN_TOP_MID, 0, 70);
    show(lbl_toast, false);

    build_dash(scr);
    build_menu(scr);
    lv_obj_move_foreground(lbl_toast);
}

/* ---------- 设置菜单 ---------- */

typedef struct {
    const char *name;
    int key;
} menu_item_t;

enum { MENU_TRIP = 100, MENU_RESET = 101, MENU_BACK = 102 };

static const menu_item_t kMenu[] = {
    {"视角", SET_VIEW},        {"亮度", SET_BRIGHT},      {"音量", SET_VOICE},        {"配色", SET_THEME},        {"地图朝向", SET_ORIENT}, {"自动缩放", SET_AUTOZOOM},
    {"路程进度环", SET_RING},  {"清爽模式", SET_CLEAN},    {"走过的路线", SET_WALKED}, {"预判", SET_LEAD},
    {"显示地名", SET_NAMES},   {"里程清零", MENU_TRIP},    {"恢复默认", MENU_RESET}, {"返回", MENU_BACK},
};
#define MENU_N ((int)(sizeof(kMenu) / sizeof(kMenu[0])))

static void menu_value_text(int key, char *out, size_t n)
{
    uint8_t v = settings_get(key);
    switch (key) {
    case SET_BRIGHT:
        snprintf(out, n, "%d%%", v);
        break;
    case SET_VOICE:
        if (v == 0) {
            snprintf(out, n, "关");
        } else {
            snprintf(out, n, "%d", v);
        }
        break;
    case SET_THEME:
        snprintf(out, n, "%s", v == 0 ? "自动" : (v == 1 ? "白天" : "夜间"));
        break;
    case SET_ORIENT:
        snprintf(out, n, "%s", v == 0 ? "车头朝上" : "正北朝上");
        break;
    case SET_VIEW:
        snprintf(out, n, "%s", v ? "2.5D" : "平面");
        break;
    case SET_WALKED:
        snprintf(out, n, "%s", v == 0 ? "变灰" : "擦除");
        break;
    case SET_LEAD:
        snprintf(out, n, "%s", v == 0 ? "关" : (v == 3 ? "0.3秒" : "0.6秒"));
        break;
    case SET_AUTOZOOM:
    case SET_RING:
    case SET_CLEAN:
    case SET_NAMES:
        snprintf(out, n, "%s", v ? "开" : "关");
        break;
    case MENU_TRIP:
        snprintf(out, n, "%.1fkm", trip_m / 1000.0);
        break;
    default:
        out[0] = 0;
        break;
    }
}

static void menu_activate(void)
{
    int key = kMenu[menu_sel].key;
    switch (key) {
    case SET_BRIGHT: {
        int b = settings_get(SET_BRIGHT);
        b = b >= 100 ? 20 : ((b / 20) + 1) * 20;
        settings_set(SET_BRIGHT, (uint8_t)b);
        apply_brightness();
        break;
    }
    case SET_VOICE: {
        int v = settings_get(SET_VOICE);
        v = v >= 100 ? 0 : ((v / 10) + 1) * 10;
        settings_set(SET_VOICE, (uint8_t)v);
        break;
    }
    case SET_THEME:
        settings_set(SET_THEME, (uint8_t)((settings_get(SET_THEME) + 1) % 3));
        break;
    case SET_LEAD: {
        int v = settings_get(SET_LEAD);
        settings_set(SET_LEAD, (uint8_t)(v == 0 ? 3 : (v == 3 ? 6 : 0)));
            break;
        }
    case SET_VIEW:
    case SET_ORIENT:
    case SET_AUTOZOOM:
    case SET_RING:
    case SET_CLEAN:
    case SET_WALKED:
    case SET_NAMES:
        settings_set(key, settings_get(key) ? 0 : 1);
        if (key == SET_ORIENT) {
            pose_snap = true;
        }
        break;
    case MENU_TRIP:
        trip_m = 0.0;
        moving_s = 0.0;
        max_kmh = 0.0f;
        toast("里程已清零");
        break;
    case MENU_RESET:
        settings_reset();
        apply_brightness();
        toast("已恢复默认");
        break;
    case MENU_BACK:
        menu_on = false;
        settings_flush(true);
        break;
    default:
        break;
    }
}

static void update_menu(void)
{
    int first = menu_sel - 3;
    if (first > MENU_N - 7) {
        first = MENU_N - 7;
    }
    if (first < 0) {
        first = 0;
    }
    char val[24];
    for (int i = 0; i < 7; i++) {
        int idx = first + i;
        if (idx >= MENU_N) {
            show(menu_rows[i], false);
            continue;
        }
        show(menu_rows[i], true);
        set_text(menu_name[i], kMenu[idx].name);
        menu_value_text(kMenu[idx].key, val, sizeof(val));
        set_text(menu_value[i], val);
        bool sel = idx == menu_sel;
        lv_obj_set_style_bg_color(menu_rows[i], lv_color_hex(sel ? ui->accent : ui->card), 0);
        lv_obj_set_style_bg_grad_dir(menu_rows[i], sel ? LV_GRAD_DIR_HOR : LV_GRAD_DIR_NONE, 0);
        lv_obj_set_style_text_color(menu_value[i], lv_color_hex(sel ? ui->sel_text : ui->value), 0);
        lv_obj_set_style_text_color(menu_name[i], lv_color_hex(sel ? ui->sel_text : ui->text), 0);
    }
}

/* ---------- 输入处理 ---------- */

/* 2.5D 下放大到这个缩放（×64）以上进入第三人称 */
#define CHASE_ZOOM 176

static bool chase_wanted(void)
{
    return settings_get(SET_VIEW) != 0 && settings_get(SET_ZOOM) >= CHASE_ZOOM;
}

static void zoom_by(float factor)
{
    bool was = chase_wanted();
    int z = (int)lroundf(settings_get(SET_ZOOM) * factor);
    if (z == settings_get(SET_ZOOM)) {
        z += factor > 1.0f ? 1 : -1;
    }
    settings_set(SET_ZOOM, (uint8_t)(z < 24 ? 24 : (z > 192 ? 192 : z)));
    bool now = chase_wanted();
    if (now && !was) {
        toast("第三人称视角");
    } else if (was && !now) {
        toast("退出第三人称");
    } else if (!now) {
        char buf[24];
        snprintf(buf, sizeof(buf), "缩放 %.1f×", settings_get(SET_ZOOM) / 64.0f);
        toast(buf);
    }
}

static void handle_events(void)
{
    int ev;
    static int hold_ticks = 0;
    while (xQueueReceive(ev_queue, &ev, 0) == pdTRUE) {
        int64_t now = esp_timer_get_time();
        if (menu_on) {
            menu_touch = now;
            switch (ev) {
            /* 实物按键的上下和引脚命名相反，菜单里按实际手感走 */
            case EV_DOWN_SHORT:
                menu_sel = (menu_sel + MENU_N - 1) % MENU_N;
                break;
            case EV_UP_SHORT:
                menu_sel = (menu_sel + 1) % MENU_N;
                break;
            case EV_UP_HOLD:
            case EV_DOWN_HOLD:
                if (++hold_ticks % 4 == 0) {
                    menu_sel = ev == EV_DOWN_HOLD ? (menu_sel + MENU_N - 1) % MENU_N : (menu_sel + 1) % MENU_N;
                }
                break;
            case EV_BOOT_SHORT:
                menu_activate();
                break;
            case EV_BOOT_LONG:
                menu_on = false;
                settings_flush(true);
                break;
            default:
                break;
            }
            continue;
        }
        switch (ev) {
        case EV_UP_SHORT:
            if (page == PAGE_MAP) {
                zoom_by(1.25f);
            }
            break;
        case EV_DOWN_SHORT:
            if (page == PAGE_MAP) {
                zoom_by(0.8f);
            }
            break;
        case EV_UP_HOLD:
            if (page == PAGE_MAP) {
                zoom_by(1.05f);
            }
            break;
        case EV_DOWN_HOLD:
            if (page == PAGE_MAP) {
                zoom_by(0.952f);
            }
            break;
        case EV_BOTH_LONG:
            settings_set(SET_ZOOM, 64);
            toast("缩放复位 1.0×");
            break;
        case EV_BOOT_SHORT:
            page = page == PAGE_MAP ? PAGE_DASH : PAGE_MAP;
            toast(page == PAGE_MAP ? "地图" : "仪表");
            break;
        case EV_BOOT_LONG:
            menu_on = true;
            menu_sel = 0;
            menu_touch = now;
            break;
        default:
            break;
        }
    }
    if (menu_on && esp_timer_get_time() - menu_touch > 15000000) {
        menu_on = false;
        settings_flush(true);
    }
}

/* ---------- 每帧 ---------- */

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

static bool is_turn(uint8_t m)
{
    return m >= 2 && m <= 6;
}

static float wrap180(float a)
{
    while (a > 180.0f) {
        a -= 360.0f;
    }
    while (a < -180.0f) {
        a += 360.0f;
    }
    return a;
}

typedef struct {
    bool route;
    bool show_turn;
    bool turn_close;
    bool turn_left;
    bool show_light;
    bool show_cam;
    bool show_limit;
    bool over_limit;
    bool game; /* 第三人称的游戏式布局 */
    bool wx;   /* 有天气数据，显示天气条 */
} hud_flags_t;

static void update_pose(const nav_view_t *nav, float speed)
{
    if (!have_geom || !nav->has_nav) {
        return;
    }
    double coslat = cos(geom->lat * M_PI / 180.0);
    float te = (float)((nav->lng - geom->lng) * 111320.0 * coslat);
    float tn = (float)((nav->lat - geom->lat) * 110540.0);
    float bearing = nav->bearing_deg;
    if (speed > 2.0f) {
        float dt = (float)(esp_timer_get_time() - nav->nav_us) / 1e6f;
        if (dt > 1.0f) {
            dt = 1.0f;
        } else if (dt < 0.0f) {
            dt = 0.0f;
        }
        dt += settings_get(SET_LEAD) / 10.0f;
        float d = speed / 3.6f * dt;
        /* 往前推只为补蓝牙延迟；推太远遇到急弯会冲出路线，最多 12 米，方向用手机给的（已贴路线） */
        d = d > 12.0f ? 12.0f : d;
        float br = bearing * (float)M_PI / 180.0f;
        te += d * sinf(br);
        tn += d * cosf(br);
    }
    float ex = te - disp_e;
    float ny = tn - disp_n;
    if (pose_snap || ex * ex + ny * ny > 80.0f * 80.0f) {
        disp_e = te;
        disp_n = tn;
        disp_b = bearing;
        pose_snap = false;
    } else {
        disp_e += ex * 0.45f;
        disp_n += ny * 0.45f;
        float turn = wrap180(bearing - disp_b);
        /* 手机在兜里时朝向会小幅来回摆：小于死区的变化不理会，低速不转 */
        if (speed > 4.0f && fabsf(turn) > 2.5f) {
            /* 小幅摆动转得柔（第三人称更柔）；真正的转弯和高速时跟得快，免得箭头和路线错开 */
            float gain = 0.2f - 0.1f * chase_lin;
            gain += fminf(fabsf(turn) / 120.0f, 0.5f) + fminf(speed / 150.0f, 0.4f);
            gain = gain > 0.9f ? 0.9f : gain;
            disp_b += turn * gain;
            if (disp_b < 0.0f) {
                disp_b += 360.0f;
            } else if (disp_b >= 360.0f) {
                disp_b -= 360.0f;
            }
        }
    }
}

static float target_scale(const nav_view_t *nav, float speed)
{
    float s = settings_get(SET_ZOOM) / 64.0f;
    if (settings_get(SET_AUTOZOOM)) {
        float k = (speed - 10.0f) / 25.0f;
        k = k < 0.0f ? 0.0f : (k > 1.0f ? 1.0f : k);
        s *= 1.0f - 0.35f * k;
        if ((nav->flags & NAV_FLAG_ROUTE) && is_turn(nav->maneuver) && nav->dist_turn_m < 150) {
            s *= 1.35f;
        }
    }
    return s;
}

/* 左转类提示卡放左边，其余放右边；摄像头条让开转向卡。 */
static int turn_card_x(const hud_flags_t *hf)
{
    return hf->turn_left ? 4 : 168;
}

static int cam_chip_x(const hud_flags_t *hf)
{
    return hf->show_turn && hf->turn_left ? 130 : 6;
}

/* 视角切换的进度，0 平面 1 倾斜；线性推进，显示时再做缓动 */
static float view_lin = -1.0f;

static float ease(float t)
{
    return t * t * (3.0f - 2.0f * t);
}

static void update_view(float dt)
{
    float target = settings_get(SET_VIEW) ? 1.0f : 0.0f;
    bool want_chase = chase_wanted();
    if (view_lin < 0.0f) {
        view_lin = target;
        chase_lin = want_chase ? 1.0f : 0.0f;
    }
    float t = dt > 0.1f ? 0.1f : dt;
    if (!want_chase && chase_lin > 0.0f) {
        chase_lin = chase_lin - t * 1.3f < 0.0f ? 0.0f : chase_lin - t * 1.3f;
        return;
    }
    float step = t * 1.7f;
    if (view_lin < target) {
        view_lin = view_lin + step > target ? target : view_lin + step;
    } else if (view_lin > target) {
        view_lin = view_lin - step < target ? target : view_lin - step;
    }
    if (want_chase && view_lin >= 1.0f) {
        chase_lin = chase_lin + t * 1.1f > 1.0f ? 1.0f : chase_lin + t * 1.1f;
    }
}

static void render_map_page(const nav_view_t *nav, const hud_flags_t *hf, const palette_t *pal,
                            map_label_t *labels, int *nlabels)
{
    bool heading_up = settings_get(SET_ORIENT) == 0;
    float tilt = ease(view_lin);
    float chase = ease(chase_lin);
    map_view_t v = {};
    v.east = disp_e;
    v.north = disp_n;
    /* 第三人称总是车头朝上 */
    float rot = heading_up ? disp_b : 0.0f;
    v.rot_deg = rot + wrap180(disp_b - rot) * chase;
    v.arrow_deg = wrap180(disp_b - v.rot_deg);
    float mpp = 1.55f / disp_scale / (1.0f + 0.35f * tilt);
    v.mpp = mpp * powf(rd_chase_mpp() / mpp, chase);
    v.tilt = tilt;
    v.chase = chase;
    v.lane_view = nav->fresh && hf->route && !(nav->flags & (NAV_FLAG_OFFROUTE | NAV_FLAG_REROUTE));
    v.turn_m = hf->show_turn ? (float)nav->dist_turn_m : -1.0f;
    v.sign_m = (hf->route && nav->sign_dist_m != NAV_NONE16 && nav->sign_mnv >= 2 && nav->sign_mnv <= 6)
                   ? (float)nav->sign_dist_m
                   : -1.0f;
    v.sign_mnv = nav->sign_mnv;
    v.anim = (float)fmod((double)esp_timer_get_time() / 1e6, 1000.0);
    v.cx = VIEW_W / 2;
    int cy_flat = heading_up ? 146 : 124;
    float cy = (float)cy_flat + (176.0f - (float)cy_flat) * tilt;
    v.cy = (int)lroundf(cy + (184.0f - cy) * chase);
    v.clean = settings_get(SET_CLEAN) != 0;
    v.erase_walked = settings_get(SET_WALKED) != 0;
    v.show_names = settings_get(SET_NAMES) != 0;

    rect_t avoid[10];
    int na = 0;
    if (hf->game) {
        avoid[na++] = {22, 2, 218, 22};
        avoid[na++] = {4, 200, 150, 236};
        avoid[na++] = {156, 156, 236, 236};
        if (hf->wx) {
            avoid[na++] = {156, 24, 236, 66};
        } else {
            avoid[na++] = {208, 24, 236, 40};
        }
        if (hf->show_turn) {
            avoid[na++] = {4, 26, 154, 74};
        }
        if (hf->show_light) {
            avoid[na++] = {4, 78, 94, 102};
        }
        if (hf->show_cam) {
            avoid[na++] = {4, 104, 108, 128};
        }
        if (hf->show_limit) {
            avoid[na++] = {200, 128, 236, 160};
        }
    } else {
        avoid[na++] = {76, 2, 164, (int16_t)(hf->wx ? 90 : 64)};
        avoid[na++] = {6, 6, 66, 30};
        avoid[na++] = {4, 190, 236, 238};
        avoid[na++] = {8, 36, 32, 60};
        if (hf->show_turn) {
            int tx = turn_card_x(hf);
            avoid[na++] = {(int16_t)tx, 62, (int16_t)(tx + 68), 152};
        }
        if (hf->show_limit) {
            avoid[na++] = {188, 6, 236, 54};
        }
        if (hf->show_light) {
            avoid[na++] = {6, 162, 96, 188};
        }
        if (hf->show_cam) {
            int cx = cam_chip_x(hf);
            avoid[na++] = {(int16_t)cx, 136, (int16_t)(cx + 104), 160};
        }
    }

    *nlabels = 0;
    rd_bind(fbs[back]);
    if (have_geom) {
        rd_map(geom, &v, avoid, na, labels, nlabels);
        if (chase > 0.5f) {
            rd_player(&v);
        } else if (v.tilt > 0.05f) {
            rd_arrow_25d(&v);
        } else {
            rd_my_arrow(v.cx, v.cy, v.arrow_deg);
        }
    } else {
        rd_fill(pal->dark ? pal->ground : rd_rgb(40, 46, 58));
    }
}

/* ---------- 第三人称的游戏式 HUD ---------- */

/* 顶部的罗盘条，橙色菱形是下一个路口的方向 */
static void draw_compass_strip(const palette_t *pal)
{
    const int cx = 120;
    const float px_per_deg = 1.6f;
    rd_panel(22, 2, 196, 20, 8, pal->panel, pal->panel_alpha);
    uint16_t dim = rd_rgb(150, 158, 172);
    uint16_t hi = rd_rgb(248, 248, 250);
    int first = (int)floorf((disp_b - 62.0f) / 15.0f);
    for (int i = first; i * 15 <= disp_b + 62.0f; i++) {
        int a = ((i * 15) % 360 + 360) % 360;
        float rel = wrap180((float)a - disp_b);
        int x = cx + (int)lroundf(rel * px_per_deg);
        if (x < 26 || x > 214) {
            continue;
        }
        if (a % 90 == 0) {
            static const char kDir[4] = {'N', 'E', 'S', 'W'};
            uint16_t c = a == 0 ? rd_rgb(255, 90, 80) : hi;
            rd_letter(x - 3, 6, kDir[a / 90], 2, c);
        } else if (a % 45 == 0) {
            rd_rect(x, 9, 2, 8, hi);
        } else {
            rd_rect(x, 13, 1, 4, dim);
        }
    }
    rd_tri(cx - 5, 22, cx + 5, 22, cx, 16, pal->panel_hi);
    float te;
    float tn;
    if (rd_turn_point(&te, &tn)) {
        float bearing = atan2f(te - disp_e, tn - disp_n) * 180.0f / (float)M_PI;
        float rel = wrap180(bearing - disp_b);
        rel = rel < -58.0f ? -58.0f : (rel > 58.0f ? 58.0f : rel);
        int x = cx + (int)lroundf(rel * px_per_deg);
        rd_tri(x - 5, 12, x + 5, 12, x, 5, pal->panel_hi);
        rd_tri(x - 5, 12, x + 5, 12, x, 19, pal->panel_hi);
    }
}

/* 右下角的速度表：刻度圈随速度点亮，超过 25 变黄、35 变红 */
static void draw_speed_gauge(const hud_flags_t *hf, const palette_t *pal, float speed)
{
    const int cx = 196;
    const int cy = 196;
    const int r = 39;
    const int ticks = 24;
    rd_panel(cx - r - 1, cy - r - 1, 2 * r + 2, 2 * r + 2, r + 1, pal->panel, pal->panel_alpha);
    int lit = (int)lroundf(speed / 50.0f * ticks);
    for (int i = 0; i < ticks; i++) {
        float a = (135.0f + 270.0f * (float)i / (float)(ticks - 1)) * (float)M_PI / 180.0f;
        float ca = cosf(a);
        float sa = sinf(a);
        uint16_t c;
        if (i >= lit) {
            c = rd_rgb(70, 76, 90);
        } else if (hf->over_limit || i >= ticks * 7 / 10) {
            c = rd_rgb(255, 80, 80);
        } else if (i >= ticks / 2) {
            c = rd_rgb(255, 176, 32);
        } else {
            c = rd_rgb(56, 216, 116);
        }
        rd_line(cx + (int)lroundf(ca * (r - 10)), cy + (int)lroundf(sa * (r - 10)), cx + (int)lroundf(ca * (r - 3)),
                cy + (int)lroundf(sa * (r - 3)), 3, c);
    }
    if (hf->show_limit) {
        rd_limit_sign(218, 144, 15);
    }
}

static void draw_hud_game(const nav_view_t *nav, const hud_flags_t *hf, const palette_t *pal, int map_pct,
                          float speed)
{
    draw_compass_strip(pal);
    if (hf->wx) {
        rd_panel(156, 26, 80, 22, 8, pal->panel, pal->panel_alpha);
        rd_wx_icon(167, 37, nav->wx_kind);
        rd_battery(212, 54, battery_pct, charging, rd_rgb(240, 242, 246));
    } else {
        rd_battery(210, 26, battery_pct, charging, rd_rgb(240, 242, 246));
    }
    if (hf->show_turn) {
        uint16_t bg = hf->turn_close ? pal->panel_hi : pal->panel;
        rd_panel(4, 26, 150, 48, 10, bg, hf->turn_close ? 235 : pal->panel_alpha);
        rd_rect(9, 32, 3, 36, hf->turn_close ? rd_rgb(255, 255, 255) : pal->panel_hi);
        rd_turn_icon(33, 50, 34, nav->maneuver, rd_rgb(255, 255, 255));
    }
    if (hf->show_light) {
        rd_panel(4, 78, 90, 24, 10, pal->panel, pal->panel_alpha);
        rd_poi_icon(14, 90, POI_LIGHT, 0, false);
    }
    if (hf->show_cam) {
        rd_panel(4, 104, 104, 24, 10, rd_rgb(200, 30, 40), 230);
        rd_poi_icon(15, 116, POI_CAMERA, 0, false);
    }
    rd_panel(4, 200, 146, 36, 10, pal->panel, pal->panel_alpha);
    if (hf->route && nav->progress_pm != NAV_NONE16) {
        int w = 134 * nav->progress_pm / 1000;
        rd_rect(10, 226, 134, 5, rd_rgb(60, 66, 80));
        rd_rect(10, 226, w, 5, pal->route);
        rd_rect(10 + w - 1, 224, 3, 9, rd_rgb(255, 255, 255));
    }
    draw_speed_gauge(hf, pal, speed);
    if (map_pct >= 0 && have_geom) {
        rd_rect(0, 0, VIEW_W * map_pct / 100, 2, rd_rgb(60, 200, 255));
    } else if (nav->dl_pct >= 0 && have_geom) {
        rd_rect(0, 0, VIEW_W * nav->dl_pct / 100, 2, rd_rgb(255, 170, 40));
    }
}

static void draw_hud(const nav_view_t *nav, const hud_flags_t *hf, const palette_t *pal, int map_pct, float speed)
{
    if (hf->game) {
        draw_hud_game(nav, hf, pal, map_pct, speed);
        return;
    }
    /* 天气接在速度牌下面：一个图标加“气温·几小时后有雨” */
    rd_panel(76, 2, 88, hf->wx ? 86 : 62, 16, pal->panel, pal->panel_alpha);
    if (hf->wx) {
        rd_rect(84, 64, 72, 1, rd_rgb(70, 76, 90));
        rd_wx_icon(87, 76, nav->wx_kind);
    }
    rd_panel(6, 6, 60, 24, 9, pal->panel, pal->panel_alpha);
    rd_battery(12, 12, battery_pct, charging, rd_rgb(240, 242, 246));
    rd_panel(4, 190, 232, 48, 14, pal->panel, pal->panel_alpha);
    bool heading_up = settings_get(SET_ORIENT) == 0;
    rd_compass(20, 48, heading_up ? -disp_b : 0.0f);
    if (hf->show_turn) {
        int tx = turn_card_x(hf);
        uint16_t bg = hf->turn_close ? pal->panel_hi : pal->panel;
        rd_panel(tx, 62, 68, 90, 14, bg, hf->turn_close ? 235 : pal->panel_alpha);
        rd_turn_icon(tx + 34, 92, 46, nav->maneuver, rd_rgb(255, 255, 255));
    }
    if (hf->show_limit) {
        rd_limit_sign(212, 30, 22);
    }
    if (hf->show_light) {
        rd_panel(6, 162, 90, 26, 10, pal->panel, pal->panel_alpha);
        rd_poi_icon(16, 175, POI_LIGHT, 0, false);
    }
    if (hf->show_cam) {
        int cx = cam_chip_x(hf);
        rd_panel(cx, 136, 104, 24, 10, rd_rgb(200, 30, 40), 230);
        rd_poi_icon(cx + 11, 148, POI_CAMERA, 0, false);
    }
    if (settings_get(SET_RING) && hf->route && nav->progress_pm != NAV_NONE16) {
        bool alert = hf->show_turn && is_turn(nav->maneuver) && nav->dist_turn_m < 100;
        rd_ring(nav->progress_pm / 1000.0f, alert);
    }
    if (map_pct >= 0 && have_geom) {
        rd_rect(0, 0, VIEW_W * map_pct / 100, 3, rd_rgb(60, 200, 255));
    } else if (nav->dl_pct >= 0 && have_geom) {
        rd_rect(0, 0, VIEW_W, 3, pal->dark ? rd_rgb(30, 36, 46) : rd_rgb(200, 204, 212));
        rd_rect(0, 0, VIEW_W * nav->dl_pct / 100, 3, rd_rgb(255, 170, 40));
    }
}

static void swap_image(void)
{
    lv_image_dsc_t *d = &dscs[back];
    lv_image_cache_drop(d);
    lv_image_set_src(map_img, d);
    lv_obj_invalidate(map_img);
    back ^= 1;
}

/* 箭头看 maneuver。路名如果还停在“左转”，直行时改成直行，避免图标和文字各说各的。 */
static const char *cue_name(const nav_view_t *nav)
{
    const char *name = nav->name;
    if (!name[0]) {
        return "沿路线行驶";
    }
    if (nav->maneuver <= 1 &&
        (strcmp(name, "左转") == 0 || strcmp(name, "右转") == 0 || strcmp(name, "掉头") == 0 ||
         strcmp(name, "偏左") == 0 || strcmp(name, "偏右") == 0)) {
        return "直行";
    }
    return name;
}

static const char *route_line2(const nav_view_t *nav, char *buf, size_t n)
{
    char note[28];
    note[0] = 0;
    if (nav->fresh && nav->grade_pct != 127 && (nav->grade_pct >= 3 || nav->grade_pct <= -3)) {
        int g = nav->grade_pct < 0 ? -nav->grade_pct : nav->grade_pct;
        snprintf(note, sizeof(note), "%s坡%d%%", nav->grade_pct > 0 ? "上" : "下", g);
    } else if (nav->fresh && (nav->ahead_kind == 1 || nav->ahead_kind == 2) && nav->ahead_dist <= 800) {
        snprintf(note, sizeof(note), "前方%s坡%um", nav->ahead_kind == 1 ? "上" : "下", (unsigned)nav->ahead_dist);
    }
    const char *name = cue_name(nav);
    // Alternate the flat-map summary with the street name. Never displace an imminent turn.
    if (view_lin <= 0.002f && nav->fresh && !(nav->flags & NAV_FLAG_OFFROUTE) &&
        !(is_turn(nav->maneuver) && nav->dist_turn_m < 100) && (esp_timer_get_time() / 5000000) % 2) {
        bool totals = nav->ascent_m != NAV_NONE16 && nav->descent_m != NAV_NONE16;
        char height[28] = {};
        if (have_geom && geom->terrain.contains(disp_e, disp_n)) {
            snprintf(height, sizeof(height), "海拔%dm", (int)lroundf(geom->terrain.altitude(disp_e, disp_n)));
        }
        if (totals) {
            snprintf(buf, n, "%s%s+%um -%um", height[0] ? height : note,
                     height[0] || note[0] ? "  " : "", (unsigned)nav->ascent_m, (unsigned)nav->descent_m);
            return buf;
        }
        if (height[0]) {
            snprintf(buf, n, "%s  %s", height, note);
            return buf;
        }
    }
    if (!note[0]) {
        return name;
    }
    snprintf(buf, n, "%s · %s", note, name);
    return buf;
}

static void update_map_labels(const nav_view_t *nav, const hud_flags_t *hf, const palette_t *pal,
                              const map_label_t *labels, int nlabels, float speed)
{
    char buf[96];
    char a[24];
    char b[24];
    bool game = hf->game;

    /* 两套布局：普通地图和第三人称的游戏式 HUD */
    lv_obj_set_pos(lbl_speed, game ? 154 : 78, game ? 173 : 5);
    lv_obj_set_pos(lbl_unit, game ? 154 : 78, game ? 213 : 46);
    lv_obj_set_pos(lbl_limit, game ? 198 : 192, game ? 134 : 20);
    lv_obj_set_pos(lbl_light, game ? 24 : 26, game ? 81 : 166);
    if (game) {
        lv_obj_set_width(lbl_turn, 96);
        lv_obj_set_style_text_align(lbl_turn, LV_TEXT_ALIGN_LEFT, 0);
        lv_obj_set_pos(lbl_line1, 10, 202);
        lv_obj_set_width(lbl_line1, 138);
        if (hf->show_turn) {
            lv_obj_set_pos(lbl_line2, 56, 51);
            lv_obj_set_width(lbl_line2, 94);
        } else {
            lv_obj_set_pos(lbl_line2, 10, 218);
            lv_obj_set_width(lbl_line2, 138);
        }
    } else {
        lv_obj_set_width(lbl_turn, 64);
        lv_obj_set_style_text_align(lbl_turn, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_pos(lbl_line1, 14, 195);
        lv_obj_set_width(lbl_line1, 212);
        lv_obj_set_pos(lbl_line2, 14, 214);
        lv_obj_set_width(lbl_line2, 212);
    }
    /* 改样式会让滚动字幕从头开始，只在颜色真的变了时才设 */
    static uint32_t line2_color = 0;
    uint32_t want_color = game && hf->show_turn ? 0xFFFFFF : 0xC8CED8;
    if (want_color != line2_color) {
        line2_color = want_color;
        text_color(lbl_line2, want_color);
    }

    snprintf(buf, sizeof(buf), "%.0f", nav->fresh ? speed : 0.0f);
    set_text(lbl_speed, buf);
    lv_obj_set_style_text_color(lbl_speed, lv_color_hex(hf->over_limit ? 0xFF4D4D : 0xFFFFFF), 0);

    show(lbl_wx, hf->wx);
    if (hf->wx) {
        lv_obj_set_pos(lbl_wx, game ? 176 : 96, game ? 28 : 67);
        uint8_t rin = nav->wx_rain_in;
        if (rin == 0) {
            snprintf(buf, sizeof(buf), "%d°·雨中", nav->wx_temp);
        } else if (rin <= 12) {
            snprintf(buf, sizeof(buf), "%d°·%uh雨", nav->wx_temp, (unsigned)rin);
        } else if (rin == 0xFE) {
            snprintf(buf, sizeof(buf), "%d°·有雨", nav->wx_temp);
        } else {
            snprintf(buf, sizeof(buf), "%d°·无雨", nav->wx_temp);
        }
        set_text(lbl_wx, buf);
        uint32_t col = rin <= 3 ? 0x7CC4FF : 0xE8EBF0;
        static uint32_t wx_col = 0;
        if (col != wx_col) {
            wx_col = col;
            text_color(lbl_wx, col);
        }
    }
    show(lbl_batt, !game);
    if (battery_pct < 0) {
        set_text(lbl_batt, "--");
    } else {
        snprintf(buf, sizeof(buf), "%d", battery_pct);
        set_text(lbl_batt, buf);
    }

    show(lbl_limit, hf->show_limit);
    if (hf->show_limit) {
        snprintf(buf, sizeof(buf), "%u", nav->speed_limit);
        set_text(lbl_limit, buf);
    }

    show(lbl_turn, hf->show_turn);
    if (hf->show_turn) {
        fmt_m(a, sizeof(a), nav->dist_turn_m);
        set_text(lbl_turn, a);
        if (game) {
            lv_obj_set_pos(lbl_turn, 56, 28);
        } else {
            lv_obj_set_pos(lbl_turn, turn_card_x(hf) + 2, 124);
        }
    }

    show(lbl_light, hf->show_light);
    if (hf->show_light) {
        fmt_m(a, sizeof(a), nav->light_dist);
        if (nav->lights_left > 0) {
            snprintf(buf, sizeof(buf), "%s 余%u", a, nav->lights_left);
        } else {
            snprintf(buf, sizeof(buf), "%s", a);
        }
        set_text(lbl_light, buf);
    }
    show(lbl_cam, hf->show_cam);
    if (hf->show_cam) {
        fmt_m(a, sizeof(a), nav->cam_dist);
        snprintf(buf, sizeof(buf), "电子眼 %s", a);
        set_text(lbl_cam, buf);
        if (game) {
            lv_obj_set_pos(lbl_cam, 26, 107);
        } else {
            lv_obj_set_pos(lbl_cam, cam_chip_x(hf) + 22, 140);
        }
    }

    char clock[8] = "";
    if (nav->clock_min != NAV_NONE16) {
        snprintf(clock, sizeof(clock), "%02u:%02u", nav->clock_min / 60, nav->clock_min % 60);
    }
    if (!nav->connected) {
        set_text(lbl_line1, "等待手机连接");
        set_text(lbl_line2, "蓝牙名 BikeHud");
    } else if (!nav->fresh) {
        set_text(lbl_line1, "等待定位");
        set_text(lbl_line2, "手机端点开始导航或模拟");
    } else if (hf->route) {
        if (nav->flags & NAV_FLAG_OFFROUTE) {
            set_text(lbl_line1, game ? "偏离路线 重新规划" : "已偏离路线 正在重新规划");
        } else {
            fmt_m(a, sizeof(a), nav->remain_m);
            if (game) {
                if (nav->eta_min > 0) {
                    snprintf(buf, sizeof(buf), "剩%s · %u分", a, nav->eta_min);
                } else {
                    snprintf(buf, sizeof(buf), "剩%s", a);
                }
            } else if (nav->eta_min > 0 && clock[0]) {
                uint32_t arrive = (nav->clock_min + nav->eta_min) % 1440;
                snprintf(buf, sizeof(buf), "剩%s · %u分 · %02lu:%02lu到", a, nav->eta_min,
                         (unsigned long)(arrive / 60), (unsigned long)(arrive % 60));
            } else if (nav->eta_min > 0) {
                snprintf(buf, sizeof(buf), "剩%s · %u分", a, nav->eta_min);
            } else {
                snprintf(buf, sizeof(buf), "剩%s", a);
            }
            set_text(lbl_line1, buf);
        }
        set_text(lbl_line2, route_line2(nav, buf, sizeof(buf)));
    } else {
        fmt_m(b, sizeof(b), (uint32_t)trip_m);
        snprintf(buf, sizeof(buf), "%s%s自由骑行", clock, clock[0] ? " · " : "");
        set_text(lbl_line1, buf);
        if (game) {
            snprintf(buf, sizeof(buf), "%s 最高%.0f", b, max_kmh);
        } else {
            if (view_lin <= 0.002f && have_geom && geom->terrain.contains(disp_e, disp_n)) {
                snprintf(buf, sizeof(buf), "本次 %s  海拔%dm", b, (int)lroundf(geom->terrain.altitude(disp_e, disp_n)));
            } else {
                snprintf(buf, sizeof(buf), "本次 %s  最高 %.0fkm/h", b, max_kmh);
            }
        }
        set_text(lbl_line2, buf);
    }

    bool hint_on = !have_geom;
    if (hint_on) {
        if (!nav->connected) {
            set_text(lbl_hint, "等待手机");
        } else if (!nav->fresh) {
            set_text(lbl_hint, "等待定位");
        } else if (nav->map_rx_pct >= 0) {
            snprintf(buf, sizeof(buf), "接收地图 %d%%", nav->map_rx_pct);
            set_text(lbl_hint, buf);
        } else if (nav->dl_pct >= 0) {
            snprintf(buf, sizeof(buf), "下载地图 %d%%", nav->dl_pct);
            set_text(lbl_hint, buf);
        } else {
            set_text(lbl_hint, "正在下载地图");
        }
    }
    show(lbl_hint, hint_on);

    for (int i = 0; i < MAP_MAX_LABELS; i++) {
        if (i >= nlabels) {
            show(lbl_poi[i], false);
            continue;
        }
        const map_label_t *l = &labels[i];
        set_text(lbl_poi[i], l->text);
        lv_obj_set_pos(lbl_poi[i], l->x, l->y);
        if (l->kind == 0) {
            lv_obj_set_style_bg_color(lbl_poi[i], lv_color_hex(pal->dark ? 0x101620 : 0xFFFFFF), 0);
            lv_obj_set_style_bg_opa(lbl_poi[i], 215, 0);
            lv_obj_set_style_text_color(lbl_poi[i], lv_color_hex(pal->dark ? 0xDCE2EC : 0x283040), 0);
        } else {
            lv_obj_set_style_bg_opa(lbl_poi[i], 0, 0);
            lv_obj_set_style_text_color(lbl_poi[i], lv_color_hex(pal->dark ? 0x9AA6B8 : 0x5A6474), 0);
        }
        show(lbl_poi[i], true);
    }
}

static void update_dash(const nav_view_t *nav, float speed)
{
    char buf[128];
    int v = (int)lroundf(nav->fresh ? speed : 0.0f);
    snprintf(buf, sizeof(buf), "%d", v);
    set_text(dash_speed, buf);
    lv_arc_set_value(dash_arc, v > 50 ? 50 : v);
    uint32_t col = v >= 35 ? 0xFF5A5A : (v >= 25 ? 0xFFB020 : (ui_night_applied == 1 ? 0x38D874 : ui->accent));
    lv_obj_set_style_arc_color(dash_arc, lv_color_hex(col), LV_PART_INDICATOR);
    bool routing = (nav->flags & NAV_FLAG_ROUTE) && nav->fresh;
    /* 导航时这一行放路名：只在换路时才变，滚动不会被打断 */
    if (routing && nav->name[0]) {
        set_text(dash_max, cue_name(nav));
    } else {
        snprintf(buf, sizeof(buf), "最高 %.0f", max_kmh);
        set_text(dash_max, buf);
    }
    if (nav->wx_ok) {
        snprintf(buf, sizeof(buf), "%s %d°", wx_name(nav->wx_kind), nav->wx_temp);
        set_text(dash_wx, buf);
    }
    show(dash_wx, nav->wx_ok);
    if (nav->clock_min != NAV_NONE16) {
        snprintf(buf, sizeof(buf), "%02u:%02u", nav->clock_min / 60, nav->clock_min % 60);
    } else {
        snprintf(buf, sizeof(buf), "--:--");
    }
    set_text(dash_clock, buf);
    if (battery_pct < 0) {
        set_text(dash_batt, "--");
    } else {
        snprintf(buf, sizeof(buf), "%s%d%%", charging ? LV_SYMBOL_CHARGE " " : "", battery_pct);
        set_text(dash_batt, buf);
    }
    /* 这一行每秒都在变，必须短到不用滚动：滚动字幕每次换字都会从头开始，看起来就是在闪 */
    if (routing) {
        char a[16];
        fmt_m(a, sizeof(a), nav->dist_turn_m);
        static const char *const turn[] = {"继续", "直行", "左转", "右转", "偏左", "偏右", "掉头", "到达", "出发"};
        const char *t = nav->maneuver <= 8 ? turn[nav->maneuver] : "继续";
        snprintf(buf, sizeof(buf), "%s 后%s", a, t);
        set_text(dash_nav, buf);
    } else if (!nav->connected) {
        set_text(dash_nav, "未连接手机");
    } else if (nav->wx_ok) {
        wx_outlook(nav, buf, sizeof(buf));
        set_text(dash_nav, buf);
    } else {
        set_text(dash_nav, "自由骑行");
    }
    char a[16];
    fmt_m(a, sizeof(a), routing ? nav->remain_m : (uint32_t)trip_m);
    set_text(dash_val[0], a);
    set_text(dash_cap[0], routing ? "剩余" : "里程");
    int mins = (int)(moving_s / 60.0);
    snprintf(buf, sizeof(buf), "%d:%02d", mins / 60, mins % 60);
    set_text(dash_val[1], buf);
    float avg = moving_s > 1.0 ? (float)(trip_m / moving_s * 3.6) : 0.0f;
    snprintf(buf, sizeof(buf), "%.1f", avg);
    set_text(dash_val[2], buf);
}

static void ui_task(void *arg)
{
    (void)arg;
    map_label_t labels[MAP_MAX_LABELS];
    int64_t last = esp_timer_get_time();
    int64_t last_status = 0;
    uint8_t last_bright = settings_get(SET_BRIGHT);
    while (true) {
        int64_t now = esp_timer_get_time();
        float dt = (float)(now - last) / 1e6f;
        last = now;
        handle_events();

    nav_view_t nav;
    nav_copy_view(&nav);
        uint32_t ver = geom_ver;
        geom = nav_geom_acquire(&ver);
        have_geom = geom != NULL;
        if (have_geom && ver != geom_ver) {
            geom_ver = ver;
            pose_snap = true;
        }

        /* 雨快来了或开始下时提醒一次 */
        static uint8_t wx_seen = 0xFF;
        uint8_t rain_in = nav.wx_ok ? nav.wx_rain_in : 0xFF;
        if (rain_in <= 1 && wx_seen > 1) {
            toast(rain_in == 0 ? "开始下雨 注意路滑" : "约1小时后有雨");
            toast_until = esp_timer_get_time() + 5000000;
        }
        wx_seen = rain_in;

        float speed = nav.fresh ? nav.speed_kmh : 0.0f;
        if (nav.fresh && speed >= 1.5f && dt < 0.5f) {
            trip_m += speed / 3.6f * dt;
            moving_s += dt;
            if (speed > max_kmh && speed < 90.0f) {
                max_kmh = speed;
            }
        }

        uint8_t theme = settings_get(SET_THEME);
        bool night = theme == 2 || (theme == 0 && (nav.flags & NAV_FLAG_NIGHT));
        const palette_t *pal = rd_palette(night);
        rd_set_palette(pal);

        hud_flags_t hf = {};
        hf.route = (nav.flags & NAV_FLAG_ROUTE) != 0 || (nav.remain_m > 0 && nav.maneuver != 0);
        hf.show_turn = nav.fresh && hf.route;
        hf.turn_close = hf.show_turn && nav.dist_turn_m <= 50 && is_turn(nav.maneuver);
        hf.turn_left = hf.show_turn && (nav.maneuver == 2 || nav.maneuver == 4 || nav.maneuver == 6);
        bool clean = settings_get(SET_CLEAN) != 0;
        hf.show_light = nav.fresh && !clean && nav.light_dist != NAV_NONE16 && nav.light_dist < 3000;
        hf.show_cam = nav.fresh && !clean && nav.cam_dist != NAV_NONE16 && nav.cam_dist < 500;
        hf.show_limit = nav.fresh && nav.speed_limit > 0;
        hf.over_limit = hf.show_limit && speed > nav.speed_limit + 1;

        int nlabels = 0;
        bool map_page = page == PAGE_MAP && !menu_on;
        if (map_page) {
            update_view(dt);
            update_pose(&nav, speed);
            float ts = target_scale(&nav, speed);
            disp_scale += (ts - disp_scale) * 0.2f;
            hf.game = have_geom && ease(chase_lin) > 0.5f;
            hf.wx = nav.wx_ok;
            render_map_page(&nav, &hf, pal, labels, &nlabels);
            draw_hud(&nav, &hf, pal, nav.map_rx_pct, nav.fresh ? speed : 0.0f);
        }

        if (settings_take_changed()) {
            nav_send_settings();
        }
        if (settings_get(SET_BRIGHT) != last_bright) {
            last_bright = settings_get(SET_BRIGHT);
            apply_brightness();
        }
        settings_flush(false);
        if (nav.connected && now - last_status > 10000000) {
            last_status = now;
            nav_send_status(battery_pct, charging);
        }

        if (lvgl_port_lock(100)) {
            apply_ui_theme(night);
            show(menu, menu_on);
            show(dash, page == PAGE_DASH && !menu_on);
            show(map_img, page == PAGE_MAP);
            show(map_layer, page == PAGE_MAP);
            if (map_page) {
                swap_image();
                update_map_labels(&nav, &hf, pal, labels, nlabels, speed);
            } else if (menu_on) {
                update_menu();
            } else if (page == PAGE_DASH) {
                update_dash(&nav, speed);
            }
            bool toast_on = now < toast_until;
            if (toast_on) {
                set_text(lbl_toast, toast_text);
                lv_obj_align(lbl_toast, LV_ALIGN_TOP_MID, 0, 70);
            }
            show(lbl_toast, toast_on);
    lvgl_port_unlock();
}
        /* 地名标签引用着地图里的文字，标签更新完才能放手 */
        geom = NULL;
        nav_geom_release();

        int64_t spent = esp_timer_get_time() - now;
        int wait_ms = 66 - (int)(spent / 1000);
        vTaskDelay(pdMS_TO_TICKS(wait_ms < 10 ? 10 : wait_ms));
    }
}

static void alloc_fb(void)
{
    for (int i = 0; i < 2; i++) {
        fbs[i] = (uint16_t *)heap_caps_malloc(VIEW_W * VIEW_H * 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (fbs[i] == NULL) {
            fbs[i] = (uint16_t *)heap_caps_malloc(VIEW_W * VIEW_H * 2, MALLOC_CAP_8BIT);
        }
        memset(fbs[i], 0, VIEW_W * VIEW_H * 2);
        lv_image_dsc_t *d = &dscs[i];
        memset(d, 0, sizeof(*d));
        d->header.magic = LV_IMAGE_HEADER_MAGIC;
        d->header.cf = LV_COLOR_FORMAT_RGB565;
        d->header.flags = LV_IMAGE_FLAGS_MODIFIABLE;
        d->header.w = VIEW_W;
        d->header.h = VIEW_H;
        d->header.stride = VIEW_W * 2;
        d->data_size = VIEW_W * VIEW_H * 2;
        d->data = (const uint8_t *)fbs[i];
    }
    rd_bind(fbs[0]);
}

extern "C" void app_main(void)
{
    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ESP_ERROR_CHECK(nvs_flash_init());
    }

    hold_power();
    settings_init();
    ev_queue = xQueueCreate(32, sizeof(int));
    nav_model_init();
    alloc_fb();
    init_lcd();
    backlight_on();
    init_inputs();

    if (lvgl_port_lock(1000)) {
        build_ui();
        lvgl_port_unlock();
    }

    ble_nav_start();
    if (xTaskCreatePinnedToCore(input_task, "input", 4096, NULL, 5, NULL, 0) != pdPASS) {
        ESP_LOGE(TAG, "input task failed");
    }
    TaskHandle_t ui = NULL;
    if (xTaskCreatePinnedToCore(ui_task, "ui", 16384, NULL, 3, &ui, 1) != pdPASS) {
        ESP_LOGW(TAG, "ui stack to psram, internal free %u",
                 (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
        xTaskCreatePinnedToCoreWithCaps(ui_task, "ui", 16384, NULL, 3, &ui, 1,
                                        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    }
    speak_init();
    ESP_LOGI(TAG, "bike hud ready, internal %u",
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
}
