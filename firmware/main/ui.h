#pragma once
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"

/* Builds the screen; call with LVGL initialised and the display started. */
void ui_start(QueueHandle_t msgs);
