#include "render.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "lane_view.h"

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
    .climb = RGB(227, 106, 18),
    .descend = RGB(28, 154, 98),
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
    .climb = RGB(255, 150, 60),
    .descend = RGB(70, 210, 130),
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

#define CAM_D 300.0f          /* 相机到观察点的距离，平面像素；同时是焦距 */
#define CAM_PITCH_MAX 63.0f   /* 完全倾斜时的俯仰角；地平线会进入画面 */
#define CAM_NEAR 0.3f         /* 深度小于 d*CAM_NEAR 的点算在相机后面 */
/* 第三人称：焦距短一些（视野约 62°），相机离地 CHASE_EYE_M 米跟在车后 */
#define CHASE_D 200.0f
/* 镜头太低时脚下几米的路面会占满半个屏幕，抬到 4.5 米、略微放平，近处路面约占三分之一屏宽 */
#define CHASE_PITCH 70.0f
#define CHASE_EYE_M 4.5f
#define CHASE_FAR_M 650.0f    /* 更远的路埋在雾里，不画 */

static struct {
    float rc, rs, inv; /* 地图旋转和缩放 */
    float east, north;
    float cx, cy;
    float ps, pc;      /* pitch 的 sin/cos */
    float tilt;
    float chase;       /* 0 普通 2.5D，1 第三人称 */
    float d;
    float near_fy;     /* 平面 fy 小于它就在近裁剪面后面 */
    float far_fy;
    float hy;          /* 地平线的屏幕 y */
    bool tilted;
} cam;

static float *fl_x;
static float *fl_y;
static uint8_t *pt_ok;

float rd_chase_mpp(void)
{
    return CHASE_EYE_M / (CHASE_D * cosf(CHASE_PITCH * (float)M_PI / 180.0f));
}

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
    cam.chase = v->chase < 0.0f ? 0.0f : (v->chase > 1.0f ? 1.0f : v->chase);
    if (cam.tilt < 0.999f) {
        cam.chase = 0.0f;
    }
    cam.d = CAM_D + (CHASE_D - CAM_D) * cam.chase;
    float pitch = CAM_PITCH_MAX + (CHASE_PITCH - CAM_PITCH_MAX) * cam.chase;
    float th = cam.tilt * pitch * (float)M_PI / 180.0f;
    cam.ps = sinf(th);
    cam.pc = cosf(th);
    cam.tilted = cam.tilt > 0.002f;
    cam.near_fy = cam.tilted ? -(1.0f - CAM_NEAR) * cam.d / cam.ps : -1e9f;
    cam.far_fy = cam.chase > 0.3f ? CHASE_FAR_M * cam.inv : 1e12f;
    cam.hy = cam.tilted ? cam.cy - cam.d * cam.pc / cam.ps : -1e9f;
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
    /* 第三人称时楼和树就在地平线附近，雾太浓会把它们洗成半透明，只留窄窄一条 */
    const int below = cam.chase > 0.5f ? 14 : 46;
    const int above = cam.chase > 0.5f ? 16 : 30;
    int hy = (int)cam.hy;
    int strength = (int)(cam.tilt * cam.tilt * (cam.chase > 0.5f ? 150.0f : 255.0f));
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

// Grid lookup in camera coordinates. Keep the camera's ground at z=0,
// including the lateral bike-lane shift. Flat mode bypasses all height sampling.
static struct {
    const terrain_t *grid;
    float x, y, rc, rs, base, gain;
} relief;

// Terrain is scenery only. Use the same plane for cached vertices, clipped
// segments, lane paint, route overlays and the rider in both tilted views.
static constexpr bool flat_road(int cls)
{
    return cls == CLS_MINOR || cls == CLS_STREET || cls == CLS_MAJOR ||
           cls == CLS_HIGHWAY || cls == CLS_CYCLE || cls == CLS_PATH ||
           cls == CLS_ROUTE || cls == CLS_CLIMB || cls == CLS_DESCEND;
}

static_assert(flat_road(CLS_CYCLE) && flat_road(CLS_CLIMB) && flat_road(CLS_DESCEND));
static_assert(!flat_road(CLS_STREAM) && !flat_road(CLS_BUILDING) && !flat_road(CLS_WOOD));

struct RoadPlane {
    const terrain_t *saved;
    explicit RoadPlane(bool enabled = true) : saved(relief.grid) {
        if (enabled) relief.grid = nullptr;
    }
    ~RoadPlane() { relief.grid = saved; }
};

static void terrain_setup(const vec_geom_t *g)
{
    relief.grid = nullptr;
    if (!cam.tilted || !g->terrain.valid) return;
    const terrain_t &t = g->terrain;
    relief.x = terrain_t::side / 2 + (cam.east - t.east) / terrain_t::step;
    relief.y = terrain_t::side / 2 + (cam.north - t.north) / terrain_t::step;
    if (relief.x < 1 || relief.y < 1 || relief.x > terrain_t::side - 2 || relief.y > terrain_t::side - 2) return;
    relief.grid = &t;
    relief.rc = cam.rc / (cam.inv * terrain_t::step);
    relief.rs = cam.rs / (cam.inv * terrain_t::step);
    relief.base = t.sample(relief.x, relief.y);
    relief.gain = cam.inv * cam.tilt;
}

static inline float ground_z(float x, float y)
{
    float u = relief.x + relief.rc * x + relief.rs * y;
    float v = relief.y - relief.rs * x + relief.rc * y;
    return (relief.grid->sample(u, v) - relief.base) * relief.gain;
}

/* z 是离地高度（平面像素）。返回该处的缩放倍数，在相机后面返回 0。 */
static inline float cam_proj(float fx, float fy, float z, float *sx, float *sy)
{
    if (!cam.tilted) {
        *sx = cam.cx + fx;
        *sy = cam.cy - fy - z;
        return 1.0f;
    }
    float depth = cam.d + fy * cam.ps;
    if (relief.grid && depth >= cam.d * CAM_NEAR) {
        // Preserve the near clipping plane used by polygon and line clipping.
        float dz = ground_z(fx, fy);
        z += fminf(dz, (depth - cam.d * CAM_NEAR) * 0.85f);
    }
    depth -= z * cam.pc;
    if (depth < cam.d * CAM_NEAR) {
        return 0.0f;
    }
    float k = cam.d / depth;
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

// Draw a view-aligned mesh back to front. Logarithmic depth spacing gives
// the foreground more detail without allocating another frame buffer.
static void draw_terrain(void)
{
    if (!relief.grid) return;
    constexpr int cols = 20;
    struct vertex_t { int x, y; float h; };
    vertex_t rows[2][cols + 1];
    float far_y = 1100.0f * cam.inv;
    float fy = far_y;
    float last_y = fy;
    for (int row = 0; row < 64; ++row) {
        vertex_t *cur = rows[row & 1], *prev = rows[(row + 1) & 1];
        float width = (cam.d + fy * cam.ps) * (VIEW_W * 0.72f / cam.d);
        for (int i = 0; i <= cols; ++i) {
            float fx = width * (2.0f * i / cols - 1.0f);
            float x = 0, y = 0;
            cam_proj(fx, fy, 0, &x, &y);
            cur[i] = {clamp_px(x), clamp_px(y), ground_z(fx, fy)};
            if (!row || !i) continue;
            const vertex_t &a = prev[i-1], &b = prev[i], &c = cur[i], &d = cur[i-1];
            float rise = (a.h + b.h - c.h - d.h) * 0.5f / (last_y - fy);
            float cross = (b.h - a.h + c.h - d.h) * (0.25f * cols / width);
            float slope = fminf(1.0f, (fabsf(rise) + fabsf(cross)) * 3.0f);
            uint16_t color = blend(pal->ground, pal->park, (uint8_t)(slope * 185));
            float light = fminf(0.4f, fmaxf(-0.4f, cross - rise * 0.45f));
            color = blend(color, light > 0 ? pal->horizon : pal->tree, (uint8_t)(fabsf(light) * 180));
            if (fy > 0) color = blend(color, pal->horizon, (uint8_t)(fy / far_y * 145));
            int xs[] = {a.x, b.x, c.x, d.x}, ys[] = {a.y, b.y, c.y, d.y};
            fill_poly(xs, ys, 4, color);
        }
        if (fy <= -0.58f * cam.d) break;
        last_y = fy;
        fy = fmaxf(-0.58f * cam.d, fy - fminf(64.0f * cam.inv, (cam.d + fy) * 0.15f));
    }
}

/* 地图坐标（离地 z 米）到屏幕；在相机后面返回 0，否则返回缩放倍数 */
static float world_to_screen_z(float e, float n, float z_m, int *x, int *y)
{
    float fx;
    float fy;
    to_flat(e, n, &fx, &fy);
    float sx;
    float sy;
    float k = cam_proj(fx, fy, z_m * cam.inv, &sx, &sy);
    if (k <= 0.0f) {
        return 0.0f;
    }
    *x = clamp_px(sx);
    *y = clamp_px(sy);
    return k;
}

static float world_to_screen(float e, float n, int *x, int *y)
{
    return world_to_screen_z(e, n, 0.0f, x, y);
}

/* 平面 fy 处的透视缩放 */
static inline float depth_k(float fy)
{
    if (!cam.tilted) {
        return 1.0f;
    }
    float depth = cam.d + fy * cam.ps;
    if (depth < cam.d * CAM_NEAR) {
        depth = cam.d * CAM_NEAR;
    }
    return cam.d / depth;
}

/* 线宽随远近变化，俯视时不变 */
static inline int depth_w(int w, float fy)
{
    if (!cam.tilted) {
        return w;
    }
    int out = (int)((float)w * depth_k(fy) + 0.5f);
    return out < 1 ? 1 : (out > w * 2 ? w * 2 : out);
}

/* 地面上的多边形（平面坐标），先按近裁剪面截掉相机后面的部分再投影填充。n 不超过 16。 */
static void poly_flat(const float *px, const float *py, int n, uint16_t c)
{
    int xs[34];
    int ys[34];
    float lim = cam.near_fy * 0.97f;
    int m = 0;
    for (int k = 0; k < n; k++) {
        int j = (k + 1) % n;
        bool ain = !cam.tilted || py[k] >= lim;
        bool bin = !cam.tilted || py[j] >= lim;
        float sx, sy;
        if (ain) {
            cam_proj(px[k], py[k], 0.0f, &sx, &sy);
            xs[m] = clamp_px(sx);
            ys[m] = clamp_px(sy);
            m++;
        }
        if (ain != bin) {
            float t = (lim - py[k]) / (py[j] - py[k]);
            cam_proj(px[k] + (px[j] - px[k]) * t, lim, 0.0f, &sx, &sy);
            xs[m] = clamp_px(sx);
            ys[m] = clamp_px(sy);
            m++;
        }
    }
    fill_poly(xs, ys, m, c);
}

/* 地面上的一段带宽度的路（平面坐标，hw 是半宽） */
static void quad_flat(float ax, float ay, float bx, float by, float hw, uint16_t c)
{
    float dx = bx - ax;
    float dy = by - ay;
    float len = sqrtf(dx * dx + dy * dy);
    if (len < 0.01f) {
        return;
    }
    float nx = -dy / len * hw;
    float ny = dx / len * hw;
    float px[4] = {ax + nx, bx + nx, bx - nx, ax - nx};
    float py[4] = {ay + ny, by + ny, by - ny, ay - ny};
    poly_flat(px, py, 4, c);
}

/* 地面上的圆（八边形），用来补路段之间的接缝 */
static void disk_flat(float x, float y, float r, uint16_t c)
{
    static const float kc[8] = {1.0f, 0.7071f, 0.0f, -0.7071f, -1.0f, -0.7071f, 0.0f, 0.7071f};
    float px[8];
    float py[8];
    for (int i = 0; i < 8; i++) {
        px[i] = x + kc[i] * r;
        py[i] = y + kc[(i + 2) & 7] * r;
    }
    poly_flat(px, py, 8, c);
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
        rd_line(px_x[i], px_y[i], px_x[j], px_y[j], depth_w(w, (fl_y[i] + fl_y[j]) * 0.5f), c);
        return;
    }
    if (!pt_ok[i] && !pt_ok[j]) {
        return;
    }
    seg_flat(fl_x[i], fl_y[i], fl_x[j], fl_y[j], w, c);
}

static float lane_shift;
static void apply_lane_view(const vec_geom_t *g, const map_view_t *v)
{
    static float filtered, last;
    if (!v->lane_view || cam.chase <= 0.0f) {
        lane_shift = filtered = 0;
        return;
    }
    float dt = v->anim - last;
    last = v->anim;
    if (dt < 0 || dt > 0.5f) dt = 0.05f;
    float target = lane_target(g, cam.east, cam.north, cam.rc, cam.rs);
    filtered += (target - filtered) * fminf(1.0f, dt * 3.0f);
    float fade = v->sign_m < 0 ? 1.0f : fminf(1.0f, fmaxf(0.0f, (v->sign_m - 6.0f) / 18.0f));
    lane_shift = filtered * cam.chase * fade;
    cam.east += lane_shift * cam.rc;
    cam.north -= lane_shift * cam.rs;
}

static void project_all(const vec_geom_t *g, const map_view_t *v)
{
    if (fl_x == NULL) {
        fl_x = (float *)heap_caps_malloc(VEC_MAX_PTS * sizeof(float), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        fl_y = (float *)heap_caps_malloc(VEC_MAX_PTS * sizeof(float), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        pt_ok = (uint8_t *)heap_caps_malloc(VEC_MAX_PTS, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    }
    cam_setup(v);
    apply_lane_view(g, v);
    terrain_setup(g);
    for (int r = 0; r < g->nroad; r++) {
        const vec_road_t *road = &g->roads[r];
        RoadPlane plane(flat_road(road->cls));
        for (int i = road->begin; i < road->begin + road->n; ++i) {
            to_flat((float)g->pts[i].e, (float)g->pts[i].n, &fl_x[i], &fl_y[i]);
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
        if (vis[r] && cam.far_fy < 1e11f) {
            float near = 1e12f;
            for (int k = 0; k < road->n; k++) {
                float fy = fl_y[road->begin + k];
                near = fy < near ? fy : near;
            }
            vis[r] = near < cam.far_fy ? 1 : 0;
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
static float *bld_key;

static int bld_cmp(const void *a, const void *b)
{
    float ka = bld_key[*(const uint16_t *)a];
    float kb = bld_key[*(const uint16_t *)b];
    return ka < kb ? 1 : (ka > kb ? -1 : 0); /* 远的先画 */
}

static uint16_t shade(uint16_t c, int a)
{
    return blend(c, 0, (uint8_t)a);
}

/* ---------- 第三人称的树 ----------
 * 只在地图标成树林（密）和公园（稀）的地块里种，草地、球场不种。
 * 树不占地图数据也不占传输：按世界坐标的固定网格现算，用坐标哈希决定有没有树、多高，车动时树不会跳。
 * 先把附近的路、河、楼画进一张 2 米格子的占用图，压在上面的树去掉，免得树长在路上。
 * 这一步只在换地图或走出 80 米后重做一次，每帧只做投影和取最近的一批。 */

#define TREE_MAX 160
#define TREE_RANGE_M 220.0f
#define WTREE_MAX 1600
#define WTREE_R_M 260.0f
#define OCC_CELL_M 2.0f
#define OCC_N 264 /* 覆盖 528 米见方 */

typedef struct {
    float fx, fy;
    float h, r;
} tree_t;

typedef struct {
    int16_t e, n;
    uint8_t h_dm, r_dm;
} wtree_t;

static tree_t *trees;
static int ntree;
static wtree_t *wtrees;
static int nwtree;
static uint8_t *occ;
static uint32_t wtree_seq = 0xFFFFFFFFu;
static float wtree_e, wtree_n;

static inline uint32_t hash2(int a, int b)
{
    uint32_t h = (uint32_t)a * 73856093u ^ (uint32_t)b * 19349663u;
    h ^= h >> 13;
    h *= 0x5bd1e995u;
    h ^= h >> 15;
    return h;
}

static void tree_add(const wtree_t *w)
{
    float fx;
    float fy;
    to_flat((float)w->e, (float)w->n, &fx, &fy);
    if (fy > TREE_RANGE_M * cam.inv) {
        return;
    }
    float depth = cam.d + fy * cam.ps;
    if (depth < cam.d * CAM_NEAR * 1.6f || fabsf(fx) * cam.d > 150.0f * depth) {
        return;
    }
    tree_t t = {fx, fy, (float)w->h_dm * 0.1f, (float)w->r_dm * 0.1f};
    if (ntree < TREE_MAX) {
        trees[ntree++] = t;
        return;
    }
    int far = 0;
    for (int i = 1; i < ntree; i++) {
        if (trees[i].fy > trees[far].fy) {
            far = i;
        }
    }
    if (trees[far].fy > fy) {
        trees[far] = t;
    }
}

static bool inside(const vec_geom_t *g, const vec_road_t *road, float e, float n)
{
    bool in = false;
    for (int k = 0, j = road->n - 1; k < road->n; j = k++) {
        const vec_pt_t *a = &g->pts[road->begin + k];
        const vec_pt_t *b = &g->pts[road->begin + j];
        if ((a->n > n) != (b->n > n) && e < (float)(b->e - a->e) * (n - a->n) / (float)(b->n - a->n) + a->e) {
            in = !in;
        }
    }
    return in;
}

static int tree_cmp(const void *a, const void *b)
{
    float ka = ((const tree_t *)a)->fy;
    float kb = ((const tree_t *)b)->fy;
    return ka < kb ? 1 : (ka > kb ? -1 : 0);
}

static void build_world_trees(const vec_geom_t *g);

static void collect_trees(const vec_geom_t *g)
{
    ntree = 0;
    if (cam.chase < 0.5f) {
        return;
    }
    if (trees == NULL) {
        trees = (tree_t *)heap_caps_malloc(TREE_MAX * sizeof(tree_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (trees == NULL) {
            return;
        }
    }
    if (wtrees == NULL) {
        wtrees = (wtree_t *)heap_caps_malloc(WTREE_MAX * sizeof(wtree_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        occ = (uint8_t *)heap_caps_malloc(OCC_N * OCC_N / 8, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (wtrees == NULL || occ == NULL) {
            return;
        }
    }
    float de = cam.east - wtree_e;
    float dn = cam.north - wtree_n;
    if (g->seq != wtree_seq || de * de + dn * dn > 80.0f * 80.0f) {
        build_world_trees(g);
    }
    for (int i = 0; i < nwtree; i++) {
        tree_add(&wtrees[i]);
    }
    qsort(trees, ntree, sizeof(tree_t), tree_cmp);
}

/* 占用图：以 (wtree_e, wtree_n) 为中心、2 米一格 */
static inline bool occ_cell(float e, float n, int *x, int *y)
{
    *x = (int)floorf((e - wtree_e) / OCC_CELL_M) + OCC_N / 2;
    *y = (int)floorf((n - wtree_n) / OCC_CELL_M) + OCC_N / 2;
    return (unsigned)*x < OCC_N && (unsigned)*y < OCC_N;
}

static void occ_box(int x0, int y0, int x1, int y1)
{
    x0 = x0 < 0 ? 0 : x0;
    y0 = y0 < 0 ? 0 : y0;
    x1 = x1 >= OCC_N ? OCC_N - 1 : x1;
    y1 = y1 >= OCC_N ? OCC_N - 1 : y1;
    for (int y = y0; y <= y1; y++) {
        for (int x = x0; x <= x1; x++) {
            occ[(y * OCC_N + x) >> 3] |= (uint8_t)(1 << (x & 7));
        }
    }
}

static bool occ_hit(float e, float n)
{
    int x;
    int y;
    if (!occ_cell(e, n, &x, &y)) {
        return true;
    }
    return (occ[(y * OCC_N + x) >> 3] >> (x & 7)) & 1;
}

/* 路、铁路、河的半宽（米），已经加上树冠要让出的距离；不是线的返回负数 */
static float line_clear_m(int cls)
{
    switch (cls) {
    case CLS_HIGHWAY:
        return 9.0f;
    case CLS_MAJOR:
        return 7.0f;
    case CLS_STREET:
        return 5.0f;
    case CLS_MINOR:
    case CLS_RAIL:
        return 4.0f;
    case CLS_PATH:
    case CLS_CYCLE:
        return 2.5f;
    case CLS_STREAM:
        return 6.0f;
    default:
        return -1.0f;
    }
}

static void build_world_trees(const vec_geom_t *g)
{
    nwtree = 0;
    wtree_seq = g->seq;
    wtree_e = cam.east;
    wtree_n = cam.north;
    memset(occ, 0, OCC_N * OCC_N / 8);
    const float half = OCC_N * OCC_CELL_M * 0.5f;
    for (int r = 0; r < g->nroad; r++) {
        const vec_road_t *road = &g->roads[r];
        if (road->cls == CLS_BUILDING || road->cls == CLS_WATER) {
            /* 楼和水面按外包框占格，粗一点无所谓 */
            float e0 = 1e9f, e1 = -1e9f, n0 = 1e9f, n1 = -1e9f;
            for (int k = 0; k < road->n; k++) {
                const vec_pt_t *p = &g->pts[road->begin + k];
                e0 = p->e < e0 ? p->e : e0;
                e1 = p->e > e1 ? p->e : e1;
                n0 = p->n < n0 ? p->n : n0;
                n1 = p->n > n1 ? p->n : n1;
            }
            if (e1 < wtree_e - half || e0 > wtree_e + half || n1 < wtree_n - half || n0 > wtree_n + half) {
                continue;
            }
            if (road->cls == CLS_WATER && (e1 - e0) * (n1 - n0) > 4000.0f) {
                continue; /* 大片水面外包框会盖住岸边的林子，交给下面逐点判断 */
            }
            int x0, y0, x1, y1;
            occ_cell(e0 - 1.5f, n0 - 1.5f, &x0, &y0);
            occ_cell(e1 + 1.5f, n1 + 1.5f, &x1, &y1);
            occ_box(x0, y0, x1, y1);
            continue;
        }
        float hw = line_clear_m(road->cls);
        if (hw < 0.0f) {
            continue;
        }
        int rad = (int)(hw / OCC_CELL_M + 0.5f);
        for (int k = 1; k < road->n; k++) {
            const vec_pt_t *a = &g->pts[road->begin + k - 1];
            const vec_pt_t *b = &g->pts[road->begin + k];
            float se = (float)(b->e - a->e);
            float sn = (float)(b->n - a->n);
            float len = sqrtf(se * se + sn * sn);
            float me = (a->e + b->e) * 0.5f - wtree_e;
            float mn = (a->n + b->n) * 0.5f - wtree_n;
            float reach = half * 1.42f + len * 0.5f;
            if (me * me + mn * mn > reach * reach) {
                continue;
            }
            int steps = (int)(len / OCC_CELL_M) + 1;
            for (int s = 0; s <= steps; s++) {
                float t = (float)s / (float)steps;
                int x;
                int y;
                occ_cell(a->e + se * t, a->n + sn * t, &x, &y);
                if (x < -rad || y < -rad || x >= OCC_N + rad || y >= OCC_N + rad) {
                    continue;
                }
                occ_box(x - rad, y - rad, x + rad, y + rad);
            }
        }
    }

    int budget = 9000;
    for (int r = 0; r < g->nroad && budget > 0; r++) {
        const vec_road_t *road = &g->roads[r];
        bool wood = road->cls == CLS_WOOD;
        if ((!wood && road->cls != CLS_PARK) || road->n < 3) {
            continue;
        }
        const float step = wood ? 8.0f : 13.0f;
        float e0 = 1e9f, e1 = -1e9f, n0 = 1e9f, n1 = -1e9f;
        for (int k = 0; k < road->n; k++) {
            const vec_pt_t *p = &g->pts[road->begin + k];
            e0 = p->e < e0 ? p->e : e0;
            e1 = p->e > e1 ? p->e : e1;
            n0 = p->n < n0 ? p->n : n0;
            n1 = p->n > n1 ? p->n : n1;
        }
        /* 树林很密，只种近处；远处的林子靠绿色地块和雾带过 */
        float reach = wood ? 150.0f : WTREE_R_M;
        e0 = fmaxf(e0, wtree_e - reach);
        e1 = fminf(e1, wtree_e + reach);
        n0 = fmaxf(n0, wtree_n - reach);
        n1 = fminf(n1, wtree_n + reach);
        float jit = step * 0.4f;
        for (float gn = floorf(n0 / step) * step; gn <= n1 && budget > 0; gn += step) {
            for (float ge = floorf(e0 / step) * step; ge <= e1 && budget > 0 && nwtree < WTREE_MAX; ge += step) {
                budget--;
                uint32_t h = hash2((int)(ge / step) + (wood ? 7919 : 0), (int)(gn / step));
                if (wood ? (h & 7) == 0 : (h & 1) == 0) {
                    continue;
                }
                float e = ge + ((float)((h >> 4) & 15) / 15.0f - 0.5f) * jit;
                float n = gn + ((float)((h >> 8) & 15) / 15.0f - 0.5f) * jit;
                if (occ_hit(e, n) || !inside(g, road, e, n)) {
                    continue;
                }
                wtree_t *w = &wtrees[nwtree++];
                w->e = (int16_t)lroundf(e);
                w->n = (int16_t)lroundf(n);
                if (wood) {
                    w->h_dm = (uint8_t)(70 + ((h >> 12) & 15) * 3);
                    w->r_dm = (uint8_t)(20 + ((h >> 16) & 7) * 1.5f);
                } else {
                    w->h_dm = (uint8_t)(50 + ((h >> 12) & 15) * 2);
                    w->r_dm = (uint8_t)(16 + ((h >> 16) & 7) * 1.5f);
                }
            }
        }
    }
}

static void draw_tree(const tree_t *t)
{
    float gx;
    float gy;
    float k = cam_proj(t->fx, t->fy, 0.0f, &gx, &gy);
    if (k <= 0.0f) {
        return;
    }
    float cx;
    float cy;
    if (cam_proj(t->fx, t->fy, t->h * cam.inv, &cx, &cy) <= 0.0f) {
        return;
    }
    int r = (int)(t->r * cam.inv * k + 0.5f);
    if (r > 70) {
        return;
    }
    uint16_t dark = pal->dark ? pal->tree : rd_rgb(82, 138, 70);
    uint16_t lite = pal->dark ? blend(pal->tree, rd_rgb(120, 150, 110), 70) : rd_rgb(124, 180, 98);
    uint16_t trunk = pal->dark ? rd_rgb(50, 40, 32) : rd_rgb(120, 92, 62);
    int tw = (int)(0.3f * cam.inv * k + 0.5f);
    rd_line((int)gx, (int)gy, (int)cx, (int)cy, tw < 1 ? 1 : tw, trunk);
    rd_disk((int)cx, (int)cy, r, dark);
    if (r >= 3) {
        rd_disk((int)cx - r / 4, (int)cy - r / 4, r * 2 / 3, lite);
    }
}

/* 楼块按远近排序后逐个画：先画朝向相机的墙（按朝向明暗），再盖楼顶 */
static void lerp_i(int ax, int ay, int bx, int by, float t, int *x, int *y)
{
    *x = ax + (int)lroundf((float)(bx - ax) * t);
    *y = ay + (int)lroundf((float)(by - ay) * t);
}

/* 墙面上的一块：t 从 0（地面）到 1（檐口），u 从左到右 */
static void wall_patch(int g0x, int g0y, int r0x, int r0y, int g1x, int g1y, int r1x, int r1y, float t0, float t1,
                       float u0, float u1, uint16_t c)
{
    int ax, ay, bx, by, cx, cy, dx, dy;
    int x0, y0, x1, y1, x2, y2, x3, y3;
    int xs[4];
    int ys[4];
    lerp_i(g0x, g0y, r0x, r0y, t0, &ax, &ay);
    lerp_i(g1x, g1y, r1x, r1y, t0, &bx, &by);
    lerp_i(g0x, g0y, r0x, r0y, t1, &cx, &cy);
    lerp_i(g1x, g1y, r1x, r1y, t1, &dx, &dy);
    lerp_i(ax, ay, bx, by, u0, &x0, &y0);
    lerp_i(ax, ay, bx, by, u1, &x1, &y1);
    lerp_i(cx, cy, dx, dy, u1, &x2, &y2);
    lerp_i(cx, cy, dx, dy, u0, &x3, &y3);
    xs[0] = x0;
    ys[0] = y0;
    xs[1] = x1;
    ys[1] = y1;
    xs[2] = x2;
    ys[2] = y2;
    xs[3] = x3;
    ys[3] = y3;
    fill_poly(xs, ys, 4, c);
}

/* 第三人称的墙：按层分成楼板和窗带。太小的墙仍是一整块。 */
static void draw_facade(int g0x, int g0y, int g1x, int g1y, int r0x, int r0y, int r1x, int r1y, float height_m,
                        int darken, uint16_t wall, int seed)
{
    int xs[4] = {g0x, g1x, r1x, r0x};
    int ys[4] = {g0y, g1y, r1y, r0y};
    int hpx = (abs(r0y - g0y) + abs(r1y - g1y)) / 2;
    int wpx = abs(g1x - g0x) + abs(g1y - g0y);
    int floors = (int)(height_m / 3.3f + 0.5f);
    uint16_t body = shade(wall, darken);
    if (floors < 3) {
        floors = 3;
    }
    if (floors > 9) {
        floors = 9;
    }
    if (hpx < 18 || wpx < 8) {
        fill_poly(xs, ys, 4, body);
        return;
    }
    uint16_t band = shade(wall, darken + 22);
    uint16_t glass = pal->dark ? rd_rgb(42, 52, 72) : rd_rgb(58, 84, 108);
    uint16_t lit = rd_rgb(255, 186, 78);
    int cols = wpx / 18;
    if (cols < 1) {
        cols = 1;
    }
    if (cols > 4 || hpx < 28) {
        cols = hpx < 28 ? 1 : cols;
        if (cols > 4) {
            cols = 4;
        }
    }
    for (int f = 0; f < floors; f++) {
        float b0 = (float)f / (float)floors;
        float b1 = (float)(f + 1) / (float)floors;
        wall_patch(g0x, g0y, r0x, r0y, g1x, g1y, r1x, r1y, b0, b1, 0.0f, 1.0f, (f & 1) ? band : body);
        float t0 = b0 + (b1 - b0) * 0.28f;
        float t1 = b0 + (b1 - b0) * 0.78f;
        for (int c = 0; c < cols; c++) {
            float u0 = 0.12f + 0.76f * ((float)c / (float)cols);
            float u1 = 0.12f + 0.76f * ((float)(c + 1) / (float)cols) - 0.06f;
            uint16_t wc = glass;
            if (pal->dark && ((seed + f * 3 + c * 5) & 3) != 0) {
                wc = lit;
            }
            wall_patch(g0x, g0y, r0x, r0y, g1x, g1y, r1x, r1y, t0, t1, u0, u1, wc);
        }
    }
}

static void draw_buildings_3d(const vec_geom_t *g, const map_view_t *v)
{
    if (bld_idx == NULL) {
        bld_idx = (uint16_t *)heap_caps_malloc(VEC_MAX_ROADS * sizeof(uint16_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        bld_key = (float *)heap_caps_malloc(VEC_MAX_ROADS * sizeof(float), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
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
        int ok = 0;
        float sum = 0.0f;
        for (int k = 0; k < road->n; k++) {
            ok += pt_ok[road->begin + k];
            sum += fl_y[road->begin + k];
        }
        /* 第三人称时路边的楼常有一角在镜头后面，照样画（那几个角贴到近裁剪面上） */
        if (ok == 0 || (ok < road->n && cam.chase < 0.5f)) {
            continue;
        }
        bld_key[r] = sum / (float)road->n;
        bld_idx[nb++] = (uint16_t)r;
    }
    qsort(bld_idx, nb, sizeof(uint16_t), bld_cmp);
    collect_trees(g);
    int ti = 0;
    float lim = cam.near_fy * 0.97f;

    static int gx[256], gy[256], rx[256], ry[256];
    uint16_t roof = pal->building;
    uint16_t wall = pal->building;
    uint16_t edge = v->mpp < 1.8f ? pal->building_edge : pal->building;
    if (cam.chase > 0.5f) {
        /* 地面很亮，楼身用实色，边线仍用普通粗细和普通颜色 */
        roof = pal->dark ? rd_rgb(96, 106, 128) : rd_rgb(186, 162, 140);
        wall = pal->dark ? rd_rgb(148, 158, 182) : rd_rgb(108, 84, 66);
    }
    float lx = -0.7f, ly = 0.7f; /* 屏幕坐标：光从左前方来 */
    for (int b = 0; b < nb; b++) {
        while (ti < ntree && trees[ti].fy > bld_key[bld_idx[b]]) {
            draw_tree(&trees[ti++]);
        }
        const vec_road_t *road = &g->roads[bld_idx[b]];
        int n = road->n;
        if (n < 3 || n > 256) {
            continue;
        }
        /* 俯视时压矮，免得挡住车标；第三人称镜头贴地，按更高的视觉高度画，楼才立得起来 */
        float stored = road->h ? (float)road->h : 0.0f;
        float hm = stored > 0.0f ? stored : 9.0f;
        if (hm > 20.0f) {
            hm = 20.0f + (hm - 20.0f) * 0.4f;
        }
        if (hm > 45.0f) {
            hm = 45.0f;
        }
        float near = (bld_key[bld_idx[b]] + 30.0f) / 150.0f;
        near = near < 0.3f ? 0.3f : (near > 1.0f ? 1.0f : near);
        hm *= near;
        float chase_h = stored > 0.0f ? stored : 12.0f;
        chase_h = chase_h * 1.65f + 10.0f;
        if (chase_h < 24.0f) {
            chase_h = 24.0f;
        }
        if (chase_h > 140.0f) {
            chase_h = 140.0f;
        }
        hm += (chase_h - hm) * cam.chase;
        float z = hm * cam.inv * cam.tilt;
        long area2 = 0;
        for (int k = 0; k < n; k++) {
            int i = road->begin + k;
            float fy = fl_y[i];
            float sx, sy;
            if (pt_ok[i]) {
                gx[k] = px_x[i];
                gy[k] = px_y[i];
            } else {
                fy = fy < lim ? lim : fy;
                cam_proj(fl_x[i], fy, 0.0f, &sx, &sy);
                gx[k] = clamp_px(sx);
                gy[k] = clamp_px(sy);
            }
            if (cam_proj(fl_x[i], fy, z, &sx, &sy) <= 0.0f) {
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
        static uint8_t wall_front[256];
        for (int k = 0; k < n; k++) {
            wall_front[k] = 0;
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
                wall_front[k] = 1;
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
                int darken = cam.chase > 0.5f ? 18 + (int)((1.0f - lit) * 55.0f) : 30 + (int)((1.0f - lit) * 90.0f);
                if (cam.chase > 0.5f) {
                    draw_facade(gx[k], gy[k], gx[j], gy[j], rx[k], ry[k], rx[j], ry[j], hm, darken, wall, b * 7 + k);
                } else {
                    fill_poly(qx, qy, 4, shade(wall, darken));
                }
            }
        }
        /* 第三人称镜头在楼腰，看不见楼顶，也不要把顶面透视画出来 */
        if (cam.chase <= 0.5f) {
            fill_poly(rx, ry, n, roof);
        }
        for (int k = 0; k < n; k++) {
            int j = (k + 1) % n;
            if (cam.chase > 0.5f) {
                /* 只勾朝向镜头的墙框。檐口是墙的上沿，不是楼顶那一面 */
                if (!wall_front[k]) {
                    continue;
                }
                rd_line(rx[k], ry[k], rx[j], ry[j], 1, edge);
                rd_line(gx[k], gy[k], gx[j], gy[j], 1, edge);
                rd_line(gx[k], gy[k], rx[k], ry[k], 1, edge);
                rd_line(gx[j], gy[j], rx[j], ry[j], 1, edge);
            } else {
                rd_line(rx[k], ry[k], rx[j], ry[j], 1, edge);
            }
        }
    }
    while (ti < ntree) {
        draw_tree(&trees[ti++]);
    }
}

static void draw_lines(const vec_geom_t *g, int cls, int w, uint16_t c)
{
    RoadPlane plane(flat_road(cls));
    for (int r = 0; r < g->nroad; r++) {
        const vec_road_t *road = &g->roads[r];
        if (road->cls != cls || !vis[r]) {
            continue;
        }
        int b = road->begin;
        for (int k = 1; k < road->n; k++) {
            int i = b + k;
            float ax = fl_x[i - 1], ay = fl_y[i - 1], bx = fl_x[i], by = fl_y[i];
            if (!relief.grid || fmaxf(fabsf(bx - ax), fabsf(by - ay)) <= 48 * cam.inv) {
                seg(i - 1, i, w, c);
                continue;
            }
            int parts = 1 + (int)fminf(31, fmaxf(fabsf(bx - ax), fabsf(by - ay)) / (48 * cam.inv));
            float x = ax, y = ay;
            for (int j = 1; j <= parts; ++j) {
                float t = (float)j / parts, u = ax + t * (bx - ax), v = ay + t * (by - ay);
                seg_flat(x, y, u, v, w, c);
                x = u;
                y = v;
            }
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

/* ---------- 第三人称：按真实宽度画路面 ---------- */

#define ROUTE_W_M 1.65f
#define CHEV_RANGE_M 160.0f

static bool turn_ok;
static float turn_e;
static float turn_n;
static bool sign_ok;
static float sign_e;
static float sign_n;
static bool sign_dir_ok;
static float sign_fe; /* 转进去之后那条车道的方向 */
static float sign_fn;

/* 路面半宽（平面像素）：普通 2.5D 用屏幕线宽 w_px，第三人称过渡到真实宽度 width_m */
static inline float world_halfw(float width_m, int w_px)
{
    return ((float)w_px + (width_m * cam.inv - (float)w_px) * cam.chase) * 0.5f;
}

/* 一段路面：近处画有透视的四边形加圆接头，远处窄到几像素就退回画线 */
static void road_segment(float ax, float ay, float bx, float by, float hw, uint16_t c)
{
    if (ay > cam.far_fy && by > cam.far_fy) {
        return;
    }
    float near = ay < by ? ay : by;
    float sw = 2.0f * hw * depth_k(near);
    if (sw < 3.0f) {
        seg_flat(ax, ay, bx, by, (int)(2.0f * hw + 0.5f), c);
        return;
    }
    float x0, y0, x1, y1;
    if (cam_proj(ax, ay, 0.0f, &x0, &y0) > 0.0f && cam_proj(bx, by, 0.0f, &x1, &y1) > 0.0f) {
        float pad = sw * 0.6f;
        if ((x0 < -pad && x1 < -pad) || (x0 > VIEW_W + pad && x1 > VIEW_W + pad) ||
            (y0 < -pad && y1 < -pad) || (y0 > VIEW_H + pad && y1 > VIEW_H + pad)) {
            return;
        }
    }
    quad_flat(ax, ay, bx, by, hw, c);
    disk_flat(ax, ay, hw, c);
    disk_flat(bx, by, hw, c);
}

// Long, simplified polylines need intermediate heights on rolling terrain.
static void road_piece(float ax, float ay, float bx, float by, float hw, uint16_t c)
{
    if (!relief.grid || (ay > cam.far_fy && by > cam.far_fy)) {
        road_segment(ax, ay, bx, by, hw, c);
        return;
    }
    float span = fmaxf(fabsf(bx - ax), fabsf(by - ay));
    int count = 1 + (int)fminf(31, span / (48.0f * cam.inv));
    float x = ax, y = ay;
    for (int i = 1; i <= count; ++i) {
        float t = (float)i / count;
        float u = ax + (bx - ax) * t, v = ay + (by - ay) * t;
        road_segment(x, y, u, v, hw, c);
        x = u;
        y = v;
    }
}

static void draw_roads_world(const vec_geom_t *g, int cls, float width_m, int w_px, uint16_t c)
{
    RoadPlane plane(flat_road(cls));
    float hw = world_halfw(width_m, w_px);
    for (int r = 0; r < g->nroad; r++) {
        const vec_road_t *road = &g->roads[r];
        if (road->cls != cls || !vis[r]) {
            continue;
        }
        int b = road->begin;
        for (int k = 1; k < road->n; k++) {
            road_piece(fl_x[b + k - 1], fl_y[b + k - 1], fl_x[b + k], fl_y[b + k], hw, c);
        }
    }
}

/* 路中间的虚线，只画近处 */
static void draw_lane_marks(const vec_geom_t *g, int cls, uint16_t c)
{
    RoadPlane plane(flat_road(cls));
    if (cam.chase < 0.6f) {
        return;
    }
    const float dash = 3.0f * cam.inv;
    const float period = 9.0f * cam.inv;
    const float hw = 0.08f * cam.inv;
    const float range = 140.0f * cam.inv;
    for (int r = 0; r < g->nroad; r++) {
        const vec_road_t *road = &g->roads[r];
        if (road->cls != cls || !vis[r]) {
            continue;
        }
        float phase = 0.0f;
        int b = road->begin;
        for (int k = 1; k < road->n; k++) {
            float ax = fl_x[b + k - 1], ay = fl_y[b + k - 1];
            float bx = fl_x[b + k], by = fl_y[b + k];
            float dx = bx - ax;
            float dy = by - ay;
            float len = sqrtf(dx * dx + dy * dy);
            if (len < 0.01f) {
                continue;
            }
            bool skip = (ay > range && by > range) || (ay < cam.near_fy && by < cam.near_fy) ||
                        (ax > range && bx > range) || (ax < -range && bx < -range);
            if (!skip) {
                for (float s = -phase; s < len; s += period) {
                    float s0 = s < 0.0f ? 0.0f : s;
                    float s1 = s + dash > len ? len : s + dash;
                    if (s1 <= s0) {
                        continue;
                    }
                    float y0 = ay + dy * s0 / len;
                    if (y0 > range) {
                        continue;
                    }
                    quad_flat(ax + dx * s0 / len, y0, ax + dx * s1 / len, ay + dy * s1 / len, hw, c);
                }
            }
            phase = fmodf(phase + len, period);
        }
    }
}

/* 路线上的行进箭头（世界坐标，米），ue/un 是前进方向 */
static void draw_chevron(float e, float n, float ue, float un, uint16_t c)
{
    static const float shape[6][2] = {{0.0f, 0.8f},  {0.9f, -0.1f},  {0.9f, -0.55f},
                                      {0.0f, 0.3f},  {-0.9f, -0.55f}, {-0.9f, -0.1f}};
    float px[6];
    float py[6];
    for (int i = 0; i < 6; i++) {
        float lat = shape[i][0] * 0.75f;
        float fwd = shape[i][1];
        to_flat(e + ue * fwd + un * lat, n + un * fwd - ue * lat, &px[i], &py[i]);
    }
    poly_flat(px, py, 6, c);
}

static bool route_cls(int cls)
{
    return cls == CLS_ROUTE || cls == CLS_CLIMB || cls == CLS_DESCEND;
}

/* 路线：找离观察点最近的线段，之前的算已走。上坡下坡和路线是同一条折线，只是颜色不同。 */
static void draw_route(const vec_geom_t *g, const map_view_t *v, int w)
{
    RoadPlane plane;
    turn_ok = false;
    int best_r = -1;
    int best_k = 0;
    float best_t = 0.0f;
    float best_d = 1e12f;
    for (int r = 0; r < g->nroad; r++) {
        const vec_road_t *road = &g->roads[r];
        if (!route_cls(road->cls)) {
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
    float split_fx = fl_x[ia] + (fl_x[ib] - fl_x[ia]) * best_t;
    float split_fy = fl_y[ia] + (fl_y[ib] - fl_y[ia]) * best_t;
    bool world = cam.chase > 0.0f;
    float hw = world_halfw(ROUTE_W_M, w);

    for (int pass = 0; pass < 4; pass++) {
        bool walked_pass = pass < 2;
        bool casing = (pass % 2) == 0;
        if (walked_pass && v->erase_walked) {
            continue;
        }
        int lw = casing ? w + 2 : w;
        float lhw = casing ? hw + world_halfw(0.6f, 2) : hw;
        for (int r = 0; r < g->nroad; r++) {
            const vec_road_t *road = &g->roads[r];
            if (!route_cls(road->cls) || !vis[r]) {
                continue;
            }
            uint16_t fill = pal->route;
            if (road->cls == CLS_CLIMB) {
                fill = pal->climb;
            } else if (road->cls == CLS_DESCEND) {
                fill = pal->descend;
            }
            uint16_t c = walked_pass ? (casing ? pal->walked_case : pal->walked) : (casing ? pal->route_case : fill);
            int b = road->begin;
            for (int k = 1; k < road->n; k++) {
                bool before = r < best_r || (r == best_r && k < best_k);
                bool at = r == best_r && k == best_k;
                float ax = fl_x[b + k - 1], ay = fl_y[b + k - 1], bx = fl_x[b + k], by = fl_y[b + k];
                if (at) {
                    if (walked_pass) {
                        bx = split_fx;
                        by = split_fy;
                    } else {
                        ax = split_fx;
                        ay = split_fy;
                    }
                } else if (before != walked_pass) {
                    continue;
                }
                if (world) {
                    road_piece(ax, ay, bx, by, lhw, c);
                } else if (at) {
                    seg_flat(ax, ay, bx, by, lw, c);
                } else {
                    seg(b + k - 1, b + k, lw, c);
                }
            }
        }
    }

    /* 沿路线往前走：找下一个路口的位置，第三人称时顺路画行进箭头 */
    const vec_pt_t *pa = &g->pts[ia];
    const vec_pt_t *pb = &g->pts[ib];
    float pe = (float)pa->e + (float)(pb->e - pa->e) * best_t;
    float pn = (float)pa->n + (float)(pb->n - pa->n) * best_t;
    bool chev = cam.chase > 0.6f;
    bool want_sign = v->sign_m >= 0.0f && v->sign_m <= 180.0f && v->sign_mnv >= 2 && v->sign_mnv <= 6;
    float last_ue = 0.0f;
    float last_un = 1.0f;
    bool have_leg = false;
    /* 手机给的是完整路线上的弯心距离，设备上的路线被简化后更短，锚点经常落在弯心后面。
     * 只在锚点之后找转向的话，来向已经是转完的方向，牌子就画不出来。 */
    const float sign_back = 56.0f;
    const float sign_fwd = 14.0f;
    float best_off = 1.0e9f;
    bool cand = false;
    float cand_e = 0.0f;
    float cand_n = 0.0f;
    float cand_fe = 1.0f;
    float cand_fn = 0.0f;
    const float gap = 7.0f;
    float next_chev = gap - fmodf(v->anim * 6.0f, gap);
    float walked = 0.0f;
    int r = best_r;
    int k = best_k;
    while (r < g->nroad && walked < 6000.0f) {
        const vec_road_t *road = &g->roads[r];
        if (!route_cls(road->cls)) {
            r++;
            k = 0;
            continue;
        }
        for (; k < road->n; k++) {
            const vec_pt_t *q = &g->pts[road->begin + k];
            float de = (float)q->e - pe;
            float dn = (float)q->n - pn;
            float len = sqrtf(de * de + dn * dn);
            if (len > 0.01f) {
                float ue = de / len;
                float un = dn / len;
                while (chev && next_chev <= walked + len && next_chev < CHEV_RANGE_M) {
                    float s = next_chev - walked;
                    draw_chevron(pe + ue * s, pn + un * s, ue, un, pal->route_case);
                    next_chev += gap;
                }
                if (!turn_ok && v->turn_m >= 0.0f && v->turn_m <= walked + len) {
                    float s = v->turn_m - walked;
                    turn_e = pe + ue * s;
                    turn_n = pn + un * s;
                    turn_ok = true;
                }
                /* 这一段的起点是上一段转过来的折点。在弯心前后挑离锚点最近的那次转向。 */
                if (want_sign && have_leg) {
                    float off = walked - v->sign_m;
                    if (off >= -sign_back && off <= sign_fwd) {
                        float dot = ue * last_ue + un * last_un;
                        float ad = fabsf(off);
                        if (dot < 0.92f && ad < best_off) {
                            best_off = ad;
                            float s = len < 8.0f ? len * 0.45f : 8.0f;
                            cand_e = pe + ue * s;
                            cand_n = pn + un * s;
                            cand_fe = ue;
                            cand_fn = un;
                            cand = true;
                        }
                    }
                }
                last_ue = ue;
                last_un = un;
                have_leg = true;
            }
            walked += len;
            pe = (float)q->e;
            pn = (float)q->n;
            bool sign_done = !want_sign || walked > v->sign_m + sign_fwd;
            if (cand && sign_done && !sign_dir_ok) {
                sign_e = cand_e;
                sign_n = cand_n;
                sign_fe = cand_fe;
                sign_fn = cand_fn;
                sign_ok = true;
                sign_dir_ok = true;
            }
            if ((turn_ok || v->turn_m < 0.0f) && sign_done && (!chev || next_chev >= CHEV_RANGE_M)) {
                return;
            }
        }
        r++;
        k = 0;
    }
    if (cand && !sign_dir_ok) {
        sign_e = cand_e;
        sign_n = cand_n;
        sign_fe = cand_fe;
        sign_fn = cand_fn;
        sign_ok = true;
        sign_dir_ok = true;
    }
}

/* 竖在路边的一个转弯箭头。shape 是 (沿目标路向前, 离地高度)，尖朝前进方向。 */
static void draw_air_chevron(float e, float n, float fx, float fy, float ix, float iy, float scale, uint16_t face, uint16_t side)
{
    static const float shape[4][2] = {{1.15f, 1.15f}, {-0.55f, 2.05f}, {0.15f, 1.15f}, {-0.55f, 0.25f}};
    int xf[4], yf[4], xb[4], yb[4];
    for (int i = 0; i < 4; i++) {
        float a = shape[i][0] * scale;
        float z = shape[i][1] * scale;
        float e0 = e + fx * a;
        float n0 = n + fy * a;
        if (world_to_screen_z(e0, n0, z, &xf[i], &yf[i]) <= 0.0f) {
            return;
        }
        if (world_to_screen_z(e0 + ix, n0 + iy, z, &xb[i], &yb[i]) <= 0.0f) {
            return;
        }
    }
    for (int i = 0; i < 4; i++) {
        int j = (i + 1) & 3;
        int qx[4] = {xf[i], xf[j], xb[j], xb[i]};
        int qy[4] = {yf[i], yf[j], yb[j], yb[i]};
        fill_poly(qx, qy, 4, side);
    }
    fill_poly(xf, yf, 4, face);
    for (int i = 0; i < 4; i++) {
        int j = (i + 1) & 3;
        rd_line(xf[i], yf[i], xf[j], yf[j], 2, side);
    }
}

/* 第三人称：竖着贴在转进去那条路的外侧边缘，一排 >>> 或 <<<，可以骑过去。 */
static void draw_turn_sign(const map_view_t *v)
{
    RoadPlane plane;
    if (!sign_ok || !sign_dir_ok || cam.chase < 0.5f || v->sign_mnv < 2 || v->sign_mnv > 6) {
        return;
    }
    float dist_m = hypotf(sign_e - cam.east, sign_n - cam.north);
    if (dist_m < 5.0f || dist_m > 160.0f) {
        return;
    }
    bool left = v->sign_mnv == 2 || v->sign_mnv == 4 || v->sign_mnv == 6;
    /* 竖在转进去那条车道的外侧，牌面朝路口，而不是顺着当前车道变成一条窄边 */
    float sx = left ? -sign_fn : sign_fn;
    float sy = left ? sign_fe : -sign_fe;
    const float edge_m = 1.6f;
    const float thick = 1.15f;
    uint16_t face = rd_rgb(255, 220, 32);
    uint16_t side = rd_rgb(120, 78, 8);
    for (int i = 0; i < 3; i++) {
        float along = 2.0f + (float)i * 7.0f;
        float e = sign_e + sign_fe * along + sx * edge_m;
        float n = sign_n + sign_fn * along + sy * edge_m;
        draw_air_chevron(e, n, sign_fe, sign_fn, -sx * thick, -sy * thick, 2.05f, face, side);
    }
}

bool rd_turn_point(float *east, float *north)
{
    if (!turn_ok) {
        return false;
    }
    *east = turn_e;
    *north = turn_n;
    return true;
}

/* 立体箭头：fx/fy 是平面坐标下的四个角，zt 是厚度，shadow 是影子偏移，单位都是平面像素 */
static void arrow_3d(const float *fx, const float *fy, float zt, float shadow)
{
    RoadPlane plane;
    float sx[4], sy[4];
    int gx[4], gy[4], tx[4], ty[4];
    for (int i = 0; i < 4; i++) {
        sx[i] = fx[i] + shadow;
        sy[i] = fy[i] - shadow;
    }
    poly_flat(sx, sy, 4, blend(pal->ground, 0, 90));
    for (int i = 0; i < 4; i++) {
        float px, py;
        if (cam_proj(fx[i], fy[i], 0.0f, &px, &py) <= 0.0f) {
            return;
        }
        gx[i] = clamp_px(px);
        gy[i] = clamp_px(py);
        if (cam_proj(fx[i], fy[i], zt, &px, &py) <= 0.0f) {
            return;
        }
        tx[i] = clamp_px(px);
        ty[i] = clamp_px(py);
    }
    uint16_t body = pal->dark ? rd_rgb(255, 255, 255) : rd_rgb(36, 104, 250);
    uint16_t side = pal->dark ? rd_rgb(150, 156, 170) : rd_rgb(20, 62, 160);
    uint16_t edge = pal->dark ? rd_rgb(10, 12, 18) : rd_rgb(255, 255, 255);
    long area2 = 0;
    for (int i = 0; i < 4; i++) {
        int j = (i + 1) & 3;
        area2 += (long)gx[i] * gy[j] - (long)gx[j] * gy[i];
    }
    for (int i = 0; i < 4; i++) {
        int j = (i + 1) & 3;
        int qx[4] = {gx[i], gx[j], tx[j], tx[i]};
        int qy[4] = {gy[i], gy[j], ty[j], ty[i]};
        long qa = 0;
        for (int q = 0; q < 4; q++) {
            int p = (q + 1) & 3;
            qa += (long)qx[q] * qy[p] - (long)qx[p] * qy[q];
        }
        if ((qa > 0) == (area2 > 0) && qa != 0) {
            fill_poly(qx, qy, 4, side);
        }
    }
    fill_poly(tx, ty, 4, body);
    for (int i = 0; i < 4; i++) {
        int j = (i + 1) & 3;
        rd_line(tx[i], ty[i], tx[j], ty[j], 2, edge);
    }
}

/* 第三人称的车标：按真实尺寸（米）贴地的立体箭头 */
void rd_player(const map_view_t *v)
{
    static const float base[4][2] = {{0.0f, 1.7f}, {0.95f, -0.9f}, {0.0f, -0.35f}, {-0.95f, -0.9f}};
    float a = v->arrow_deg * (float)M_PI / 180.0f;
    float c = cosf(a);
    float s = sinf(a);
    float fx[4], fy[4];
    for (int i = 0; i < 4; i++) {
        float x = base[i][0] * cam.inv;
        float y = base[i][1] * cam.inv;
        fx[i] = x * c + y * s;
        fy[i] = -x * s + y * c;
    }
    arrow_3d(fx, fy, 0.35f * cam.inv, 0.3f * cam.inv);
}

/* 2.5D 的车标：尺寸按屏幕像素定（和平面箭头一样大），倾斜越多越显出厚度和影子 */
void rd_arrow_25d(const map_view_t *v)
{
    static const float base[4][2] = {{0, 15}, {11, -12}, {0, -6}, {-11, -12}};
    float a = v->arrow_deg * (float)M_PI / 180.0f;
    float c = cosf(a);
    float s = sinf(a);
    float fx[4], fy[4];
    for (int i = 0; i < 4; i++) {
        float x = base[i][0];
        float y = base[i][1];
        fx[i] = x * c + y * s;
        fy[i] = -x * s + y * c;
    }
    arrow_3d(fx, fy, 3.0f + 4.0f * cam.tilt, 1.0f + 3.0f * cam.tilt);
}

/* 天气小图标，约 14 像素见方 */
void rd_wx_icon(int cx, int cy, uint8_t kind)
{
    uint16_t sun = RGB(255, 196, 40);
    uint16_t cloud = RGB(214, 220, 230);
    uint16_t dark = RGB(150, 158, 172);
    uint16_t drop = RGB(90, 170, 255);
    switch (kind) {
    case 1: /* 晴 */
        for (int i = 0; i < 8; i++) {
            float ang = (float)i * (float)M_PI / 4.0f;
            rd_line(cx + (int)lroundf(cosf(ang) * 5.0f), cy + (int)lroundf(sinf(ang) * 5.0f),
                    cx + (int)lroundf(cosf(ang) * 7.0f), cy + (int)lroundf(sinf(ang) * 7.0f), 1, sun);
        }
        rd_disk(cx, cy, 3, sun);
        return;
    case 2: /* 多云：太阳躲在云后 */
        rd_disk(cx + 3, cy - 3, 4, sun);
        break;
    case 4: /* 雾 */
        for (int i = -1; i <= 1; i++) {
            rd_rect(cx - 6, cy + i * 4, 12, 2, dark);
        }
        return;
    default:
        break;
    }
    uint16_t c = (kind == 3 || kind >= 5) ? dark : cloud;
    rd_disk(cx - 3, cy, 3, c);
    rd_disk(cx + 1, cy - 2, 4, c);
    rd_disk(cx + 4, cy + 1, 3, c);
    rd_rect(cx - 4, cy + 1, 9, 3, c);
    if (kind >= 5 && kind <= 7) {
        int n = kind - 3; /* 小雨 2 道，大雨 4 道 */
        for (int i = 0; i < n; i++) {
            int x = cx - 4 + i * 8 / (n > 1 ? n - 1 : 1);
            rd_line(x, cy + 5, x - 1, cy + 8, 1, drop);
        }
    } else if (kind == 8) {
        int bx[4] = {cx, cx - 3, cx, cx - 2};
        int by[4] = {cy + 4, cy + 7, cy + 7, cy + 10};
        for (int i = 0; i < 3; i++) {
            rd_line(bx[i], by[i], bx[i + 1], by[i + 1], 1, sun);
        }
    } else if (kind == 9) {
        rd_disk(cx - 3, cy + 7, 1, RGB(255, 255, 255));
        rd_disk(cx + 1, cy + 8, 1, RGB(255, 255, 255));
        rd_disk(cx + 4, cy + 6, 1, RGB(255, 255, 255));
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

    /* 第三人称时图标立在离地几米的杆子上，远处的也要显示 */
    float lift = 2.6f * cam.chase;
    float kmin_icon = 0.4f + (cam.d / cam.inv / 220.0f - 0.4f) * cam.chase;
    float kmin_name = 0.4f + (cam.d / cam.inv / 120.0f - 0.4f) * cam.chase;
    float kmin_label = 0.55f + (cam.d / cam.inv / 300.0f - 0.55f) * cam.chase;
    uint16_t stalk = pal->dark ? rd_rgb(200, 206, 216) : rd_rgb(90, 96, 108);

    /* 浮层是半透明的，图标叠在下面也看得见，所以图标不做避让；低优先级先画，重要的盖在上面 */
    for (int prio = 3; prio >= 0; prio--) {
        for (int i = 0; i < g->npoi && placed < MAX_ICONS; i++) {
            const vec_poi_t *p = &g->pois[i];
            if (poi_prio(p, v->mpp) != prio) {
                continue;
            }
            int x;
            int y;
            RoadPlane plane((p->flags & 1) || p->type == POI_LIGHT || p->type == POI_CAMERA || p->type == POI_LIMIT);
            float k = world_to_screen_z((float)p->e, (float)p->n, lift, &x, &y);
            if (k < kmin_icon) {
                continue;
            }
            if (x < -8 || x > VIEW_W + 8 || y < -8 || y > VIEW_H + 8) {
                continue;
            }
            int gx;
            int gy;
            if (cam.chase > 0.5f && world_to_screen((float)p->e, (float)p->n, &gx, &gy) > 0.0f && gy - y > 10) {
                rd_line(gx, gy, x, y, 1, stalk);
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
            RoadPlane plane((p->flags & 1) || p->type == POI_LIGHT || p->type == POI_CAMERA || p->type == POI_LIMIT);
            float k = world_to_screen_z((float)p->e, (float)p->n, lift, &x, &y);
            if (k < kmin_name) {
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
        if (world_to_screen((float)l->e, (float)l->n, &x, &y) < kmin_label) {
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
    turn_ok = false;
    sign_ok = false;
    sign_dir_ok = false;
    rd_fill(pal->ground);
    if (g == NULL || !g->ok || px_x == NULL) {
        return;
    }
    project_all(g, v);
    draw_sky();
    draw_terrain();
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
    bool chase = cam.chase > 0.5f;
    draw_areas(g, CLS_GRASS, pal->park, pal->park, false, 0);
    draw_areas(g, CLS_PARK, pal->park, pal->park, !pal->dark && v->mpp < 2.5f && !chase, pal->tree);
    draw_areas(g, CLS_WOOD, blend(pal->park, pal->tree, 110), blend(pal->park, pal->tree, 110),
               !pal->dark && v->mpp < 2.5f && !chase, pal->tree);
    draw_areas(g, CLS_WATER, pal->water, chase ? blend(pal->water, pal->ground, 110) : pal->water, false, 0);
    bool buildings_3d = cam.tilted && v->mpp < 3.2f;
    if (v->mpp < 3.2f && !buildings_3d) {
        draw_areas(g, CLS_BUILDING, pal->building, v->mpp < 1.8f ? pal->building_edge : pal->building, false, 0);
    }
    draw_dashed(g, CLS_RAIL, 3, pal->rail, pal->ground);
    if (cam.chase > 0.0f) {
        /* 第三人称：路面按真实宽度（米）画，带路肩和中线 */
        /* 小河、水渠按 8 米画，岸边压一道深色 */
        draw_roads_world(g, CLS_STREAM, 9.5f, w_stream + 1, blend(pal->stream, pal->ground, 110));
        draw_roads_world(g, CLS_STREAM, 8.0f, w_stream, pal->stream);
        draw_roads_world(g, CLS_PATH, 1.6f, 1, pal->path);
        draw_roads_world(g, CLS_MINOR, 4.0f, w_minor + 2, pal->minor_case);
        draw_roads_world(g, CLS_STREET, 6.8f, w_street + 2, pal->street_case);
        draw_roads_world(g, CLS_MAJOR, 10.0f, w_major + 2, pal->major_case);
        draw_roads_world(g, CLS_HIGHWAY, 13.0f, w_hw + 2, pal->highway_case);
        draw_roads_world(g, CLS_MINOR, 3.4f, w_minor, pal->minor);
        draw_roads_world(g, CLS_STREET, 6.0f, w_street, pal->street);
        draw_roads_world(g, CLS_MAJOR, 9.0f, w_major, pal->major);
        draw_roads_world(g, CLS_HIGHWAY, 12.0f, w_hw, pal->highway);
        draw_roads_world(g, CLS_CYCLE, 2.0f, w_minor > 2 ? w_minor : 2, pal->cycle);
        uint16_t mark = pal->dark ? rd_rgb(150, 150, 140) : rd_rgb(255, 255, 255);
        draw_lane_marks(g, CLS_STREET, pal->street_case);
        draw_lane_marks(g, CLS_MAJOR, mark);
        draw_lane_marks(g, CLS_HIGHWAY, mark);
    } else {
        draw_lines(g, CLS_STREAM, w_stream, pal->stream);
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
    }
    /* 第三人称的楼放在雾之后，不然地平线那一层雾会把楼洗掉 */
    if (buildings_3d && cam.chase <= 0.35f) {
        draw_buildings_3d(g, v);
    }
    draw_haze();
    if (buildings_3d && cam.chase > 0.35f) {
        draw_buildings_3d(g, v);
    }
    // Keep route, moving chevrons and turn signs together under the rider.
    float eye_e = cam.east, eye_n = cam.north;
    if (lane_shift != 0.0f) {
        cam.east = v->east;
        cam.north = v->north;
        for (int r = 0; r < g->nroad; ++r) {
            const vec_road_t &road = g->roads[r];
            if (!route_cls(road.cls)) continue;
            for (int k = 0; k < road.n; ++k) fl_x[road.begin + k] += lane_shift * cam.inv;
        }
    }
    draw_route(g, v, w_route);
    draw_turn_sign(v);
    cam.east = eye_e;
    cam.north = eye_n;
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
    case 1:
        p[0] = {0, 0.95f};
        p[1] = {0, -0.30f};
        n = 2;
        tip = {0, -0.95f};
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

void rd_tri(int x0, int y0, int x1, int y1, int x2, int y2, uint16_t c)
{
    fill_tri(x0, y0, x1, y1, x2, y2, c);
}

void rd_letter(int x, int y, char ch, int scale, uint16_t c)
{
    static const uint8_t kN[5] = {5, 7, 7, 7, 5};
    static const uint8_t kE[5] = {7, 4, 6, 4, 7};
    static const uint8_t kS[5] = {7, 4, 7, 1, 7};
    static const uint8_t kW[5] = {5, 5, 7, 7, 5};
    const uint8_t *rows = ch == 'N' ? kN : (ch == 'E' ? kE : (ch == 'S' ? kS : (ch == 'W' ? kW : NULL)));
    if (rows == NULL) {
        return;
    }
    for (int r = 0; r < 5; r++) {
        for (int col = 0; col < 3; col++) {
            if (rows[r] & (4 >> col)) {
                rd_rect(x + col * scale, y + r * scale, scale, scale, c);
            }
        }
    }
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
