#include <assert.h>
#include <stdio.h>

#include "device/touch_rotation.h"

#ifdef NDEBUG
#error "This test requires asserts"
#endif

#define LAST 479u

typedef struct {
    uint16_t x, y;
} point_t;

static point_t map(unsigned degrees, point_t p)
{
    buddy_touch_map(degrees, LAST, &p.x, &p.y);
    return p;
}

static void expect(point_t actual, point_t expected)
{
    assert(actual.x == expected.x && actual.y == expected.y);
}

static void test_corners(void)
{
    const point_t visible[] = {{0, 0}, {LAST, 0}, {0, LAST}, {LAST, LAST}};
    /* In each row: the normalized touch reported for visible TL, TR, BL, BR. */
    const point_t raw[][4] = {
        {{0, 0}, {LAST, 0}, {0, LAST}, {LAST, LAST}},             /* 0xA0 */
        {{0, LAST}, {0, 0}, {LAST, LAST}, {LAST, 0}},             /* 0xC0 */
        {{LAST, LAST}, {0, LAST}, {LAST, 0}, {0, 0}},             /* 0x60 */
        {{LAST, 0}, {LAST, LAST}, {0, 0}, {0, LAST}},             /* 0x00 */
    };
    for (unsigned turn = 0; turn < 4; ++turn) {
        for (unsigned corner = 0; corner < 4; ++corner) {
            expect(map(90 * turn, raw[turn][corner]), visible[corner]);
        }
    }
}

static void test_swipes(void)
{
    /* The same visible left-to-right and top-to-bottom paths at both quarter turns. */
    const point_t start[] = {{58, 150}, {58, 150}};
    const point_t end[] = {{320, 150}, {58, 350}};
    const point_t raw_90[][2] = {{{150, 421}, {150, 159}}, {{150, 421}, {350, 421}}};
    const point_t raw_270[][2] = {{{329, 58}, {329, 320}}, {{329, 58}, {129, 58}}};
    for (unsigned axis = 0; axis < 2; ++axis) {
        expect(map(90, raw_90[axis][0]), start[axis]);
        expect(map(90, raw_90[axis][1]), end[axis]);
        expect(map(270, raw_270[axis][0]), start[axis]);
        expect(map(270, raw_270[axis][1]), end[axis]);
    }
}

static void test_bounds(void)
{
    const point_t outside = {UINT16_MAX, LAST + 1};
    expect(map(0, outside), outside);
    expect(map(90, outside), (point_t){0, LAST});
    expect(map(180, outside), (point_t){0, 0});
    expect(map(270, outside), (point_t){LAST, 0});
}

int main(void)
{
    test_corners();
    test_swipes();
    test_bounds();
    puts("touch rotation corners, swipes and bounds passed");
    return 0;
}
