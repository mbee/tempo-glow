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
    bool has_data;          /* True after at least one successful fetch */
} tempo_state_t;

/**
 * Parse a single-day JSON payload from api-couleur-tempo.fr, e.g.:
 * {"dateJour":"2026-11-29","codeJour":1,"periode":"2026-2027","libCouleur":"Bleu"}
 *
 * Returns the parsed tempo_color_t (or TEMPO_COLOR_UNKNOWN on error/unknown).
 * If out_date is non-NULL and out_date_len > 0, writes dateJour if found (else "").
 */
tempo_color_t tempo_parse_day_json(const char *json, char *out_date, size_t out_date_len);

/**
 * Compute how many seconds to wait before the next Tempo API refresh.
 *
 * - Exponential backoff on consecutive failures (30s..300s).
 * - Frequent polling (5 min) when tomorrow is still unknown during RTE's
 *   announcement window (10:30–15:00 Paris time) or when today is unknown.
 * - Gentle hourly polling once both colors are known, always aligning to wake
 *   shortly after the 06:00 Paris Tempo day rollover (06:01).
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
