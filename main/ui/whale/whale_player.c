#include "whale_player.h"

#define US_PER_MS UINT64_C(1000)

void whale_player_select(whale_player_t *player, whale_anim_id_t anim, whale_mode_t mode, int64_t now_us)
{
    if (player->mode == mode && player->anim == anim) return;
    *player = (whale_player_t){.start_us = now_us, .anim = anim, .mode = mode};
}

void whale_player_stop(whale_player_t *player)
{
    player->mode = WHALE_STOPPED;
}

bool whale_player_sample(const whale_player_t *player, int64_t now_us, whale_sample_t *sample)
{
    if (player->mode == WHALE_STOPPED) return false;
    const whale_clip_t *clip = &whale_clips[player->anim];
    const uint16_t last = clip->steps[clip->step_count - 1].frame_id;
    /* Measure against the original schedule, not the time of the last poll. This
     * skips expired steps without slowing the clip or emitting multiple frames. */
    const uint64_t elapsed_us = now_us > player->start_us ?
        (uint64_t)now_us - (uint64_t)player->start_us : 0;
    uint64_t position_ms = elapsed_us / US_PER_MS;
    *sample = (whale_sample_t){.frame_id = clip->steps[0].frame_id};
    if (player->mode == WHALE_STATIC_FIRST) return true;
    const unsigned plays = player->mode == WHALE_THRICE ? 3 : player->mode == WHALE_ONCE ? 1 : 0;
    const bool finished = plays && position_ms >= (uint64_t)clip->total_ms * plays;
    if (player->mode == WHALE_STATIC_LAST || finished) {
        sample->frame_id = last;
        sample->finished = finished;
        return true;
    }
    if (player->mode == WHALE_LOOP || player->mode == WHALE_THRICE) position_ms %= clip->total_ms;
    uint32_t deadline_ms = 0;
    for (uint16_t i = 0; i < clip->step_count; ++i) {
        deadline_ms += clip->steps[i].hold_ms;
        if (position_ms < deadline_ms) {
            sample->frame_id = clip->steps[i].frame_id;
            break;
        }
    }
    return true;
}
