idf_component_register(
    SRCS "main.cc" "ble_nav.cc" "nav_model.cc" "map_jpeg.cc" "hud_gfx.cc" "wifi_map.cc" "font_puhui_20_4.c"
    INCLUDE_DIRS "."
    REQUIRES esp_lcd driver esp_adc nvs_flash bt esp_lvgl_port lvgl esp_new_jpeg esp_wifi esp_http_server esp_netif esp_event
)
