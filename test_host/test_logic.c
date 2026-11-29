#include "display_logic.h"
#include "tempo_logic.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

static void test_tempo_parse(void) {
    char date[12] = {0};

    const char *j_blue =
        "{\"dateJour\":\"2026-11-29\",\"codeJour\":1,\"periode\":\"2026-2027\",\"libCouleur\":\"Bleu\"}";
    assert(tempo_parse_day_json(j_blue, date, sizeof(date)) == TEMPO_COLOR_BLUE);
    assert(strcmp(date, "2026-11-29") == 0);

    const char *j_white =
        "{\"dateJour\":\"2026-11-30\",\"codeJour\":2,\"libCouleur\":\"Blanc\"}";
    assert(tempo_parse_day_json(j_white, date, sizeof(date)) == TEMPO_COLOR_WHITE);
    assert(strcmp(date, "2026-11-30") == 0);

    const char *j_red =
        "{\"dateJour\":\"2026-12-01\",\"codeJour\":3,\"libCouleur\":\"Rouge\"}";
    assert(tempo_parse_day_json(j_red, date, sizeof(date)) == TEMPO_COLOR_RED);

    const char *j_unknown =
        "{\"dateJour\":\"2026-12-02\",\"codeJour\":0,\"libCouleur\":\"Inconnu\"}";
    assert(tempo_parse_day_json(j_unknown, date, sizeof(date)) == TEMPO_COLOR_UNKNOWN);
    assert(strcmp(date, "2026-12-02") == 0);

    /* Fallback to libCouleur when codeJour is omitted */
    const char *j_fallback = "{\"libCouleur\": \"Rouge\"}";
    assert(tempo_parse_day_json(j_fallback, date, sizeof(date)) == TEMPO_COLOR_RED);
    assert(strcmp(date, "") == 0);

    /* Malformed / empty input */
    assert(tempo_parse_day_json("", NULL, 0) == TEMPO_COLOR_UNKNOWN);
    assert(tempo_parse_day_json(NULL, NULL, 0) == TEMPO_COLOR_UNKNOWN);
}

static void test_tempo_schedule(void) {
    tempo_state_t st = {
        .today = TEMPO_COLOR_BLUE,
        .tomorrow = TEMPO_COLOR_RED,
        .has_data = true,
    };
    struct tm t = {0};

    /* Consecutive failure backoff: 30, 60, 120, 240, 300 */
    assert(tempo_next_refresh_seconds(&st, &t, true, 1) == 30);
    assert(tempo_next_refresh_seconds(&st, &t, true, 2) == 60);
    assert(tempo_next_refresh_seconds(&st, &t, true, 3) == 120);
    assert(tempo_next_refresh_seconds(&st, &t, true, 4) == 240);
    assert(tempo_next_refresh_seconds(&st, &t, true, 5) == 300);

    /* Both known at 14:00 -> hourly refresh */
    t.tm_hour = 14;
    t.tm_min = 0;
    t.tm_sec = 0;
    assert(tempo_next_refresh_seconds(&st, &t, true, 0) == 3600);

    /* Both known at 05:45 -> wake right at 06:01 (16 min = 960 s) */
    t.tm_hour = 5;
    t.tm_min = 45;
    t.tm_sec = 0;
    assert(tempo_next_refresh_seconds(&st, &t, true, 0) == 960);

    /* Tomorrow unknown during 11:00 announcement window -> 5 min */
    st.tomorrow = TEMPO_COLOR_UNKNOWN;
    t.tm_hour = 11;
    t.tm_min = 0;
    t.tm_sec = 0;
    assert(tempo_next_refresh_seconds(&st, &t, true, 0) == 300);

    /* Tomorrow unknown at 10:25 -> wait 10 min until 10:35 */
    t.tm_hour = 10;
    t.tm_min = 25;
    t.tm_sec = 0;
    assert(tempo_next_refresh_seconds(&st, &t, true, 0) == 600);
}

static void test_display_mapping(void) {
    /* Bounds checks */
    assert(display_map_xy(-1, 0, MATRIX_ROT_0, false) == -1);
    assert(display_map_xy(8, 0, MATRIX_ROT_0, false) == -1);
    assert(display_map_xy(0, 8, MATRIX_ROT_0, false) == -1);

    /* Normal linear */
    assert(display_map_xy(0, 0, MATRIX_ROT_0, false) == 0);
    assert(display_map_xy(7, 7, MATRIX_ROT_0, false) == 63);
    assert(display_map_xy(1, 2, MATRIX_ROT_0, false) == 17);

    /* 180° matches v1 orientation=1: idx = 63 - (x + y*8) */
    assert(display_map_xy(0, 0, MATRIX_ROT_180, false) == 63);
    assert(display_map_xy(7, 7, MATRIX_ROT_180, false) == 0);
    assert(display_map_xy(1, 2, MATRIX_ROT_180, false) == 63 - 17);

    /* Serpentine row 1 reverses x */
    assert(display_map_xy(0, 1, MATRIX_ROT_0, true) == 15);
    assert(display_map_xy(7, 1, MATRIX_ROT_0, true) == 8);
}

static void test_display_brightness(void) {
    rgb8_t white = {255, 255, 255};
    rgb8_t blue = {0, 90, 255};

    rgb8_t off = display_scale_rgb(white, 0.0f);
    assert(off.r == 0 && off.g == 0 && off.b == 0);

    rgb8_t full = display_scale_rgb(white, 100.0f);
    assert(full.r == 255 && full.g == 255 && full.b == 255);

    /* Dim 6% stays visible (>= 1) and much dimmer than active 45% */
    rgb8_t dim_b = display_scale_rgb(blue, 6.0f);
    rgb8_t act_b = display_scale_rgb(blue, 45.0f);
    assert(dim_b.r == 0 && dim_b.g >= 1 && dim_b.b >= 1);
    assert(act_b.b > dim_b.b && act_b.b < 255);

    /* Easing monotonicity */
    assert(display_ease_in_out(0.0f) == 0.0f);
    assert(display_ease_in_out(0.5f) == 0.5f);
    assert(display_ease_in_out(1.0f) == 1.0f);
    assert(display_ease_in_out(0.25f) < display_ease_in_out(0.5f));
}

int main(void) {
    test_tempo_parse();
    test_tempo_schedule();
    test_display_mapping();
    test_display_brightness();
    printf("All tempo-glow host unit tests passed!\n");
    return 0;
}
