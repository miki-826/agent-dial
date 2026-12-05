#include "scene.h"

#include <math.h>
#include <string.h>

#define RGB(hex) ((uint16_t)((((hex) >> 19) & 0x1F) << 11 | (((hex) >> 10) & 0x3F) << 5 | (((hex) >> 3) & 0x1F)))

/* Claude orange and friends */
#define C_ORANGE RGB(0xD97757)
#define C_ORANGE_D RGB(0xB25E44)
#define C_EYE RGB(0x1A1414)
#define C_WHITE RGB(0xFFFFFF)

#define HORIZON 58   /* first ground row */
#define FEET 62      /* critter's feet row */
#define CK 2         /* critter drawn at 2x */

static uint16_t s_fb[SCENE_LH][SCENE_LW];

/* ---- primitives ---- */

static inline void px(int x, int y, uint16_t c)
{
    if ((unsigned)x < SCENE_LW && (unsigned)y < SCENE_LH) s_fb[y][x] = c;
}

static void rect(int x, int y, int w, int h, uint16_t c)
{
    for (int j = y; j < y + h; j++)
        for (int i = x; i < x + w; i++) px(i, j, c);
}

static void disc(int cx, int cy, int r, uint16_t c)
{
    for (int j = -r; j <= r; j++)
        for (int i = -r; i <= r; i++)
            if (i * i + j * j <= r * r + r) px(cx + i, cy + j, c);
}

static uint16_t mix(uint32_t a, uint32_t b, int num, int den)
{
    int r = (int)((a >> 16) & 0xFF) + ((int)((b >> 16) & 0xFF) - (int)((a >> 16) & 0xFF)) * num / den;
    int g = (int)((a >> 8) & 0xFF) + ((int)((b >> 8) & 0xFF) - (int)((a >> 8) & 0xFF)) * num / den;
    int bl = (int)(a & 0xFF) + ((int)(b & 0xFF) - (int)(a & 0xFF)) * num / den;
    return RGB(((uint32_t)r << 16) | ((uint32_t)g << 8) | (uint32_t)bl);
}

static uint32_t hash(int v)
{
    uint32_t h = (uint32_t)v * 2654435761u;
    h ^= h >> 15;
    h *= 2246822519u;
    h ^= h >> 13;
    return h;
}

/* 3x5 glyphs, one row per byte (bit 2 = left), drawn at scale k */
static const uint8_t G_Q[5] = { 0x7, 0x1, 0x3, 0x0, 0x2 };   /* ? */
static const uint8_t G_X[5] = { 0x2, 0x2, 0x2, 0x0, 0x2 };   /* ! */
static const uint8_t G_Z[3] = { 0x7, 0x2, 0x7 };             /* z (3x3) */

static void glyph(const uint8_t *rows, int n, int x, int y, int k, uint16_t c)
{
    for (int j = 0; j < n; j++)
        for (int i = 0; i < 3; i++)
            if (rows[j] & (4 >> i)) rect(x + i * k, y + j * k, k, k, c);
}

/* ---- the critter ----
 * Local grid 14 x 9: body 12x7 at (1,0), arms at columns 0 and 13, legs in
 * rows 7-8. Drawn at CK x. (ox, bottom) = left edge, feet row. */

typedef enum { EYES_SIDE, EYES_FRONT, EYES_CLOSED, EYES_HAPPY } eyes_t;
typedef enum { LEGS_STAND, LEGS_RUN_A, LEGS_RUN_B, LEGS_NONE } legs_t;

static int s_ox, s_oy;
static void cp(int x, int y, int w, int h, uint16_t c)
{
    rect(s_ox + x * CK, s_oy + y * CK, w * CK, h * CK, c);
}

static void critter(int ox, int bottom, eyes_t eyes, legs_t legs, bool arms_up)
{
    s_ox = ox;
    s_oy = bottom - (legs == LEGS_NONE ? 7 : 9) * CK;
    cp(1, 0, 12, 7, C_ORANGE);
    cp(1, 6, 12, 1, C_ORANGE_D);   /* a hint of shade underneath */
    if (arms_up) {
        cp(0, -1, 1, 2, C_ORANGE);
        cp(13, -1, 1, 2, C_ORANGE);
    } else {
        cp(0, 3, 1, 2, C_ORANGE);
        cp(13, 3, 1, 2, C_ORANGE);
    }
    switch (eyes) {
    case EYES_SIDE:
        cp(7, 2, 1, 2, C_EYE);
        cp(10, 2, 1, 2, C_EYE);
        break;
    case EYES_FRONT:
        cp(4, 2, 1, 2, C_EYE);
        cp(9, 2, 1, 2, C_EYE);
        break;
    case EYES_CLOSED:
        cp(3, 3, 2, 1, C_EYE);
        cp(9, 3, 2, 1, C_EYE);
        break;
    case EYES_HAPPY:
        cp(3, 3, 1, 1, C_EYE); cp(4, 2, 1, 1, C_EYE); cp(5, 3, 1, 1, C_EYE);
        cp(8, 3, 1, 1, C_EYE); cp(9, 2, 1, 1, C_EYE); cp(10, 3, 1, 1, C_EYE);
        break;
    }
    switch (legs) {
    case LEGS_STAND:
        cp(2, 7, 1, 2, C_ORANGE); cp(4, 7, 1, 2, C_ORANGE);
        cp(9, 7, 1, 2, C_ORANGE); cp(11, 7, 1, 2, C_ORANGE);
        break;
    case LEGS_RUN_A:   /* one pair reaching, the other tucked */
        cp(1, 7, 1, 2, C_ORANGE); cp(8, 7, 1, 2, C_ORANGE);
        cp(4, 7, 1, 1, C_ORANGE); cp(11, 7, 1, 1, C_ORANGE);
        break;
    case LEGS_RUN_B:
        cp(3, 7, 1, 1, C_ORANGE); cp(10, 7, 1, 1, C_ORANGE);
        cp(5, 7, 1, 2, C_ORANGE); cp(12, 7, 1, 2, C_ORANGE);
        break;
    case LEGS_NONE:
        break;
    }
}

/* ---- meadow ---- */

static void meadow(float t, float speed)
{
    /* sky */
    for (int y = 0; y < HORIZON; y++) rect(0, y, SCENE_LW, 1, mix(0x5DB6FF, 0xD2F0FF, y, HORIZON - 1));
    disc(94, 30, 6, RGB(0xFFE07A));
    disc(94, 30, 4, RGB(0xFFF0A8));
    /* clouds drift on their own, a little faster when running */
    float cx = t * (1.5f + speed * 0.05f);
    for (int k = 0; k < 4; k++) {
        int x = 140 - (int)fmodf(cx + k * 41.0f, 164.0f) - 20;
        int y = 12 + (k * 11) % 26;
        rect(x, y, 13, 3, C_WHITE);
        rect(x + 3, y - 2, 7, 2, C_WHITE);
    }
    /* far hills, then a hedge line, each scrolling slower than the ground */
    float hx = t * speed * 0.25f;
    for (int x = 0; x < SCENE_LW; x++) {
        float w = (float)x + hx;
        int h = 7 + (int)(4.0f * sinf(w * 0.09f) + 3.0f * sinf(w * 0.037f + 1.0f));
        rect(x, HORIZON - h, 1, h, RGB(0x8ACB7E));
    }
    float nx = t * speed * 0.55f;
    for (int x = 0; x < SCENE_LW; x++) {
        int w = x + (int)nx;
        int h = 2 + (int)(hash(w / 3) % 3);
        rect(x, HORIZON - h, 1, h, RGB(0x63A85A));
    }
    /* ground: mowing stripes, a dirt path and flowers, at full speed */
    int g = (int)(t * speed);
    for (int y = HORIZON; y < SCENE_LH; y++) {
        for (int x = 0; x < SCENE_LW; x++) {
            int w = x + g;
            bool stripe = ((w + (y - HORIZON) * 2) / 8) % 2;
            uint16_t c = stripe ? RGB(0x5DBA4B) : RGB(0x54AD43);
            if (y == HORIZON && (hash(w) & 3) == 0) c = RGB(0x3E8E34);   /* grass tips */
            s_fb[y][x] = c;
        }
    }
    rect(0, FEET - 2, SCENE_LW, 5, RGB(0xC9A66B));
    for (int x = 0; x < SCENE_LW; x++) {
        int w = x + g;
        uint32_t h = hash(w * 5 + 1);
        if (h % 9 == 0) px(x, FEET - 2 + (int)(h >> 9) % 5, RGB(0xA88550));   /* pebbles */
    }
    for (int x = 0; x < SCENE_LW; x++) {
        int w = x + g;
        uint32_t h = hash(w * 7 + 3);
        int y = FEET + 4 + (int)(h >> 8) % (SCENE_LH - FEET - 6);
        if (h % 19 == 0) px(x, y, RGB(0xFFFFFF));
        else if (h % 23 == 0) px(x, y, RGB(0xFFD54F));
        else if (h % 31 == 0) px(x, y, RGB(0xFF8AB0));
    }
}

/* ---- home ---- */

static void home(int hour, bool dark)
{
    bool night = hour < 6 || hour >= 18 || dark;
    /* wall with soft stripes */
    for (int y = 0; y < HORIZON + 2; y++)
        for (int x = 0; x < SCENE_LW; x++) s_fb[y][x] = (x / 5) % 2 ? RGB(0x4E3858) : RGB(0x47324F);
    rect(0, HORIZON, SCENE_LW, 2, RGB(0x2F2136));   /* skirting */
    /* floor planks */
    for (int y = HORIZON + 2; y < SCENE_LH; y++)
        for (int x = 0; x < SCENE_LW; x++) {
            int row = (y - HORIZON - 2) / 4;
            bool seam = (y - HORIZON - 2) % 4 == 3 || ((x + row * 11) % 22) == 0;
            s_fb[y][x] = seam ? RGB(0x6C4530) : RGB(0x8C5C3C);
        }
    /* window */
    rect(10, 26, 28, 24, RGB(0x2A1E30));
    rect(11, 27, 26, 22, night ? RGB(0x1C2650) : RGB(0x9AD6FF));
    if (night) {
        disc(29, 33, 3, RGB(0xF7EFC0));
        px(15, 30, C_WHITE); px(20, 42, C_WHITE); px(33, 45, C_WHITE); px(14, 45, RGB(0xC8D0FF));
    } else {
        rect(14, 32, 8, 2, C_WHITE);
        rect(16, 31, 4, 1, C_WHITE);
        rect(11, 44, 26, 5, RGB(0x7CC46F));
    }
    rect(23, 27, 1, 22, RGB(0x2A1E30));
    rect(11, 37, 26, 1, RGB(0x2A1E30));
    /* picture frame */
    rect(80, 28, 16, 12, RGB(0xC9A45C));
    rect(81, 29, 14, 5, RGB(0x9AD6FF));
    rect(81, 34, 14, 5, RGB(0x6FB062));
    rect(89, 31, 2, 2, RGB(0xD97757));
    /* plant */
    rect(99, 52, 7, 6, RGB(0xB5653F));
    rect(101, 45, 1, 7, RGB(0x4E9A44));
    rect(104, 44, 1, 8, RGB(0x4E9A44));
    rect(98, 46, 3, 3, RGB(0x6CC05C));
    rect(104, 45, 3, 3, RGB(0x6CC05C));
    rect(101, 42, 3, 3, RGB(0x6CC05C));
    /* cushion */
    rect(36, 60, 46, 6, RGB(0xB94A4A));
    rect(38, 59, 42, 1, RGB(0xD46A64));
    rect(36, 66, 46, 1, RGB(0x8E3636));
}

static void darken(void)
{
    for (int y = 0; y < SCENE_LH; y++)
        for (int x = 0; x < SCENE_LW; x++) s_fb[y][x] = (uint16_t)((s_fb[y][x] >> 1) & 0x7BEF);
}

/* ---- scenes ---- */

void scene_render(uint16_t *out, scene_mode_t mode, float t, float mode_t, bool danger, int hour)
{
    switch (mode) {
    case SCENE_RUN: {
        meadow(t, 26.0f);
        bool b = ((int)(t * 9.0f)) % 2;
        critter(40, FEET - (b ? CK : 0), EYES_SIDE, b ? LEGS_RUN_B : LEGS_RUN_A, false);
        int d = (int)(t * 9.0f) % 3;   /* dust kicked up behind */
        rect(36 - d * 2, FEET - 3, 2, 2, RGB(0xE6DCC0));
        rect(32 - d * 3, FEET - 5, 2, 2, RGB(0xF1EBD8));
        break;
    }
    case SCENE_THINK: {
        meadow(t, 7.0f);
        bool b = ((int)(t * 3.0f)) % 2;
        critter(40, FEET, EYES_SIDE, b ? LEGS_RUN_B : LEGS_RUN_A, false);
        int n = (int)(t * 2.0f) % 4;   /* bubbles pop in one by one */
        if (n >= 1) rect(70, 40, 2, 2, C_WHITE);
        if (n >= 2) rect(74, 35, 3, 3, C_WHITE);
        if (n >= 3) {
            rect(78, 24, 16, 8, C_WHITE);
            rect(80, 22, 12, 12, C_WHITE);
            rect(81, 27, 2, 2, C_EYE); rect(85, 27, 2, 2, C_EYE); rect(89, 27, 2, 2, C_EYE);
        }
        break;
    }
    case SCENE_ASK:
    case SCENE_ALERT: {
        meadow(t, 0.0f);
        int hop = mode_t < 0.6f ? (int)(fabsf(sinf(mode_t * 10.5f)) * 4.0f) : 0;
        critter(44, FEET - hop, EYES_FRONT, LEGS_STAND, false);
        bool on = ((int)(t * 2.5f)) % 2 == 0 || mode_t < 1.0f;
        uint16_t c = danger ? RGB(0xFF3B3B) : RGB(0xFFC530);
        if (on) {
            rect(52, 26, 13, 17, RGB(0x1A1414));
            glyph(mode == SCENE_ASK && !danger ? G_Q : G_X, 5, 55, 29, 2, c);
            rect(57, 43, 3, 2, RGB(0x1A1414));
        }
        break;
    }
    case SCENE_HOME_HAPPY: {
        home(hour, false);
        int hop = (int)(fabsf(sinf(t * 6.0f)) * 6.0f);
        critter(44, FEET - hop, EYES_HAPPY, LEGS_STAND, true);
        int s = (int)(t * 6.0f) % 4;   /* sparkles */
        uint16_t sc = RGB(0xFFE07A);
        if (s == 0 || s == 2) { rect(38, 34, 2, 2, sc); rect(36, 36, 2, 2, sc); rect(40, 36, 2, 2, sc); rect(38, 38, 2, 2, sc); }
        if (s == 1 || s == 3) { rect(78, 30, 2, 2, sc); rect(76, 32, 2, 2, sc); rect(80, 32, 2, 2, sc); rect(78, 34, 2, 2, sc); }
        break;
    }
    case SCENE_HOME_REST:
    case SCENE_HOME_DARK: {
        bool dark = mode == SCENE_HOME_DARK;
        home(hour, dark);
        int breathe = ((int)(t / 1.6f)) % 2;
        critter(45, 60 + breathe, EYES_CLOSED, LEGS_NONE, false);
        for (int k = 0; k < 3; k++) {
            float p = fmodf(t * 0.35f + (float)k / 3.0f, 1.0f);
            if (p > 0.85f) continue;
            glyph(G_Z, 3, 74 + (int)(p * 10.0f), 42 - (int)(p * 20.0f), 2, C_WHITE);
        }
        if (dark) darken();
        break;
    }
    }

    /* scale up */
    for (int y = 0; y < SCENE_LH; y++) {
        uint16_t *row = out + (size_t)y * SCENE_SCALE * SCENE_W;
        for (int x = 0; x < SCENE_LW; x++) {
            uint16_t c = s_fb[y][x];
            for (int k = 0; k < SCENE_SCALE; k++) row[x * SCENE_SCALE + k] = c;
        }
        for (int k = 1; k < SCENE_SCALE; k++) memcpy(row + (size_t)k * SCENE_W, row, SCENE_W * sizeof(uint16_t));
    }
}
