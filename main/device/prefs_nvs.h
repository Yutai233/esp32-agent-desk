#pragma once

#include "device.h"

/* Replace the caller's defaults only when a valid record exists. Returns
 * whether the store is available for subsequent writes. */
bool buddy_prefs_nvs_start(buddy_prefs_t *boot_prefs);
/* Called only by the device worker after a successful start. */
void buddy_prefs_nvs_save(buddy_prefs_t prefs);
