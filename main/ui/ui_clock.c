#include "ui_clock.h"

#include <string.h>

bool ui_decode_local_seconds(int64_t seconds, struct tm *out)
{
    const time_t value = (time_t)seconds;
#if defined(_WIN32)
    return gmtime_s(out, &value) == 0;
#else
    return gmtime_r(&value, out) != NULL;
#endif
}

void ui_format_clock(char out[6], const struct tm *time)
{
    if (!time || strftime(out, 6, "%H:%M", time) != 5) strcpy(out, "--:--");
}
