#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

void ble_nav_start(void);
/* 经 FFE2 通知手机；没连上或手机没订阅时直接丢掉 */
bool ble_nav_notify(const uint8_t *data, uint16_t len);

#ifdef __cplusplus
}
#endif
