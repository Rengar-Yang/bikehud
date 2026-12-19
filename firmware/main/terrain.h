#pragma once

#include <stdint.h>
#include <stddef.h>

// Elevation in signed metres, origin at the grid centre. Rows run south to north.
struct terrain_t {
    static constexpr int side = 49;
    static constexpr int count = side * side;
    static constexpr int bytes = 4 + count * 2;
    static constexpr float step = 64.0f;
    bool valid;
    int16_t east, north;
    int16_t height[count];

    static constexpr int16_t read16(const uint8_t *p) {
        return (int16_t)(p[0] | ((uint16_t)p[1] << 8));
    }

    constexpr bool decode(const uint8_t *p, size_t len) {
        valid = false;
        if (len < bytes) return false;
        east = read16(p);
        north = read16(p + 2);
        if (east < -800 || east > 800 || north < -800 || north > 800) return false;
        for (int i = 0; i < count; ++i) {
            int16_t h = read16(p + 4 + i * 2);
            if (h < -600 || h > 9100) return false;
            height[i] = h;
        }
        valid = true;
        return true;
    }

    constexpr bool contains(float e, float n) const {
        constexpr float radius = (side / 2) * step;
        return valid && e >= east - radius && e <= east + radius &&
               n >= north - radius && n <= north + radius;
    }

    constexpr float altitude(float e, float n) const {
        return sample(side / 2 + (e - east) / step, side / 2 + (n - north) / step);
    }

    static constexpr float bound(float x) {
        return x < 0 ? 0 : x > side - 1 ? side - 1 : x;
    }

    constexpr float sample(float x, float y) const {
        x = bound(x);
        y = bound(y);
        int i = x >= side - 1 ? side - 2 : (int)x;
        int j = y >= side - 1 ? side - 2 : (int)y;
        const int16_t *p = height + j * side + i;
        float a = p[0] + (p[1] - p[0]) * (x - i);
        float b = p[side] + (p[side + 1] - p[side]) * (x - i);
        return a + (b - a) * (y - j);
    }
};
