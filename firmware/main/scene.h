#pragma once
/* Pixel-art scenes with the orange Claude critter: a side-scrolling meadow
 * while Claude works, and a little home where it rests in between. Drawn at
 * SCENE_LW x SCENE_LH and scaled by SCENE_SCALE into an RGB565 buffer. */
#include <stdbool.h>
#include <stdint.h>

#define SCENE_LW 80
#define SCENE_LH 40
#define SCENE_SCALE 4
#define SCENE_W (SCENE_LW * SCENE_SCALE)
#define SCENE_H (SCENE_LH * SCENE_SCALE)

typedef enum {
    SCENE_RUN,        /* running across the meadow (tool calls) */
    SCENE_THINK,      /* strolling with a thought bubble */
    SCENE_ASK,        /* stopped, facing you, "?" (danger: red "!") */
    SCENE_ALERT,      /* stopped, facing you, "!" */
    SCENE_HOME_HAPPY, /* just got home: hopping */
    SCENE_HOME_REST,  /* resting on the cushion, Zzz */
    SCENE_HOME_DARK,  /* PC not connected: lights off, asleep */
} scene_mode_t;

/* out: SCENE_W * SCENE_H native RGB565 pixels.
 * t: seconds since boot; mode_t: seconds in this mode; hour: local 0-23. */
void scene_render(uint16_t *out, scene_mode_t mode, float t, float mode_t, bool danger, int hour);
