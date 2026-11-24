#include "ble_nav.h"

#include <stdio.h>
#include <string.h>

#include "esp_bt.h"
#include "esp_bt_main.h"
#include "esp_gap_ble_api.h"
#include "esp_gatt_common_api.h"
#include "esp_gatts_api.h"
#include "esp_log.h"
#include "nav_model.h"
#include "nvs_flash.h"

static const char *TAG = "ble";

#define DEVICE_NAME "BikeHud"
#define APP_ID 0x42

enum {
    IDX_SVC,
    IDX_CHAR,
    IDX_CHAR_VAL,
    IDX_NB,
};

static uint16_t handles[IDX_NB];

static const uint16_t service_uuid = 0xFFE0;
static const uint16_t char_uuid = 0xFFE1;
static const uint16_t primary_service_uuid = ESP_GATT_UUID_PRI_SERVICE;
static const uint16_t character_declaration_uuid = ESP_GATT_UUID_CHAR_DECLARE;
static const uint8_t char_prop = ESP_GATT_CHAR_PROP_BIT_WRITE | ESP_GATT_CHAR_PROP_BIT_WRITE_NR;
static uint8_t char_value[4];

/* Flags + service UUID 0xFFE0 + name BikeHud */
static uint8_t raw_adv[] = {
    0x02, 0x01, 0x06, 0x03, 0x03, 0xE0, 0xFF, 0x08, 0x09, 'B', 'i', 'k', 'e', 'H', 'u', 'd',
};

static esp_ble_adv_params_t adv_params = {
    .adv_int_min = 0x20,
    .adv_int_max = 0x40,
    .adv_type = ADV_TYPE_IND,
    .own_addr_type = BLE_ADDR_TYPE_PUBLIC,
    .channel_map = ADV_CHNL_ALL,
    .adv_filter_policy = ADV_FILTER_ALLOW_SCAN_ANY_CON_ANY,
};

static const esp_gatts_attr_db_t gatt_db[IDX_NB] = {
    [IDX_SVC] = {{ESP_GATT_AUTO_RSP},
                 {ESP_UUID_LEN_16, (uint8_t *)&primary_service_uuid, ESP_GATT_PERM_READ, sizeof(uint16_t),
                  sizeof(service_uuid), (uint8_t *)&service_uuid}},
    [IDX_CHAR] = {{ESP_GATT_AUTO_RSP},
                  {ESP_UUID_LEN_16, (uint8_t *)&character_declaration_uuid, ESP_GATT_PERM_READ, sizeof(uint8_t),
                   sizeof(uint8_t), (uint8_t *)&char_prop}},
    [IDX_CHAR_VAL] = {{ESP_GATT_AUTO_RSP},
                      {ESP_UUID_LEN_16, (uint8_t *)&char_uuid, ESP_GATT_PERM_WRITE, 512, sizeof(char_value),
                       char_value}},
};

static void gap_handler(esp_gap_ble_cb_event_t event, esp_ble_gap_cb_param_t *param)
{
    switch (event) {
    case ESP_GAP_BLE_ADV_DATA_RAW_SET_COMPLETE_EVT:
        esp_ble_gap_start_advertising(&adv_params);
        break;
    case ESP_GAP_BLE_ADV_START_COMPLETE_EVT:
        if (param->adv_start_cmpl.status == ESP_BT_STATUS_SUCCESS) {
            ESP_LOGI(TAG, "advertising %s", DEVICE_NAME);
        } else {
            ESP_LOGE(TAG, "advertising failed");
        }
        break;
    default:
        break;
    }
}

static void profile_handler(esp_gatts_cb_event_t event, esp_gatt_if_t gatts_if, esp_ble_gatts_cb_param_t *param)
{
    switch (event) {
    case ESP_GATTS_REG_EVT:
        esp_ble_gap_set_device_name(DEVICE_NAME);
        esp_ble_gap_config_adv_data_raw(raw_adv, sizeof(raw_adv));
        esp_ble_gatts_create_attr_tab(gatt_db, gatts_if, IDX_NB, 0);
        break;
    case ESP_GATTS_CREAT_ATTR_TAB_EVT:
        if (param->add_attr_tab.status == ESP_GATT_OK && param->add_attr_tab.num_handle == IDX_NB) {
            memcpy(handles, param->add_attr_tab.handles, sizeof(handles));
            esp_ble_gatts_start_service(handles[IDX_SVC]);
        } else {
            ESP_LOGE(TAG, "create table failed");
        }
        break;
    case ESP_GATTS_WRITE_EVT:
        if (!param->write.is_prep && param->write.handle == handles[IDX_CHAR_VAL]) {
            nav_on_packet(param->write.value, param->write.len);
        }
        if (param->write.need_rsp) {
            esp_ble_gatts_send_response(gatts_if, param->write.conn_id, param->write.trans_id, ESP_GATT_OK, NULL);
        }
        break;
    case ESP_GATTS_CONNECT_EVT: {
        ESP_LOGI(TAG, "phone connected");
        nav_on_link(true);
        esp_ble_conn_update_params_t conn = {0};
        memcpy(conn.bda, param->connect.remote_bda, sizeof(esp_bd_addr_t));
        conn.min_int = 0x06;
        conn.max_int = 0x0c;
        conn.latency = 0;
        conn.timeout = 400;
        esp_ble_gap_update_conn_params(&conn);
        break;
    }
    case ESP_GATTS_DISCONNECT_EVT:
        ESP_LOGI(TAG, "phone disconnected");
        nav_on_link(false);
        esp_ble_gap_start_advertising(&adv_params);
        break;
    case ESP_GATTS_MTU_EVT:
        ESP_LOGI(TAG, "mtu %d", param->mtu.mtu);
        break;
    default:
        break;
    }
}

static void gatts_handler(esp_gatts_cb_event_t event, esp_gatt_if_t gatts_if, esp_ble_gatts_cb_param_t *param)
{
    if (event == ESP_GATTS_REG_EVT && param->reg.status != ESP_GATT_OK) {
        ESP_LOGE(TAG, "reg app failed");
        return;
    }
    profile_handler(event, gatts_if, param);
}

void ble_nav_start(void)
{
    esp_err_t rel = esp_bt_controller_mem_release(ESP_BT_MODE_CLASSIC_BT);
    if (rel != ESP_OK && rel != ESP_ERR_NOT_SUPPORTED && rel != ESP_ERR_INVALID_STATE) {
        ESP_LOGW(TAG, "release classic: %s", esp_err_to_name(rel));
    }

    esp_bt_controller_config_t cfg = BT_CONTROLLER_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_bt_controller_init(&cfg));
    ESP_ERROR_CHECK(esp_bt_controller_enable(ESP_BT_MODE_BLE));
    ESP_ERROR_CHECK(esp_bluedroid_init());
    ESP_ERROR_CHECK(esp_bluedroid_enable());
    ESP_ERROR_CHECK(esp_ble_gatts_register_callback(gatts_handler));
    ESP_ERROR_CHECK(esp_ble_gap_register_callback(gap_handler));
    ESP_ERROR_CHECK(esp_ble_gatts_app_register(APP_ID));
    ESP_ERROR_CHECK(esp_ble_gatt_set_local_mtu(247));
}
