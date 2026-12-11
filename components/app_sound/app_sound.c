// SPDX-License-Identifier: Apache-2.0
/*
 * Touchdown sound: plays the embedded "TouchDown!!" clip (stadium horn, voice,
 * crowd roar; see tools/gen_sound.py) and pulses the vibration motor.
 * Audio set-up follows the esp-mosaico-bsp examples: speaker-only I2S,
 * 16 kHz mono, 16-bit.
 */
#include "app_sound.h"

#include <stdbool.h>
#include <stdint.h>

#include "bsp/esp_mosaico.h"
#include "esp_codec_dev.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "sdkconfig.h"

static const char *TAG = "app_sound";

#define SAMPLE_RATE 16000
#define CHUNK_SAMPLES 320 /* 20 ms per write */
#define QUEUE_LEN 2
#define TASK_STACK 4096
#define TASK_PRIO 5
#define MOTOR_STRENGTH 70
#define BUZZ_PERIOD_MS 450
#define BUZZ_ON_MS 300
#define BUZZ_COUNT 3

extern const uint8_t k_clip_start[] asm("_binary_touchdown_pcm_start");
extern const uint8_t k_clip_end[] asm("_binary_touchdown_pcm_end");

/* Single owner: the playback task; init runs once before it starts. */
static struct {
    QueueHandle_t queue;
    esp_codec_dev_handle_t speaker;
    bool audio_ok;
    bool motor_ok;
} s_sound;

static void init_speaker(void)
{
    i2s_std_config_t cfg = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(SAMPLE_RATE),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(16, I2S_SLOT_MODE_STEREO),
        .gpio_cfg = {
            .mclk = BSP_AUDIO_I2S_MCLK,
            .bclk = BSP_AUDIO_I2S_SCLK,
            .ws = BSP_AUDIO_I2S_LRCLK,
            .dout = BSP_AUDIO_I2S_SDOUT,
            .din = GPIO_NUM_NC,
        },
    };
    cfg.clk_cfg.mclk_multiple = I2S_MCLK_MULTIPLE_256;
    esp_err_t err = bsp_audio_init(&cfg);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Sound off: I2S init failed (%s)", esp_err_to_name(err));
        return;
    }
    s_sound.speaker = bsp_audio_codec_speaker_init();
    if (!s_sound.speaker) {
        ESP_LOGW(TAG, "Sound off: speaker codec init failed");
        return;
    }
    esp_codec_dev_sample_info_t info = {
        .sample_rate = SAMPLE_RATE,
        .bits_per_sample = 16,
        .channel = 1,
        .channel_mask = 0,
    };
    int ret = esp_codec_dev_open(s_sound.speaker, &info);
    if (ret != ESP_CODEC_DEV_OK) {
        ESP_LOGW(TAG, "Sound off: speaker open failed (%d)", ret);
        return;
    }
#if CONFIG_TD_SOUND
    esp_codec_dev_set_out_vol(s_sound.speaker, CONFIG_TD_VOLUME);
#endif
    s_sound.audio_ok = true;
}

static void motor_for_time(uint32_t elapsed_ms)
{
    if (!s_sound.motor_ok) {
        return;
    }
    const bool on = elapsed_ms < BUZZ_PERIOD_MS * BUZZ_COUNT &&
                    (elapsed_ms % BUZZ_PERIOD_MS) < BUZZ_ON_MS;
    bsp_motor_set(on);
}

static void play_clip(void)
{
    const int16_t *pcm = (const int16_t *)k_clip_start;
    const size_t total = (size_t)(k_clip_end - k_clip_start) / sizeof(int16_t);
    for (size_t done = 0; done < total;) {
        const size_t n = total - done < CHUNK_SAMPLES ? total - done : CHUNK_SAMPLES;
        motor_for_time((uint32_t)(done * 1000 / SAMPLE_RATE));
        if (esp_codec_dev_write(s_sound.speaker, (void *)(pcm + done),
                                (int)(n * sizeof(int16_t))) != ESP_CODEC_DEV_OK) {
            ESP_LOGW(TAG, "Sound write failed; disabling sound");
            s_sound.audio_ok = false;
            break;
        }
        done += n;
    }
}

static void buzz_only(void)
{
    for (uint32_t t = 0; t < BUZZ_PERIOD_MS * BUZZ_COUNT; t += 50) {
        motor_for_time(t);
        vTaskDelay(pdMS_TO_TICKS(50));
    }
}

static void sound_task(void *arg)
{
    (void)arg;
    uint8_t token;
    for (;;) {
        xQueueReceive(s_sound.queue, &token, portMAX_DELAY);
        if (s_sound.motor_ok) {
            bsp_motor_set_strength(MOTOR_STRENGTH);
        }
        if (s_sound.audio_ok) {
            play_clip();
        } else {
            buzz_only();
        }
        if (s_sound.motor_ok) {
            bsp_motor_set(false);
        }
    }
}

esp_err_t app_sound_init(void)
{
    if (s_sound.queue) {
        return ESP_ERR_INVALID_STATE;
    }
#if CONFIG_TD_VIBRATE
    if (bsp_motor_init() == ESP_OK) {
        bsp_motor_set(false);
        s_sound.motor_ok = true;
    } else {
        ESP_LOGW(TAG, "Vibration off: motor init failed");
    }
#endif
#if CONFIG_TD_SOUND
    init_speaker();
#endif
    if (!s_sound.audio_ok && !s_sound.motor_ok) {
        ESP_LOGI(TAG, "Touchdown alert: screen only");
        return ESP_OK;
    }
    s_sound.queue = xQueueCreate(QUEUE_LEN, sizeof(uint8_t));
    if (!s_sound.queue) {
        return ESP_ERR_NO_MEM;
    }
    if (xTaskCreate(sound_task, "sound", TASK_STACK, NULL, TASK_PRIO, NULL) != pdPASS) {
        vQueueDelete(s_sound.queue);
        s_sound.queue = NULL;
        return ESP_ERR_NO_MEM;
    }
    ESP_LOGI(TAG, "Touchdown alert ready: sound=%s vibration=%s",
             s_sound.audio_ok ? "on" : "off", s_sound.motor_ok ? "on" : "off");
    return ESP_OK;
}

void app_sound_touchdown(void)
{
    if (s_sound.queue) {
        const uint8_t token = 1;
        (void)xQueueSend(s_sound.queue, &token, 0);
    }
}
