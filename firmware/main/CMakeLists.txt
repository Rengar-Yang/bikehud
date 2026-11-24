idf_component_register(
    SRCS "main.cc" "ble_nav.cc" "nav_model.cc" "map_jpeg.cc" "font_puhui_20_4.c"
    INCLUDE_DIRS "."
    REQUIRES esp_lcd driver esp_adc nvs_flash bt esp_lvgl_port lvgl esp_new_jpeg
)
