#include "scene.h"

#include <math.h>
#include <string.h>

#define RGB(hex) ((uint16_t)((((hex) >> 19) & 0x1F) << 11 | (((hex) >> 10) & 0x3F) << 5 | (((hex) >> 3) & 0x1F)))

/* Claude orange and friends */
#define C_ORANGE RGB(0xD97757)
#define C_ORANGE_D RGB(0xB25E44)
#define C_EYE RGB(0x1A1414)
#define C_WHITE RGB(0xFFFFFF)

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

/* 3x5 glyphs, one row per byte (bit 2 = left) */
static const uint8_t G_Q[5] = { 0x7, 0x1, 0x3, 0x0, 0x2 };   /* ? */
static const uint8_t G_X[5] = { 0x2, 0x2, 0x2, 0x0, 0x2 };   /* ! */
static const uint8_t G_Z[3] = { 0x7, 0x2, 0x7 };             /* z (3x3) */

static void glyph(const uint8_t *rows, int n, int x, int y, uint16_t c)
{
    for (int j = 0; j < n; j++)
        for (int i = 0; i < 3; i++)
            if (rows[j] & (4 >> i)) px(x + i, y + j, c);
}

/* ---- the critter ----
 * A 12x7 orange body, little arms, four legs. bottom = feet row. */

typedef enum { EYES_SIDE, EYES_FRONT, EYES_CLOSED, EYES_HAPPY } eyes_t;
typedef enum { LEGS_STAND, LEGS_RUN_A, LEGS_RUN_B, LEGS_NONE } legs_t;

static void critter(int bx, int bottom, eyes_t eyes, legs_t legs, bool arms_up)
{
    int by = bottom - (legs == LEGS_NONE ? 7 : 9);
    rect(bx, by, 12, 7, C_ORANGE);
    rect(bx, by + 6, 12, 1, C_ORANGE_D);   /* a hint of shade underneath */
    if (arms_up) {
        rect(bx - 1, by - 1, 1, 2, C_ORANGE);
        rect(bx + 12, by - 1, 1, 2, C_ORANGE);
    } else {
        rect(bx - 1, by + 3, 1, 2, C_ORANGE);
        rect(bx + 12, by + 3, 1, 2, C_ORANGE);
    }
    switch (eyes) {
    case EYES_SIDE:
        rect(bx + 6, by + 2, 1, 2, C_EYE);
        rect(bx + 9, by + 2, 1, 2, C_EYE);
        break;
    case EYES_FRONT:
        rect(bx + 3, by + 2, 1, 2, C_EYE);
        rect(bx + 8, by + 2, 1, 2, C_EYE);
        break;
    case EYES_CLOSED:
        rect(bx + 2, by + 3, 2, 1, C_EYE);
        rect(bx + 8, by + 3, 2, 1, C_EYE);
        break;
    case EYES_HAPPY:
        px(bx + 2, by + 3, C_EYE); px(bx + 3, by + 2, C_EYE); px(bx + 4, by + 3, C_EYE);
        px(bx + 7, by + 3, C_EYE); px(bx + 8, by + 2, C_EYE); px(bx + 9, by + 3, C_EYE);
        break;
    }
    int ly = by + 7;
    switch (legs) {
    case LEGS_STAND:
        for (int i = 0; i < 4; i++) rect(bx + (int[]){ 1, 3, 8, 10 }[i], ly, 1, 2, C_ORANGE);
        break;
    case LEGS_RUN_A:   /* front/back pair reaching, the others tucked */
        rect(bx + 0, ly, 1, 2, C_ORANGE);
        rect(bx + 7, ly, 1, 2, C_ORANGE);
        rect(bx + 3, ly, 1, 1, C_ORANGE);
        rect(bx + 10, ly, 1, 1, C_ORANGE);
        break;
    case LEGS_RUN_B:
        rect(bx + 2, ly, 1, 1, C_ORANGE);
        rect(bx + 9, ly, 1, 1, C_ORANGE);
        rect(bx + 4, ly, 1, 2, C_ORANGE);
        rect(bx + 11, ly, 1, 2, C_ORANGE);
        break;
    case LEGS_NONE:
        break;
    }
}

/* ---- meadow ---- */

static void meadow(float t, float speed)
{
    /* sky */
    for (int y = 0; y < 30; y++) rect(0, y, SCENE_LW, 1, mix(0x6EC1FF, 0xD2F0FF, y, 29));
    disc(66, 7, 4, RGB(0xFFE07A));
    /* clouds drift on their own, a little faster when running */
    float cx = t * (1.5f + speed * 0.05f);
    for (int k = 0; k < 3; k++) {
        int x = 100 - (int)fmodf(cx + k * 37.0f, 120.0f) - 10;
        int y = 4 + k * 5 % 9;
        rect(x, y, 9, 2, C_WHITE);
        rect(x + 2, y - 1, 5, 1, C_WHITE);
    }
    /* far hills */
    float hx = t * speed * 0.25f;
    for (int x = 0; x < SCENE_LW; x++) {
        float w = (float)x + hx;
        int h = 4 + (int)(3.0f * sinf(w * 0.11f) + 2.0f * sinf(w * 0.047f + 1.0f));
        rect(x, 30 - h, 1, h, RGB(0x8ACB7E));
    }
    /* near hedge line */
    float nx = t * speed * 0.55f;
    for (int x = 0; x < SCENE_LW; x++) {
        int w = x + (int)nx;
        int h = 1 + (int)(hash(w / 3) % 3);
        rect(x, 30 - h, 1, h, RGB(0x63A85A));
    }
    /* ground: mowing stripes and flowers scroll at full speed */
    int g = (int)(t * speed);
    for (int y = 30; y < SCENE_LH; y++) {
        for (int x = 0; x < SCENE_LW; x++) {
            int w = x + g;
            bool stripe = ((w + (y - 30) * 2) / 6) % 2;
            uint16_t c = stripe ? RGB(0x5DBA4B) : RGB(0x54AD43);
            if (y == 30 && (hash(w) & 3) == 0) c = RGB(0x3E8E34);   /* grass tips */
            s_fb[y][x] = c;
        }
    }
    for (int x = 0; x < SCENE_LW; x++) {
        int w = x + g;
        uint32_t h = hash(w * 7 + 3);
        if (h % 23 == 0) px(x, 32 + (int)(h >> 8) % 7, RGB(0xFFFFFF));
        else if (h % 29 == 0) px(x, 32 + (int)(h >> 8) % 7, RGB(0xFFD54F));
        else if (h % 37 == 0) px(x, 32 + (int)(h >> 8) % 7, RGB(0xFF8AB0));
    }
}

/* ---- home ---- */

static void home(int hour, bool dark)
{
    bool night = hour < 6 || hour >= 18 || dark;
    /* wall with soft stripes */
    for (int y = 0; y < 30; y++)
        for (int x = 0; x < SCENE_LW; x++) s_fb[y][x] = (x / 4) % 2 ? RGB(0x4E3858) : RGB(0x47324F);
    rect(0, 28, SCENE_LW, 2, RGB(0x2F2136));   /* skirting */
    /* floor planks */
    for (int y = 30; y < SCENE_LH; y++)
        for (int x = 0; x < SCENE_LW; x++) {
            int row = (y - 30) / 3;
            bool seam = (y - 30) % 3 == 2 || ((x + row * 9) % 18) == 0;
            s_fb[y][x] = seam ? RGB(0x6C4530) : RGB(0x8C5C3C);
        }
    /* window */
    rect(5, 5, 20, 16, RGB(0x2A1E30));
    rect(6, 6, 18, 14, night ? RGB(0x1C2650) : RGB(0x9AD6FF));
    if (night) {
        disc(19, 10, 2, RGB(0xF7EFC0));
        px(9, 8, C_WHITE); px(13, 15, C_WHITE); px(22, 17, C_WHITE); px(8, 17, RGB(0xC8D0FF));
    } else {
        rect(8, 9, 6, 2, C_WHITE);
        rect(9, 8, 3, 1, C_WHITE);
        rect(6, 17, 18, 3, RGB(0x7CC46F));
    }
    rect(14, 6, 1, 14, RGB(0x2A1E30));
    rect(6, 12, 18, 1, RGB(0x2A1E30));
    /* picture frame */
    rect(50, 6, 12, 9, RGB(0xC9A45C));
    rect(51, 7, 10, 4, RGB(0x9AD6FF));
    rect(51, 11, 10, 3, RGB(0x6FB062));
    px(58, 8, RGB(0xD97757)); px(59, 8, RGB(0xD97757));
    /* plant */
    rect(71, 24, 5, 4, RGB(0xB5653F));
    rect(72, 19, 1, 5, RGB(0x4E9A44));
    rect(74, 18, 1, 6, RGB(0x4E9A44));
    rect(70, 20, 2, 2, RGB(0x6CC05C));
    rect(75, 19, 2, 2, RGB(0x6CC05C));
    rect(72, 17, 2, 2, RGB(0x6CC05C));
    /* cushion */
    rect(29, 31, 24, 4, RGB(0xB94A4A));
    rect(30, 30, 22, 1, RGB(0xD46A64));
    rect(29, 35, 24, 1, RGB(0x8E3636));
}

static void darken(void)
{
    for (int y = 0; y < SCENE_LH; y++)
        for (int x = 0; x < SCENE_LW; x++) {
            uint16_t c = s_fb[y][x];
            /* halve each channel */
            s_fb[y][x] = (uint16_t)((c >> 1) & 0x7BEF);
        }
}

/* ---- scenes ---- */

void scene_render(uint16_t *out, scene_mode_t mode, float t, float mode_t, bool danger, int hour)
{
    switch (mode) {
    case SCENE_RUN: {
        meadow(t, 26.0f);
        bool b = ((int)(t * 9.0f)) % 2;
        critter(30, 35 - (b ? 1 : 0), EYES_SIDE, b ? LEGS_RUN_B : LEGS_RUN_A, false);
        /* dust kicked up behind */
        int d = (int)(t * 9.0f) % 3;
        px(27 - d, 34, RGB(0xD8C9A3));
        px(25 - d * 2, 33, RGB(0xE6DCC0));
        break;
    }
    case SCENE_THINK: {
        meadow(t, 7.0f);
        bool b = ((int)(t * 3.0f)) % 2;
        critter(30, 35, EYES_SIDE, b ? LEGS_RUN_B : LEGS_RUN_A, false);
        int n = (int)(t * 2.0f) % 4;   /* bubbles pop in one by one */
        if (n >= 1) rect(44, 24, 1, 1, C_WHITE);
        if (n >= 2) rect(46, 21, 2, 2, C_WHITE);
        if (n >= 3) {
            rect(49, 15, 7, 4, C_WHITE);
            rect(50, 14, 5, 6, C_WHITE);
            px(51, 17, C_EYE); px(52, 17, C_EYE); px(53, 17, C_EYE);
        }
        break;
    }
    case SCENE_ASK:
    case SCENE_ALERT: {
        meadow(t, 0.0f);
        int hop = mode_t < 0.6f ? (int)(fabsf(sinf(mode_t * 10.5f)) * 2.0f) : 0;
        critter(34, 35 - hop, EYES_FRONT, LEGS_STAND, false);
        bool on = ((int)(t * 2.5f)) % 2 == 0 || mode_t < 1.0f;
        uint16_t c = danger ? RGB(0xFF3B3B) : RGB(0xFFC530);
        if (on) {
            rect(37, 14, 7, 9, RGB(0x1A1414));
            glyph(mode == SCENE_ASK && !danger ? G_Q : G_X, 5, 39, 16, c);
            px(40, 23, RGB(0x1A1414));
        }
        break;
    }
    case SCENE_HOME_HAPPY: {
        home(hour, false);
        int hop = (int)(fabsf(sinf(t * 6.0f)) * 4.0f);
        critter(34, 35 - hop, EYES_HAPPY, LEGS_STAND, true);
        int s = (int)(t * 6.0f) % 4;   /* sparkles */
        uint16_t sc = RGB(0xFFE07A);
        if (s == 0 || s == 2) { px(30, 20, sc); px(29, 21, sc); px(31, 21, sc); px(30, 22, sc); }
        if (s == 1 || s == 3) { px(50, 18, sc); px(49, 19, sc); px(51, 19, sc); px(50, 20, sc); }
        break;
    }
    case SCENE_HOME_REST:
    case SCENE_HOME_DARK: {
        bool dark = mode == SCENE_HOME_DARK;
        home(hour, dark);
        int breathe = ((int)(t / 1.6f)) % 2;
        critter(35, 31 + breathe, EYES_CLOSED, LEGS_NONE, false);
        for (int k = 0; k < 3; k++) {
            float p = fmodf(t * 0.35f + (float)k / 3.0f, 1.0f);
            if (p > 0.85f) continue;
            glyph(G_Z, 3, 47 + (int)(p * 7.0f), 20 - (int)(p * 16.0f), C_WHITE);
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
