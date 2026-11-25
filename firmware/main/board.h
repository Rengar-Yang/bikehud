#pragma once

#include "driver/gpio.h"

/* 苑学 1.54 WIFI，和已经点亮的小智固件同一块屏 */
#define LCD_HOST SPI3_HOST
#define PIN_MOSI GPIO_NUM_41
#define PIN_SCLK GPIO_NUM_42
#define PIN_CS GPIO_NUM_21
#define PIN_DC GPIO_NUM_40
#define PIN_RST GPIO_NUM_45
#define PIN_BL GPIO_NUM_20
#define PIN_POWER_HOLD GPIO_NUM_2
#define PIN_BOOT GPIO_NUM_0
#define PIN_ZOOM_IN GPIO_NUM_10
#define PIN_ZOOM_OUT GPIO_NUM_39
#define PIN_CHARGE GPIO_NUM_9

#define LCD_W 240
#define LCD_H 240
#define VIEW_W 240
#define VIEW_H 240

/* 一帧地图：道路、街区、水系、建筑、地名和图标点。 */
#define VEC_MAX_PTS 4200
#define VEC_MAX_ROADS 640
#define VEC_MAX_LABELS 80
#define VEC_LABEL_CHARS 19
#define VEC_MAX_BYTES (48 * 1024)
#define CLS_LABEL 20
#define CLS_ICON_LIGHT 21
#define CLS_ICON_CAMERA 22
#define CLS_ICON_SPEED 23
#define CLS_ICON_SUBWAY 24
#define CLS_ICON_SHOP 25
