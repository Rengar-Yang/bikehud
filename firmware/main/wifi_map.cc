#include "wifi_map.h"

#include <stdlib.h>
#include <string.h>

#include "board.h"

#include "esp_event.h"
#include "esp_heap_caps.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "nav_model.h"

static const char *TAG = "wifi_map";
static httpd_handle_t server;
static bool net_ready;
static bool ap_up;
static bool http_up;
static bool evt_reg;
static SemaphoreHandle_t mu;
static esp_timer_handle_t auto_off;

static uint32_t rd_u32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void log_heap(const char *when);

static void stop_http(void)
{
    if (server != NULL) {
        httpd_stop(server);
        server = NULL;
    }
    http_up = false;
}

static void auto_off_cb(void *arg)
{
    (void)arg;
    wifi_map_stop();
}

static void arm_auto_off(int sec)
{
    if (auto_off == NULL) {
        return;
    }
    esp_timer_stop(auto_off);
    esp_timer_start_once(auto_off, (uint64_t)sec * 1000000ULL);
}

static esp_err_t map_post(httpd_req_t *req)
{
    if (req->content_len < 12 || req->content_len > VEC_MAX_BYTES + 16) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "bad size");
        return ESP_FAIL;
    }
    uint8_t *buf = (uint8_t *)heap_caps_malloc(req->content_len, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (buf == NULL) {
        buf = (uint8_t *)malloc(req->content_len);
    }
    if (buf == NULL) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "oom");
        return ESP_FAIL;
    }
    int got = 0;
    while (got < req->content_len) {
        int n = httpd_req_recv(req, (char *)buf + got, req->content_len - got);
        if (n <= 0) {
            free(buf);
            httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "recv");
            return ESP_FAIL;
        }
        got += n;
    }
    if (got < 12 || memcmp(buf, "BHMP", 4) != 0) {
        free(buf);
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "magic");
        return ESP_FAIL;
    }
    double lat = (int32_t)rd_u32(buf + 4) / 1e7;
    double lng = (int32_t)rd_u32(buf + 8) / 1e7;
    bool ok = nav_install_vector(buf + 12, (uint32_t)(got - 12), lat, lng);
    free(buf);
    if (!ok) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "parse");
        return ESP_FAIL;
    }
    httpd_resp_sendstr(req, "OK");
    ESP_LOGI(TAG, "map via wifi %d bytes", got - 12);
    /* 收完图尽快关 SoftAP，把射频还给 BLE 导航 */
    arm_auto_off(2);
    return ESP_OK;
}

static esp_err_t ping_get(httpd_req_t *req)
{
    httpd_resp_sendstr(req, "BikeHud");
    return ESP_OK;
}

static void start_http(void)
{
    if (http_up) {
        return;
    }
    /* 先清掉上次残留，避免 listen EADDRINUSE(112) */
    stop_http();
    server = NULL;

    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.server_port = 8080;
    cfg.ctrl_port = 32769;
    cfg.max_uri_handlers = 4;
    cfg.max_open_sockets = 3;
    cfg.stack_size = 4096;
    cfg.recv_wait_timeout = 12;
    cfg.send_wait_timeout = 12;
    cfg.lru_purge_enable = true;

    esp_err_t err = ESP_FAIL;
    for (int attempt = 1; attempt <= 4; ++attempt) {
        log_heap("httpd start");
        err = httpd_start(&server, &cfg);
        if (err == ESP_OK) {
            break;
        }
        ESP_LOGW(TAG, "httpd_start try%d %s", attempt, esp_err_to_name(err));
        server = NULL;
        stop_http();
        vTaskDelay(pdMS_TO_TICKS(200 * attempt));
    }
    if (err != ESP_OK || server == NULL) {
        ESP_LOGE(TAG, "httpd start failed final %s", esp_err_to_name(err));
        return;
    }
    httpd_uri_t map_uri = {.uri = "/map", .method = HTTP_POST, .handler = map_post, .user_ctx = NULL};
    httpd_uri_t ping_uri = {.uri = "/ping", .method = HTTP_GET, .handler = ping_get, .user_ctx = NULL};
    httpd_register_uri_handler(server, &map_uri);
    httpd_register_uri_handler(server, &ping_uri);
    http_up = true;
    ESP_LOGI(TAG, "HTTP :%d ready", cfg.server_port);
}

static void wifi_evt(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;
    if (base != WIFI_EVENT) {
        return;
    }
    if (id == WIFI_EVENT_AP_START) {
        ESP_LOGI(TAG, "AP_START ssid=BikeHud ch=1");
        /* netif/DHCP 就绪后再起 HTTP，避免 listen 失败 */
        start_http();
    } else if (id == WIFI_EVENT_AP_STOP) {
        ESP_LOGI(TAG, "AP_STOP");
        stop_http();
    } else if (id == WIFI_EVENT_AP_STACONNECTED) {
        wifi_event_ap_staconnected_t *e = (wifi_event_ap_staconnected_t *)data;
        ESP_LOGI(TAG, "STA join aid=%d", e ? e->aid : -1);
    } else if (id == WIFI_EVENT_AP_STADISCONNECTED) {
        wifi_event_ap_stadisconnected_t *e = (wifi_event_ap_stadisconnected_t *)data;
        ESP_LOGI(TAG, "STA leave aid=%d", e ? e->aid : -1);
    }
}

static void log_heap(const char *when)
{
    ESP_LOGI(TAG, "%s heap int=%u largest=%u spiram=%u", when,
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_DMA),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
}

static esp_err_t wifi_init_slim(void)
{
    /* SoftAP 只服务 1 台手机，尽量少占内部 DMA 内存（曾 OOM: malloc buffer fail） */
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    cfg.static_rx_buf_num = 4;
    cfg.dynamic_rx_buf_num = 16;
    cfg.tx_buf_type = 1; /* dynamic TX buffers */
    cfg.dynamic_tx_buf_num = 16;
    cfg.cache_tx_buf_num = 0;
    cfg.csi_enable = false;
    cfg.ampdu_rx_enable = false;
    cfg.ampdu_tx_enable = false;
    cfg.amsdu_tx_enable = false;
    cfg.nvs_enable = false;
    cfg.nano_enable = false;
    cfg.rx_ba_win = 3;
    cfg.mgmt_sbuf_num = 8;
    log_heap("before wifi_init");
    esp_err_t err = esp_wifi_init(&cfg);
    if (err == ESP_OK || err == ESP_ERR_INVALID_STATE) {
        return ESP_OK;
    }
    ESP_LOGW(TAG, "wifi_init %s, retry tinier", esp_err_to_name(err));
    cfg.static_rx_buf_num = 2;
    cfg.dynamic_rx_buf_num = 8;
    cfg.dynamic_tx_buf_num = 8;
    cfg.mgmt_sbuf_num = 4;
    cfg.rx_ba_win = 2;
    log_heap("retry wifi_init");
    err = esp_wifi_init(&cfg);
    if (err == ESP_ERR_INVALID_STATE) {
        return ESP_OK;
    }
    return err;
}

static void ensure_net(void)
{
    if (mu == NULL) {
        mu = xSemaphoreCreateMutex();
    }
    if (auto_off == NULL) {
        esp_timer_create_args_t args = {.callback = auto_off_cb, .name = "ap_off"};
        esp_timer_create(&args, &auto_off);
    }
    if (net_ready) {
        return;
    }
    esp_err_t err = esp_netif_init();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        ESP_LOGE(TAG, "netif %s", esp_err_to_name(err));
        return;
    }
    err = esp_event_loop_create_default();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        ESP_LOGE(TAG, "event %s", esp_err_to_name(err));
        return;
    }
    esp_netif_create_default_wifi_ap();
    err = wifi_init_slim();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "wifi_init %s", esp_err_to_name(err));
        return;
    }
    esp_wifi_set_storage(WIFI_STORAGE_RAM);
    if (!evt_reg) {
        esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, &wifi_evt, NULL);
        evt_reg = true;
    }
    net_ready = true;
    log_heap("wifi stack ready");
    ESP_LOGI(TAG, "wifi stack ready (SoftAP on-demand)");
}

void wifi_map_init(void)
{
    ESP_LOGI(TAG, "wifi_map_init (driver only)");
    ensure_net();
}

void wifi_map_start(void)
{
    ESP_LOGI(TAG, "wifi_map_start requested");
    ensure_net();
    if (mu == NULL || !net_ready) {
        ESP_LOGE(TAG, "wifi_map_start: stack not ready");
        return;
    }
    xSemaphoreTake(mu, portMAX_DELAY);
    if (ap_up) {
        arm_auto_off(20);
        ESP_LOGI(TAG, "SoftAP already ON, refresh auto-off 20s");
        xSemaphoreGive(mu);
        return;
    }
    esp_err_t err = esp_wifi_set_mode(WIFI_MODE_AP);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "set_mode %s", esp_err_to_name(err));
        xSemaphoreGive(mu);
        return;
    }
    wifi_config_t ap = {};
    memcpy(ap.ap.ssid, "BikeHud", 7);
    ap.ap.ssid_len = 7;
    memcpy(ap.ap.password, "bikehud12", 9);
    ap.ap.channel = 1;
    ap.ap.authmode = WIFI_AUTH_WPA2_PSK;
    ap.ap.max_connection = 2;
    ap.ap.beacon_interval = 100;
    ap.ap.ssid_hidden = 0;
    err = esp_wifi_set_config(WIFI_IF_AP, &ap);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "set_config %s", esp_err_to_name(err));
        xSemaphoreGive(mu);
        return;
    }
    err = esp_wifi_start();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "wifi_start %s", esp_err_to_name(err));
        xSemaphoreGive(mu);
        return;
    }
    esp_wifi_set_ps(WIFI_PS_NONE);
    ap_up = true;
    /* HTTP 在 WIFI_EVENT_AP_START 里启动 */
    arm_auto_off(25);
    ESP_LOGI(TAG, "SoftAP BikeHud starting (HTTP on AP_START, auto-off 25s)");
    xSemaphoreGive(mu);
}

void wifi_map_stop(void)
{
    if (mu == NULL) {
        return;
    }
    xSemaphoreTake(mu, portMAX_DELAY);
    if (auto_off != NULL) {
        esp_timer_stop(auto_off);
    }
    stop_http();
    if (ap_up) {
        esp_wifi_stop();
        ap_up = false;
        ESP_LOGI(TAG, "SoftAP OFF (BLE free)");
    }
    xSemaphoreGive(mu);
}

bool wifi_map_ready(void)
{
    return ap_up && http_up;
}
