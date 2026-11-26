#pragma once

#include <time.h>
#include <stdint.h>
#include <stdbool.h>

/* The model already applied the host offset; decode without another offset. */
bool ui_decode_local_seconds(int64_t seconds, struct tm *out);
void ui_format_clock(char out[6], const struct tm *time);
