#include "display.h"

#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "led_strip.h"
#include <math.h>
#include <string.h>
#include <time.h>

static const char *TAG = "display";

#define DISPLAY_RMT_RES_HZ      (10 * 1000 * 1000) /* 10 MHz */
#define DISPLAY_FRAME_MS        20                 /* 50 FPS during animations */
#define DISPLAY_TASK_STACK      5120
#define DISPLAY_TASK_PRIO       5
#define NOTIFY_MAX_TEXT_LEN     96
#define REMINDER_COOLDOWN_US    (30LL * 1000000LL) /* Re-trigger at most every 30s */

typedef struct {
    uint8_t x;
    uint8_t y;
} px_t;

/* Top-left down arrow (↓) = Today */
static const px_t k_today_arrow[] = {
    {1, 0}, {1, 1}, {0, 2}, {1, 2}, {2, 2}, {1, 3},
};
/* Top-right right arrow (→) = Tomorrow */
static const px_t k_tomorrow_arrow[] = {
    {6, 1}, {4, 2}, {5, 2}, {6, 2}, {7, 2}, {6, 3},
};
/* Bottom-left 2x2 square = Today's Tempo color */
static const px_t k_today_block[] = {
    {1, 5}, {2, 5}, {1, 6}, {2, 6},
};
/* Bottom-right 2x2 square = Tomorrow's Tempo color */
static const px_t k_tomorrow_block[] = {
    {5, 5}, {6, 5}, {5, 6}, {6, 6},
};
/* Unknown / pending 2-pixel diagonal */
static const px_t k_today_unknown[]    = {{1, 5}, {2, 6}};
static const px_t k_tomorrow_unknown[] = {{5, 5}, {6, 6}};

/* Base RGB palette */
static const rgb8_t k_col_blue          = {0, 90, 255};
static const rgb8_t k_col_white         = {255, 255, 255};
static const rgb8_t k_col_red           = {255, 18, 0};
static const rgb8_t k_col_arrow_normal  = {140, 140, 150};
static const rgb8_t k_col_arrow_pending = {50, 50, 60};
static const rgb8_t k_col_unknown_dots  = {90, 65, 15};
static const rgb8_t k_col_boot_pulse    = {0, 140, 220};
static const rgb8_t k_col_stale_dot     = {200, 70, 0};
static const rgb8_t k_col_hp_dot        = {110, 55, 0};
static const rgb8_t k_col_hc_dot        = {0, 120, 45};
static const rgb8_t k_col_reminder_dot  = {220, 40, 255};
static const rgb8_t k_col_ota_bar       = {0, 200, 255};
static const rgb8_t k_col_ota_done      = {0, 255, 80};

/* Multi-color smiley palette */
static rgb8_t smiley_char_color(char ch) {
    switch (ch) {
        case 'Y': return (rgb8_t){255, 185, 0};   /* golden face */
        case 'P': return (rgb8_t){255, 50, 95};   /* rosy cheeks */
        case 'R': return (rgb8_t){255, 18, 25};   /* red hearts / tongue */
        case 'B': return (rgb8_t){0, 60, 210};    /* sunglasses frame */
        case 'C': return (rgb8_t){0, 210, 255};   /* cyan lens */
        case 'W': return (rgb8_t){255, 255, 255}; /* white glint */
        case 'O': return (rgb8_t){130, 55, 0};    /* wink crease */
        default:  return (rgb8_t){0, 0, 0};
    }
}

static const char *k_art_smile[8] = {
    "..YYYY..", ".YYYYYY.", "YY.YY.YY", "YYYYYYYY",
    "YP.YY.PY", "YYY..YYY", ".YYYYYY.", "..YYYY..",
};
static const char *k_art_wink[8] = {
    "..YYYY..", ".YYYYYY.", "YY.YYOYY", "YYYYYYYY",
    "YP.YY.PY", "YYY..RYY", ".YYYYRY.", "..YYYY..",
};
static const char *k_art_love[8] = {
    "..YYYY..", "R.RYYR.R", "RRRYYRRR", ".R.YY.R.",
    "YY.YY.YY", "YYY..YYY", ".YYYYYY.", "..YYYY..",
};
static const char *k_art_cool[8] = {
    "..YYYY..", ".YYYYYY.", "BWCBBWCB", "YCCYYCCY",
    "YYYYYYYY", "YYY...YY", ".YYYYYY.", "..YYYY..",
};

static const rgb8_t k_confetti_colors[6] = {
    {255, 30, 120}, {0, 220, 255}, {60, 255, 70},
    {255, 110, 0},  {170, 50, 255}, {255, 255, 80},
};

const char *display_effect_name(display_effect_t effect) {
    switch (effect) {
        case DISPLAY_EFFECT_SOLID:  return "Solid";
        case DISPLAY_EFFECT_SMILE:  return "Smile";
        case DISPLAY_EFFECT_WINK:   return "Wink";
        case DISPLAY_EFFECT_LOVE:   return "Love";
        case DISPLAY_EFFECT_COOL:   return "Cool";
        case DISPLAY_EFFECT_PARTY:  return "Party";
        case DISPLAY_EFFECT_FIRE:   return "Fire";
        case DISPLAY_EFFECT_MATRIX: return "Matrix";
        case DISPLAY_EFFECT_PLASMA: return "Plasma";
        case DISPLAY_EFFECT_LIFE:   return "Life";
        case DISPLAY_EFFECT_RAIN:   return "Rain";
        case DISPLAY_EFFECT_GAUGE:  return "Gauge";
        case DISPLAY_EFFECT_CANVAS: return "Canvas";
        default:                    return "Tempo";
    }
}

bool display_effect_from_name(const char *name, display_effect_t *out) {
    if (!name || !out) return false;
    if (strcmp(name, "Tempo")  == 0) { *out = DISPLAY_EFFECT_TEMPO;  return true; }
    if (strcmp(name, "Solid")  == 0) { *out = DISPLAY_EFFECT_SOLID;  return true; }
    if (strcmp(name, "Smile")  == 0) { *out = DISPLAY_EFFECT_SMILE;  return true; }
    if (strcmp(name, "Wink")   == 0) { *out = DISPLAY_EFFECT_WINK;   return true; }
    if (strcmp(name, "Love")   == 0) { *out = DISPLAY_EFFECT_LOVE;   return true; }
    if (strcmp(name, "Cool")   == 0) { *out = DISPLAY_EFFECT_COOL;   return true; }
    if (strcmp(name, "Party")  == 0) { *out = DISPLAY_EFFECT_PARTY;  return true; }
    if (strcmp(name, "Fire")   == 0) { *out = DISPLAY_EFFECT_FIRE;   return true; }
    if (strcmp(name, "Matrix") == 0) { *out = DISPLAY_EFFECT_MATRIX; return true; }
    if (strcmp(name, "Plasma") == 0) { *out = DISPLAY_EFFECT_PLASMA; return true; }
    if (strcmp(name, "Life")   == 0) { *out = DISPLAY_EFFECT_LIFE;   return true; }
    if (strcmp(name, "Rain")   == 0) { *out = DISPLAY_EFFECT_RAIN;   return true; }
    if (strcmp(name, "Gauge")  == 0) { *out = DISPLAY_EFFECT_GAUGE;  return true; }
    if (strcmp(name, "Canvas") == 0) { *out = DISPLAY_EFFECT_CANVAS; return true; }
    return false;
}

typedef struct {
    bool active;
    char text[NOTIFY_MAX_TEXT_LEN];
    rgb8_t color;
    display_icon_t icon;
    uint8_t repeat;
    uint16_t speed_ms;
    int64_t start_us;
} notify_state_t;

typedef struct {
    bool active;
    int64_t start_us;
    uint32_t duration_sec;
    rgb8_t color;
    bool celebrating;
    int64_t celebrate_until_us;
} timer_state_t;

typedef struct {
    uint8_t cols[MATRIX_WIDTH];      /* 0..100 history left->right */
    bool solar_export[MATRIX_WIDTH]; /* true = solar surplus (green) */
} gauge_state_t;

/* Tiny stateful procedural animation state (only ~120 bytes RAM) */
typedef struct {
    uint32_t rng;
    int64_t last_step_ms;
    /* Fire */
    uint8_t heat[MATRIX_LEDS];
    /* Matrix & Rain drops */
    int8_t drop_y[MATRIX_WIDTH];
    uint8_t drop_speed[MATRIX_WIDTH];
    /* Game of Life */
    uint8_t life_rows[8];
    uint8_t life_prev[8];
    uint8_t life_prev2[8];
    uint16_t life_gen;
    uint8_t life_stagnant;
} fx_state_t;

static struct {
    display_config_t cfg;
    led_strip_handle_t strip;
    SemaphoreHandle_t lock;
    TaskHandle_t task_handle;

    tempo_state_t tempo;
    bool prev_is_hp;
    bool wifi_connected;
    bool fetch_ok;
    bool presence_active;
    bool night_mode;

    display_light_state_t light;
    notify_state_t notify;
    notify_state_t reminder; /* Sticky PIR-replayed notification */
    int64_t last_reminder_play_us;
    timer_state_t timer;
    gauge_state_t gauge;
    rgb8_t canvas[MATRIX_LEDS];
    fx_state_t fx;
    int ota_progress_pct;

    /* Smooth brightness fade state */
    float cur_brightness;
    float fade_start_brightness;
    float target_brightness;
    int64_t fade_start_us;
    uint32_t fade_duration_ms;
    bool dirty;
} s_disp = {0};

static uint32_t fx_rand(fx_state_t *fx) {
    uint32_t x = fx->rng ? fx->rng : 0xA5A51234U;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    fx->rng = x;
    return x;
}

static rgb8_t hsv_to_rgb(uint8_t h, uint8_t s, uint8_t v) {
    uint8_t region = h / 43;
    uint8_t rem = (uint8_t)((h - (region * 43)) * 6);
    uint8_t p = (uint8_t)((v * (255 - s)) >> 8);
    uint8_t q = (uint8_t)((v * (255 - ((s * rem) >> 8))) >> 8);
    uint8_t t = (uint8_t)((v * (255 - ((s * (255 - rem)) >> 8))) >> 8);
    switch (region) {
        case 0:  return (rgb8_t){v, t, p};
        case 1:  return (rgb8_t){q, v, p};
        case 2:  return (rgb8_t){p, v, t};
        case 3:  return (rgb8_t){p, q, v};
        case 4:  return (rgb8_t){t, p, v};
        default: return (rgb8_t){v, p, q};
    }
}

static bool is_night_quiet_now(bool night_enabled, bool time_synced) {
    if (!night_enabled || !time_synced) {
        return false;
    }
    time_t now = 0;
    struct tm lt = {0};
    time(&now);
    localtime_r(&now, &lt);
    return tempo_is_night_time(lt.tm_hour, lt.tm_min);
}

static rgb8_t tempo_to_rgb(tempo_color_t c) {
    switch (c) {
        case TEMPO_COLOR_BLUE:  return k_col_blue;
        case TEMPO_COLOR_WHITE: return k_col_white;
        case TEMPO_COLOR_RED:   return k_col_red;
        default:                return k_col_unknown_dots;
    }
}

static void fb_set(rgb8_t fb[MATRIX_LEDS], int x, int y, rgb8_t col) {
    int idx = display_map_xy(x, y, s_disp.cfg.rotation, s_disp.cfg.serpentine);
    if (idx >= 0 && idx < MATRIX_LEDS) {
        fb[idx] = col;
    }
}

static void fb_draw_pixels(rgb8_t fb[MATRIX_LEDS], const px_t *pts, size_t count, rgb8_t col) {
    for (size_t i = 0; i < count; i++) {
        fb_set(fb, pts[i].x, pts[i].y, col);
    }
}

static void fb_draw_icon(rgb8_t fb[MATRIX_LEDS], display_icon_t icon, int x_offset, rgb8_t col) {
    const uint8_t *rows = font5x7_icon_bitmap(icon);
    if (!rows) {
        return;
    }
    for (int y = 0; y < 8; y++) {
        uint8_t bits = rows[y];
        for (int x = 0; x < 8; x++) {
            if (bits & (0x80U >> x)) {
                int dx = x + x_offset;
                if (dx >= 0 && dx < MATRIX_WIDTH) {
                    fb_set(fb, dx, y, col);
                }
            }
        }
    }
}

static void fb_draw_smiley_art(rgb8_t fb[MATRIX_LEDS],
                               const char *art[8],
                               float brightness_pct,
                               float red_boost) {
    for (int y = 0; y < 8; y++) {
        for (int x = 0; x < 8; x++) {
            char ch = art[y][x];
            if (ch == '.') continue;
            float br = (ch == 'R') ? (brightness_pct * red_boost) : brightness_pct;
            if (br > 100.0f) br = 100.0f;
            fb_set(fb, x, y, display_scale_rgb(smiley_char_color(ch), br));
        }
    }
}

static void render_smiley(rgb8_t fb[MATRIX_LEDS],
                          display_effect_t effect,
                          float brightness_pct,
                          int64_t now_us) {
    int64_t ms = now_us / 1000LL;
    switch (effect) {
        case DISPLAY_EFFECT_SMILE:
            fb_draw_smiley_art(fb, k_art_smile, brightness_pct, 1.0f);
            break;
        case DISPLAY_EFFECT_WINK: {
            bool winking = ((ms % 2800LL) >= 2100LL);
            fb_draw_smiley_art(fb, winking ? k_art_wink : k_art_smile, brightness_pct, 1.0f);
            break;
        }
        case DISPLAY_EFFECT_LOVE: {
            float phase = (float)(ms % 1200LL) / 1200.0f;
            float pulse = 0.65f + 0.55f * (0.5f - 0.5f * cosf(phase * 6.2831853f));
            fb_draw_smiley_art(fb, k_art_love, brightness_pct, pulse);
            break;
        }
        case DISPLAY_EFFECT_COOL:
            fb_draw_smiley_art(fb, k_art_cool, brightness_pct, 1.0f);
            break;
        case DISPLAY_EFFECT_PARTY: {
            fb_draw_smiley_art(fb, k_art_smile, brightness_pct, 1.0f);
            static const px_t corners[8] = {
                {0, 0}, {1, 0}, {6, 0}, {7, 0},
                {0, 7}, {1, 7}, {6, 7}, {7, 7},
            };
            int tick = (int)(ms / 220LL);
            for (int i = 0; i < 8; i++) {
                if (((tick + i * 3) % 4) < 2) {
                    rgb8_t c = k_confetti_colors[(tick + i) % 6];
                    fb_set(fb, corners[i].x, corners[i].y, display_scale_rgb(c, brightness_pct));
                }
            }
            break;
        }
        default:
            break;
    }
}

/* ---------- Procedural Generative Eye Candy ---------- */

static void render_fire(rgb8_t fb[MATRIX_LEDS], fx_state_t *fx, float brightness_pct, int64_t now_us) {
    int64_t ms = now_us / 1000LL;
    if (ms - fx->last_step_ms >= 65) {
        fx->last_step_ms = ms;
        /* Cool down each cell */
        for (int i = 0; i < MATRIX_LEDS; i++) {
            uint8_t cool = (uint8_t)(fx_rand(fx) % 34);
            fx->heat[i] = (fx->heat[i] > cool) ? (uint8_t)(fx->heat[i] - cool) : 0;
        }
        /* Drift heat upward */
        for (int y = 0; y < MATRIX_HEIGHT - 1; y++) {
            for (int x = 0; x < MATRIX_WIDTH; x++) {
                int below = (y + 1) * MATRIX_WIDTH + x;
                int bl = (y + 1) * MATRIX_WIDTH + ((x > 0) ? x - 1 : 0);
                int br = (y + 1) * MATRIX_WIDTH + ((x < 7) ? x + 1 : 7);
                int avg = (fx->heat[below] * 2 + fx->heat[bl] + fx->heat[br]) / 4;
                fx->heat[y * MATRIX_WIDTH + x] = (uint8_t)avg;
            }
        }
        /* Ignite sparks on bottom row */
        for (int x = 0; x < MATRIX_WIDTH; x++) {
            if ((fx_rand(fx) % 100) < 62) {
                fx->heat[7 * MATRIX_WIDTH + x] = (uint8_t)(180 + (fx_rand(fx) % 76));
            }
        }
    }

    for (int y = 0; y < MATRIX_HEIGHT; y++) {
        for (int x = 0; x < MATRIX_WIDTH; x++) {
            uint8_t h = fx->heat[y * MATRIX_WIDTH + x];
            rgb8_t c;
            if (h < 85) {
                c = (rgb8_t){(uint8_t)(h * 3), 0, 0};
            } else if (h < 170) {
                c = (rgb8_t){255, (uint8_t)((h - 85) * 3), 0};
            } else {
                c = (rgb8_t){255, 255, (uint8_t)((h - 170) * 3)};
            }
            fb_set(fb, x, y, display_scale_rgb(c, brightness_pct));
        }
    }
}

static void render_drops(rgb8_t fb[MATRIX_LEDS],
                         fx_state_t *fx,
                         float brightness_pct,
                         int64_t now_us,
                         bool is_matrix) {
    int64_t ms = now_us / 1000LL;
    if (ms - fx->last_step_ms >= (is_matrix ? 95 : 85)) {
        fx->last_step_ms = ms;
        for (int x = 0; x < MATRIX_WIDTH; x++) {
            if (fx->drop_speed[x] == 0) {
                fx->drop_y[x] = (int8_t)-(int)(fx_rand(fx) % 10);
                fx->drop_speed[x] = (uint8_t)(1 + (fx_rand(fx) % 2));
            }
            if ((fx_rand(fx) % 3) < fx->drop_speed[x]) {
                fx->drop_y[x]++;
                if (fx->drop_y[x] > 12) {
                    fx->drop_y[x] = (int8_t)-(int)(fx_rand(fx) % 6);
                }
            }
        }
    }

    for (int x = 0; x < MATRIX_WIDTH; x++) {
        int head = fx->drop_y[x];
        for (int y = 0; y < MATRIX_HEIGHT; y++) {
            int dist = head - y;
            if (dist == 0) {
                rgb8_t c = is_matrix ? (rgb8_t){190, 255, 200} : (rgb8_t){140, 220, 255};
                fb_set(fb, x, y, display_scale_rgb(c, brightness_pct));
            } else if (dist > 0 && dist <= (is_matrix ? 4 : 2)) {
                uint8_t fade = (uint8_t)(255 - dist * (is_matrix ? 55 : 95));
                rgb8_t c = is_matrix ? (rgb8_t){0, fade, 20} : (rgb8_t){0, (uint8_t)(fade / 3), fade};
                fb_set(fb, x, y, display_scale_rgb(c, brightness_pct));
            }
        }
        /* Tiny splash on bottom row for Rain */
        if (!is_matrix && head == 8) {
            rgb8_t splash = display_scale_rgb((rgb8_t){60, 160, 255}, brightness_pct * 0.6f);
            if (x > 0) fb_set(fb, x - 1, 7, splash);
            if (x < 7) fb_set(fb, x + 1, 7, splash);
        }
    }
}

static void render_plasma(rgb8_t fb[MATRIX_LEDS], float brightness_pct, int64_t now_us) {
    float t = (float)(now_us / 1000LL) * 0.0018f;
    for (int y = 0; y < MATRIX_HEIGHT; y++) {
        for (int x = 0; x < MATRIX_WIDTH; x++) {
            float v = sinf((float)x * 0.65f + t)
                    + sinf((float)y * 0.65f - t * 0.8f)
                    + sinf(((float)x + (float)y) * 0.45f + t * 1.2f);
            uint8_t hue = (uint8_t)(((v + 3.0f) / 6.0f) * 255.0f);
            fb_set(fb, x, y, display_scale_rgb(hsv_to_rgb(hue, 240, 255), brightness_pct));
        }
    }
}

static void life_reseed(fx_state_t *fx) {
    for (int y = 0; y < 8; y++) {
        fx->life_rows[y] = (uint8_t)(fx_rand(fx) & 0xFF) & (uint8_t)(fx_rand(fx) & 0xFF);
        fx->life_prev[y] = 0;
        fx->life_prev2[y] = 0;
    }
    fx->life_stagnant = 0;
}

static void render_life(rgb8_t fb[MATRIX_LEDS], fx_state_t *fx, float brightness_pct, int64_t now_us) {
    int64_t ms = now_us / 1000LL;
    bool empty = true;
    for (int y = 0; y < 8; y++) {
        if (fx->life_rows[y] != 0) empty = false;
    }
    if (empty) {
        life_reseed(fx);
    }

    if (ms - fx->last_step_ms >= 220) {
        fx->last_step_ms = ms;
        uint8_t next[8] = {0};
        for (int y = 0; y < 8; y++) {
            for (int x = 0; x < 8; x++) {
                int neighbors = 0;
                for (int dy = -1; dy <= 1; dy++) {
                    for (int dx = -1; dx <= 1; dx++) {
                        if (dx == 0 && dy == 0) continue;
                        int ny = (y + dy + 8) & 7;
                        int nx = (x + dx + 8) & 7;
                        if (fx->life_rows[ny] & (1U << nx)) neighbors++;
                    }
                }
                bool alive = (fx->life_rows[y] & (1U << x)) != 0;
                if ((alive && (neighbors == 2 || neighbors == 3)) || (!alive && neighbors == 3)) {
                    next[y] |= (uint8_t)(1U << x);
                }
            }
        }
        bool same1 = (memcmp(next, fx->life_rows, 8) == 0);
        bool same2 = (memcmp(next, fx->life_prev, 8) == 0) || (memcmp(next, fx->life_prev2, 8) == 0);
        memcpy(fx->life_prev2, fx->life_prev, 8);
        memcpy(fx->life_prev, fx->life_rows, 8);
        memcpy(fx->life_rows, next, 8);
        fx->life_gen++;
        if (same1 || same2) {
            fx->life_stagnant++;
            if (fx->life_stagnant >= 8) {
                life_reseed(fx);
            }
        } else {
            fx->life_stagnant = 0;
        }
    }

    uint8_t base_hue = (uint8_t)((fx->life_gen * 9) & 0xFF);
    for (int y = 0; y < 8; y++) {
        for (int x = 0; x < 8; x++) {
            if (fx->life_rows[y] & (1U << x)) {
                uint8_t h = (uint8_t)(base_hue + x * 10 + y * 10);
                fb_set(fb, x, y, display_scale_rgb(hsv_to_rgb(h, 230, 255), brightness_pct));
            }
        }
    }
}

static void render_gauge(rgb8_t fb[MATRIX_LEDS], const gauge_state_t *g, float brightness_pct) {
    for (int x = 0; x < MATRIX_WIDTH; x++) {
        uint8_t val = g->cols[x];
        int height = (val * MATRIX_HEIGHT + 50) / 100;
        if (val > 0 && height == 0) height = 1;
        if (height > MATRIX_HEIGHT) height = MATRIX_HEIGHT;

        for (int row = 0; row < height; row++) {
            int y = (MATRIX_HEIGHT - 1) - row;
            rgb8_t c;
            if (g->solar_export[x]) {
                c = (rgb8_t){0, 235, 90}; /* Solar surplus = vibrant green */
            } else if (row < 3) {
                c = (rgb8_t){0, 180, 255}; /* Low draw = cyan */
            } else if (row < 6) {
                c = (rgb8_t){255, 160, 0}; /* Medium/high = orange */
            } else {
                c = (rgb8_t){255, 25, 0};  /* Peak load = red */
            }
            fb_set(fb, x, y, display_scale_rgb(c, brightness_pct));
        }
    }
}

static bool effect_is_animated(display_effect_t eff) {
    return (eff == DISPLAY_EFFECT_WINK ||
            eff == DISPLAY_EFFECT_LOVE ||
            eff == DISPLAY_EFFECT_PARTY ||
            eff == DISPLAY_EFFECT_FIRE ||
            eff == DISPLAY_EFFECT_MATRIX ||
            eff == DISPLAY_EFFECT_PLASMA ||
            eff == DISPLAY_EFFECT_LIFE ||
            eff == DISPLAY_EFFECT_RAIN);
}

static float compute_desired_brightness_locked(void) {
    if (s_disp.ota_progress_pct >= 0) {
        return (float)s_disp.cfg.brightness_active_pct;
    }
    if (s_disp.notify.active || s_disp.timer.active) {
        return (float)s_disp.cfg.brightness_active_pct;
    }
    if (!s_disp.light.power_on) {
        return 0.0f;
    }
    if (s_disp.light.effect != DISPLAY_EFFECT_TEMPO) {
        return ((float)s_disp.light.ha_brightness / 255.0f) * 100.0f;
    }
    if (is_night_quiet_now(s_disp.night_mode, s_disp.tempo.time_synced)) {
        /* Smart Night Mode: pitch black when idle, gentle 3% hallway nightlight on motion */
        return s_disp.presence_active ? 3.5f : 0.0f;
    }
    return s_disp.presence_active ? (float)s_disp.cfg.brightness_active_pct
                                  : (float)s_disp.cfg.brightness_dim_pct;
}

static void update_fade_target_locked(uint32_t duration_ms) {
    float new_target = compute_desired_brightness_locked();
    if (fabsf(new_target - s_disp.target_brightness) > 0.05f) {
        s_disp.fade_start_brightness = s_disp.cur_brightness;
        s_disp.target_brightness = new_target;
        s_disp.fade_start_us = esp_timer_get_time();
        s_disp.fade_duration_ms = duration_ms;
        s_disp.dirty = true;
    }
}

static bool render_notification(rgb8_t fb[MATRIX_LEDS],
                                const notify_state_t *n,
                                float brightness_pct,
                                int64_t now_us) {
    int64_t elapsed_ms = (now_us - n->start_us) / 1000LL;
    if (elapsed_ms < 0) elapsed_ms = 0;

    size_t text_len = strlen(n->text);
    rgb8_t col = display_scale_rgb(n->color, brightness_pct);

    if (text_len == 0 && n->icon != DISPLAY_ICON_NONE) {
        int64_t total_ms = (int64_t)n->repeat * 2000LL;
        if (total_ms < 2500LL) total_ms = 2500LL;
        if (elapsed_ms >= total_ms) return false;
        float phase = (float)(elapsed_ms % 1000LL) / 1000.0f;
        float wave = 0.45f + 0.55f * (0.5f - 0.5f * cosf(phase * 6.2831853f));
        fb_draw_icon(fb, n->icon, 0, display_scale_rgb(n->color, brightness_pct * wave));
        return true;
    }

    if (text_len == 0) return false;

    int icon_cols = (n->icon != DISPLAY_ICON_NONE) ? 10 : 0;
    int content_cols = icon_cols + (int)text_len * FONT5X7_ADVANCE;
    int pass_cols = MATRIX_WIDTH + content_cols;
    int total_cols = pass_cols * (n->repeat > 0 ? (int)n->repeat : 1);

    int step = (int)(elapsed_ms / (n->speed_ms > 20 ? n->speed_ms : 20));
    if (step >= total_cols) return false;

    int pass_col = step % pass_cols;
    int origin_x = MATRIX_WIDTH - pass_col;

    if (n->icon != DISPLAY_ICON_NONE) {
        fb_draw_icon(fb, n->icon, origin_x, col);
    }

    int text_start_x = origin_x + icon_cols;
    for (size_t ci = 0; ci < text_len; ci++) {
        int gx = text_start_x + (int)ci * FONT5X7_ADVANCE;
        if (gx + FONT5X7_WIDTH <= 0 || gx >= MATRIX_WIDTH) continue;
        const uint8_t *glyph = font5x7_glyph((uint8_t)n->text[ci]);
        for (int c = 0; c < FONT5X7_WIDTH; c++) {
            int dx = gx + c;
            if (dx < 0 || dx >= MATRIX_WIDTH) continue;
            uint8_t col_bits = glyph[c];
            for (int r = 0; r < FONT5X7_HEIGHT; r++) {
                if (col_bits & (1U << r)) {
                    fb_set(fb, dx, r + 1, col);
                }
            }
        }
    }
    return true;
}

static void render_timer(rgb8_t fb[MATRIX_LEDS],
                         const timer_state_t *tm,
                         float brightness_pct,
                         int64_t now_us) {
    if (tm->celebrating) {
        render_smiley(fb, DISPLAY_EFFECT_PARTY, brightness_pct, now_us);
        return;
    }
    int64_t total_us = (int64_t)tm->duration_sec * 1000000LL;
    int64_t elapsed_us = now_us - tm->start_us;
    if (elapsed_us < 0) elapsed_us = 0;
    int64_t rem_us = total_us - elapsed_us;
    if (rem_us < 0) rem_us = 0;

    float frac = (total_us > 0) ? ((float)rem_us / (float)total_us) : 0.0f;
    int lit = (int)ceilf(frac * (float)MATRIX_LEDS);
    if (lit > MATRIX_LEDS) lit = MATRIX_LEDS;

    rgb8_t base_col = tm->color;
    float pulse = 1.0f;
    if (frac < 0.10f) {
        base_col = (rgb8_t){255, 25, 0};
        float phase = (float)((now_us / 1000LL) % 500LL) / 500.0f;
        pulse = 0.4f + 0.6f * (0.5f - 0.5f * cosf(phase * 6.2831853f));
    } else if (frac < 0.25f) {
        base_col = (rgb8_t){255, 165, 0};
    }

    rgb8_t col = display_scale_rgb(base_col, brightness_pct * pulse);
    /* Drain from top-left downwards like an hourglass */
    int start_idx = MATRIX_LEDS - lit;
    for (int i = start_idx; i < MATRIX_LEDS; i++) {
        fb_set(fb, i % MATRIX_WIDTH, i / MATRIX_WIDTH, col);
    }
}

static void render_frame(const tempo_state_t *tempo,
                         const display_light_state_t *light,
                         const notify_state_t *notify,
                         const timer_state_t *tm,
                         const gauge_state_t *gauge,
                         const rgb8_t canvas[MATRIX_LEDS],
                         bool has_reminder,
                         bool night_quiet,
                         int ota_pct,
                         bool wifi_connected,
                         bool fetch_ok,
                         float brightness_pct,
                         int64_t now_us,
                         bool *out_notify_finished) {
    rgb8_t fb[MATRIX_LEDS];
    memset(fb, 0, sizeof(fb));
    *out_notify_finished = false;

    if (ota_pct >= 0) {
        int lit = (ota_pct * MATRIX_LEDS) / 100;
        if (lit > MATRIX_LEDS) lit = MATRIX_LEDS;
        rgb8_t bar_col = display_scale_rgb((ota_pct >= 100) ? k_col_ota_done : k_col_ota_bar,
                                           brightness_pct);
        for (int i = 0; i < lit; i++) {
            fb_set(fb, i % MATRIX_WIDTH, i / MATRIX_WIDTH, bar_col);
        }
    } else if (notify->active) {
        if (!render_notification(fb, notify, brightness_pct, now_us)) {
            *out_notify_finished = true;
        }
    } else if (tm->active) {
        render_timer(fb, tm, brightness_pct, now_us);
    } else if (!light->power_on && brightness_pct <= 0.05f) {
        /* Stay dark */
    } else if (light->effect == DISPLAY_EFFECT_SOLID) {
        rgb8_t c = display_scale_rgb(light->solid_color, brightness_pct);
        for (int y = 0; y < MATRIX_HEIGHT; y++) {
            for (int x = 0; x < MATRIX_WIDTH; x++) {
                fb_set(fb, x, y, c);
            }
        }
    } else if (light->effect == DISPLAY_EFFECT_FIRE) {
        render_fire(fb, &s_disp.fx, brightness_pct, now_us);
    } else if (light->effect == DISPLAY_EFFECT_MATRIX) {
        render_drops(fb, &s_disp.fx, brightness_pct, now_us, true);
    } else if (light->effect == DISPLAY_EFFECT_RAIN) {
        render_drops(fb, &s_disp.fx, brightness_pct, now_us, false);
    } else if (light->effect == DISPLAY_EFFECT_PLASMA) {
        render_plasma(fb, brightness_pct, now_us);
    } else if (light->effect == DISPLAY_EFFECT_LIFE) {
        render_life(fb, &s_disp.fx, brightness_pct, now_us);
    } else if (light->effect == DISPLAY_EFFECT_GAUGE) {
        render_gauge(fb, gauge, brightness_pct);
    } else if (light->effect == DISPLAY_EFFECT_CANVAS) {
        for (int y = 0; y < MATRIX_HEIGHT; y++) {
            for (int x = 0; x < MATRIX_WIDTH; x++) {
                fb_set(fb, x, y, display_scale_rgb(canvas[y * MATRIX_WIDTH + x], brightness_pct));
            }
        }
    } else if (light->effect != DISPLAY_EFFECT_TEMPO) {
        render_smiley(fb, light->effect, brightness_pct, now_us);
    } else if (!tempo->has_data) {
        float phase = (float)((now_us / 1000LL) % 1600LL) / 1600.0f;
        float wave = 0.25f + 0.75f * (0.5f - 0.5f * cosf(phase * 6.2831853f));
        rgb8_t pulse_col = wifi_connected ? k_col_boot_pulse : k_col_stale_dot;
        rgb8_t scaled = display_scale_rgb(pulse_col, brightness_pct * wave);
        fb_set(fb, 3, 3, scaled);
        fb_set(fb, 4, 3, scaled);
        fb_set(fb, 3, 4, scaled);
        fb_set(fb, 4, 4, scaled);
    } else {
        /* EDF Tempo display */
        rgb8_t arrow_col = night_quiet ? (rgb8_t){120, 20, 0} : k_col_arrow_normal;
        fb_draw_pixels(fb, k_today_arrow,
                       sizeof(k_today_arrow) / sizeof(k_today_arrow[0]),
                       display_scale_rgb(arrow_col, brightness_pct));

        if (tempo->today != TEMPO_COLOR_UNKNOWN) {
            fb_draw_pixels(fb, k_today_block,
                           sizeof(k_today_block) / sizeof(k_today_block[0]),
                           display_scale_rgb(tempo_to_rgb(tempo->today), brightness_pct));
        } else {
            fb_draw_pixels(fb, k_today_unknown,
                           sizeof(k_today_unknown) / sizeof(k_today_unknown[0]),
                           display_scale_rgb(k_col_unknown_dots, brightness_pct));
        }

        if (tempo->tomorrow != TEMPO_COLOR_UNKNOWN) {
            fb_draw_pixels(fb, k_tomorrow_arrow,
                           sizeof(k_tomorrow_arrow) / sizeof(k_tomorrow_arrow[0]),
                           display_scale_rgb(arrow_col, brightness_pct));
            fb_draw_pixels(fb, k_tomorrow_block,
                           sizeof(k_tomorrow_block) / sizeof(k_tomorrow_block[0]),
                           display_scale_rgb(tempo_to_rgb(tempo->tomorrow), brightness_pct));
        } else {
            fb_draw_pixels(fb, k_tomorrow_arrow,
                           sizeof(k_tomorrow_arrow) / sizeof(k_tomorrow_arrow[0]),
                           display_scale_rgb(k_col_arrow_pending, brightness_pct));
            fb_draw_pixels(fb, k_tomorrow_unknown,
                           sizeof(k_tomorrow_unknown) / sizeof(k_tomorrow_unknown[0]),
                           display_scale_rgb(k_col_unknown_dots, brightness_pct));
        }

        /* Subtle HP (amber) / HC (green) indicator at bottom center (3,7)-(4,7) */
        if (tempo->time_synced && !night_quiet) {
            rgb8_t period_col = display_scale_rgb(tempo->is_hp ? k_col_hp_dot : k_col_hc_dot,
                                                  brightness_pct);
            fb_set(fb, 3, 7, period_col);
            fb_set(fb, 4, 7, period_col);
        }

        /* Red HP peak-price shimmer on bottom corners (0,7) & (7,7) */
        if (tempo->today == TEMPO_COLOR_RED && tempo->is_hp && !night_quiet) {
            float phase = (float)((now_us / 1000LL) % 1800LL) / 1800.0f;
            float wave = 0.25f + 0.75f * (0.5f - 0.5f * cosf(phase * 6.2831853f));
            rgb8_t shimmer = display_scale_rgb(k_col_red, brightness_pct * wave);
            fb_set(fb, 0, 7, shimmer);
            fb_set(fb, 7, 7, shimmer);
        }

        /* Sticky unread reminder pulsing dot at top-left corner (0,0) */
        if (has_reminder) {
            float phase = (float)((now_us / 1000LL) % 1200LL) / 1200.0f;
            float wave = 0.3f + 0.7f * (0.5f - 0.5f * cosf(phase * 6.2831853f));
            fb_set(fb, 0, 0, display_scale_rgb(k_col_reminder_dot, brightness_pct * wave));
        }

        /* Offline / stale status pixel at top-right corner (7,0) */
        if (!wifi_connected || !fetch_ok) {
            fb_set(fb, 7, 0, display_scale_rgb(k_col_stale_dot, brightness_pct));
        }
    }

    for (int i = 0; i < MATRIX_LEDS; i++) {
        led_strip_set_pixel(s_disp.strip, (uint32_t)i, fb[i].r, fb[i].g, fb[i].b);
    }
    ESP_ERROR_CHECK_WITHOUT_ABORT(led_strip_refresh(s_disp.strip));
}

static void display_task(void *arg) {
    (void)arg;

    while (true) {
        tempo_state_t tempo_copy;
        display_light_state_t light_copy;
        notify_state_t notify_copy;
        timer_state_t timer_copy;
        gauge_state_t gauge_copy;
        rgb8_t canvas_copy[MATRIX_LEDS];
        bool has_reminder;
        bool night_quiet;
        int ota_copy;
        bool wifi_copy;
        bool fetch_ok_copy;
        float brightness;
        bool animating = false;
        const char *timer_event = NULL;
        int64_t now_us = esp_timer_get_time();

        xSemaphoreTake(s_disp.lock, portMAX_DELAY);

        /* Check timer completion / celebration timeout */
        if (s_disp.timer.active) {
            if (!s_disp.timer.celebrating) {
                int64_t total_us = (int64_t)s_disp.timer.duration_sec * 1000000LL;
                if ((now_us - s_disp.timer.start_us) >= total_us) {
                    s_disp.timer.celebrating = true;
                    s_disp.timer.celebrate_until_us = now_us + 5000000LL;
                    timer_event = "done";
                    s_disp.dirty = true;
                }
            } else if (now_us >= s_disp.timer.celebrate_until_us) {
                s_disp.timer.active = false;
                s_disp.timer.celebrating = false;
                timer_event = "idle";
                update_fade_target_locked(s_disp.cfg.fade_out_ms);
                s_disp.dirty = true;
            }
        }

        /* Re-evaluate smart night mode periodically in Tempo mode */
        night_quiet = is_night_quiet_now(s_disp.night_mode, s_disp.tempo.time_synced);
        if (s_disp.light.effect == DISPLAY_EFFECT_TEMPO) {
            update_fade_target_locked(s_disp.presence_active ? s_disp.cfg.fade_in_ms
                                                             : s_disp.cfg.fade_out_ms);
        }

        /* Advance smooth brightness fade */
        if (fabsf(s_disp.cur_brightness - s_disp.target_brightness) > 0.05f) {
            float elapsed_ms = (float)(now_us - s_disp.fade_start_us) / 1000.0f;
            float t = (s_disp.fade_duration_ms > 0)
                          ? (elapsed_ms / (float)s_disp.fade_duration_ms)
                          : 1.0f;
            if (t >= 1.0f) {
                s_disp.cur_brightness = s_disp.target_brightness;
            } else {
                float eased = display_ease_in_out(t);
                s_disp.cur_brightness =
                    s_disp.fade_start_brightness +
                    (s_disp.target_brightness - s_disp.fade_start_brightness) * eased;
                animating = true;
            }
            s_disp.dirty = true;
        }

        bool tempo_anim = (s_disp.ota_progress_pct < 0 &&
                           s_disp.light.effect == DISPLAY_EFFECT_TEMPO &&
                           (!s_disp.tempo.has_data ||
                            s_disp.reminder.active ||
                            (s_disp.tempo.today == TEMPO_COLOR_RED && s_disp.tempo.is_hp && !night_quiet)));
        bool fx_anim = (s_disp.ota_progress_pct < 0 &&
                        s_disp.light.power_on &&
                        effect_is_animated(s_disp.light.effect));

        if (s_disp.notify.active || s_disp.timer.active || tempo_anim || fx_anim) {
            animating = true;
            s_disp.dirty = true;
        }

        bool should_render = s_disp.dirty;
        s_disp.dirty = false;
        tempo_copy = s_disp.tempo;
        light_copy = s_disp.light;
        notify_copy = s_disp.notify;
        timer_copy = s_disp.timer;
        gauge_copy = s_disp.gauge;
        memcpy(canvas_copy, s_disp.canvas, sizeof(canvas_copy));
        has_reminder = s_disp.reminder.active;
        ota_copy = s_disp.ota_progress_pct;
        wifi_copy = s_disp.wifi_connected;
        fetch_ok_copy = s_disp.fetch_ok;
        brightness = s_disp.cur_brightness;

        xSemaphoreGive(s_disp.lock);

        if (timer_event && s_disp.cfg.on_timer_state) {
            s_disp.cfg.on_timer_state(timer_event, s_disp.cfg.cb_ctx);
        }

        if (should_render) {
            bool notify_done = false;
            render_frame(&tempo_copy, &light_copy, &notify_copy, &timer_copy,
                         &gauge_copy, canvas_copy, has_reminder, night_quiet,
                         ota_copy, wifi_copy, fetch_ok_copy, brightness, now_us, &notify_done);
            if (notify_done) {
                xSemaphoreTake(s_disp.lock, portMAX_DELAY);
                s_disp.notify.active = false;
                update_fade_target_locked(s_disp.cfg.fade_out_ms);
                s_disp.dirty = true;
                xSemaphoreGive(s_disp.lock);
                animating = true;
            }
        }

        if (animating) {
            ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(DISPLAY_FRAME_MS));
        } else {
            /* Wake every 30s to evaluate night-mode clock boundaries at ~0% CPU */
            ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(30000));
        }
    }
}

static void wake_display(void) {
    if (s_disp.task_handle) {
        xTaskNotifyGive(s_disp.task_handle);
    }
}

esp_err_t display_start(const display_config_t *config) {
    if (!config || !GPIO_IS_VALID_OUTPUT_GPIO(config->gpio_num)) {
        return ESP_ERR_INVALID_ARG;
    }

    memset(&s_disp, 0, sizeof(s_disp));
    s_disp.cfg = *config;
    s_disp.fetch_ok = true;
    s_disp.presence_active = true;
    s_disp.night_mode = config->night_mode;
    s_disp.ota_progress_pct = -1;
    s_disp.prev_is_hp = true;
    s_disp.fx.rng = 0x13572468U;

    s_disp.light.power_on = true;
    s_disp.light.effect = DISPLAY_EFFECT_TEMPO;
    s_disp.light.ha_brightness = (uint8_t)((config->brightness_active_pct * 255U) / 100U);
    s_disp.light.solid_color = (rgb8_t){255, 255, 255};

    s_disp.cur_brightness = (float)config->brightness_active_pct;
    s_disp.fade_start_brightness = s_disp.cur_brightness;
    s_disp.target_brightness = s_disp.cur_brightness;
    s_disp.dirty = true;

    s_disp.lock = xSemaphoreCreateMutex();
    if (!s_disp.lock) {
        return ESP_ERR_NO_MEM;
    }

    led_strip_config_t strip_cfg = {
        .strip_gpio_num = (uint32_t)config->gpio_num,
        .max_leds = MATRIX_LEDS,
        .led_model = LED_MODEL_WS2812,
        .color_component_format = LED_STRIP_COLOR_COMPONENT_FMT_GRB,
        .flags.invert_out = false,
    };

    led_strip_rmt_config_t rmt_cfg = {
        .clk_src = RMT_CLK_SRC_DEFAULT,
        .resolution_hz = DISPLAY_RMT_RES_HZ,
        .mem_block_symbols = 0,
        .flags.with_dma = false,
    };

    esp_err_t err = led_strip_new_rmt_device(&strip_cfg, &rmt_cfg, &s_disp.strip);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "led_strip_new_rmt_device failed: %s", esp_err_to_name(err));
        return err;
    }
    ESP_ERROR_CHECK(led_strip_clear(s_disp.strip));

    BaseType_t ok = xTaskCreate(display_task,
                                "display_task",
                                DISPLAY_TASK_STACK,
                                NULL,
                                DISPLAY_TASK_PRIO,
                                &s_disp.task_handle);
    if (ok != pdPASS) {
        return ESP_ERR_NO_MEM;
    }

    ESP_LOGI(TAG, "WS2812B 8x8 display started on GPIO %d (rot=%d, active=%u%%, dim=%u%%, night=%s)",
             (int)config->gpio_num, (int)config->rotation,
             config->brightness_active_pct, config->brightness_dim_pct,
             config->night_mode ? "on" : "off");
    return ESP_OK;
}

void display_set_tempo(const tempo_state_t *state, bool fetch_ok) {
    if (!state || !s_disp.lock) return;
    bool trigger_hc_celebration = false;

    xSemaphoreTake(s_disp.lock, portMAX_DELAY);
    if (s_disp.tempo.has_data && state->time_synced && s_disp.prev_is_hp && !state->is_hp &&
        (state->today == TEMPO_COLOR_WHITE || state->today == TEMPO_COLOR_RED)) {
        trigger_hc_celebration = true;
    }
    if (state->time_synced) {
        s_disp.prev_is_hp = state->is_hp;
    }
    s_disp.tempo = *state;
    s_disp.fetch_ok = fetch_ok;
    s_disp.dirty = true;
    xSemaphoreGive(s_disp.lock);

    if (trigger_hc_celebration) {
        display_show_notification("HC", (rgb8_t){0, 230, 90}, DISPLAY_ICON_CHECK, 2, 85, false);
    } else {
        wake_display();
    }
}

void display_set_wifi_connected(bool connected) {
    if (!s_disp.lock) return;
    xSemaphoreTake(s_disp.lock, portMAX_DELAY);
    s_disp.wifi_connected = connected;
    s_disp.dirty = true;
    xSemaphoreGive(s_disp.lock);
    wake_display();
}

void display_set_presence(bool present) {
    if (!s_disp.lock) return;
    xSemaphoreTake(s_disp.lock, portMAX_DELAY);
    bool rising = (!s_disp.presence_active && present);
    s_disp.presence_active = present;

    /* Replay sticky unread reminder when someone walks past (with cooldown) */
    if (rising && s_disp.reminder.active && !s_disp.notify.active && s_disp.ota_progress_pct < 0) {
        int64_t now = esp_timer_get_time();
        if ((now - s_disp.last_reminder_play_us) >= REMINDER_COOLDOWN_US) {
            s_disp.notify = s_disp.reminder;
            s_disp.notify.start_us = now;
            s_disp.notify.active = true;
            s_disp.last_reminder_play_us = now;
            ESP_LOGI(TAG, "Replaying sticky reminder on PIR motion: '%s'", s_disp.notify.text);
        }
    }

    update_fade_target_locked(present ? s_disp.cfg.fade_in_ms : s_disp.cfg.fade_out_ms);
    xSemaphoreGive(s_disp.lock);
    wake_display();
}

void display_set_brightness_limits(uint8_t active_pct, uint8_t dim_pct) {
    if (!s_disp.lock) return;
    if (active_pct < 5) active_pct = 5;
    if (active_pct > 100) active_pct = 100;
    if (dim_pct > 100) dim_pct = 100;

    xSemaphoreTake(s_disp.lock, portMAX_DELAY);
    s_disp.cfg.brightness_active_pct = active_pct;
    s_disp.cfg.brightness_dim_pct = dim_pct;
    update_fade_target_locked(300);
    s_disp.dirty = true;
    xSemaphoreGive(s_disp.lock);
    wake_display();
}

void display_set_night_mode(bool enabled) {
    if (!s_disp.lock) return;
    xSemaphoreTake(s_disp.lock, portMAX_DELAY);
    s_disp.night_mode = enabled;
    update_fade_target_locked(400);
    s_disp.dirty = true;
    xSemaphoreGive(s_disp.lock);
    wake_display();
}

void display_set_light(const display_light_state_t *light) {
    if (!light || !s_disp.lock) return;
    xSemaphoreTake(s_disp.lock, portMAX_DELAY);
    s_disp.light = *light;
    update_fade_target_locked(350);
    s_disp.dirty = true;
    xSemaphoreGive(s_disp.lock);
    wake_display();
}

void display_get_light(display_light_state_t *out) {
    if (!out || !s_disp.lock) return;
    xSemaphoreTake(s_disp.lock, portMAX_DELAY);
    *out = s_disp.light;
    xSemaphoreGive(s_disp.lock);
}

void display_show_notification(const char *utf8_text,
                               rgb8_t color,
                               display_icon_t icon,
                               uint8_t repeat,
                               uint16_t speed_ms,
                               bool sticky) {
    if (!s_disp.lock) return;
    char normalized[NOTIFY_MAX_TEXT_LEN] = {0};
    if (utf8_text && utf8_text[0] != '\0') {
        font5x7_normalize_utf8(utf8_text, normalized, sizeof(normalized));
    }
    if (normalized[0] == '\0' && icon == DISPLAY_ICON_NONE) {
        return;
    }

    ESP_LOGI(TAG, "Notification: '%s' (icon=%d, rgb=%u,%u,%u, repeat=%u, sticky=%d)",
             normalized, (int)icon, color.r, color.g, color.b, repeat, sticky ? 1 : 0);

    int64_t now = esp_timer_get_time();
    xSemaphoreTake(s_disp.lock, portMAX_DELAY);
    notify_state_t n = {0};
    strncpy(n.text, normalized, sizeof(n.text) - 1);
    n.color = color;
    n.icon = icon;
    n.repeat = (repeat > 0 && repeat <= 10) ? repeat : 2;
    n.speed_ms = (speed_ms >= 35 && speed_ms <= 300) ? speed_ms : 80;
    n.start_us = now;
    n.active = true;

    s_disp.notify = n;
    if (sticky) {
        s_disp.reminder = n;
        s_disp.last_reminder_play_us = now;
    }
    update_fade_target_locked(250);
    s_disp.dirty = true;
    xSemaphoreGive(s_disp.lock);
    wake_display();
}

void display_clear_reminder(void) {
    if (!s_disp.lock) return;
    xSemaphoreTake(s_disp.lock, portMAX_DELAY);
    s_disp.reminder.active = false;
    s_disp.dirty = true;
    xSemaphoreGive(s_disp.lock);
    ESP_LOGI(TAG, "Sticky reminder cleared");
    wake_display();
}

bool display_has_reminder(void) {
    if (!s_disp.lock) return false;
    xSemaphoreTake(s_disp.lock, portMAX_DELAY);
    bool r = s_disp.reminder.active;
    xSemaphoreGive(s_disp.lock);
    return r;
}

void display_start_timer(uint32_t duration_sec, rgb8_t color) {
    if (!s_disp.lock) return;
    const char *state_str = (duration_sec > 0) ? "running" : "idle";
    xSemaphoreTake(s_disp.lock, portMAX_DELAY);
    if (duration_sec == 0) {
        s_disp.timer.active = false;
        s_disp.timer.celebrating = false;
        update_fade_target_locked(s_disp.cfg.fade_out_ms);
    } else {
        s_disp.timer.active = true;
        s_disp.timer.celebrating = false;
        s_disp.timer.duration_sec = duration_sec;
        s_disp.timer.color = (color.r == 0 && color.g == 0 && color.b == 0)
                                 ? (rgb8_t){0, 220, 180}
                                 : color;
        s_disp.timer.start_us = esp_timer_get_time();
        update_fade_target_locked(250);
    }
    s_disp.dirty = true;
    xSemaphoreGive(s_disp.lock);

    if (s_disp.cfg.on_timer_state) {
        s_disp.cfg.on_timer_state(state_str, s_disp.cfg.cb_ctx);
    }
    ESP_LOGI(TAG, "Visual timer -> %s (%lus)", state_str, (unsigned long)duration_sec);
    wake_display();
}

void display_push_gauge(int value_pct, bool solar_export, bool switch_to_gauge) {
    if (!s_disp.lock) return;
    if (value_pct < 0) {
        solar_export = true;
        value_pct = -value_pct;
    }
    if (value_pct > 100) value_pct = 100;

    xSemaphoreTake(s_disp.lock, portMAX_DELAY);
    for (int i = 0; i < MATRIX_WIDTH - 1; i++) {
        s_disp.gauge.cols[i] = s_disp.gauge.cols[i + 1];
        s_disp.gauge.solar_export[i] = s_disp.gauge.solar_export[i + 1];
    }
    s_disp.gauge.cols[MATRIX_WIDTH - 1] = (uint8_t)value_pct;
    s_disp.gauge.solar_export[MATRIX_WIDTH - 1] = solar_export;
    if (switch_to_gauge) {
        s_disp.light.power_on = true;
        s_disp.light.effect = DISPLAY_EFFECT_GAUGE;
        update_fade_target_locked(250);
    }
    s_disp.dirty = true;
    xSemaphoreGive(s_disp.lock);
    wake_display();
}

void display_set_canvas(const rgb8_t pixels[MATRIX_LEDS], bool activate_canvas) {
    if (!pixels || !s_disp.lock) return;
    xSemaphoreTake(s_disp.lock, portMAX_DELAY);
    memcpy(s_disp.canvas, pixels, sizeof(s_disp.canvas));
    if (activate_canvas) {
        s_disp.light.power_on = true;
        s_disp.light.effect = DISPLAY_EFFECT_CANVAS;
        update_fade_target_locked(250);
    }
    s_disp.dirty = true;
    xSemaphoreGive(s_disp.lock);
    wake_display();
}

void display_set_canvas_pixel(int x, int y, rgb8_t color, bool activate_canvas) {
    if (!s_disp.lock || x < 0 || x >= MATRIX_WIDTH || y < 0 || y >= MATRIX_HEIGHT) return;
    xSemaphoreTake(s_disp.lock, portMAX_DELAY);
    s_disp.canvas[y * MATRIX_WIDTH + x] = color;
    if (activate_canvas) {
        s_disp.light.power_on = true;
        s_disp.light.effect = DISPLAY_EFFECT_CANVAS;
        update_fade_target_locked(250);
    }
    s_disp.dirty = true;
    xSemaphoreGive(s_disp.lock);
    wake_display();
}

void display_get_canvas(rgb8_t out_pixels[MATRIX_LEDS]) {
    if (!out_pixels || !s_disp.lock) return;
    xSemaphoreTake(s_disp.lock, portMAX_DELAY);
    memcpy(out_pixels, s_disp.canvas, sizeof(s_disp.canvas));
    xSemaphoreGive(s_disp.lock);
}

void display_set_ota_progress(int pct) {
    if (!s_disp.lock) return;
    xSemaphoreTake(s_disp.lock, portMAX_DELAY);
    s_disp.ota_progress_pct = pct;
    update_fade_target_locked(200);
    s_disp.dirty = true;
    xSemaphoreGive(s_disp.lock);
    wake_display();
}
