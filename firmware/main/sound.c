/*
 * Approval chime. Codec, rail and amp handling follow the Muse Gadget SDK's
 * components/muse/boards/board_m5stack_stopwatch.c (Apache-2.0, Meta): ES8311
 * over a master I2S channel clocked from MCLK, powered by the expander's IO3
 * (AU_L3B), speaker amp AW8737A on IO10 switched by the codec driver's pa_pin
 * while the speaker is open. Output only; the rail is switched on once and
 * left on (Muse: a quickly cycled rail misfires).
 */
#include "sound.h"

#include <math.h>

#include "board.h"
#include "driver/gpio.h"
#include "driver/i2s_std.h"
#include "esp_check.h"
#include "esp_codec_dev.h"
#include "esp_codec_dev_defaults.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"

static const char *TAG = "sound";

#define I2S_MCLK GPIO_NUM_18
#define I2S_BCLK GPIO_NUM_17
#define I2S_WS GPIO_NUM_15
#define I2S_DOUT GPIO_NUM_21
#define I2S_DIN GPIO_NUM_16        /* unused; parked as the codec's input line */
#define IOE_PIN_AUDIO 3            /* AU_L3B rail */
#define IOE_PIN_SPK 10             /* amp enable (es8311 pa_pin) */
#define CODEC_POWER_UP_MS 10       /* AU_L3B up before the ES8311's setup, as M5Unified waits */

#define RATE 24000
#define CHUNK 240                  /* frames per write, 10 ms */
#define AMPLITUDE 0.8f            /* of full scale; the codec volume is on top */
static int s_volume = 90;          /* esp_codec_dev 0..100, see sound_set_volume */
#define FADE_IN_MS 6
#define FADE_OUT_MS 35
#define LEAD_MS 30                 /* silence around the tones: amp and codec settle, no pop */
#define TAIL_MS 50

static QueueHandle_t s_q;
static esp_codec_dev_handle_t s_spk;
static volatile bool s_enabled = true;
static volatile bool s_ready;
static bool s_pa_high;

/* The codec driver switches the amp through this as the speaker opens and closes. */
static int pa_setup(int16_t gpio, audio_gpio_dir_t dir, audio_gpio_mode_t mode)
{
    (void)gpio;
    (void)dir;
    (void)mode;
    return ESP_CODEC_DEV_OK;
}

static int pa_set(int16_t gpio, bool high)
{
    (void)gpio;
    if (board_ioe_set(IOE_PIN_SPK, high) != ESP_OK) return ESP_CODEC_DEV_WRITE_FAIL;
    s_pa_high = high;
    return ESP_CODEC_DEV_OK;
}

static bool pa_get(int16_t gpio)
{
    (void)gpio;
    return s_pa_high;
}

static const audio_codec_gpio_if_t s_pa_gpio = {
    .setup = pa_setup,
    .set = pa_set,
    .get = pa_get,
};

/* A sine of freq Hz (0 = silence) for ms, with a short fade in and out. */
static void tone(float freq, int ms)
{
    static int16_t buf[CHUNK * 2];   /* stereo; only the sound task writes */
    int total = RATE * ms / 1000;
    int fade_in = RATE * FADE_IN_MS / 1000;
    int fade_out = RATE * FADE_OUT_MS / 1000;
    for (int done = 0; done < total; done += CHUNK) {
        int n = total - done < CHUNK ? total - done : CHUNK;
        for (int i = 0; i < n; i++) {
            int k = done + i;
            float env = 1.0f;
            if (k < fade_in) env = (float)k / fade_in;
            if (total - k < fade_out) env = fminf(env, (float)(total - k) / fade_out);
            int16_t s = freq > 0 ? (int16_t)(sinf(2.0f * (float)M_PI * freq * k / RATE) * env * AMPLITUDE * 32767) : 0;
            buf[2 * i] = s;
            buf[2 * i + 1] = s;
        }
        esp_codec_dev_write(s_spk, buf, n * 2 * sizeof(int16_t));
    }
}

static void play(bool danger)
{
    esp_codec_dev_sample_info_t fs = { .bits_per_sample = 16, .channel = 2, .sample_rate = RATE };
    if (esp_codec_dev_open(s_spk, &fs) != ESP_CODEC_DEV_OK) {
        ESP_LOGW(TAG, "speaker open failed");
        return;
    }
    esp_codec_dev_set_out_vol(s_spk, s_volume);
    tone(0, LEAD_MS);
    if (danger) {
        for (int i = 0; i < 3; i++) {
            tone(988, 90);              /* B5 */
            if (i < 2) tone(0, 70);
        }
    } else {
        tone(659, 100);                 /* E5, then A5 up: ~250 ms */
        tone(880, 150);
    }
    tone(0, TAIL_MS);
    esp_codec_dev_close(s_spk);
}

static void sound_task(void *arg)
{
    (void)arg;
    uint8_t danger;
    for (;;) {
        if (xQueueReceive(s_q, &danger, portMAX_DELAY) == pdTRUE && s_enabled) {
            play(danger);
        }
    }
}

static esp_err_t audio_setup(void)
{
    ESP_RETURN_ON_ERROR(board_ioe_set(IOE_PIN_AUDIO, true), TAG, "audio rail");
    vTaskDelay(pdMS_TO_TICKS(CODEC_POWER_UP_MS));

    i2s_chan_handle_t tx;
    i2s_chan_config_t chan_cfg = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
    chan_cfg.auto_clear = true;
    ESP_RETURN_ON_ERROR(i2s_new_channel(&chan_cfg, &tx, NULL), TAG, "i2s channel");
    const i2s_std_config_t std_cfg = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(RATE),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO),
        .gpio_cfg = {
            .mclk = I2S_MCLK,
            .bclk = I2S_BCLK,
            .ws = I2S_WS,
            .dout = I2S_DOUT,
            .din = I2S_GPIO_UNUSED,
        },
    };
    ESP_RETURN_ON_ERROR(i2s_channel_init_std_mode(tx, &std_cfg), TAG, "i2s tx");
    ESP_RETURN_ON_ERROR(i2s_channel_enable(tx), TAG, "i2s tx on");

    audio_codec_i2s_cfg_t i2s_cfg = { .port = I2S_NUM_0, .tx_handle = tx };
    const audio_codec_data_if_t *data_if = audio_codec_new_i2s_data(&i2s_cfg);
    audio_codec_i2c_cfg_t i2c_cfg = {
        .port = I2C_NUM_0,
        .addr = ES8311_CODEC_DEFAULT_ADDR,
        .bus_handle = board_i2c_bus(),
    };
    const audio_codec_ctrl_if_t *ctrl_if = audio_codec_new_i2c_ctrl(&i2c_cfg);
    ESP_RETURN_ON_FALSE(data_if && ctrl_if, ESP_ERR_NO_MEM, TAG, "codec interfaces");

    es8311_codec_cfg_t es_cfg = {
        .ctrl_if = ctrl_if,
        .gpio_if = &s_pa_gpio,
        .codec_mode = ESP_CODEC_DEV_WORK_MODE_DAC,
        .pa_pin = IOE_PIN_SPK,
        .use_mclk = true,
        .hw_gain = { .pa_voltage = 5.0, .codec_dac_voltage = 3.3 },
    };
    const audio_codec_if_t *codec = es8311_codec_new(&es_cfg);
    ESP_RETURN_ON_FALSE(codec, ESP_FAIL, TAG, "ES8311 not responding");
    esp_codec_dev_cfg_t out_cfg = { .dev_type = ESP_CODEC_DEV_TYPE_OUT, .codec_if = codec, .data_if = data_if };
    s_spk = esp_codec_dev_new(&out_cfg);
    ESP_RETURN_ON_FALSE(s_spk, ESP_FAIL, TAG, "codec device");
    return ESP_OK;
}

void sound_init(void)
{
    s_q = xQueueCreate(4, sizeof(uint8_t));
    esp_err_t err = s_q ? audio_setup() : ESP_ERR_NO_MEM;
    if (err == ESP_OK &&
        xTaskCreatePinnedToCore(sound_task, "sound", 4096, NULL, 2, NULL, 0) != pdPASS) {
        err = ESP_ERR_NO_MEM;
    }
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "sound disabled: %s", esp_err_to_name(err));
        return;
    }
    s_ready = true;
}

void sound_play_approval(bool danger)
{
    if (!s_ready || !s_enabled) return;
    uint8_t d = danger;
    xQueueSend(s_q, &d, 0);
}

void sound_set_enabled(bool on)
{
    s_enabled = on;
}

void sound_set_volume(int pct)
{
    s_volume = pct < 0 ? 0 : pct > 100 ? 100 : pct;
}
