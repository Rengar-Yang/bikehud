#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 编号和手机 BoardSettings.kt 一致，不要改已有编号。 */
enum {
    SET_BRIGHT = 1,   /* 10..100 */
    SET_THEME = 2,    /* 0 自动 1 白天 2 夜间 */
    SET_ORIENT = 3,   /* 0 车头朝上 1 正北朝上 */
    SET_AUTOZOOM = 4, /* 0/1 */
    SET_RING = 5,     /* 0/1 路程进度环 */
    SET_CLEAN = 6,    /* 0/1 清爽模式 */
    SET_WALKED = 7,   /* 0 变灰 1 擦除 */
    SET_LEAD = 8,     /* 预判，单位 0.1 秒：0 / 3 / 6 */
    SET_ZOOM = 9,     /* 缩放 ×64，24..192 */
    SET_NAMES = 10,   /* 0/1 显示地名 */
    SET_VIEW = 11,    /* 0 平面 1 2.5D */
    SET_VOICE = 12,   /* 喇叭音量 0..100，0 为关 */
    SET_COUNT = 13,
};

void settings_init(void);
uint8_t settings_get(int key);
/* 会限制在合法范围内；返回是否真的改了 */
bool settings_set(int key, uint8_t value);
void settings_reset(void);
/* 有改动时写 NVS，延迟写避免按住缩放时一直擦写 */
void settings_flush(bool force);
/* 打包成 [key,value]...，返回字节数 */
int settings_pack(uint8_t *out, int cap);
/* 设置被改过（手机或按键），用来触发通知 */
bool settings_take_changed(void);

#ifdef __cplusplus
}
#endif
