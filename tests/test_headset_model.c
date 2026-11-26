#undef NDEBUG
#include <assert.h>
#include <stdio.h>
#include "headset_model.h"

static void put(headset_model_t *m, headset_update_kind_t kind, int value, int64_t ms)
{
    const headset_update_t h = {.kind = kind, .value = value};
    headset_model_ingest(m, &h, ms * 1000);
}
static void tick(headset_model_t *m, int64_t ms) { headset_model_tick(m, ms * 1000); }

static void expiry_and_isolation(void)
{
    headset_model_t m;
    headset_model_init(&m);
    put(&m, HEADSET_BATTERY, 77, 0);
    assert(m.status.connection == HEADSET_UNKNOWN && m.status.battery_pct == -1);
    put(&m, HEADSET_CONN, HEADSET_CONNECTED, 1);
    put(&m, HEADSET_BATTERY, 0, 2);
    put(&m, HEADSET_AUDIO, 0, 3);
    tick(&m, 603);
    assert(m.status.audio_level == 0 && m.status.battery_pct == 0);
    tick(&m, 604);
    assert(m.status.audio_level == -1 && m.status.battery_pct == 0);
    for (int64_t ms = 1000; ms <= 45000; ms += 1000) put(&m, HEADSET_CONN, HEADSET_CONNECTED, ms);
    tick(&m, 45002);
    assert(m.status.battery_pct == 0);
    tick(&m, 45003);
    assert(m.status.battery_pct == -1 && m.status.connection == HEADSET_CONNECTED);
    put(&m, HEADSET_BATTERY, 65, 45004);
    tick(&m, 48000);
    assert(m.status.connection == HEADSET_CONNECTED);
    put(&m, HEADSET_CONN, HEADSET_CONNECTED, 48001); /* Expire before applying late heartbeat. */
    assert(m.status.battery_pct == -1);
    tick(&m, 51002);
    assert(m.status.connection == HEADSET_UNKNOWN);
    put(&m, HEADSET_CONN, HEADSET_CONNECTED, 51003);
    put(&m, HEADSET_BATTERY, 100, 51004);
    put(&m, HEADSET_CONN, HEADSET_DISCONNECTED, 51005);
    assert(m.status.connection == HEADSET_DISCONNECTED && m.status.battery_pct == -1);
}

static void music_hold(void)
{
    headset_model_t m;
    headset_model_init(&m);
    put(&m, HEADSET_CONN, HEADSET_CONNECTED, 0);
    put(&m, HEADSET_AUDIO, 2, 0);
    tick(&m, 300);
    assert(!m.status.music); /* One old sample must not start music. */
    put(&m, HEADSET_AUDIO, 1, 300);
    put(&m, HEADSET_AUDIO, 3, 310);
    put(&m, HEADSET_AUDIO, 3, 609);
    assert(!m.status.music);
    put(&m, HEADSET_AUDIO, 7, 610);
    assert(m.status.music);
    put(&m, HEADSET_AUDIO, 0, 650);
    put(&m, HEADSET_AUDIO, 1, 1000);
    put(&m, HEADSET_AUDIO, 2, 1010);
    for (int64_t ms = 1100; ms < 2600; ms += 300) {
        put(&m, HEADSET_AUDIO, 1, ms);
        assert(m.status.music);
    }
    put(&m, HEADSET_AUDIO, 0, 2600);
    assert(!m.status.music && m.status.audio_level == 0);
    put(&m, HEADSET_CONN, HEADSET_CONNECTED, 2601);
    put(&m, HEADSET_AUDIO, 3, 2700);
    put(&m, HEADSET_AUDIO, 3, 3000);
    assert(m.status.music);
    tick(&m, 3601);
    assert(!m.status.music && m.status.audio_level == -1);
    put(&m, HEADSET_AUDIO, 2, 3700);
    put(&m, HEADSET_AUDIO, 2, 4000);
    assert(m.status.music);
    put(&m, HEADSET_AUDIO, -1, 4001);
    assert(!m.status.music && m.status.audio_level == -1);
    put(&m, HEADSET_AUDIO, 3, 4100);
    put(&m, HEADSET_AUDIO, 3, 4400);
    put(&m, HEADSET_CONN, HEADSET_UNKNOWN, 4401);
    assert(!m.status.music && m.status.audio_level == -1);
}

int main(void)
{
    expiry_and_isolation();
    music_hold();
    puts("headset freshness and music hysteresis passed");
    return 0;
}
