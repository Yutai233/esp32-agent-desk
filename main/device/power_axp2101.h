#pragma once

#include "device.h"

/* Called after the BSP has initialized the shared I²C bus. */
void buddy_axp2101_start(void);
buddy_power_t buddy_axp2101_read(void);
