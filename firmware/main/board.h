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
/* 和小智同一路 I2S 喇叭，无独立音频芯片 */
#define PIN_SPK_BCLK GPIO_NUM_15
#define PIN_SPK_LRCK GPIO_NUM_16
#define PIN_SPK_DOUT GPIO_NUM_7

#define LCD_W 240
#define LCD_H 240
#define VIEW_W 240
#define VIEW_H 240

#define FW_VER_MAJOR 2
#define FW_VER_MINOR 6

/* 一帧地图：道路、街区、水系、建筑、地名和兴趣点。都在 PSRAM 里。 */
#define VEC_MAX_PTS 20000
#define VEC_MAX_ROADS 3800
#define VEC_MAX_LABELS 48
#define VEC_MAX_POIS 240
#define VEC_LABEL_CHARS 25
#define VEC_MAX_RAW (200 * 1024)
#define VEC_MAX_Z (160 * 1024)

/* 和手机 MapVec.kt 同一套分类 */
#define CLS_MINOR 0
#define CLS_STREET 1
#define CLS_MAJOR 2
#define CLS_ROUTE 3
#define CLS_CYCLE 4
#define CLS_RAIL 5
#define CLS_PATH 6
#define CLS_HIGHWAY 7
#define CLS_BUILDING 10
#define CLS_PARK 11
#define CLS_WATER 12
#define CLS_BLOCK 13
#define CLS_STREAM 15
#define CLS_WOOD 16  /* 树林：成片种树 */
#define CLS_GRASS 17 /* 草地、球场：不种树 */
/* 路线上的上坡、下坡。必须小于 CLS_LABEL，解析时按折线读 */
#define CLS_CLIMB 18
#define CLS_DESCEND 19
#define CLS_LABEL 20
#define CLS_POI 21
/* 带高度的建筑：cls, 高度(米), n, 点... ；解析后按 CLS_BUILDING 存 */
#define CLS_BUILDING_H 22
#define CLS_TERRAIN 23

#define POI_LIGHT 1
#define POI_CAMERA 2
#define POI_LIMIT 3
#define POI_SUBWAY 4
#define POI_BUS 5
#define POI_MARKET 6
#define POI_STORE 7
#define POI_TOILET 8
#define POI_FUEL 9
#define POI_HOSPITAL 10
#define POI_BIKE 11
#define POI_WATER 12
#define POI_FOOD 13
#define POI_SIGHT 14
#define POI_SCHOOL 15
#define POI_PARKING 16
#define POI_TYPES 17
