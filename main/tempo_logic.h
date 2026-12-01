#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <time.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    TEMPO_COLOR_UNKNOWN = 0,
    TEMPO_COLOR_BLUE = 1,
    TEMPO_COLOR_WHITE = 2,
    TEMPO_COLOR_RED = 3,
} tempo_color_t;

typedef struct {
    tempo_color_t today;
    tempo_color_t tomorrow;
    char today_date[12];    /* "YYYY-MM-DD" */
    char tomorrow_date[12]; /* "YYYY-MM-DD" */
    int16_t blue_remaining; /* -1 if unknown */
    int16_t white_remaining;
    int16_t red_remaining;
    bool is_hp;             /* true = Heures Pleines (06:00-22:00), false = Heures Creuses */
    bool time_synced;       /* true once SNTP time is valid */
    bool has_data;          /* true after at least one successful fetch */
} tempo_state_t;

/**
 * Parse a single-day JSON payload from api-couleur-tempo.fr.
 */
tempo_color_t tempo_parse_day_json(const char *json, char *out_date, size_t out_date_len);

/**
 * Parse the /api/stats JSON payload from api-couleur-tempo.fr to extract
 * remaining Blue / White / Red days in the current Tempo season.
 */
bool tempo_parse_stats_json(const char *json,
                            int16_t *out_blue,
                            int16_t *out_white,
                            int16_t *out_red);

/**
 * Returns true during EDF Tempo Heures Pleines (06:00..21:59 Paris time).
 */
bool tempo_is_hp_hour(int local_hour);

/**
 * Returns true during smart night quiet hours (23:00..06:29 Paris time).
 */
bool tempo_is_night_time(int local_hour, int local_min);

/**
 * Compute how many seconds to wait before the next Tempo API refresh.
 */
uint32_t tempo_next_refresh_seconds(const tempo_state_t *state,
                                    const struct tm *local_now,
                                    bool time_synced,
                                    uint8_t consecutive_failures);

/**
 * Human-readable name of a Tempo color.
 */
const char *tempo_color_name(tempo_color_t color);

#ifdef __cplusplus
}
#endif
