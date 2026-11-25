#include "render.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "esp_heap_caps.h"

#define RGB(r, g, b) ((uint16_t)((((r) & 0xF8) << 8) | (((g) & 0xFC) << 3) | ((b) >> 3)))

static uint16_t *fb;
static const palette_t *pal;
static int16_t *px_x;
static int16_t *px_y;
static uint8_t *vis;

static const palette_t kDay = {
    .ground = RGB(242, 239, 233),
    .block = RGB(232, 227, 218),
    .park = RGB(200, 232, 182),
    .tree = RGB(150, 200, 130),
    .water = RGB(160, 206, 232),
    .stream = RGB(120, 186, 226),
    .building = RGB(217, 208, 201),
    .building_edge = RGB(194, 184, 176),
    .path = RGB(214, 176, 160),
    .minor = RGB(255, 255, 255),
    .minor_case = RGB(208, 202, 194),
    .street = RGB(255, 255, 255),
    .street_case = RGB(186, 180, 172),
    .major = RGB(252, 222, 150),
    .major_case = RGB(206, 164, 92),
    .highway = RGB(248, 176, 128),
    .highway_case = RGB(196, 116, 76),
    .cycle = RGB(70, 140, 240),
    .rail = RGB(146, 146, 150),
    .route = RGB(232, 36, 150),
    .route_case = RGB(255, 255, 255),
    .walked = RGB(168, 168, 176),
    .walked_case = RGB(255, 255, 255),
    .panel = RGB(16, 18, 26),
    .panel_hi = RGB(255, 132, 30),
    .text = RGB(248, 248, 250),
    .text_dim = RGB(190, 196, 206),
    .label_bg = RGB(255, 255, 255),
    .label_text = RGB(40, 48, 60),
    .sky = RGB(126, 182, 238),
    .horizon = RGB(226, 236, 246),
    .panel_alpha = 196,
    .dark = false,
};

static const palette_t kNight = {
    .ground = RGB(24, 26, 31),
    .block = RGB(30, 33, 39),
    .park = RGB(30, 50, 40),
    .tree = RGB(40, 68, 52),
    .water = RGB(20, 44, 70),
    .stream = RGB(46, 92, 136),
    .building = RGB(50, 54, 63),
    .building_edge = RGB(78, 84, 97),
    .path = RGB(56, 60, 68),
    .minor = RGB(58, 62, 71),
    .minor_case = RGB(24, 26, 31),
    .street = RGB(80, 85, 96),
    .street_case = RGB(30, 32, 38),
    .major = RGB(150, 128, 92),
    .major_case = RGB(44, 40, 34),
    .highway = RGB(204, 148, 82),
    .highway_case = RGB(58, 44, 30),
    .cycle = RGB(62, 128, 196),
    .rail = RGB(84, 88, 98),
    .route = RGB(255, 86, 178),
    .route_case = RGB(70, 16, 50),
    .walked = RGB(96, 100, 110),
    .walked_case = RGB(30, 32, 38),
    .panel = RGB(6, 7, 9),
    .panel_hi = RGB(255, 132, 30),
    .text = RGB(242, 243, 245),
    .text_dim = RGB(160, 166, 176),
    .label_bg = RGB(36, 39, 46),
    .label_text = RGB(222, 225, 230),
    .sky = RGB(8, 9, 13),
    .horizon = RGB(46, 50, 62),
    .panel_alpha = 206,
    .dark = true,
};

uint16_t rd_rgb(int r, int g, int b)
{
    return RGB(r, g, b);
}

const palette_t *rd_palette(bool night)
{
    return night ? &kNight : &kDay;
}

void rd_set_palette(const palette_t *p)
{
    pal = p;
}

void rd_bind(uint16_t *buf)
{
    fb = buf;
    if (pal == NULL) {
        pal = &kDay;
    }
    if (px_x == NULL) {
        px_x = (int16_t *)heap_caps_malloc(VEC_MAX_PTS * sizeof(int16_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        px_y = (int16_t *)heap_caps_malloc(VEC_MAX_PTS * sizeof(int16_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        vis = (uint8_t *)heap_caps_malloc(VEC_MAX_ROADS, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    }
}

/* ---------- 基本图元 ---------- */

static inline uint16_t blend(uint16_t d, uint16_t s, uint8_t a)
{
    uint32_t ia = 255 - a;
    uint32_t r = (((s >> 11) & 31) * a + ((d >> 11) & 31) * ia) / 255;
    uint32_t g = (((s >> 5) & 63) * a + ((d >> 5) & 63) * ia) / 255;
    uint32_t b = ((s & 31) * a + (d & 31) * ia) / 255;
    return (uint16_t)((r << 11) | (g << 5) | b);
}

static inline void put(int x, int y, uint16_t c)
{
    if ((unsigned)x < VIEW_W && (unsigned)y < VIEW_H) {
        fb[y * VIEW_W + x] = c;
    }
}

static void hspan(int y, int x0, int x1, uint16_t c)
{
    if ((unsigned)y >= VIEW_H) {
        return;
    }
    if (x0 > x1) {
        int t = x0;
        x0 = x1;
        x1 = t;
    }
    if (x1 < 0 || x0 >= VIEW_W) {
        return;
    }
    if (x0 < 0) {
        x0 = 0;
    }
    if (x1 >= VIEW_W) {
        x1 = VIEW_W - 1;
    }
    uint16_t *row = fb + y * VIEW_W;
    for (int x = x0; x <= x1; x++) {
        row[x] = c;
    }
}

static void hspan_blend(int y, int x0, int x1, uint16_t c, uint8_t a)
{
    if ((unsigned)y >= VIEW_H) {
        return;
    }
    if (x0 < 0) {
        x0 = 0;
    }
    if (x1 >= VIEW_W) {
        x1 = VIEW_W - 1;
    }
    uint16_t *row = fb + y * VIEW_W;
    for (int x = x0; x <= x1; x++) {
        row[x] = blend(row[x], c, a);
    }
}

static void vspan(int x, int y0, int y1, uint16_t c)
{
    if ((unsigned)x >= VIEW_W) {
        return;
    }
    if (y0 > y1) {
        int t = y0;
        y0 = y1;
        y1 = t;
    }
    if (y1 < 0 || y0 >= VIEW_H) {
        return;
    }
    if (y0 < 0) {
        y0 = 0;
    }
    if (y1 >= VIEW_H) {
        y1 = VIEW_H - 1;
    }
    uint16_t *p = fb + y0 * VIEW_W + x;
    for (int y = y0; y <= y1; y++, p += VIEW_W) {
        *p = c;
    }
}

void rd_fill(uint16_t c)
{
    int n = VIEW_W * VIEW_H;
    for (int i = 0; i < n; i++) {
        fb[i] = c;
    }
}

void rd_rect(int x, int y, int w, int h, uint16_t c)
{
    for (int yy = y; yy < y + h; yy++) {
        hspan(yy, x, x + w - 1, c);
    }
}

void rd_panel(int x, int y, int w, int h, int r, uint16_t c, uint8_t alpha)
{
    if (r * 2 > h) {
        r = h / 2;
    }
    if (r * 2 > w) {
        r = w / 2;
    }
    for (int row = 0; row < h; row++) {
        int inset = 0;
        int d = -1;
        if (row < r) {
            d = r - row;
        } else if (row >= h - r) {
            d = row - (h - r - 1);
        }
        if (d > 0) {
            float dy = (float)d - 0.5f;
            float span = sqrtf((float)(r * r) - dy * dy);
            inset = r - (int)(span + 0.5f);
        }
        if (alpha >= 250) {
            hspan(y + row, x + inset, x + w - 1 - inset, c);
        } else {
            hspan_blend(y + row, x + inset, x + w - 1 - inset, c, alpha);
        }
    }
}

void rd_disk(int x, int y, int r, uint16_t c)
{
    if (r <= 0) {
        put(x, y, c);
        return;
    }
    int r2 = r * r + r;
    for (int dy = -r; dy <= r; dy++) {
        int dx = 0;
        while ((dx + 1) * (dx + 1) + dy * dy <= r2) {
            dx++;
        }
        hspan(y + dy, x - dx, x + dx, c);
    }
}

static int outcode(int x, int y)
{
    int c = 0;
    if (x < -12) {
        c |= 1;
    }
    if (x >= VIEW_W + 12) {
        c |= 2;
    }
    if (y < -12) {
        c |= 4;
    }
    if (y >= VIEW_H + 12) {
        c |= 8;
    }
    return c;
}

static bool clip_seg(int *x0, int *y0, int *x1, int *y1)
{
    int c0 = outcode(*x0, *y0);
    int c1 = outcode(*x1, *y1);
    for (int n = 0; n < 8; n++) {
        if ((c0 | c1) == 0) {
            return true;
        }
        if (c0 & c1) {
            return false;
        }
        int c = c0 != 0 ? c0 : c1;
        int x;
        int y;
        if ((c & 12) && *y1 == *y0) {
            return false;
        }
        if ((c & 3) && *x1 == *x0) {
            return false;
        }
        if (c & 4) {
            y = -12;
            x = *x0 + (int)(((int32_t)(*x1 - *x0) * (y - *y0)) / (*y1 - *y0));
        } else if (c & 8) {
            y = VIEW_H + 11;
            x = *x0 + (int)(((int32_t)(*x1 - *x0) * (y - *y0)) / (*y1 - *y0));
        } else if (c & 1) {
            x = -12;
            y = *y0 + (int)(((int32_t)(*y1 - *y0) * (x - *x0)) / (*x1 - *x0));
        } else {
            x = VIEW_W + 11;
            y = *y0 + (int)(((int32_t)(*y1 - *y0) * (x - *x0)) / (*x1 - *x0));
        }
        if (c == c0) {
            *x0 = x;
            *y0 = y;
            c0 = outcode(x, y);
        } else {
            *x1 = x;
            *y1 = y;
            c1 = outcode(x, y);
        }
    }
    return false;
}

void rd_line(int x0, int y0, int x1, int y1, int w, uint16_t c)
{
    if (!clip_seg(&x0, &y0, &x1, &y1)) {
        return;
    }
    int dx = x1 > x0 ? x1 - x0 : x0 - x1;
    int dy = y1 > y0 ? y1 - y0 : y0 - y1;
    int sx = x0 < x1 ? 1 : -1;
    int sy = y0 < y1 ? 1 : -1;
    bool steep = dy > dx;
    int lo = 0;
    int hi = 0;
    if (w > 1) {
        int major = steep ? dy : dx;
        float len = sqrtf((float)(dx * dx + dy * dy));
        int span = major > 0 ? (int)((float)w * len / (float)major + 0.5f) : w;
        lo = (span - 1) / 2;
        hi = span / 2;
    }
    int err = dx - dy;
    int x = x0;
    int y = y0;
    for (;;) {
        if (w <= 1) {
            put(x, y, c);
        } else if (steep) {
            hspan(y, x - lo, x + hi, c);
        } else {
            vspan(x, y - lo, y + hi, c);
        }
        if (x == x1 && y == y1) {
            break;
        }
        int e2 = err << 1;
        if (e2 > -dy) {
            err -= dy;
            x += sx;
        }
        if (e2 < dx) {
            err += dx;
            y += sy;
        }
    }
    if (w >= 3) {
        rd_disk(x0, y0, (w - 1) / 2, c);
        rd_disk(x1, y1, (w - 1) / 2, c);
    }
}

static void fill_poly(const int *xs, const int *ys, int n, uint16_t c)
{
    if (n < 3) {
        return;
    }
    int ymin = ys[0];
    int ymax = ys[0];
    for (int i = 1; i < n; i++) {
        if (ys[i] < ymin) {
            ymin = ys[i];
        }
        if (ys[i] > ymax) {
            ymax = ys[i];
        }
    }
    if (ymax < 0 || ymin >= VIEW_H) {
        return;
    }
    if (ymin < 0) {
        ymin = 0;
    }
    if (ymax >= VIEW_H) {
        ymax = VIEW_H - 1;
    }
    int cross[64];
    for (int y = ymin; y <= ymax; y++) {
        int count = 0;
        for (int i = 0, j = n - 1; i < n; j = i++) {
            int ya = ys[j];
            int yb = ys[i];
            if (((ya <= y && yb > y) || (yb <= y && ya > y)) && count < 64) {
                cross[count++] = xs[j] + (int)(((int32_t)(xs[i] - xs[j]) * (y - ya)) / (yb - ya));
            }
        }
        for (int a = 1; a < count; a++) {
            int v = cross[a];
            int b = a - 1;
            while (b >= 0 && cross[b] > v) {
                cross[b + 1] = cross[b];
                b--;
            }
            cross[b + 1] = v;
        }
        for (int a = 0; a + 1 < count; a += 2) {
            hspan(y, cross[a], cross[a + 1], c);
        }
    }
}

static void fill_tri(int x0, int y0, int x1, int y1, int x2, int y2, uint16_t c)
{
    int xs[3] = {x0, x1, x2};
    int ys[3] = {y0, y1, y2};
    fill_poly(xs, ys, 3, c);
}

/* ---------- 小字和图标 ---------- */

static const uint8_t kDigits[10][5] = {
    {7, 5, 5, 5, 7}, {2, 6, 2, 2, 7}, {7, 1, 7, 4, 7}, {7, 1, 7, 1, 7}, {5, 5, 7, 1, 1},
    {7, 4, 7, 1, 7}, {7, 4, 7, 5, 7}, {7, 1, 1, 2, 2}, {7, 5, 7, 5, 7}, {7, 5, 7, 1, 7},
};

static void draw_num(int cx, int cy, int value, int scale, uint16_t c)
{
    char buf[6];
    int n = 0;
    if (value <= 0) {
        buf[n++] = 0;
    }
    while (value > 0 && n < 5) {
        buf[n++] = (char)(value % 10);
        value /= 10;
    }
    int w = n * 3 * scale + (n - 1) * scale;
    int x = cx - w / 2;
    int y = cy - (5 * scale) / 2;
    for (int i = n - 1; i >= 0; i--) {
        const uint8_t *rows = kDigits[(int)buf[i]];
        for (int r = 0; r < 5; r++) {
            for (int col = 0; col < 3; col++) {
                if (rows[r] & (4 >> col)) {
                    rd_rect(x + col * scale, y + r * scale, scale, scale, c);
                }
            }
        }
        x += 4 * scale;
    }
}

static const char *const kGlyph[POI_TYPES][7] = {
    {0},
    {0}, /* 红绿灯单独画 */
    {"  ###  ", "#######", "##   ##", "## # ##", "##   ##", "#######", "       "},
    {0}, /* 限速牌单独画 */
    {"#     #", "##   ##", "# # # #", "#  #  #", "#     #", "#     #", "#     #"},
    {" ##### ", "#######", "#  #  #", "#######", "#######", "#######", " #   # "},
    {"##     ", " ######", " ##### ", " ##### ", "  #### ", "       ", "  #  # "},
    {"#######", "# # # #", "#######", " #   # ", " # # # ", " # # # ", " ##### "},
    {" #   # ", "### ###", "### ###", "### ###", " #  ###", " #   # ", " #   # "},
    {"####   ", "#  ##  ", "#  # # ", "####  #", "####  #", "#### # ", "####   "},
    {"  ###  ", "  ###  ", "#######", "#######", "#######", "  ###  ", "  ###  "},
    {"   ##  ", "    #  ", "  ###  ", " # # # ", "#  #  #", "#  #  #", " #   # "},
    {"   #   ", "  ###  ", "  ###  ", " ##### ", " ##### ", " ##### ", "  ###  "},
    {"# # # #", "# # # #", "##### #", "  #  ##", "  #   #", "  #   #", "  #   #"},
    {"   #   ", "  ###  ", "#######", " ##### ", "  ###  ", " ## ## ", " #   # "},
    {" ## ## ", "#  #  #", "#  #  #", "#  #  #", "#  #  #", "#  #  #", " ## ## "},
    {" ####  ", " #   # ", " #   # ", " ####  ", " #     ", " #     ", " #     "},
};

static const uint16_t kPoiColor[POI_TYPES] = {
    0,
    RGB(30, 30, 34),
    RGB(30, 110, 220),
    RGB(255, 255, 255),
    RGB(214, 38, 60),
    RGB(40, 128, 220),
    RGB(244, 150, 20),
    RGB(36, 170, 96),
    RGB(22, 160, 133),
    RGB(52, 73, 94),
    RGB(230, 60, 60),
    RGB(142, 68, 173),
    RGB(52, 152, 219),
    RGB(230, 120, 34),
    RGB(155, 89, 182),
    RGB(44, 62, 80),
    RGB(41, 128, 185),
};

void rd_limit_sign(int cx, int cy, int r)
{
    rd_disk(cx, cy, r, RGB(226, 32, 40));
    int ring = r / 5 < 2 ? 2 : r / 5;
    rd_disk(cx, cy, r - ring, RGB(255, 255, 255));
}

static void draw_light(int x, int y, bool big)
{
    int w = big ? 9 : 7;
    int h = big ? 19 : 15;
    int dot = big ? 2 : 1;
    int step = big ? 5 : 4;
    rd_panel(x - w / 2 - 1, y - h / 2 - 1, w + 2, h + 2, 4, RGB(255, 255, 255), 255);
    rd_panel(x - w / 2, y - h / 2, w, h, 3, RGB(28, 28, 32), 255);
    rd_disk(x, y - step, dot, RGB(255, 60, 50));
    rd_disk(x, y, dot, RGB(255, 200, 40));
    rd_disk(x, y + step, dot, RGB(60, 220, 90));
}

void rd_poi_icon(int x, int y, uint8_t type, uint8_t value, bool big)
{
    if (type == 0 || type >= POI_TYPES) {
        return;
    }
    if (type == POI_LIGHT) {
        draw_light(x, y, big);
        return;
    }
    if (type == POI_LIMIT) {
        int r = big ? 10 : 8;
        rd_limit_sign(x, y, r);
        draw_num(x, y, value, 1, RGB(20, 20, 20));
        return;
    }
    int r = big ? 9 : 8;
    rd_disk(x, y, r, RGB(255, 255, 255));
    rd_disk(x, y, r - 1, kPoiColor[type]);
    const char *const *g = kGlyph[type];
    if (g[0] == NULL) {
        return;
    }
    for (int row = 0; row < 7; row++) {
        const char *line = g[row];
        for (int col = 0; col < 7 && line[col]; col++) {
            if (line[col] == '#') {
                put(x - 3 + col, y - 3 + row, RGB(255, 255, 255));
            }
        }
    }
}

/* ---------- 地图 ---------- */

static int zoom_w(float z, float base, int min)
{
    int w = (int)(base * z + 0.5f);
    return w < min ? min : w;
}

/* ---------- 相机 ----------
 * 先把地图转成"平面像素"：fx 向右，fy 向前（观察点为原点）。
 * 俯视时屏幕坐标就是 (cx+fx, cy-fy)；倾斜时绕水平轴转 pitch，再做透视。
 * tilt=0 时公式退化成俯视，所以 tilt 连续变化就是过渡动画。 */

#define CAM_D 300.0f          /* 相机到观察点的距离，平面像素 */
#define CAM_PITCH_MAX 63.0f   /* 完全倾斜时的俯仰角；地平线会进入画面 */
#define CAM_NEAR 0.3f         /* 深度小于 CAM_D*CAM_NEAR 的点算在相机后面 */

static struct {
    float rc, rs, inv; /* 地图旋转和缩放 */
    float east, north;
    float cx, cy;
    float ps, pc;      /* pitch 的 sin/cos */
    float tilt;
    float near_fy;     /* 平面 fy 小于它就在近裁剪面后面 */
    float hy;          /* 地平线的屏幕 y */
    bool tilted;
} cam;

static int16_t *fl_x;
static int16_t *fl_y;
static uint8_t *pt_ok;

static void cam_setup(const map_view_t *v)
{
    float rad = v->rot_deg * (float)M_PI / 180.0f;
    cam.rc = cosf(rad);
    cam.rs = sinf(rad);
    cam.inv = 1.0f / v->mpp;
    cam.east = v->east;
    cam.north = v->north;
    cam.cx = (float)v->cx;
    cam.cy = (float)v->cy;
    cam.tilt = v->tilt < 0.0f ? 0.0f : (v->tilt > 1.0f ? 1.0f : v->tilt);
    float th = cam.tilt * CAM_PITCH_MAX * (float)M_PI / 180.0f;
    cam.ps = sinf(th);
    cam.pc = cosf(th);
    cam.tilted = cam.tilt > 0.002f;
    cam.near_fy = cam.tilted ? -(1.0f - CAM_NEAR) * CAM_D / cam.ps : -1e9f;
    cam.hy = cam.tilted ? cam.cy - CAM_D * cam.pc / cam.ps : -1e9f;
}

static uint16_t sky_at(int y)
{
    float hy = cam.hy;
    int a = hy > 1.0f ? (int)(255.0f * (float)y / hy) : 255;
    return blend(pal->sky, pal->horizon, (uint8_t)(a < 0 ? 0 : (a > 255 ? 255 : a)));
}

/* 地平线以上画天空渐变 */
static void draw_sky(void)
{
    if (!cam.tilted || cam.hy <= 0.0f) {
        return;
    }
    int hy = (int)cam.hy;
    for (int y = 0; y <= hy && y < VIEW_H; y++) {
        uint16_t c = sky_at(y);
        uint16_t *row = fb + y * VIEW_W;
        for (int x = 0; x < VIEW_W; x++) {
            row[x] = c;
        }
    }
}

/* 地平线附近的雾：远处的路和楼渐渐融进天色，也盖住地图数据的边缘 */
static void draw_haze(void)
{
    if (!cam.tilted || cam.hy < -30.0f) {
        return;
    }
    const int below = 46;
    const int above = 30;
    int hy = (int)cam.hy;
    int strength = (int)(cam.tilt * cam.tilt * 255.0f);
    for (int y = hy - above; y <= hy + below; y++) {
        if ((unsigned)y >= VIEW_H) {
            continue;
        }
        int a;
        uint16_t c;
        if (y < hy) {
            a = 150 + 80 * (y - (hy - above)) / above;
            c = sky_at(y);
        } else {
            float t = 1.0f - (float)(y - hy) / (float)below;
            a = (int)(235.0f * t * t);
            c = pal->horizon;
        }
        a = a * strength / 255;
        if (a <= 0) {
            continue;
        }
        uint16_t *row = fb + y * VIEW_W;
        for (int x = 0; x < VIEW_W; x++) {
            row[x] = blend(row[x], c, (uint8_t)a);
        }
    }
}

static inline void to_flat(float e, float n, float *fx, float *fy)
{
    float dx = e - cam.east;
    float dy = n - cam.north;
    *fx = (cam.rc * dx - cam.rs * dy) * cam.inv;
    *fy = (cam.rs * dx + cam.rc * dy) * cam.inv;
}

/* z 是离地高度（平面像素）。返回该处的缩放倍数，在相机后面返回 0。 */
static inline float cam_proj(float fx, float fy, float z, float *sx, float *sy)
{
    if (!cam.tilted) {
        *sx = cam.cx + fx;
        *sy = cam.cy - fy - z;
        return 1.0f;
    }
    float depth = CAM_D + fy * cam.ps - z * cam.pc;
    if (depth < CAM_D * CAM_NEAR) {
        return 0.0f;
    }
    float k = CAM_D / depth;
    *sx = cam.cx + fx * k;
    *sy = cam.cy - (fy * cam.pc + z * cam.ps) * k;
    return k;
}

static inline int16_t clamp_px(float v)
{
    if (v > 6000.0f) {
        return 6000;
    }
    if (v < -6000.0f) {
        return -6000;
    }
    return (int16_t)lroundf(v);
}

static inline int16_t clamp_fl(float v)
{
    if (v > 30000.0f) {
        return 30000;
    }
    if (v < -30000.0f) {
        return -30000;
    }
    return (int16_t)lroundf(v);
}

/* 地图坐标到屏幕；在相机后面返回 0，否则返回缩放倍数 */
static float world_to_screen(float e, float n, int *x, int *y)
{
    float fx;
    float fy;
    to_flat(e, n, &fx, &fy);
    float sx;
    float sy;
    float k = cam_proj(fx, fy, 0.0f, &sx, &sy);
    if (k <= 0.0f) {
        return 0.0f;
    }
    *x = clamp_px(sx);
    *y = clamp_px(sy);
    return k;
}

/* 线宽随远近变化，俯视时不变 */
static inline int depth_w(int w, float fy)
{
    if (!cam.tilted) {
        return w;
    }
    float k = CAM_D / (CAM_D + fy * cam.ps);
    int out = (int)((float)w * k + 0.5f);
    return out < 1 ? 1 : (out > w * 2 ? w * 2 : out);
}

/* 平面坐标的线段：先在近裁剪面截断再投影 */
static void seg_flat(float ax, float ay, float bx, float by, int w, uint16_t c)
{
    float lim = cam.near_fy * 0.97f;
    if (cam.tilted) {
        if (ay < lim && by < lim) {
            return;
        }
        if (ay < lim || by < lim) {
            float t = (lim - ay) / (by - ay);
            float ix = ax + (bx - ax) * t;
            if (ay < lim) {
                ax = ix;
                ay = lim;
            } else {
                bx = ix;
                by = lim;
            }
        }
    }
    float x0, y0, x1, y1;
    cam_proj(ax, ay, 0.0f, &x0, &y0);
    cam_proj(bx, by, 0.0f, &x1, &y1);
    rd_line(clamp_px(x0), clamp_px(y0), clamp_px(x1), clamp_px(y1), depth_w(w, (ay + by) * 0.5f), c);
}

/* 两个顶点之间的线段，常见情况直接用投影缓存 */
static void seg(int i, int j, int w, uint16_t c)
{
    if (pt_ok[i] && pt_ok[j]) {
        rd_line(px_x[i], px_y[i], px_x[j], px_y[j], depth_w(w, (float)(fl_y[i] + fl_y[j]) * 0.5f), c);
        return;
    }
    if (!pt_ok[i] && !pt_ok[j]) {
        return;
    }
    seg_flat(fl_x[i], fl_y[i], fl_x[j], fl_y[j], w, c);
}

static void project_all(const vec_geom_t *g, const map_view_t *v)
{
    if (fl_x == NULL) {
        fl_x = (int16_t *)heap_caps_malloc(VEC_MAX_PTS * sizeof(int16_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        fl_y = (int16_t *)heap_caps_malloc(VEC_MAX_PTS * sizeof(int16_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        pt_ok = (uint8_t *)heap_caps_malloc(VEC_MAX_PTS, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    }
    cam_setup(v);
    for (int i = 0; i < g->npt; i++) {
        float fx;
        float fy;
        to_flat((float)g->pts[i].e, (float)g->pts[i].n, &fx, &fy);
        fl_x[i] = clamp_fl(fx);
        fl_y[i] = clamp_fl(fy);
        float sx;
        float sy;
        if (cam_proj(fl_x[i], fl_y[i], 0.0f, &sx, &sy) > 0.0f) {
            pt_ok[i] = 1;
            px_x[i] = clamp_px(sx);
            px_y[i] = clamp_px(sy);
        } else {
            pt_ok[i] = 0;
            px_x[i] = (int16_t)v->cx;
            px_y[i] = 6000;
        }
    }
    for (int r = 0; r < g->nroad; r++) {
        const vec_road_t *road = &g->roads[r];
        int code = 0x0f;
        for (int k = 0; k < road->n; k++) {
            int i = road->begin + k;
            code &= outcode(px_x[i], px_y[i]);
        }
        vis[r] = code == 0 ? 1 : 0;
        if (!vis[r] && road->n >= 2) {
            int x0 = px_x[road->begin];
            int y0 = px_y[road->begin];
            int minx = x0, maxx = x0, miny = y0, maxy = y0;
            for (int k = 1; k < road->n; k++) {
                int i = road->begin + k;
                if (px_x[i] < minx) minx = px_x[i];
                if (px_x[i] > maxx) maxx = px_x[i];
                if (px_y[i] < miny) miny = px_y[i];
                if (px_y[i] > maxy) maxy = px_y[i];
            }
            vis[r] = (maxx >= -12 && minx < VIEW_W + 12 && maxy >= -12 && miny < VIEW_H + 12) ? 1 : 0;
        }
    }
}

/* 多边形顶点投影到 xs/ys；有顶点在相机后面时先在平面上按近裁剪面截掉（Sutherland-Hodgman）。返回点数。 */
static int area_screen(const vec_road_t *road, int *xs, int *ys)
{
    int n = road->n;
    bool all_ok = true;
    for (int k = 0; k < n && all_ok; k++) {
        all_ok = pt_ok[road->begin + k] != 0;
    }
    if (all_ok) {
        for (int k = 0; k < n; k++) {
            xs[k] = px_x[road->begin + k];
            ys[k] = px_y[road->begin + k];
        }
        return n;
    }
    float lim = cam.near_fy * 0.97f;
    int m = 0;
    for (int k = 0; k < n; k++) {
        int a = road->begin + k;
        int b = road->begin + (k + 1) % n;
        float ax = fl_x[a], ay = fl_y[a], bx = fl_x[b], by = fl_y[b];
        bool ain = ay >= lim;
        bool bin = by >= lim;
        float sx, sy;
        if (ain) {
            cam_proj(ax, ay, 0.0f, &sx, &sy);
            xs[m] = clamp_px(sx);
            ys[m] = clamp_px(sy);
            m++;
        }
        if (ain != bin) {
            float t = (lim - ay) / (by - ay);
            cam_proj(ax + (bx - ax) * t, lim, 0.0f, &sx, &sy);
            xs[m] = clamp_px(sx);
            ys[m] = clamp_px(sy);
            m++;
        }
    }
    return m;
}

static void draw_areas(const vec_geom_t *g, int cls, uint16_t c, uint16_t edge, bool trees, uint16_t tree)
{
    static int xs[520];
    static int ys[520];
    for (int r = 0; r < g->nroad; r++) {
        const vec_road_t *road = &g->roads[r];
        if (road->cls != cls || !vis[r] || road->n < 3) {
            continue;
        }
        int n = area_screen(road, xs, ys);
        if (n < 3) {
            continue;
        }
        int sx = 0;
        int sy = 0;
        for (int k = 0; k < n; k++) {
            sx += xs[k];
            sy += ys[k];
        }
        fill_poly(xs, ys, n, c);
        if (edge != c) {
            for (int k = 0; k < n; k++) {
                int j = (k + 1) % n;
                rd_line(xs[k], ys[k], xs[j], ys[j], 1, edge);
            }
        }
        if (trees) {
            sx /= n;
            sy /= n;
            if ((unsigned)sx < VIEW_W && (unsigned)sy < VIEW_H) {
                rd_disk(sx, sy, 3, tree);
                rd_disk(sx + 8, sy - 5, 2, tree);
                rd_disk(sx - 7, sy + 4, 2, tree);
            }
        }
    }
}

/* ---------- 2.5D 建筑 ---------- */

static uint16_t *bld_idx;
static int16_t *bld_key;

static int bld_cmp(const void *a, const void *b)
{
    int ka = bld_key[*(const uint16_t *)a];
    int kb = bld_key[*(const uint16_t *)b];
    return kb - ka; /* 远的先画 */
}

static uint16_t shade(uint16_t c, int a)
{
    return blend(c, 0, (uint8_t)a);
}

/* 楼块按远近排序后逐个画：先画朝向相机的墙（按朝向明暗），再盖楼顶 */
static void draw_buildings_3d(const vec_geom_t *g, const map_view_t *v)
{
    if (bld_idx == NULL) {
        bld_idx = (uint16_t *)heap_caps_malloc(VEC_MAX_ROADS * sizeof(uint16_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        bld_key = (int16_t *)heap_caps_malloc(VEC_MAX_ROADS * sizeof(int16_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (bld_idx == NULL || bld_key == NULL) {
            return;
        }
    }
    int nb = 0;
    for (int r = 0; r < g->nroad; r++) {
        const vec_road_t *road = &g->roads[r];
        if (road->cls != CLS_BUILDING || !vis[r] || road->n < 3) {
            continue;
        }
        bool ok = true;
        int sum = 0;
        for (int k = 0; k < road->n && ok; k++) {
            ok = pt_ok[road->begin + k] != 0;
            sum += fl_y[road->begin + k];
        }
        if (!ok) {
            continue;
        }
        bld_key[r] = (int16_t)(sum / road->n);
        bld_idx[nb++] = (uint16_t)r;
    }
    qsort(bld_idx, nb, sizeof(uint16_t), bld_cmp);

    static int gx[256], gy[256], rx[256], ry[256];
    uint16_t roof = pal->building;
    uint16_t wall = pal->building;
    uint16_t edge = v->mpp < 1.8f ? pal->building_edge : pal->building;
    float lx = -0.7f, ly = 0.7f; /* 屏幕坐标：光从左前方来 */
    for (int b = 0; b < nb; b++) {
        const vec_road_t *road = &g->roads[bld_idx[b]];
        int n = road->n;
        /* 高楼压缩，离观察点近的再压低，免得挡住车标附近 */
        float hm = road->h ? (float)road->h : 9.0f;
        if (hm > 20.0f) {
            hm = 20.0f + (hm - 20.0f) * 0.4f;
        }
        if (hm > 45.0f) {
            hm = 45.0f;
        }
        float near = ((float)bld_key[bld_idx[b]] + 30.0f) / 150.0f;
        near = near < 0.3f ? 0.3f : (near > 1.0f ? 1.0f : near);
        float z = hm * near * cam.inv * cam.tilt;
        long area2 = 0;
        for (int k = 0; k < n; k++) {
            int i = road->begin + k;
            gx[k] = px_x[i];
            gy[k] = px_y[i];
            float sx, sy;
            if (cam_proj(fl_x[i], fl_y[i], z, &sx, &sy) <= 0.0f) {
                sx = gx[k];
                sy = gy[k];
            }
            rx[k] = clamp_px(sx);
            ry[k] = clamp_px(sy);
        }
        for (int k = 0; k < n; k++) {
            int j = (k + 1) % n;
            area2 += (long)gx[k] * gy[j] - (long)gx[j] * gy[k];
        }
        if (z >= 1.5f) {
            for (int k = 0; k < n; k++) {
                int j = (k + 1) % n;
                int qx[4] = {gx[k], gx[j], rx[j], rx[k]};
                int qy[4] = {gy[k], gy[j], ry[j], ry[k]};
                long qa = 0;
                for (int q = 0; q < 4; q++) {
                    int p = (q + 1) & 3;
                    qa += (long)qx[q] * qy[p] - (long)qx[p] * qy[q];
                }
                if ((qa > 0) != (area2 > 0) || qa == 0) {
                    continue;
                }
                float ex = (float)(gx[j] - gx[k]);
                float ey = (float)(gy[j] - gy[k]);
                float len = sqrtf(ex * ex + ey * ey);
                float lit = 0.5f;
                if (len > 0.01f) {
                    /* 屏幕坐标下的外法线，方向取决于多边形绕向 */
                    float nx = area2 > 0 ? ey / len : -ey / len;
                    float ny = area2 > 0 ? -ex / len : ex / len;
                    lit = 0.5f + 0.5f * (nx * lx + ny * ly);
                }
                fill_poly(qx, qy, 4, shade(wall, 30 + (int)((1.0f - lit) * 90.0f)));
            }
        }
        fill_poly(rx, ry, n, roof);
        for (int k = 0; k < n; k++) {
            int j = (k + 1) % n;
            rd_line(rx[k], ry[k], rx[j], ry[j], 1, edge);
        }
    }
}

static void draw_lines(const vec_geom_t *g, int cls, int w, uint16_t c)
{
    for (int r = 0; r < g->nroad; r++) {
        const vec_road_t *road = &g->roads[r];
        if (road->cls != cls || !vis[r]) {
            continue;
        }
        int b = road->begin;
        for (int k = 1; k < road->n; k++) {
            seg(b + k - 1, b + k, w, c);
        }
    }
}

static void draw_dashed(const vec_geom_t *g, int cls, int w, uint16_t c, uint16_t gap)
{
    for (int r = 0; r < g->nroad; r++) {
        const vec_road_t *road = &g->roads[r];
        if (road->cls != cls || !vis[r]) {
            continue;
        }
        int b = road->begin;
        for (int k = 1; k < road->n; k++) {
            if (!pt_ok[b + k - 1] || !pt_ok[b + k]) {
                continue;
            }
            int x0 = px_x[b + k - 1];
            int y0 = px_y[b + k - 1];
            int x1 = px_x[b + k];
            int y1 = px_y[b + k];
            rd_line(x0, y0, x1, y1, w, c);
            int dx = x1 - x0;
            int dy = y1 - y0;
            float len = sqrtf((float)(dx * dx + dy * dy));
            if (len < 1.0f || len > 2000.0f) {
                continue;
            }
            for (float t = 6.0f; t + 3.0f < len; t += 12.0f) {
                int ax = x0 + (int)(dx * t / len);
                int ay = y0 + (int)(dy * t / len);
                int bx = x0 + (int)(dx * (t + 5.0f) / len);
                int by = y0 + (int)(dy * (t + 5.0f) / len);
                rd_line(ax, ay, bx, by, w > 2 ? w - 2 : 1, gap);
            }
        }
    }
}

/* 路线：找离观察点最近的线段，之前的算已走 */
static void draw_route(const vec_geom_t *g, const map_view_t *v, int w)
{
    int best_r = -1;
    int best_k = 0;
    float best_t = 0.0f;
    float best_d = 1e12f;
    for (int r = 0; r < g->nroad; r++) {
        const vec_road_t *road = &g->roads[r];
        if (road->cls != CLS_ROUTE) {
            continue;
        }
        for (int k = 1; k < road->n; k++) {
            const vec_pt_t *a = &g->pts[road->begin + k - 1];
            const vec_pt_t *b = &g->pts[road->begin + k];
            float abx = (float)(b->e - a->e);
            float aby = (float)(b->n - a->n);
            float apx = v->east - (float)a->e;
            float apy = v->north - (float)a->n;
            float ab2 = abx * abx + aby * aby;
            float t = ab2 < 0.5f ? 0.0f : (apx * abx + apy * aby) / ab2;
            if (t < 0.0f) {
                t = 0.0f;
            } else if (t > 1.0f) {
                t = 1.0f;
            }
            float ex = apx - abx * t;
            float ey = apy - aby * t;
            float d = ex * ex + ey * ey;
            if (d < best_d) {
                best_d = d;
                best_r = r;
                best_k = k;
                best_t = t;
            }
        }
    }
    if (best_r < 0) {
        return;
    }
    const vec_road_t *sr = &g->roads[best_r];
    int ia = sr->begin + best_k - 1;
    int ib = sr->begin + best_k;
    float split_fx = fl_x[ia] + (float)(fl_x[ib] - fl_x[ia]) * best_t;
    float split_fy = fl_y[ia] + (float)(fl_y[ib] - fl_y[ia]) * best_t;

    for (int pass = 0; pass < 4; pass++) {
        bool walked_pass = pass < 2;
        bool casing = (pass % 2) == 0;
        if (walked_pass && v->erase_walked) {
            continue;
        }
        uint16_t c = walked_pass ? (casing ? pal->walked_case : pal->walked) : (casing ? pal->route_case : pal->route);
        int lw = casing ? w + 2 : w;
        for (int r = 0; r < g->nroad; r++) {
            const vec_road_t *road = &g->roads[r];
            if (road->cls != CLS_ROUTE || !vis[r]) {
                continue;
            }
            int b = road->begin;
            for (int k = 1; k < road->n; k++) {
                bool before = r < best_r || (r == best_r && k < best_k);
                bool at = r == best_r && k == best_k;
                if (at) {
                    if (walked_pass) {
                        seg_flat(fl_x[b + k - 1], fl_y[b + k - 1], split_fx, split_fy, lw, c);
                    } else {
                        seg_flat(split_fx, split_fy, fl_x[b + k], fl_y[b + k], lw, c);
                    }
                } else if (before == walked_pass) {
                    seg(b + k - 1, b + k, lw, c);
                }
            }
        }
    }
}

static int label_width(const char *s)
{
    int w = 0;
    for (const unsigned char *p = (const unsigned char *)s; *p;) {
        if (*p >= 0xE0) {
            w += 16;
            p += 3;
        } else if (*p >= 0xC0) {
            w += 12;
            p += 2;
        } else {
            w += 8;
            p += 1;
        }
    }
    return w + 6;
}

static bool hits(const rect_t *a, const rect_t *b)
{
    return a->x0 < b->x1 && b->x0 < a->x1 && a->y0 < b->y1 && b->y0 < a->y1;
}

typedef struct {
    rect_t used[MAP_MAX_LABELS + 8];
    int n;
} taken_t;

static bool free_rect(const rect_t *r, const rect_t *avoid, int navoid, const taken_t *t)
{
    if (r->x0 < 2 || r->y0 < 2 || r->x1 > VIEW_W - 2 || r->y1 > VIEW_H - 2) {
        return false;
    }
    for (int i = 0; i < navoid; i++) {
        if (hits(r, &avoid[i])) {
            return false;
        }
    }
    for (int i = 0; i < t->n; i++) {
        if (hits(r, &t->used[i])) {
            return false;
        }
    }
    return true;
}

static int poi_prio(const vec_poi_t *p, float mpp)
{
    bool on = (p->flags & 1) != 0;
    switch (p->type) {
    case POI_LIGHT:
        return on ? 0 : (mpp < 1.3f ? 3 : -1);
    case POI_CAMERA:
    case POI_LIMIT:
        return 0;
    case POI_SUBWAY:
    case POI_MARKET:
    case POI_HOSPITAL:
        return 1;
    case POI_STORE:
    case POI_TOILET:
    case POI_FUEL:
    case POI_BIKE:
    case POI_WATER:
        return 2;
    default:
        return mpp < 2.2f ? 3 : -1;
    }
}

static bool poi_named(uint8_t type)
{
    return type == POI_SUBWAY || type == POI_MARKET || type == POI_HOSPITAL || type == POI_SIGHT ||
           type == POI_SCHOOL || type == POI_STORE;
}

static void place_pois(const vec_geom_t *g, const map_view_t *v, const rect_t *avoid, int navoid,
                       map_label_t *labels, int *nlabels)
{
    enum { MAX_ICONS = 96 };
    static int placed_x[MAX_ICONS];
    static int placed_y[MAX_ICONS];
    int placed = 0;
    taken_t taken;
    taken.n = 0;
    rect_t me = {v->cx - 16, v->cy - 18, v->cx + 16, v->cy + 18};
    taken.used[taken.n++] = me;

    /* 浮层是半透明的，图标叠在下面也看得见，所以图标不做避让；低优先级先画，重要的盖在上面 */
    for (int prio = 3; prio >= 0; prio--) {
        for (int i = 0; i < g->npoi && placed < MAX_ICONS; i++) {
            const vec_poi_t *p = &g->pois[i];
            if (poi_prio(p, v->mpp) != prio) {
                continue;
            }
            int x;
            int y;
            float k = world_to_screen((float)p->e, (float)p->n, &x, &y);
            if (k < 0.4f) {
                continue;
            }
            if (x < -8 || x > VIEW_W + 8 || y < -8 || y > VIEW_H + 8) {
                continue;
            }
            bool big = (p->flags & 1) != 0 && (p->type == POI_LIGHT || p->type == POI_CAMERA);
            rd_poi_icon(x, y, p->type, p->value, big);
            placed_x[placed] = x;
            placed_y[placed] = y;
            placed++;
        }
    }

    /* 名字是不透明的文字框，仍然避开浮层和彼此 */
    for (int prio = 0; prio <= 3 && v->show_names; prio++) {
        for (int i = 0; i < g->npoi && *nlabels < 5; i++) {
            const vec_poi_t *p = &g->pois[i];
            if (poi_prio(p, v->mpp) != prio || p->name[0] == 0 || !poi_named(p->type)) {
                continue;
            }
            int x;
            int y;
            float k = world_to_screen((float)p->e, (float)p->n, &x, &y);
            if (k < 0.4f) {
                continue;
            }
            if (x < 8 || x > VIEW_W - 8 || y < 8 || y > VIEW_H - 8) {
                continue;
            }
            int w = label_width(p->name);
            rect_t right = {x + 10, y - 9, x + 10 + w, y + 9};
            rect_t left = {x - 10 - w, y - 9, x - 10, y + 9};
            const rect_t *pick = NULL;
            if (free_rect(&right, avoid, navoid, &taken)) {
                pick = &right;
            } else if (free_rect(&left, avoid, navoid, &taken)) {
                pick = &left;
            }
            if (pick == NULL) {
                continue;
            }
            taken.used[taken.n++] = *pick;
            map_label_t *lab = &labels[(*nlabels)++];
            lab->x = pick->x0;
            lab->y = pick->y0;
            lab->w = w;
            lab->kind = 0;
            memcpy(lab->text, p->name, VEC_LABEL_CHARS);
        }
    }

    if (!v->show_names || v->mpp > 3.0f) {
        return;
    }
    for (int i = 0; i < g->nlabel && *nlabels < MAP_MAX_LABELS; i++) {
        const vec_label_t *l = &g->labels[i];
        int x;
        int y;
        if (world_to_screen((float)l->e, (float)l->n, &x, &y) < 0.55f) {
            continue;
        }
        int w = label_width(l->name);
        rect_t r = {x - w / 2, y - 9, x - w / 2 + w, y + 9};
        if (!free_rect(&r, avoid, navoid, &taken)) {
            continue;
        }
        bool near_icon = false;
        for (int k = 0; k < placed && !near_icon; k++) {
            rect_t icon = {placed_x[k] - 8, placed_y[k] - 8, placed_x[k] + 8, placed_y[k] + 8};
            near_icon = hits(&r, &icon);
        }
        if (near_icon) {
            continue;
        }
        taken.used[taken.n++] = r;
        map_label_t *lab = &labels[(*nlabels)++];
        lab->x = r.x0;
        lab->y = r.y0;
        lab->w = w;
        lab->kind = 1;
        memcpy(lab->text, l->name, VEC_LABEL_CHARS);
    }
}

void rd_map(const vec_geom_t *g, const map_view_t *v, const rect_t *avoid, int navoid, map_label_t *labels,
            int *nlabels)
{
    *nlabels = 0;
    rd_fill(pal->ground);
    if (g == NULL || !g->ok || px_x == NULL) {
        return;
    }
    project_all(g, v);
    draw_sky();
    float z = 1.55f / v->mpp;
    if (z < 0.5f) {
        z = 0.5f;
    } else if (z > 2.6f) {
        z = 2.6f;
    }
    int w_minor = zoom_w(z, 2.0f, 1);
    int w_street = zoom_w(z, 3.2f, 2);
    int w_major = zoom_w(z, 5.0f, 3);
    int w_hw = zoom_w(z, 6.0f, 4);
    int w_route = zoom_w(z, 5.0f, 4);
    int w_stream = zoom_w(z, 2.0f, 1);

    draw_areas(g, CLS_BLOCK, pal->block, pal->block, false, 0);
    draw_areas(g, CLS_PARK, pal->park, pal->park, !pal->dark && v->mpp < 2.5f, pal->tree);
    draw_areas(g, CLS_WATER, pal->water, pal->water, false, 0);
    bool buildings_3d = cam.tilted && v->mpp < 3.2f;
    if (v->mpp < 3.2f && !buildings_3d) {
        draw_areas(g, CLS_BUILDING, pal->building, v->mpp < 1.8f ? pal->building_edge : pal->building, false, 0);
    }
    draw_lines(g, CLS_STREAM, w_stream, pal->stream);
    draw_dashed(g, CLS_RAIL, 3, pal->rail, pal->ground);
    if (v->mpp < 2.5f) {
        draw_lines(g, CLS_PATH, 1, pal->path);
    }
    if (v->mpp < 2.2f) {
        draw_lines(g, CLS_MINOR, w_minor + 2, pal->minor_case);
    }
    draw_lines(g, CLS_STREET, w_street + 2, pal->street_case);
    draw_lines(g, CLS_MAJOR, w_major + 2, pal->major_case);
    draw_lines(g, CLS_HIGHWAY, w_hw + 2, pal->highway_case);
    draw_lines(g, CLS_MINOR, w_minor, pal->minor);
    draw_lines(g, CLS_STREET, w_street, pal->street);
    draw_lines(g, CLS_MAJOR, w_major, pal->major);
    draw_lines(g, CLS_HIGHWAY, w_hw, pal->highway);
    draw_lines(g, CLS_CYCLE, w_minor > 2 ? w_minor : 2, pal->cycle);
    if (buildings_3d) {
        draw_buildings_3d(g, v);
    }
    draw_haze();
    draw_route(g, v, w_route);
    if (!v->clean) {
        place_pois(g, v, avoid, navoid, labels, nlabels);
    }
}

/* ---------- 浮层 ---------- */

static void arrow_head(float tx, float ty, float bx, float by, float hw, uint16_t c)
{
    float dx = tx - bx;
    float dy = ty - by;
    float len = sqrtf(dx * dx + dy * dy);
    if (len < 0.01f) {
        return;
    }
    float px = -dy / len * hw;
    float py = dx / len * hw;
    fill_tri((int)lroundf(tx), (int)lroundf(ty), (int)lroundf(bx + px), (int)lroundf(by + py),
             (int)lroundf(bx - px), (int)lroundf(by - py), c);
}

typedef struct {
    float x, y;
} fpt_t;

static void shaft(int cx, int cy, float k, const fpt_t *p, int n, int w, uint16_t c)
{
    for (int i = 1; i < n; i++) {
        rd_line(cx + (int)lroundf(p[i - 1].x * k), cy + (int)lroundf(p[i - 1].y * k), cx + (int)lroundf(p[i].x * k),
                cy + (int)lroundf(p[i].y * k), w, c);
    }
}

void rd_turn_icon(int cx, int cy, int size, uint8_t maneuver, uint16_t color)
{
    float k = size * 0.5f;
    int w = size / 7 < 3 ? 3 : size / 7;
    float hw = size * 0.30f;
    bool mirror = maneuver == 3 || maneuver == 5;
    fpt_t p[10];
    int n = 0;
    fpt_t tip = {0, -0.95f};
    switch (maneuver) {
    case 2:
    case 3:
        p[0] = {0.40f, 0.95f};
        p[1] = {0.40f, 0.05f};
        p[2] = {0.30f, -0.12f};
        p[3] = {0.12f, -0.20f};
        p[4] = {-0.30f, -0.20f};
        n = 5;
        tip = {-0.95f, -0.20f};
        break;
    case 4:
    case 5:
        p[0] = {0.30f, 0.95f};
        p[1] = {0.30f, 0.15f};
        p[2] = {-0.15f, -0.30f};
        n = 3;
        tip = {-0.62f, -0.77f};
        break;
    case 6:
        p[0] = {0.42f, 0.95f};
        p[1] = {0.42f, -0.30f};
        p[2] = {0.34f, -0.58f};
        p[3] = {0.10f, -0.72f};
        p[4] = {-0.14f, -0.62f};
        p[5] = {-0.26f, -0.36f};
        p[6] = {-0.26f, 0.12f};
        n = 7;
        tip = {-0.26f, 0.75f};
        break;
    case 7: {
        int px0 = cx - (int)(0.40f * k);
        rd_line(px0, cy + (int)(0.95f * k), px0, cy - (int)(0.90f * k), w > 3 ? w - 1 : w, color);
        int fx = px0;
        int fy = cy - (int)(0.90f * k);
        int fw = (int)(1.15f * k);
        int fh = (int)(0.80f * k);
        int cell = fw / 4 < 2 ? 2 : fw / 4;
        for (int row = 0; row * cell < fh; row++) {
            for (int col = 0; col * cell < fw; col++) {
                if (((row + col) & 1) == 0) {
                    rd_rect(fx + col * cell, fy + row * cell, cell, cell, color);
                }
            }
        }
        rd_line(fx, fy, fx + fw, fy, 1, color);
        rd_line(fx, fy + fh, fx + fw, fy + fh, 1, color);
        rd_line(fx + fw, fy, fx + fw, fy + fh, 1, color);
        return;
    }
    default:
        p[0] = {0, 0.95f};
        p[1] = {0, -0.30f};
        n = 2;
        tip = {0, -0.95f};
        break;
    }
    if (mirror) {
        for (int i = 0; i < n; i++) {
            p[i].x = -p[i].x;
        }
        tip.x = -tip.x;
    }
    shaft(cx, cy, k, p, n, w, color);
    arrow_head(cx + tip.x * k, cy + tip.y * k, cx + p[n - 1].x * k, cy + p[n - 1].y * k, hw, color);
}

void rd_battery(int x, int y, int pct, bool charging, uint16_t fg)
{
    rd_rect(x, y, 20, 1, fg);
    rd_rect(x, y + 10, 20, 1, fg);
    rd_rect(x, y, 1, 11, fg);
    rd_rect(x + 19, y, 1, 11, fg);
    rd_rect(x + 20, y + 3, 2, 5, fg);
    if (pct < 0) {
        return;
    }
    uint16_t c = charging ? RGB(60, 200, 255) : (pct > 30 ? RGB(70, 220, 110) : (pct > 15 ? RGB(255, 170, 40) : RGB(255, 60, 60)));
    int w = pct * 16 / 100;
    if (w < 1) {
        w = 1;
    }
    rd_rect(x + 2, y + 2, w, 7, c);
    if (charging) {
        static const char *const bolt[9] = {
            "....##.", "...##..", "..##...", ".######", "..###..", "..##...", ".##....", ".#.....", "#......",
        };
        uint16_t edge = RGB(20, 24, 30);
        uint16_t gold = RGB(255, 214, 40);
        for (int pass = 0; pass < 2; pass++) {
            for (int r = 0; r < 9; r++) {
                for (int k = 0; k < 7; k++) {
                    if (bolt[r][k] != '#') {
                        continue;
                    }
                    if (pass == 0) {
                        rd_rect(x + 6 + k, y + r, 3, 3, edge);
                    } else {
                        rd_rect(x + 7 + k, y + r + 1, 1, 1, gold);
                    }
                }
            }
        }
    }
}

static void ring_point(int p, int *x, int *y)
{
    const int side = 236;
    int q = (p + side / 2) % (4 * side);
    if (q < side) {
        *x = 2 + q;
        *y = 2;
    } else if (q < 2 * side) {
        *x = 238;
        *y = 2 + (q - side);
    } else if (q < 3 * side) {
        *x = 238 - (q - 2 * side);
        *y = 238;
    } else {
        *x = 2;
        *y = 238 - (q - 3 * side);
    }
}

void rd_ring(float progress, bool alert)
{
    const int total = 4 * 236;
    uint16_t walked = pal->dark ? RGB(70, 76, 90) : RGB(150, 154, 164);
    uint16_t remain = alert ? RGB(255, 150, 30) : RGB(56, 216, 116);
    if (progress < 0.0f) {
        progress = 0.0f;
    } else if (progress > 1.0f) {
        progress = 1.0f;
    }
    int split = (int)(progress * total);
    for (int p = 0; p < total; p++) {
        int x;
        int y;
        ring_point(p, &x, &y);
        rd_rect(x - 2, y - 2, 4, 4, p < split ? walked : remain);
    }
}

void rd_compass(int cx, int cy, float north_deg)
{
    rd_disk(cx, cy, 10, pal->dark ? RGB(10, 14, 20) : RGB(255, 255, 255));
    rd_disk(cx, cy, 9, pal->dark ? RGB(30, 36, 46) : RGB(236, 238, 242));
    float a = north_deg * (float)M_PI / 180.0f;
    float sx = sinf(a);
    float sy = -cosf(a);
    float px = -sy;
    float py = sx;
    int tx = cx + (int)lroundf(sx * 8.0f);
    int ty = cy + (int)lroundf(sy * 8.0f);
    int bx = cx - (int)lroundf(sx * 8.0f);
    int by = cy - (int)lroundf(sy * 8.0f);
    int lx = cx + (int)lroundf(px * 3.5f);
    int ly = cy + (int)lroundf(py * 3.5f);
    int rx = cx - (int)lroundf(px * 3.5f);
    int ry = cy - (int)lroundf(py * 3.5f);
    fill_tri(tx, ty, lx, ly, rx, ry, RGB(232, 48, 48));
    fill_tri(bx, by, lx, ly, rx, ry, pal->dark ? RGB(200, 206, 216) : RGB(120, 126, 136));
}

void rd_my_arrow(int cx, int cy, float deg)
{
    static const float base[4][2] = {{0, -13}, {9, 10}, {0, 5}, {-9, 10}};
    float a = deg * (float)M_PI / 180.0f;
    float c = cosf(a);
    float s = sinf(a);
    int xs[4];
    int ys[4];
    int ox[4];
    int oy[4];
    for (int i = 0; i < 4; i++) {
        float x = base[i][0];
        float y = base[i][1];
        float bx = x * 1.32f;
        float by = (y - 1.0f) * 1.32f + 1.0f;
        xs[i] = cx + (int)lroundf(c * x - s * y);
        ys[i] = cy + (int)lroundf(s * x + c * y);
        ox[i] = cx + (int)lroundf(c * bx - s * by);
        oy[i] = cy + (int)lroundf(s * bx + c * by);
    }
    uint16_t edge = pal->dark ? RGB(10, 12, 18) : RGB(255, 255, 255);
    uint16_t body = pal->dark ? RGB(255, 255, 255) : RGB(36, 104, 250);
    fill_poly(ox, oy, 4, edge);
    fill_poly(xs, ys, 4, body);
}
