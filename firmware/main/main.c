/* claude-watch: Claude Code companion for the M5Stack StopWatch (SPEC.md). */
#include "board.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lvgl.h"
#include "protocol.h"
#include "sound.h"
#include "ui.h"

static const char *TAG = "main";

static uint32_t tick_ms(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000);
}

static void lvgl_task(void *arg)
{
    (void)arg;
    lv_init();
    lv_tick_set_cb(tick_ms);
    board_display_start();
    ui_start((QueueHandle_t)arg);
    for (;;) {
        uint32_t wait = lv_timer_handler();
        vTaskDelay(pdMS_TO_TICKS(wait < 5 ? 5 : wait > 30 ? 30 : wait));
    }
}

void app_main(void)
{
    ESP_ERROR_CHECK(board_init());
    sound_init();
    QueueHandle_t q = proto_start();
    ESP_LOGI(TAG, "starting UI");
    xTaskCreatePinnedToCore(lvgl_task, "lvgl", 12 * 1024, q, 4, NULL, 1);
}
