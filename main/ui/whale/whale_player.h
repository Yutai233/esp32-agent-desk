#pragma once

#include <stdbool.h>
#include "whale_assets.h"

typedef enum {
    WHALE_STOPPED,
    WHALE_LOOP,
    WHALE_ONCE,
    WHALE_STATIC_FIRST,
    WHALE_STATIC_LAST,
    WHALE_THRICE,
} whale_mode_t;

typedef struct {
    int64_t start_us;
    whale_anim_id_t anim;
    whale_mode_t mode;
} whale_player_t;

typedef struct {
    uint16_t frame_id;
    bool finished; /* Finite playback reached the end; still refers to the last frame. */
} whale_sample_t;

/* Zero-init yields stopped. Reselecting the same clip and mode preserves phase. */
void whale_player_select(whale_player_t *player, whale_anim_id_t anim, whale_mode_t mode, int64_t now_us);
void whale_player_stop(whale_player_t *player);
/* Return false only when stopped. No clock, graphics or business-state dependencies. */
bool whale_player_sample(const whale_player_t *player, int64_t now_us, whale_sample_t *sample);
