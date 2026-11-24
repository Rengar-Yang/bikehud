#pragma once

#include <stdbool.h>
#include <stdint.h>

bool map_decode_jpeg(const uint8_t *jpg, int len, uint8_t *out, int out_cap, int *w, int *h, int *stride);
