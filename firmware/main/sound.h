#pragma once
/*
 * Approval chime through the StopWatch's ES8311 codec and speaker amp, played
 * by its own low-priority task so callers never block.
 */
#include <stdbool.h>

/* Once, after board_init(). On any failure it logs and disables sound. */
void sound_init(void);
/* Short two-note chime; danger gives an urgent triple beep. Returns at once. */
void sound_play_approval(bool danger);
/* Runtime mute. */
void sound_set_enabled(bool on);
/* Codec output volume 0-100, used from the next chime on. */
void sound_set_volume(int pct);
