#include <assert.h>
#include <stdio.h>

#include "device/orientation.h"

#ifdef NDEBUG
#error "This test requires asserts"
#endif

static void expect(buddy_orientation_policy_t *policy, int32_t x, int32_t y, int32_t z,
                   uint32_t ms, int degrees)
{
    uint16_t actual = UINT16_MAX;
    assert(buddy_orientation_policy_sample(policy, x, y, z, ms, &actual) == (degrees >= 0));
    assert(actual == (degrees < 0 ? UINT16_MAX : (uint16_t)degrees));
}

static void until_stable_at(buddy_orientation_policy_t *policy, int32_t x, int32_t y, int32_t z,
                            uint32_t start_ms, int degrees)
{
    for (uint32_t elapsed = 0; elapsed < 600; elapsed += BUDDY_ORIENTATION_POLL_MS) {
        expect(policy, x, y, z, start_ms + elapsed, -1);
    }
    expect(policy, x, y, z, start_ms + 600, degrees);
}

static void test_four_directions(void)
{
    const int32_t axes[][3] = {{0, 1000, 0}, {-1000, 0, 0}, {0, -1000, 0}, {1000, 0, 0}};
    for (unsigned i = 0; i < 4; ++i) {
        buddy_orientation_policy_t policy;
        buddy_orientation_policy_reset(&policy);
        const int32_t x = axes[i][0], y = axes[i][1], z = axes[i][2];
        until_stable_at(&policy, x, y, z, 0, (int)i * 90);
        expect(&policy, x, y, z, 650, (int)i * 90);
        /* A duplicate timestamp must not falsely advertise a fresh result. */
        expect(&policy, x, y, z, 650, -1);
    }
}

static void test_flat_and_lift(void)
{
    buddy_orientation_policy_t policy = {0};
    /* A desk stand tilted ~45 degrees is sufficiently upright. */
    until_stable_at(&policy, -707, 0, 707, 0, 90);
    /* The filter is still tracking 90 on the first nearly flat sample. */
    for (uint32_t ms = 650; ms <= 1250; ms += BUDDY_ORIENTATION_POLL_MS) {
        expect(&policy, -100, 0, 995, ms, -1);
    }
    /* A mode change discards all samples even when the old pose returns. */
    buddy_orientation_policy_reset(&policy);
    until_stable_at(&policy, -707, 0, 707, 1300, 90);
}

static void test_ambiguity(void)
{
    buddy_orientation_policy_t policy = {0};
    for (uint32_t ms = 0; ms <= 500; ms += BUDDY_ORIENTATION_POLL_MS) {
        expect(&policy, 0, 1000, 0, ms, -1);
    }
    /* A short excursion cannot publish but can preserve the candidate. */
    expect(&policy, 707, 707, 0, 550, -1);
    expect(&policy, 707, 707, 0, 600, -1);
    expect(&policy, 0, 1000, 0, 650, 0);
    /* Persistent diagonal invalidates the old candidate. */
    for (uint32_t ms = 700; ms <= 1300; ms += BUDDY_ORIENTATION_POLL_MS) {
        expect(&policy, 707, 707, 0, ms, -1);
    }
    for (uint32_t ms = 1350; ms < 1950; ms += BUDDY_ORIENTATION_POLL_MS) {
        expect(&policy, 0, 1000, 0, ms, -1);
    }
}

static void test_motion_and_new_direction(void)
{
    buddy_orientation_policy_t policy = {0};
    until_stable_at(&policy, 0, 1000, 0, 0, 0);
    /* No stale output on either invalid acceleration or a contrary new pose. */
    expect(&policy, INT32_MAX, 1000, 0, 650, -1);
    until_stable_at(&policy, 0, 1000, 0, 700, 0);
    for (uint32_t ms = 1350; ms < 1950; ms += BUDDY_ORIENTATION_POLL_MS) {
        expect(&policy, 1000, 0, 0, ms, -1);
    }
    bool stable = false;
    for (uint32_t ms = 1950; ms <= 2300; ms += BUDDY_ORIENTATION_POLL_MS) {
        uint16_t degrees = UINT16_MAX;
        if (buddy_orientation_policy_sample(&policy, 1000, 0, 0, ms, &degrees)) {
            assert(degrees == 270);
            stable = true;
        }
    }
    assert(stable);
}

static void test_gap_sample_count_and_clock_wrap(void)
{
    buddy_orientation_policy_t policy = {0};
    for (uint32_t ms = 0; ms <= 600; ms += 150) {
        expect(&policy, 0, -1000, 0, ms, -1);
    }
    expect(&policy, 0, -1000, 0, 750, 180);
    until_stable_at(&policy, 0, -1000, 0, 901, 180);
    buddy_orientation_policy_reset(&policy);
    until_stable_at(&policy, 0, -1000, 0, UINT32_MAX - 250u, 180);
}

int main(void)
{
    test_four_directions();
    test_flat_and_lift();
    test_ambiguity();
    test_motion_and_new_direction();
    test_gap_sample_count_and_clock_wrap();
    puts("orientation policy tests passed");
    return 0;
}
