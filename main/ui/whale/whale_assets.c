#include "whale_assets.h"
#include <string.h>

#define PATCH_BIT (UINT32_C(1) << 31)
#define OFFSET_MASK (PATCH_BIT - 1u)

#include "whale_assets_data.inc"

static bool is_patch(uint16_t frame_id)
{
    return (record_offsets[step_records[frame_id]] & PATCH_BIT) != 0;
}

static bool decode_record(uint16_t frame_id, uint8_t pixels[WHALE_W * WHALE_H])
{
    const uint16_t record = step_records[frame_id];
    const uint32_t start = record_offsets[record];
    const uint8_t *src = record_data + (start & OFFSET_MASK);
    const uint8_t *end = record_data + (record_offsets[record + 1] & OFFSET_MASK);
    if (start & PATCH_BIT) {
        /* A patch consists of sorted, nonoverlapping spans contained in source rows. */
        unsigned last_end = 0;
        while (src < end) {
            if (end - src < 3) return false;
            const unsigned index = src[0] | ((unsigned)src[1] << 8);
            const unsigned count = src[2];
            src += 3;
            if (index < last_end || !count || count > WHALE_W - index % WHALE_W ||
                index + count > WHALE_W * WHALE_H || end - src < (int)count) return false;
            memcpy(pixels + index, src, count);
            src += count;
            last_end = index + count;
        }
        return true;
    }

    unsigned remaining = WHALE_W * WHALE_H;
    while (src < end) {
        const uint8_t tag = *src++;
        const unsigned count = (tag & 127u) + 1u;
        if (count > remaining) return false;
        if (tag & 128u) {
            if (src == end) return false;
            memset(pixels, *src++, count);
        } else {
            if (end - src < (int)count) return false;
            memcpy(pixels, src, count);
            src += count;
        }
        pixels += count;
        remaining -= count;
    }
    return remaining == 0;
}

bool whale_decode_update(uint16_t previous_id, uint16_t frame_id,
                         uint8_t pixels[WHALE_W * WHALE_H])
{
    if (!pixels || frame_id >= WHALE_FRAME_COUNT) return false;
    if (frame_id == previous_id) return true;
    if (!is_patch(frame_id)) return decode_record(frame_id, pixels);

    /* A patch cannot be a clip's first step. Adjacent global timeline IDs here
     * therefore imply the previous step belongs to the same clip. */
    if (frame_id > 0 && previous_id == frame_id - 1) return decode_record(frame_id, pixels);

    uint16_t anchor = frame_id;
    do {
        if (!anchor || frame_id - anchor >= WHALE_MAX_PATCH_CHAIN) return false;
        --anchor;
    } while (is_patch(anchor));
    if (!decode_record(anchor, pixels)) return false;
    while (anchor < frame_id) {
        if (!decode_record(++anchor, pixels)) return false;
    }
    return true;
}

bool whale_decode_frame(uint16_t frame_id, uint8_t pixels[WHALE_W * WHALE_H])
{
    return whale_decode_update(UINT16_MAX, frame_id, pixels);
}
