#include "tempo_logic.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

static const char *skip_ws(const char *p) {
    while (*p && isspace((unsigned char)*p)) {
        p++;
    }
    return p;
}

/* Find `"key" : <value>` in a flat JSON object and return pointer to start of value. */
static const char *find_json_field(const char *json, const char *key) {
    if (!json || !key) {
        return NULL;
    }
    size_t key_len = strlen(key);
    const char *p = json;

    while (*p) {
        const char *q = strchr(p, '"');
        if (!q) {
            return NULL;
        }
        q++;
        if (strncmp(q, key, key_len) == 0 && q[key_len] == '"') {
            const char *after_key = skip_ws(q + key_len + 1);
            if (*after_key == ':') {
                return skip_ws(after_key + 1);
            }
        }
        /* Advance past the closing quote of this string (respecting escapes). */
        p = q;
        while (*p && *p != '"') {
            if (*p == '\\' && p[1] != '\0') {
                p += 2;
            } else {
                p++;
            }
        }
        if (*p == '"') {
            p++;
        }
    }
    return NULL;
}

static bool extract_json_string(const char *val, char *out, size_t out_len) {
    if (!val || *val != '"' || !out || out_len == 0) {
        return false;
    }
    val++;
    size_t i = 0;
    while (*val && *val != '"' && i + 1 < out_len) {
        if (*val == '\\' && val[1] != '\0') {
            val++;
        }
        out[i++] = *val++;
    }
    out[i] = '\0';
    return (*val == '"');
}

tempo_color_t tempo_parse_day_json(const char *json, char *out_date, size_t out_date_len) {
    if (out_date && out_date_len > 0) {
        out_date[0] = '\0';
    }
    if (!json) {
        return TEMPO_COLOR_UNKNOWN;
    }

    const char *date_val = find_json_field(json, "dateJour");
    if (date_val && out_date && out_date_len > 0) {
        extract_json_string(date_val, out_date, out_date_len);
    }

    const char *code_val = find_json_field(json, "codeJour");
    if (code_val && (isdigit((unsigned char)*code_val) || *code_val == '-')) {
        char *endptr = NULL;
        long code = strtol(code_val, &endptr, 10);
        if (endptr != code_val) {
            switch (code) {
                case 1:
                    return TEMPO_COLOR_BLUE;
                case 2:
                    return TEMPO_COLOR_WHITE;
                case 3:
                    return TEMPO_COLOR_RED;
                default:
                    return TEMPO_COLOR_UNKNOWN;
            }
        }
    }

    /* Fallback to libCouleur if codeJour was missing */
    const char *lib_val = find_json_field(json, "libCouleur");
    if (lib_val) {
        char label[24] = {0};
        if (extract_json_string(lib_val, label, sizeof(label))) {
            if (strcmp(label, "Bleu") == 0 || strcmp(label, "TEMPO_BLEU") == 0) {
                return TEMPO_COLOR_BLUE;
            }
            if (strcmp(label, "Blanc") == 0 || strcmp(label, "TEMPO_BLANC") == 0) {
                return TEMPO_COLOR_WHITE;
            }
            if (strcmp(label, "Rouge") == 0 || strcmp(label, "TEMPO_ROUGE") == 0) {
                return TEMPO_COLOR_RED;
            }
        }
    }

    return TEMPO_COLOR_UNKNOWN;
}

static bool extract_json_int(const char *json, const char *key, int16_t *out) {
    const char *val = find_json_field(json, key);
    if (!val || (!isdigit((unsigned char)*val) && *val != '-')) {
        return false;
    }
    char *endptr = NULL;
    long n = strtol(val, &endptr, 10);
    if (endptr == val) {
        return false;
    }
    *out = (int16_t)n;
    return true;
}

bool tempo_parse_stats_json(const char *json,
                            int16_t *out_blue,
                            int16_t *out_white,
                            int16_t *out_red) {
    if (!json) {
        return false;
    }
    int16_t b = -1, w = -1, r = -1;
    bool ok_b = extract_json_int(json, "joursBleusRestants", &b);
    bool ok_w = extract_json_int(json, "joursBlancsRestants", &w);
    bool ok_r = extract_json_int(json, "joursRougesRestants", &r);
    if (out_blue)  *out_blue = b;
    if (out_white) *out_white = w;
    if (out_red)   *out_red = r;
    return ok_b && ok_w && ok_r;
}

bool tempo_is_hp_hour(int local_hour) {
    return (local_hour >= 6 && local_hour < 22);
}

bool tempo_is_night_time(int local_hour, int local_min) {
    if (local_hour >= 23) {
        return true;
    }
    if (local_hour < 6) {
        return true;
    }
    if (local_hour == 6 && local_min < 30) {
        return true;
    }
    return false;
}

static uint32_t seconds_until_time_of_day(const struct tm *now, int target_hour, int target_min) {
    int now_sec = now->tm_hour * 3600 + now->tm_min * 60 + now->tm_sec;
    int target_sec = target_hour * 3600 + target_min * 60;
    int diff = target_sec - now_sec;
    if (diff <= 0) {
        diff += 24 * 3600;
    }
    return (uint32_t)diff;
}

uint32_t tempo_next_refresh_seconds(const tempo_state_t *state,
                                    const struct tm *local_now,
                                    bool time_synced,
                                    uint8_t consecutive_failures) {
    if (consecutive_failures > 0) {
        uint8_t shift = consecutive_failures - 1;
        if (shift > 4) {
            shift = 4;
        }
        uint32_t backoff = 30U << shift; /* 30, 60, 120, 240, 480 */
        return backoff > 300U ? 300U : backoff;
    }

    if (!state || !state->has_data || state->today == TEMPO_COLOR_UNKNOWN) {
        return 300U; /* 5 minutes */
    }

    if (!time_synced || !local_now) {
        return (state->tomorrow == TEMPO_COLOR_UNKNOWN) ? 300U : 1800U;
    }

    uint32_t until_rollover = seconds_until_time_of_day(local_now, 6, 1); /* 06:01 Paris */

    if (state->tomorrow == TEMPO_COLOR_UNKNOWN) {
        int now_min = local_now->tm_hour * 60 + local_now->tm_min;
        /* RTE publishes tomorrow's color around 11:00; poll actively between 10:30 and 15:00 */
        if (now_min >= (10 * 60 + 30) && now_min < (15 * 60)) {
            return 300U; /* 5 minutes */
        }
        /* Early morning (06:00–10:30): sleep until 10:35, capped at 30 minutes */
        if (now_min >= (6 * 60) && now_min < (10 * 60 + 30)) {
            uint32_t until_window = seconds_until_time_of_day(local_now, 10, 35);
            return until_window < 1800U ? until_window : 1800U;
        }
        /* Outside expected window but still unknown: retry every 15 minutes */
        return 900U;
    }

    /* Both today & tomorrow are known: hourly check, clamped to wake at 06:01 rollover */
    uint32_t interval = 3600U;
    if (until_rollover < interval) {
        interval = until_rollover;
    }
    return interval < 60U ? 60U : interval;
}

const char *tempo_color_name(tempo_color_t color) {
    switch (color) {
        case TEMPO_COLOR_BLUE:
            return "BLUE";
        case TEMPO_COLOR_WHITE:
            return "WHITE";
        case TEMPO_COLOR_RED:
            return "RED";
        default:
            return "UNKNOWN";
    }
}
