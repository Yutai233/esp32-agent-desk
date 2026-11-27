#pragma once

#include "device.h"

#ifdef ESP_PLATFORM
/* Start once during application initialization. Requests never wait for the speaker. */
void desk_audio_start(void);
#endif

#if defined(ESP_PLATFORM) || defined(DESK_AUDIO_HOST_RECORD)
void desk_audio_play(buddy_sound_id_t sound, uint8_t volume);
#else
/* The portable preview has no board speaker. */
static inline void desk_audio_play(buddy_sound_id_t sound, uint8_t volume)
{
    (void)sound;
    (void)volume;
}
#endif
