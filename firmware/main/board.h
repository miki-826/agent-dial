#pragma once
/*
 * M5Stack StopWatch hardware: power chip, IO expander, CO5300 AMOLED over
 * QSPI with CST820 touch, two rim keys and the vibration motor.
 * Pins and init sequences follow the Muse Gadget SDK's
 * components/muse/boards/board_m5stack_stopwatch.c (Apache-2.0, Meta).
 */
#include <stdbool.h>
#include <stdint.h>
#include "driver/i2c_master.h"
#include "esp_err.h"
#include "lvgl.h"

#define BOARD_RES 466

esp_err_t board_init(void);
/* Panel, LVGL display and touch input. Call once, after lv_init(). */
lv_display_t *board_display_start(void);
/* 0..255; call from the LVGL task. */
void board_set_brightness(uint8_t level);
/* Plays on/off steps in ms (on, off, on, ...), replacing any pattern playing. */
void board_vibrate(const uint16_t *steps, int n);
/* The shared I2C bus (valid after board_init()). */
i2c_master_bus_handle_t board_i2c_bus(void);
/* Drive an IO-expander output, pin 1..16 (IO3 = audio rail, IO10 = speaker amp; both start low). */
esp_err_t board_ioe_set(int pin, bool high);
bool board_key_left(void);   /* yellow, upper left */
bool board_key_right(void);   /* blue, upper right */
