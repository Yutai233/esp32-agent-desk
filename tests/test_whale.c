#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "whale_player.h"

#ifdef NDEBUG
#error "This test requires asserts"
#endif

#define MS INT64_C(1000)

static whale_sample_t sample(const whale_player_t *player, int64_t now)
{
    whale_sample_t result;
    assert(whale_player_sample(player, now, &result));
    return result;
}

static void verify_clip(whale_anim_id_t id)
{
    const int64_t start = 27103;
    const whale_clip_t *clip = &whale_clips[id];
    assert(clip->step_count > 0);
    whale_player_t player = {0};
    whale_sample_t unused;
    assert(!whale_player_sample(&player, start, &unused));
    whale_player_select(&player, id, WHALE_LOOP, start);
    assert(sample(&player, start - 1).frame_id == clip->steps[0].frame_id);
    uint32_t time_ms = 0;
    for (uint16_t i = 0; i < clip->step_count; ++i) {
        const whale_step_t *step = &clip->steps[i];
        assert(step->hold_ms && step->frame_id < WHALE_FRAME_COUNT);
        const int64_t now = start + time_ms * MS;
        whale_player_select(&player, id, WHALE_LOOP, now);  /* Model retransmit. */
        assert(player.start_us == start);
        const whale_sample_t current = sample(&player, now);
        assert(!current.finished && current.frame_id == step->frame_id);
        assert(sample(&player, now + step->hold_ms * MS - 1).frame_id == step->frame_id);
        const int64_t delayed = now + clip->total_ms * MS * INT64_C(3000000);
        assert(sample(&player, delayed).frame_id == step->frame_id);
        time_ms += step->hold_ms;
    }
    assert(time_ms == clip->total_ms);
    assert(sample(&player, start + time_ms * MS).frame_id == clip->steps[0].frame_id);
    whale_player_select(&player, id, WHALE_ONCE, start);
    assert(!sample(&player, start + time_ms * MS - 1).finished);
    const whale_sample_t final = sample(&player, start + time_ms * MS);
    assert(final.finished && final.frame_id == clip->steps[clip->step_count - 1].frame_id);
    assert(sample(&player, INT64_MAX).finished);
    whale_player_select(&player, id, WHALE_STATIC_FIRST, start);
    assert(sample(&player, INT64_MAX).frame_id == clip->steps[0].frame_id);
    whale_player_select(&player, id, WHALE_STATIC_LAST, start);
    assert(!sample(&player, INT64_MAX).finished && sample(&player, INT64_MAX).frame_id == final.frame_id);
    whale_player_stop(&player);
    assert(!whale_player_sample(&player, INT64_MAX, &unused));
    whale_player_select(&player, id, WHALE_ONCE, 2 * start);
    assert(player.start_us == 2 * start);
}

static void verify_happy_repeats(void)
{
    const whale_clip_t *clip = &whale_clips[WHALE_ANIM_HAPPY];
    const int64_t start = 27103;
    const int64_t duration = clip->total_ms * MS;
    const uint16_t first = clip->steps[0].frame_id;
    const uint16_t last = clip->steps[clip->step_count - 1].frame_id;
    whale_player_t player = {0};
    whale_player_select(&player, WHALE_ANIM_HAPPY, WHALE_THRICE, start);
    for (unsigned i = 0; i < 3; ++i) {
        const int64_t cycle = start + i * duration;
        const whale_sample_t head = sample(&player, cycle);
        const whale_sample_t tail = sample(&player, cycle + duration - 1);
        assert(!head.finished && head.frame_id == first);
        assert(!tail.finished && tail.frame_id == last);
    }
    const whale_sample_t final = sample(&player, start + 3 * duration);
    assert(final.finished && final.frame_id == last);
}

static void verify_archive_rgba(void)
{
    uint8_t pixels[WHALE_W * WHALE_H];
    assert(WHALE_W == 69 && WHALE_H == 66);
    assert(whale_palette_rgba[0][3] == 0);
    assert(WHALE_ASSET_BYTES <= 256 * 1024);
    assert(!whale_decode_frame(WHALE_FRAME_COUNT, pixels));
    assert(!whale_decode_frame(0, NULL));

    /* FNV-1a over independent PNG RGBA extraction, in clip/step/row order. */
    uint32_t hash = UINT32_C(2166136261);
    for (whale_anim_id_t id = WHALE_ANIM_IDLE; id < WHALE_ANIM_COUNT; ++id) {
        const whale_clip_t *clip = &whale_clips[id];
        for (uint16_t step = 0; step < clip->step_count; ++step) {
            assert(whale_decode_frame(clip->steps[step].frame_id, pixels));
            for (unsigned pixel = 0; pixel < sizeof(pixels); ++pixel) {
                assert(pixels[pixel] < WHALE_PALETTE_COUNT);
                for (unsigned c = 0; c < 4; ++c) {
                    hash = (hash ^ whale_palette_rgba[pixels[pixel]][c]) * UINT32_C(16777619);
                }
            }
        }
    }
    assert(hash == UINT32_C(0x80032de0));
}

static void verify_incremental_playback(void)
{
    uint8_t expected[WHALE_W * WHALE_H], current[WHALE_W * WHALE_H];
    uint16_t previous = UINT16_MAX;
    for (whale_anim_id_t id = WHALE_ANIM_IDLE; id < WHALE_ANIM_COUNT; ++id) {
        const whale_clip_t *clip = &whale_clips[id];
        for (uint16_t i = 0; i < clip->step_count; ++i) {
            const uint16_t frame = clip->steps[i].frame_id;
            assert(whale_decode_update(previous, frame, current));
            assert(whale_decode_frame(frame, expected));
            assert(memcmp(current, expected, sizeof(current)) == 0);
            assert(whale_decode_update(frame, frame, current));
            assert(memcmp(current, expected, sizeof(current)) == 0);
            previous = frame;
        }
        /* Wrap to the first frame, then seek backwards (including a jump to the tail). */
        const uint16_t first = clip->steps[0].frame_id;
        assert(whale_decode_update(previous, first, current));
        assert(whale_decode_frame(first, expected));
        assert(memcmp(current, expected, sizeof(current)) == 0);
        previous = first;
        for (uint16_t i = clip->step_count; i > 0; --i) {
            const uint16_t frame = clip->steps[i - 1].frame_id;
            assert(whale_decode_update(previous, frame, current));
            assert(whale_decode_frame(frame, expected));
            assert(memcmp(current, expected, sizeof(current)) == 0);
            previous = frame;
        }
        /* A patch can be the first displayed step when switching clips and polling late. */
        const whale_clip_t *other = &whale_clips[(id + 1) % WHALE_ANIM_COUNT];
        for (uint16_t i = 0; i < other->step_count; ++i) {
            const uint16_t frame = other->steps[i].frame_id;
            assert(whale_decode_update(previous, frame, current));
            assert(whale_decode_frame(frame, expected));
            assert(memcmp(current, expected, sizeof(current)) == 0);
            assert(whale_decode_update(frame, first, current));
        }
    }
}

int main(void)
{
    assert(WHALE_ANIM_COUNT == 22 && WHALE_FRAME_COUNT == 268 && WHALE_MAX_PATCH_CHAIN == 3);
    verify_archive_rgba();
    verify_incremental_playback();
    for (whale_anim_id_t id = WHALE_ANIM_IDLE; id < WHALE_ANIM_COUNT; ++id) verify_clip(id);
    verify_happy_repeats();
    assert(whale_clips[WHALE_ANIM_IDLE].total_ms == 5280);
    assert(whale_clips[WHALE_ANIM_ERROR].total_ms == 1480);
    assert(whale_clips[WHALE_ANIM_HAPPY].total_ms == 1520);
    assert(whale_clips[WHALE_ANIM_POKE_LEFT].total_ms == 2110);
    assert(whale_clips[WHALE_ANIM_POKE_RIGHT].total_ms == 2110);
    puts("Whale asset/player timing tests passed");
    return 0;
}
