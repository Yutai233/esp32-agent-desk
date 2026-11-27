#include "desk_audio.h"

#include <stddef.h>
#include "bsp/esp32_s3_touch_amoled_2_16.h"
#include "esp_codec_dev.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#define SAMPLE_RATE 22050
#define CHUNK_SAMPLES 240
/* NS4150B startup is typically 120 ms. The BSP sends silence until we write PCM. */
#define AMP_STARTUP_MS 140
#define DMA_DRAIN_MS 80 /* BSP default: 6 x 240 I2S frames, about 66 ms. */
#define OUTPUT_LEVEL 75 /* Fixed codec gain; each cue is scaled in software. */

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

static void audio_task(void *arg)
{
    (void)arg;
    esp_codec_dev_handle_t speaker = NULL;
    bool init_attempted = false;
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        buddy_sound_id_t sound;
        uint8_t volume;
        while (next_clip(&sound, &volume)) {
            if (!init_attempted) {
                init_attempted = true;
                speaker = bsp_audio_codec_speaker_init();
                if (!speaker) ESP_LOGW(TAG, "speaker initialization failed");
            }
            if (!speaker) continue;
            esp_codec_dev_sample_info_t format = {
                .sample_rate = SAMPLE_RATE, .channel = 1, .bits_per_sample = 16,
            };
            int result = esp_codec_dev_open(speaker, &format);
            if (result == ESP_CODEC_DEV_OK) result = esp_codec_dev_set_out_vol(speaker, OUTPUT_LEVEL);
            if (result == ESP_CODEC_DEV_OK) {
                /* Opening the codec raises PA enable; keep I2S silent during startup. */
                vTaskDelay(pdMS_TO_TICKS(AMP_STARTUP_MS) + 1);
                result = play_clip(speaker, sound, volume);
            }
            esp_codec_dev_close(speaker); /* Turn off the speaker amplifier between cues. */
            if (result != ESP_CODEC_DEV_OK) ESP_LOGW(TAG, "sound %d failed: %d", (int)sound, result);
        }
    }
}

void desk_audio_start(void)
{
    if (!worker && xTaskCreate(audio_task, "desk_audio", 4096, NULL, 3, &worker) != pdPASS) {
        ESP_LOGW(TAG, "could not start audio worker");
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
