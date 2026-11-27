idf_component_register(
    SRCS "main.cc" "ble_nav.cc" "nav_model.cc" "settings.cc" "render.cc" "speak.cc" "font_puhui_20_4.c" "font_puhui_16_4.c"
    INCLUDE_DIRS "."
    REQUIRES esp_lcd driver esp_adc nvs_flash bt esp_lvgl_port lvgl esp_rom esp_timer 78__esp-opus-encoder 78__esp-opus
)
