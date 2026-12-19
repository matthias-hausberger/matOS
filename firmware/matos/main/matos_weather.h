#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    bool valid;
    bool busy;
    bool is_day;
    int weather_code;      // WMO code (0=Clear, 1-3=Cloudy, 45-48=Fog, 51-67/80-82=Rain, 71-77=Snow, 95-99=Storm)
    float temp_c;
    float feels_c;
    float temp_min_c;
    float temp_max_c;
    float uv_max;
    int rain_prob_pct;
    int humidity_pct;
    float wind_kmh;
    char location[40];
    char condition[20];
    char status_msg[32];
} matos_weather_state_t;

void matos_weather_refresh(void);
int matos_weather_utc_offset_s(void); // Local offset to UTC in seconds (learned from the last forecast, 0 until then)
void matos_weather_get_state(matos_weather_state_t *out);
