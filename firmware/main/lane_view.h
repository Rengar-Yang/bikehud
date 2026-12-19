#pragma once

#include <math.h>
#include "nav_model.h"

// Sample the same road at the rider and 9 m ahead in heading coordinates.
// Only the chase camera moves. Never change the GPS fix or route progress.
static constexpr float lane_target(const vec_geom_t *g, float east, float north, float rc, float rs)
{
    float cycle = 100.0f, center = 100.0f, shoulder = 0.0f;
    for (int r = 0; r < g->nroad; ++r) {
        const vec_road_t &road = g->roads[r];
        int cls = road.cls;
        if (cls != CLS_CYCLE && cls != CLS_STREET && cls != CLS_MAJOR &&
            cls != CLS_MINOR && cls != CLS_PATH) continue;
        float lateral[2] = {100.0f, 100.0f};
        for (int k = 1; k < road.n; ++k) {
            const vec_pt_t &a = g->pts[road.begin + k - 1], &b = g->pts[road.begin + k];
            float e = a.e - east, n = a.n - north;
            float de = b.e - a.e, dn = b.n - a.n;
            if ((e > 18 && e + de > 18) || (e < -18 && e + de < -18) ||
                (n > 18 && n + dn > 18) || (n < -18 && n + dn < -18)) continue;
            float dx = rc * de - rs * dn, dy = rs * de + rc * dn;
            if (fabsf(dy) < 0.5f || fabsf(dx) > 0.40f * fabsf(dy)) continue;
            float x = rc * e - rs * n, y = rs * e + rc * n;
            for (int j = 0; j < 2; ++j) {
                float t = (9.0f * j - y) / dy;
                if (t < 0 || t > 1) continue;
                float offset = x + t * dx;
                if (fabsf(offset) < fabsf(lateral[j])) lateral[j] = offset;
            }
        }
        float x = lateral[0];
        if (fabsf(lateral[1] - x) > 2.0f) continue;
        if (cls == CLS_CYCLE && x >= -1.2f && x <= 6.5f && fabsf(x) < fabsf(cycle)) {
            cycle = x;
        } else if (cls != CLS_CYCLE && fabsf(x) < center) {
            center = fabsf(x);
            shoulder = cls == CLS_MAJOR ? 3.1f + x : cls == CLS_STREET ? 1.8f + x : 0.0f;
        }
    }
    if (center < 0.8f && shoulder == 0.0f) return 0.0f;
    if (cycle < 100.0f) return cycle < 0.6f ? 0.0f : cycle;
    return center < 1.2f ? shoulder : 0.0f;
}
