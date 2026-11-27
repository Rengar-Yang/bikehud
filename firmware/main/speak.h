#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

void speak_init(void);
/* 蓝牙回调里调用，只把一帧 Opus 放进队列 */
void speak_on_packet(const uint8_t *data, uint16_t len);
/* 断开时丢掉还没播完的 */
void speak_stop(void);

#ifdef __cplusplus
}
#endif
