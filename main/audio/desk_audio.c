#include "desk_audio.h"

#include <stddef.h>
#include "bsp/esp32_s3_touch_amoled_2_16.h"
#include "driver/i2c_master.h"
#include "driver/i2s_std.h"
#include "esp_codec_dev.h"
#include "esp_codec_dev_defaults.h"
#include "esp_err.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/task.h"
#include "sdkconfig.h"

#define SAMPLE_RATE 22050
#define CHUNK_SAMPLES 240
/* NS4150B startup is typically 120 ms. I2S sends silence until we write PCM. */
#define AMP_STARTUP_MS 140
#define DMA_DRAIN_MS 80 /* IDF default: 6 x 240 I2S frames, about 66 ms. */
#define OUTPUT_LEVEL 75 /* Fixed codec gain; each cue is scaled in software. */
#define WORKER_STACK_BYTES 4096
#define WORKER_PRIORITY 3

static const char *TAG = "desk_audio";

extern const uint8_t approval_start[] asm("_binary_approval_pcm_start");
extern const uint8_t approval_end[] asm("_binary_approval_pcm_end");
extern const uint8_t tick_start[] asm("_binary_tick_pcm_start");
extern const uint8_t tick_end[] asm("_binary_tick_pcm_end");
#ifdef DESK_AUDIO_HAS_LOCAL_FINISHED
extern const uint8_t finished_start[] asm("_binary_finished_local_pcm_start");
extern const uint8_t finished_end[] asm("_binary_finished_local_pcm_end");
#endif

static const struct {
    const uint8_t *start, *end;
} clips[BUDDY_SOUND_COUNT] = {
    [BUDDY_SOUND_APPROVAL] = {approval_start, approval_end},
#ifdef DESK_AUDIO_HAS_LOCAL_FINISHED
    [BUDDY_SOUND_FINISHED] = {finished_start, finished_end},
#endif
    [BUDDY_SOUND_TICK] = {tick_start, tick_end},
};

static TaskHandle_t worker;
static portMUX_TYPE lock = portMUX_INITIALIZER_UNLOCKED;
/* One pending request per sound; repeated clicks never build up a backlog. */
static uint8_t pending[BUDDY_SOUND_COUNT];
static bool busy;

static bool next_clip(buddy_sound_id_t *sound, uint8_t *volume)
{
    const buddy_sound_id_t order[] = {BUDDY_SOUND_APPROVAL, BUDDY_SOUND_FINISHED, BUDDY_SOUND_TICK};
    bool found = false;
    portENTER_CRITICAL(&lock);
    for (size_t i = 0; i < sizeof(order) / sizeof(order[0]); ++i) {
        if (!pending[order[i]]) continue;
        *sound = order[i];
        *volume = pending[*sound];
        pending[*sound] = 0;
        found = true;
        break;
    }
    busy = found;
    portEXIT_CRITICAL(&lock);
    return found;
}

static int play_clip(esp_codec_dev_handle_t speaker, buddy_sound_id_t sound, uint8_t volume)
{
    const uint8_t *p = clips[sound].start, *end = clips[sound].end;
    int16_t chunk[CHUNK_SAMPLES];
    size_t samples = ((uintptr_t)end - (uintptr_t)p) / 2;
    while (samples) {
        const size_t len = samples > CHUNK_SAMPLES ? CHUNK_SAMPLES : samples;
        for (size_t i = 0; i < len; ++i, p += 2) {
            int32_t sample = (int32_t)p[0] + ((int32_t)p[1] << 8);
            if (sample >= 32768) sample -= 65536;
            chunk[i] = (int16_t)(sample * volume / BUDDY_VOLUME_MAX);
        }
        const int result = esp_codec_dev_write(speaker, chunk, (int)(len * sizeof(chunk[0])));
        if (result != ESP_CODEC_DEV_OK) return result;
        samples -= len;
    }
    /* Writes enqueue DMA data; don't mute/stop I2S while the tail is still queued. */
    vTaskDelay(pdMS_TO_TICKS(DMA_DRAIN_MS) + 1);
    return ESP_CODEC_DEV_OK;
}

typedef struct {
    i2s_chan_handle_t tx;
    const audio_codec_data_if_t *data;
    const audio_codec_ctrl_if_t *ctrl;
    const audio_codec_gpio_if_t *gpio;
    const audio_codec_if_t *codec;
    esp_codec_dev_handle_t dev;
} speaker_t;

static void speaker_cleanup(speaker_t *speaker, bool tx_enabled)
{
    esp_codec_dev_delete(speaker->dev); /* Closes opened playback, including TX. */
    if (speaker->codec) audio_codec_delete_codec_if(speaker->codec);
    if (speaker->gpio) audio_codec_delete_gpio_if(speaker->gpio);
    if (speaker->ctrl) audio_codec_delete_ctrl_if(speaker->ctrl);
    if (speaker->data) audio_codec_delete_data_if(speaker->data);
    if (speaker->tx) {
        if (tx_enabled) i2s_channel_disable(speaker->tx);
        const esp_err_t err = i2s_del_channel(speaker->tx);
        if (err != ESP_OK) ESP_LOGW(TAG, "I2S TX cleanup failed: %s", esp_err_to_name(err));
    }
    *speaker = (speaker_t){0};
}

/* The BSP speaker helper configures RX too and can abort on I2S errors. Audio
 * here is optional: keep the board's playback wiring but own only TX. */
static void speaker_init(speaker_t *speaker)
{
    const uint32_t dma_caps = MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA;
    ESP_LOGI(TAG, "speaker init: internal DMA free=%zu max block=%zu",
             heap_caps_get_free_size(dma_caps), heap_caps_get_largest_free_block(dma_caps));

    const char *stage = "shared I2C bus lookup";
    i2c_master_bus_handle_t bus;
    bool tx_enabled = false;
    esp_err_t err = i2c_master_get_bus_handle(BSP_I2C_NUM, &bus);
    if (err != ESP_OK) goto fail;

    stage = "allocate I2S TX";
    i2s_chan_config_t channel = I2S_CHANNEL_DEFAULT_CONFIG(CONFIG_BSP_I2S_NUM, I2S_ROLE_MASTER);
    channel.auto_clear = true;
    err = i2s_new_channel(&channel, &speaker->tx, NULL);
    if (err != ESP_OK) goto fail;

    stage = "configure I2S TX";
#ifdef CONFIG_BUDDY_AUDIO_TEST_INIT_OOM
    stage = "configure I2S TX (injected)";
    err = ESP_ERR_NO_MEM;
#else
    const i2s_std_config_t standard = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(SAMPLE_RATE),
        .slot_cfg = I2S_STD_PHILIP_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_MONO),
        .gpio_cfg = {
            .mclk = BSP_I2S_MCLK, .bclk = BSP_I2S_SCLK, .ws = BSP_I2S_LCLK,
            .dout = BSP_I2S_DOUT, .din = I2S_GPIO_UNUSED,
        },
    };
    err = i2s_channel_init_std_mode(speaker->tx, &standard);
#endif
    if (err != ESP_OK) goto fail;
    stage = "enable I2S TX";
    err = i2s_channel_enable(speaker->tx);
    if (err != ESP_OK) goto fail;
    tx_enabled = true;

    audio_codec_i2s_cfg_t data_cfg = {.port = CONFIG_BSP_I2S_NUM, .tx_handle = speaker->tx};
    audio_codec_i2c_cfg_t ctrl_cfg = {.port = BSP_I2C_NUM, .addr = ES8311_CODEC_DEFAULT_ADDR, .bus_handle = bus};
    /* These constructors return only NULL, not the underlying error. */
    err = ESP_FAIL;
    stage = "create I2S data interface";
    speaker->data = audio_codec_new_i2s_data(&data_cfg);
    if (!speaker->data) goto fail;
    stage = "create I2C control interface";
    speaker->ctrl = audio_codec_new_i2c_ctrl(&ctrl_cfg);
    if (!speaker->ctrl) goto fail;
    stage = "create codec GPIO interface";
    speaker->gpio = audio_codec_new_gpio();
    if (!speaker->gpio) goto fail;
    stage = "initialize ES8311 DAC";
    es8311_codec_cfg_t codec_cfg = {
        .ctrl_if = speaker->ctrl, .gpio_if = speaker->gpio,
        .codec_mode = ESP_CODEC_DEV_WORK_MODE_DAC, .pa_pin = BSP_POWER_AMP_IO,
        .use_mclk = true, .hw_gain = {.pa_voltage = 5.0, .codec_dac_voltage = 3.3},
    };
    speaker->codec = es8311_codec_new(&codec_cfg);
    if (!speaker->codec) goto fail;
    stage = "create playback device";
    esp_codec_dev_cfg_t device_cfg = {
        .dev_type = ESP_CODEC_DEV_TYPE_OUT, .codec_if = speaker->codec, .data_if = speaker->data,
    };
    speaker->dev = esp_codec_dev_new(&device_cfg);
    if (!speaker->dev) goto fail;
    return;

fail:
    ESP_LOGW(TAG, "%s failed: %s (0x%x); audio disabled until reboot", stage, esp_err_to_name(err), (unsigned)err);
    speaker_cleanup(speaker, tx_enabled);
}

static void audio_task(void *arg)
{
    (void)arg;
    speaker_t speaker = {0};
    bool init_attempted = false;
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        buddy_sound_id_t sound;
        uint8_t volume;
        while (next_clip(&sound, &volume)) {
            if (!init_attempted) {
                init_attempted = true;
                speaker_init(&speaker);
            }
            if (!speaker.dev) continue;
            esp_codec_dev_sample_info_t format = {
                .sample_rate = SAMPLE_RATE, .channel = 1, .bits_per_sample = 16,
            };
            int result = esp_codec_dev_open(speaker.dev, &format);
            if (result != ESP_CODEC_DEV_OK) {
                ESP_LOGW(TAG, "open playback device failed: %d; audio disabled until reboot", result);
                speaker_cleanup(&speaker, false);
                continue;
            }
            result = esp_codec_dev_set_out_vol(speaker.dev, OUTPUT_LEVEL);
            if (result == ESP_CODEC_DEV_OK) {
                /* Opening the codec raises PA enable; keep I2S silent during startup. */
                vTaskDelay(pdMS_TO_TICKS(AMP_STARTUP_MS) + 1);
                result = play_clip(speaker.dev, sound, volume);
            }
            esp_codec_dev_close(speaker.dev); /* Turn off the speaker amplifier between cues. */
            if (result != ESP_CODEC_DEV_OK) ESP_LOGW(TAG, "sound %d failed: %d", (int)sound, result);
        }
    }
}

void desk_audio_start(void)
{
    if (worker) return;
#if defined(CONFIG_SPIRAM_XIP_FROM_PSRAM) && defined(CONFIG_FREERTOS_TASK_CREATE_ALLOW_EXT_MEM)
    /* Only the stack is moved to PSRAM. I2S copies the samples into its own DMA buffers. */
    if (xTaskCreateWithCaps(audio_task, "desk_audio", WORKER_STACK_BYTES, NULL, WORKER_PRIORITY,
                            &worker, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) == pdPASS) return;
#endif
    if (xTaskCreate(audio_task, "desk_audio", WORKER_STACK_BYTES, NULL, WORKER_PRIORITY, &worker) != pdPASS) {
        ESP_LOGW(TAG, "could not start audio worker (largest internal block=%zu)",
                 heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
    }
}

void desk_audio_play(buddy_sound_id_t sound, uint8_t volume)
{
    if (!worker || !volume || (unsigned)sound >= BUDDY_SOUND_COUNT || !clips[sound].start) return;
    if (volume > BUDDY_VOLUME_MAX) volume = BUDDY_VOLUME_MAX;
    portENTER_CRITICAL(&lock);
    const bool enqueue = sound != BUDDY_SOUND_TICK ||
                         (!busy && !pending[BUDDY_SOUND_APPROVAL] && !pending[BUDDY_SOUND_FINISHED] &&
                          !pending[BUDDY_SOUND_TICK]);
    if (enqueue) {
        pending[sound] = volume;
        /* An alert arriving before the worker picked up a click takes its place. */
        if (sound != BUDDY_SOUND_TICK) pending[BUDDY_SOUND_TICK] = 0;
    }
    portEXIT_CRITICAL(&lock);
    if (enqueue) xTaskNotifyGive(worker);
}
