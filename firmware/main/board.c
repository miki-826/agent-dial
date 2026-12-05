/*
 * M5Stack StopWatch hardware. Register values, pins and the init order are
 * the Muse Gadget SDK's (components/muse/boards/board_m5stack_stopwatch.c,
 * Copyright (c) Meta Platforms, Inc. and affiliates, Apache-2.0), cut down to
 * what this firmware uses (audio lives in sound.c): no IMU, no light sleep.
 */
#include "board.h"

#include <string.h>

#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "driver/spi_master.h"
#include "esp_check.h"
#include "esp_heap_caps.h"
#include "esp_lcd_co5300.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

static const char *TAG = "board";

#define LCD_GAP_X 6                /* the 466 columns in the controller's 480 */
#define LCD_HOST SPI2_HOST
#define LCD_CS GPIO_NUM_39
#define LCD_SCLK GPIO_NUM_40
#define LCD_D0 GPIO_NUM_41
#define LCD_D1 GPIO_NUM_42
#define LCD_D2 GPIO_NUM_46
#define LCD_D3 GPIO_NUM_45
#define DRAW_LINES 40
#define MAX_TRANSFER (BOARD_RES * 20 * 2)

#define I2C_SDA GPIO_NUM_47
#define I2C_SCL GPIO_NUM_48
#define KEY_RIGHT_GPIO GPIO_NUM_1  /* KEYB, blue, upper right */
#define KEY_LEFT_GPIO GPIO_NUM_2   /* KEYA, yellow, upper left */

#define TP_ADDR 0x15
#define TP_REG_POINTS 0x02
#define TP_REG_NO_AUTO_SLEEP 0xFE

#define PMIC_ADDR 0x6E
#define PMIC_PWR_CFG 0x06
#define PMIC_PWR_LED (1 << 4)
#define PMIC_PWR_5V_OUT 0x08
#define PMIC_I2C_CFG 0x09
#define PMIC_WDT 0x0A
#define PMIC_BTN_CFG1 0x49
#define PMIC_SINGLE_RESET_DISABLE (1 << 0)
#define PMIC_LONG_DELAY_MASK 0x18
#define PMIC_LONG_DELAY_4S 0x18

#define IOE_ADDR 0x4F
#define IOE_MODE 0x03
#define IOE_OUT 0x05
#define IOE_OD 0x13
#define IOE_PWM1_DUTY 0x1B
#define IOE_I2C_CFG 0x23
#define IOE_PWM_FREQ 0x25
#define IOE_PIN(n) ((uint16_t)(1u << ((n) - 1)))
#define IOE_AUDIO IOE_PIN(3)
#define IOE_TP_RST IOE_PIN(4)
#define IOE_LCD_RST IOE_PIN(5)
#define IOE_L3B IOE_PIN(8)
#define IOE_MOTOR IOE_PIN(9)
#define IOE_SPK IOE_PIN(10)
#define IOE_OUTPUTS (IOE_AUDIO | IOE_TP_RST | IOE_LCD_RST | IOE_L3B | IOE_MOTOR | IOE_SPK)
#define MOTOR_PWM_HZ 5000
#define MOTOR_DUTY (0x0FFF * 85 / 100)
#define MOTOR_PWM_ON 0x8000

static i2c_master_bus_handle_t s_i2c;
static i2c_master_dev_handle_t s_pmic, s_ioe, s_tp;
static SemaphoreHandle_t s_i2c_lock;
static esp_lcd_panel_io_handle_t s_io;
static esp_lcd_panel_handle_t s_panel;
static lv_display_t *s_disp;
static QueueHandle_t s_vib_q;

typedef struct {
    uint16_t steps[8];
    int n;
} vib_t;

/* Both chips are microcontrollers that now and then miss a transfer: retry. */
static esp_err_t reg_read(i2c_master_dev_handle_t dev, uint8_t reg, uint8_t *buf, size_t n)
{
    esp_err_t err = ESP_FAIL;
    xSemaphoreTake(s_i2c_lock, portMAX_DELAY);
    for (int i = 0; i < 3 && err != ESP_OK; i++) {
        err = i2c_master_transmit_receive(dev, &reg, 1, buf, n, 50);
        if (err != ESP_OK && i < 2) vTaskDelay(pdMS_TO_TICKS(10));
    }
    xSemaphoreGive(s_i2c_lock);
    return err;
}

static esp_err_t reg_write(i2c_master_dev_handle_t dev, uint8_t reg, const uint8_t *val, size_t n)
{
    uint8_t buf[3] = { reg };
    if (n > 2) return ESP_ERR_INVALID_ARG;
    memcpy(buf + 1, val, n);
    esp_err_t err = ESP_FAIL;
    xSemaphoreTake(s_i2c_lock, portMAX_DELAY);
    for (int i = 0; i < 3 && err != ESP_OK; i++) {
        err = i2c_master_transmit(dev, buf, n + 1, 50);
        if (err != ESP_OK && i < 2) vTaskDelay(pdMS_TO_TICKS(10));
    }
    xSemaphoreGive(s_i2c_lock);
    return err;
}

static esp_err_t pmic_update(uint8_t reg, uint8_t mask, uint8_t bits)
{
    uint8_t v;
    ESP_RETURN_ON_ERROR(reg_read(s_pmic, reg, &v, 1), TAG, "pmic read %02x", reg);
    uint8_t want = (v & ~mask) | (bits & mask);
    return want == v ? ESP_OK : reg_write(s_pmic, reg, &want, 1);
}

static esp_err_t ioe_update(uint8_t reg, uint16_t mask, uint16_t bits)
{
    uint8_t b[2];
    ESP_RETURN_ON_ERROR(reg_read(s_ioe, reg, b, 2), TAG, "ioe read %02x", reg);
    uint16_t v = b[0] | b[1] << 8;
    uint16_t want = (v & ~mask) | (bits & mask);
    if (want == v) return ESP_OK;
    b[0] = want & 0xFF;
    b[1] = want >> 8;
    return reg_write(s_ioe, reg, b, 2);
}

static esp_err_t ioe_set(uint16_t pins, bool high)
{
    return ioe_update(IOE_OUT, pins, high ? pins : 0);
}

static esp_err_t add_device(uint8_t addr, uint32_t hz, i2c_master_dev_handle_t *dev)
{
    const i2c_device_config_t cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = addr,
        .scl_speed_hz = hz,
    };
    return i2c_master_bus_add_device(s_i2c, &cfg, dev);
}

/* For the audio module: the shared I2C bus and a push-pull expander output (IO1..IO16). */
i2c_master_bus_handle_t board_i2c_bus(void)
{
    return s_i2c;
}

esp_err_t board_ioe_set(int pin, bool high)
{
    ESP_RETURN_ON_FALSE(s_ioe && pin >= 1 && pin <= 16, ESP_ERR_INVALID_ARG, TAG, "ioe pin");
    return ioe_set(IOE_PIN(pin), high);
}

/* ---- vibration ---- */

static void motor(bool on)
{
    uint16_t duty = on ? MOTOR_PWM_ON | MOTOR_DUTY : 0;
    reg_write(s_ioe, IOE_PWM1_DUTY, (uint8_t[]){ duty & 0xFF, duty >> 8 }, 2);
}

static void vib_task(void *arg)
{
    (void)arg;
    reg_write(s_ioe, IOE_PWM_FREQ, (uint8_t[]){ MOTOR_PWM_HZ & 0xFF, MOTOR_PWM_HZ >> 8 }, 2);
    vib_t v;
    for (;;) {
        if (xQueueReceive(s_vib_q, &v, portMAX_DELAY) != pdTRUE) continue;
    play:
        for (int i = 0; i < v.n; i++) {
            motor(i % 2 == 0);
            /* A new pattern replaces this one at once. */
            if (xQueueReceive(s_vib_q, &v, pdMS_TO_TICKS(v.steps[i])) == pdTRUE) {
                goto play;
            }
        }
        motor(false);
    }
}

void board_vibrate(const uint16_t *steps, int n)
{
    if (!s_vib_q || n <= 0) return;
    vib_t v = { .n = n > 8 ? 8 : n };
    for (int i = 0; i < v.n; i++) {
        v.steps[i] = steps[i] > 2000 ? 2000 : steps[i];
    }
    xQueueOverwrite(s_vib_q, &v);
}

/* ---- keys ---- */

bool board_key_left(void)
{
    return gpio_get_level(KEY_LEFT_GPIO) == 0;
}

bool board_key_right(void)
{
    return gpio_get_level(KEY_RIGHT_GPIO) == 0;
}

esp_err_t board_init(void)
{
    s_i2c_lock = xSemaphoreCreateMutex();
    ESP_RETURN_ON_FALSE(s_i2c_lock, ESP_ERR_NO_MEM, TAG, "lock");
    const i2c_master_bus_config_t i2c_cfg = {
        .i2c_port = I2C_NUM_0,
        .sda_io_num = I2C_SDA,
        .scl_io_num = I2C_SCL,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };
    ESP_RETURN_ON_ERROR(i2c_new_master_bus(&i2c_cfg, &s_i2c), TAG, "i2c");
    ESP_RETURN_ON_ERROR(add_device(PMIC_ADDR, 100000, &s_pmic), TAG, "pmic");
    ESP_RETURN_ON_ERROR(add_device(IOE_ADDR, 100000, &s_ioe), TAG, "ioe");
    ESP_RETURN_ON_ERROR(add_device(TP_ADDR, 400000, &s_tp), TAG, "touch");

    /* As Muse and M5GFX do on every boot: the power chip's I2C sleep and
     * watchdog off, the Grove 5 V boost off, single-click reset off and the
     * long-press power-off at 4 s. Charging settings are left as they are. */
    ESP_RETURN_ON_ERROR(reg_write(s_pmic, PMIC_I2C_CFG, (uint8_t[]){ 0 }, 1), TAG, "pmic i2c sleep off");
    ESP_RETURN_ON_ERROR(reg_write(s_pmic, PMIC_WDT, (uint8_t[]){ 0 }, 1), TAG, "pmic watchdog off");
    ESP_RETURN_ON_ERROR(pmic_update(PMIC_PWR_CFG, PMIC_PWR_5V_OUT | PMIC_PWR_LED, PMIC_PWR_LED), TAG, "pmic power");
    ESP_RETURN_ON_ERROR(pmic_update(PMIC_BTN_CFG1, PMIC_SINGLE_RESET_DISABLE | PMIC_LONG_DELAY_MASK,
                                    PMIC_SINGLE_RESET_DISABLE | PMIC_LONG_DELAY_4S), TAG, "power key");

    /* Motor and amp off, the panel rail on, then reset panel and touch. */
    ESP_RETURN_ON_ERROR(reg_write(s_ioe, IOE_I2C_CFG, (uint8_t[]){ 0 }, 1), TAG, "ioe i2c sleep off");
    ESP_RETURN_ON_ERROR(reg_write(s_ioe, IOE_PWM1_DUTY, (uint8_t[]){ 0, 0 }, 2), TAG, "motor off");
    ESP_RETURN_ON_ERROR(ioe_update(IOE_OD, IOE_OUTPUTS, 0), TAG, "ioe push-pull");
    ESP_RETURN_ON_ERROR(ioe_update(IOE_OUT, IOE_OUTPUTS, IOE_TP_RST | IOE_LCD_RST | IOE_L3B), TAG, "ioe levels");
    ESP_RETURN_ON_ERROR(ioe_update(IOE_MODE, IOE_OUTPUTS, IOE_OUTPUTS), TAG, "ioe outputs");
    vTaskDelay(pdMS_TO_TICKS(10));
    ESP_RETURN_ON_ERROR(ioe_set(IOE_TP_RST | IOE_LCD_RST, false), TAG, "panel reset");
    vTaskDelay(pdMS_TO_TICKS(10));
    ESP_RETURN_ON_ERROR(ioe_set(IOE_TP_RST | IOE_LCD_RST, true), TAG, "panel reset");
    vTaskDelay(pdMS_TO_TICKS(120));
    if (reg_write(s_tp, TP_REG_NO_AUTO_SLEEP, (uint8_t[]){ 0x01 }, 1) != ESP_OK) {
        ESP_LOGW(TAG, "touch not answering");
    }

    const gpio_config_t keys = {
        .pin_bit_mask = (1ULL << KEY_LEFT_GPIO) | (1ULL << KEY_RIGHT_GPIO),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
    };
    ESP_RETURN_ON_ERROR(gpio_config(&keys), TAG, "keys");

    s_vib_q = xQueueCreate(1, sizeof(vib_t));
    if (!s_vib_q || xTaskCreatePinnedToCore(vib_task, "vib", 3072, NULL, 3, NULL, 0) != pdPASS) {
        ESP_LOGW(TAG, "no vibration");
    }
    return ESP_OK;
}

/* ---- display ---- */

static const co5300_lcd_init_cmd_t s_lcd_init[] = {
    { 0x11, NULL, 0, 150 },                     /* sleep out */
    { 0xC4, (uint8_t[]){ 0x80 }, 1, 0 },
    { 0x53, (uint8_t[]){ 0x20 }, 1, 0 },        /* brightness control on */
};

static void lcd_cmd(uint8_t cmd, const void *param, size_t n)
{
    esp_lcd_panel_io_tx_param(s_io, (0x02 << 24) | (cmd << 8), param, n);
}

void board_set_brightness(uint8_t level)
{
    if (s_io) lcd_cmd(0x51, &level, 1);
}

static bool on_trans_done(esp_lcd_panel_io_handle_t io, esp_lcd_panel_io_event_data_t *ev, void *ctx)
{
    (void)io;
    (void)ev;
    (void)ctx;
    if (s_disp) lv_display_flush_ready(s_disp);
    return false;
}

static void flush_cb(lv_display_t *disp, const lv_area_t *a, uint8_t *px)
{
    (void)disp;
    lv_draw_sw_rgb565_swap(px, lv_area_get_size(a));
    esp_lcd_panel_draw_bitmap(s_panel, a->x1, a->y1, a->x2 + 1, a->y2 + 1, px);
}

/* The CO5300 needs even-aligned update windows. */
static void round_area(lv_event_t *e)
{
    lv_area_t *a = lv_event_get_param(e);
    a->x1 &= ~1;
    a->y1 &= ~1;
    a->x2 |= 1;
    a->y2 |= 1;
}

static void tp_read(lv_indev_t *indev, lv_indev_data_t *data)
{
    (void)indev;
    uint8_t b[5];
    if (reg_read(s_tp, TP_REG_POINTS, b, sizeof(b)) != ESP_OK || (b[0] & 0x0F) == 0) {
        data->state = LV_INDEV_STATE_RELEASED;
        return;
    }
    int x = (b[1] & 0x0F) << 8 | b[2];
    int y = (b[3] & 0x0F) << 8 | b[4];
    data->point.x = x < BOARD_RES ? x : BOARD_RES - 1;
    data->point.y = y < BOARD_RES ? y : BOARD_RES - 1;
    data->state = LV_INDEV_STATE_PRESSED;
}

lv_display_t *board_display_start(void)
{
    const spi_bus_config_t bus = CO5300_PANEL_BUS_QSPI_CONFIG(LCD_SCLK, LCD_D0, LCD_D1, LCD_D2, LCD_D3, MAX_TRANSFER);
    ESP_ERROR_CHECK(spi_bus_initialize(LCD_HOST, &bus, SPI_DMA_CH_AUTO));
    const esp_lcd_panel_io_spi_config_t io_cfg = CO5300_PANEL_IO_QSPI_CONFIG(LCD_CS, on_trans_done, NULL);
    ESP_ERROR_CHECK(esp_lcd_new_panel_io_spi(LCD_HOST, &io_cfg, &s_io));
    co5300_vendor_config_t vendor_cfg = {
        .init_cmds = s_lcd_init,
        .init_cmds_size = sizeof(s_lcd_init) / sizeof(s_lcd_init[0]),
        .flags.use_qspi_interface = 1,
    };
    const esp_lcd_panel_dev_config_t panel_cfg = {
        .reset_gpio_num = GPIO_NUM_NC,          /* the expander's IO5, pulsed in board_init() */
        .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB,
        .bits_per_pixel = 16,
        .vendor_config = &vendor_cfg,
    };
    ESP_ERROR_CHECK(esp_lcd_new_panel_co5300(s_io, &panel_cfg, &s_panel));
    esp_lcd_panel_set_gap(s_panel, LCD_GAP_X, 0);
    esp_lcd_panel_reset(s_panel);
    esp_lcd_panel_init(s_panel);

    /* Black over the panel's random memory before it's switched on. */
    size_t black_bytes = BOARD_RES * 8 * 2;
    uint8_t *black = heap_caps_calloc(1, black_bytes, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    if (black) {
        for (int y = 0; y < BOARD_RES; y += 8) {
            esp_lcd_panel_draw_bitmap(s_panel, 0, y, BOARD_RES, y + 8 < BOARD_RES ? y + 8 : BOARD_RES, black);
        }
    }
    uint8_t level = 0xA0;
    lcd_cmd(0x51, &level, 1);                   /* waits for the queued draws */
    esp_lcd_panel_disp_on_off(s_panel, true);
    free(black);

    size_t buf_bytes = BOARD_RES * DRAW_LINES * 2;
    void *b1 = heap_caps_malloc(buf_bytes, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    void *b2 = heap_caps_malloc(buf_bytes, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    assert(b1 && b2);
    s_disp = lv_display_create(BOARD_RES, BOARD_RES);
    lv_display_set_color_format(s_disp, LV_COLOR_FORMAT_RGB565);
    lv_display_set_buffers(s_disp, b1, b2, buf_bytes, LV_DISPLAY_RENDER_MODE_PARTIAL);
    lv_display_set_flush_cb(s_disp, flush_cb);
    lv_display_add_event_cb(s_disp, round_area, LV_EVENT_INVALIDATE_AREA, NULL);

    lv_indev_t *touch = lv_indev_create();
    lv_indev_set_type(touch, LV_INDEV_TYPE_POINTER);
    lv_indev_set_display(touch, s_disp);
    lv_indev_set_read_cb(touch, tp_read);
    return s_disp;
}
