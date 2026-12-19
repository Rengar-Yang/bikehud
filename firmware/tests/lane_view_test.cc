// Compile with the same includes as render.cc using -fsyntax-only.
#include "lane_view.h"

constexpr float sample(int cls, vec_pt_t a, vec_pt_t b, bool major = false, bool east = false)
{
    vec_geom_t g = {};
    g.nroad = major ? 2 : 1;
    g.roads[0] = {(uint8_t)cls, 2, 0, 0};
    g.pts[0] = a;
    g.pts[1] = b;
    g.roads[1] = {CLS_MAJOR, 2, 2, 0};
    g.pts[2] = {0, -30};
    g.pts[3] = {0, 30};
    return lane_target(&g, 0, 0, east ? 0 : 1, east ? 1 : 0);
}

static_assert(sample(CLS_CYCLE, {4,-20}, {4,20}, true) == 4);
static_assert(sample(CLS_CYCLE, {4,20}, {4,-20}) == 4);
static_assert(sample(CLS_CYCLE, {-4,-20}, {-4,20}) == 0);
static_assert(sample(CLS_CYCLE, {-20,4}, {20,4}) == 0);
static_assert(sample(CLS_CYCLE, {-20,-3}, {20,-3}, false, true) == 3);
static_assert(sample(CLS_CYCLE, {0,-20}, {0,20}, true) == 0);
static_assert(sample(CLS_CYCLE, {4,-20}, {4,4}) == 0);
static_assert(sample(CLS_CYCLE, {8,-20}, {8,20}) == 0);
static_assert(sample(CLS_MAJOR, {0,-20}, {0,20}) == 3.1f);
static_assert(sample(CLS_STREET, {0,-20}, {0,20}) == 1.8f);
static_assert(sample(CLS_MAJOR, {-3,-20}, {-3,20}) == 0);
static_assert(sample(CLS_PATH, {0,-20}, {0,20}) == 0);
static_assert(sample(CLS_MINOR, {0,-20}, {0,20}) == 0);
