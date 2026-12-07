#pragma once

#include <stdbool.h>
#include <stdint.h>

#define AIR_AQI_MAX 999
#define AIR_PM25_MAX 9990 /* Tenths of µg/m³. */
#define AIR_TTL_MAX 3600
#define AIR_MISSING (-1)

typedef struct {
    int16_t aqi, pm25_tenths;
    uint8_t pm25_band; /* 0 = unavailable, 1–6 = EPA 24h category. */
} air_day_t;

typedef struct {
    bool selected;
    uint16_t ttl_s;
    air_day_t days[2]; /* Today, tomorrow, in the selected city's time zone. */
} air_quality_t;

static inline bool air_quality_fresh(const air_quality_t *data, int64_t rx_us, int64_t now_us)
{
    return data->selected && now_us >= rx_us && now_us - rx_us < data->ttl_s * INT64_C(1000000);
}

static inline unsigned air_aqi_band(int aqi)
{
    if (aqi < 0) return 0;
    if (aqi <= 50) return 1;
    if (aqi <= 100) return 2;
    if (aqi <= 150) return 3;
    if (aqi <= 200) return 4;
    if (aqi <= 300) return 5;
    return 6;
}
