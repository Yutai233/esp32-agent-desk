#pragma once

#include <stdint.h>

/* Convert 0°-calibrated touch coordinates to LVGL coordinates under the
 * CO5300's active MADCTL setting. `last` is the square panel's max index. */
static inline void buddy_touch_map(unsigned degrees, uint16_t last, uint16_t *x, uint16_t *y)
{
    const uint16_t px = *x > last ? last : *x;
    const uint16_t py = *y > last ? last : *y;
    switch (degrees) {
    case 90: /* MADCTL 0xC0 */
        *x = last - py;
        *y = px;
        break;
    case 180: /* MADCTL 0x60 */
        *x = last - px;
        *y = last - py;
        break;
    case 270: /* MADCTL 0x00 */
        *x = py;
        *y = last - px;
        break;
    default: /* Preserve the existing 0° touch calibration. */
        break;
    }
}
