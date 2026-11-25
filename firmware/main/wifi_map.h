#pragma once

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 开机预初始化 WiFi 驱动（不开热点）；发图前 BLE 0x10 再 SoftAP */
void wifi_map_init(void);
void wifi_map_start(void);
void wifi_map_stop(void);
bool wifi_map_ready(void);

#ifdef __cplusplus
}
#endif
