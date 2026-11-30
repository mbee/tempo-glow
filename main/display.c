#include "display.h"

#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "led_strip.h"
#include <math.h>
#include <string.h>

static const char *TAG = "display";

#define DISPLAY_RMT_RES_HZ   (10 * 1000 * 1000) /* 10 MHz */
#define DISPLAY_FRAME_MS     20                 /* 50 FPS during fades & scrolling */
#define DISPLAY_TASK_STACK   4096
#define DISPLAY_TASK_PRIO    5
#define NOTIFY_MAX_TEXT_LEN  96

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

/* Pending / unknown 2-pixel diagonal so it is never confused with a White day */
static const px_t k_today_unknown[] = {
    {1, 5}, {2, 6},
};
static const px_t k_tomorrow_unknown[] = {
    {5, 5}, {6, 6},
};

/* Base RGB palette before brightness/gamma scaling */
static const rgb8_t k_col_blue          = {0, 90, 255};
static const rgb8_t k_col_white         = {255, 255, 255};
static const rgb8_t k_col_red           = {255, 18, 0};
static const rgb8_t k_col_arrow_normal  = {140, 140, 150};
static const rgb8_t k_col_arrow_pending = {50, 50, 60};
static const rgb8_t k_col_unknown_dots  = {90, 65, 15};
static const rgb8_t k_col_boot_pulse    = {0, 140, 220};
static const rgb8_t k_col_stale_dot     = {200, 70, 0};
static const rgb8_t k_col_ota_bar       = {0, 200, 255};
static const rgb8_t k_col_ota_done      = {0, 255, 80};

/* Multi-color smiley palette */
static const rgb8_t k_smiley_palette[] = {
    {0, 0, 0},       /* 0: '.' off / high-contrast eyes & mouth */
    {255, 185, 0},   /* 1: 'Y' warm golden smiley face */
    {255, 50, 95},   /* 2: 'P' rosy pink cheeks */
    {255, 18, 25},   /* 3: 'R' bright red hearts / tongue */
    {0, 60, 210},    /* 4: 'B' sunglasses frame */
    {0, 210, 255},   /* 5: 'C' sunglasses cyan lens */
    {255, 255, 255}, /* 6: 'W' white glint */
    {130, 55, 0},    /* 7: 'O' soft wink crease */
};

static rgb8_t smiley_char_color(char ch) {
    switch (ch) {
        case 'Y': return k_smiley_palette[1];
        case 'P': return k_smiley_palette[2];
        case 'R': return k_smiley_palette[3];
        case 'B': return k_smiley_palette[4];
        case 'C': return k_smiley_palette[5];
        case 'W': return k_smiley_palette[6];
        case 'O': return k_smiley_palette[7];
        default:  return k_smiley_palette[0];
    }
}

static const char *k_art_smile[8] = {
    "..YYYY..",
    ".YYYYYY.",
    "YY.YY.YY",
    "YYYYYYYY",
    "YP.YY.PY",
    "YYY..YYY",
    ".YYYYYY.",
    "..YYYY..",
};

static const char *k_art_wink[8] = {
    "..YYYY..",
    ".YYYYYY.",
    "YY.YYOYY",
    "YYYYYYYY",
    "YP.YY.PY",
    "YYY..RYY",
    ".YYYYRY.",
    "..YYYY..",
};

static const char *k_art_love[8] = {
    "..YYYY..",
    "R.RYYR.R",
    "RRRYYRRR",
    ".R.YY.R.",
    "YY.YY.YY",
    "YYY..YYY",
    ".YYYYYY.",
    "..YYYY..",
};

static const char *k_art_cool[8] = {
    "..YYYY..",
    ".YYYYYY.",
    "BWCBBWCB",
    "YCCYYCCY",
    "YYYYYYYY",
    "YYY...YY",
    ".YYYYYY.",
    "..YYYY..",
};

static const rgb8_t k_confetti_colors[6] = {
    {255, 30, 120}, /* magenta */
    {0, 220, 255},  /* cyan */
    {60, 255, 70},  /* lime */
    {255, 110, 0},  /* orange */
    {170, 50, 255}, /* violet */
    {255, 255, 80}, /* sparkle yellow */
};

const char *display_effect_name(display_effect_t effect) {
    switch (effect) {
        case DISPLAY_EFFECT_SOLID: return "Solid";
        case DISPLAY_EFFECT_SMILE: return "Smile";
        case DISPLAY_EFFECT_WINK:  return "Wink";
        case DISPLAY_EFFECT_LOVE:  return "Love";
        case DISPLAY_EFFECT_COOL:  return "Cool";
        case DISPLAY_EFFECT_PARTY: return "Party";
        default:                   return "Tempo";
    }
}

bool display_effect_from_name(const char *name, display_effect_t *out) {
    if (!name || !out) return false;
    if (strcmp(name, "Tempo") == 0) { *out = DISPLAY_EFFECT_TEMPO; return true; }
    if (strcmp(name, "Solid") == 0) { *out = DISPLAY_EFFECT_SOLID; return true; }
    if (strcmp(name, "Smile") == 0) { *out = DISPLAY_EFFECT_SMILE; return true; }
    if (strcmp(name, "Wink")  == 0) { *out = DISPLAY_EFFECT_WINK;  return true; }
    if (strcmp(name, "Love")  == 0) { *out = DISPLAY_EFFECT_LOVE;  return true; }
    if (strcmp(name, "Cool")  == 0) { *out = DISPLAY_EFFECT_COOL;  return true; }
    if (strcmp(name, "Party") == 0) { *out = DISPLAY_EFFECT_PARTY; return true; }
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

static struct {
    display_config_t cfg;
    led_strip_handle_t strip;
    SemaphoreHandle_t lock;
    TaskHandle_t task_handle;

    tempo_state_t tempo;
    bool wifi_connected;
    bool fetch_ok;
    bool presence_active;

    display_light_state_t light;
    notify_state_t notify;
    int ota_progress_pct; /* -1 when idle */

    /* Smooth brightness fade state */
    float cur_brightness;
    float fade_start_brightness;
    float target_brightness;
    int64_t fade_start_us;
    uint32_t fade_duration_ms;
    bool dirty;
} s_disp = {0};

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
            if (ch == '.') {
                continue;
            }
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
            /* Open smile for 2.1s, cheeky wink + red tongue for 0.7s */
            bool winking = ((ms % 2800LL) >= 2100LL);
            fb_draw_smiley_art(fb, winking ? k_art_wink : k_art_smile, brightness_pct, 1.0f);
            break;
        }

        case DISPLAY_EFFECT_LOVE: {
            /* Gently pulsing red heart eyes */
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
            /* Twinkling rainbow confetti in the 4 outer corners around the round face */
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

static bool effect_is_animated(display_effect_t eff) {
    return (eff == DISPLAY_EFFECT_WINK ||
            eff == DISPLAY_EFFECT_LOVE ||
            eff == DISPLAY_EFFECT_PARTY);
}

static float compute_desired_brightness_locked(void) {
    if (s_disp.ota_progress_pct >= 0) {
        return (float)s_disp.cfg.brightness_active_pct;
    }
    if (s_disp.notify.active) {
        return (float)s_disp.cfg.brightness_active_pct;
    }
    if (!s_disp.light.power_on) {
        return 0.0f;
    }
    if (s_disp.light.effect != DISPLAY_EFFECT_TEMPO) {
        return ((float)s_disp.light.ha_brightness / 255.0f) * 100.0f;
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

/* Render notification frame; returns false when notification finished */
static bool render_notification(rgb8_t fb[MATRIX_LEDS],
                                const notify_state_t *n,
                                float brightness_pct,
                                int64_t now_us) {
    int64_t elapsed_ms = (now_us - n->start_us) / 1000LL;
    if (elapsed_ms < 0) {
        elapsed_ms = 0;
    }

    size_t text_len = strlen(n->text);
    rgb8_t col = display_scale_rgb(n->color, brightness_pct);

    /* Icon-only alert: pulse gently for 4 seconds */
    if (text_len == 0 && n->icon != DISPLAY_ICON_NONE) {
        int64_t total_ms = (int64_t)n->repeat * 2000LL;
        if (total_ms < 2500LL) total_ms = 2500LL;
        if (elapsed_ms >= total_ms) {
            return false;
        }
        float phase = (float)(elapsed_ms % 1000LL) / 1000.0f;
        float wave = 0.45f + 0.55f * (0.5f - 0.5f * cosf(phase * 6.2831853f));
        fb_draw_icon(fb, n->icon, 0, display_scale_rgb(n->color, brightness_pct * wave));
        return true;
    }

    if (text_len == 0) {
        return false;
    }

    int icon_cols = (n->icon != DISPLAY_ICON_NONE) ? 10 : 0; /* 8px icon + 2px gap */
    int content_cols = icon_cols + (int)text_len * FONT5X7_ADVANCE;
    int pass_cols = MATRIX_WIDTH + content_cols; /* Scroll fully in from right and off left */
    int total_cols = pass_cols * (n->repeat > 0 ? (int)n->repeat : 1);

    int step = (int)(elapsed_ms / (n->speed_ms > 20 ? n->speed_ms : 20));
    if (step >= total_cols) {
        return false;
    }

    int pass_col = step % pass_cols;
    int origin_x = MATRIX_WIDTH - pass_col;

    if (n->icon != DISPLAY_ICON_NONE) {
        fb_draw_icon(fb, n->icon, origin_x, col);
    }

    int text_start_x = origin_x + icon_cols;
    for (size_t ci = 0; ci < text_len; ci++) {
        int gx = text_start_x + (int)ci * FONT5X7_ADVANCE;
        if (gx + FONT5X7_WIDTH <= 0 || gx >= MATRIX_WIDTH) {
            continue;
        }
        const uint8_t *glyph = font5x7_glyph((uint8_t)n->text[ci]);
        for (int c = 0; c < FONT5X7_WIDTH; c++) {
            int dx = gx + c;
            if (dx < 0 || dx >= MATRIX_WIDTH) {
                continue;
            }
            uint8_t col_bits = glyph[c];
            for (int r = 0; r < FONT5X7_HEIGHT; r++) {
                if (col_bits & (1U << r)) {
                    fb_set(fb, dx, r + 1, col); /* Center 7px tall font on rows 1..7 */
                }
            }
        }
    }

    return true;
}

static void render_frame(const tempo_state_t *tempo,
                         const display_light_state_t *light,
                         const notify_state_t *notify,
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
        /* OTA flashing progress bar: fill 0..64 LEDs row-by-row */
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
    } else if (light->effect == DISPLAY_EFFECT_SOLID) {
        rgb8_t c = display_scale_rgb(light->solid_color, brightness_pct);
        for (int y = 0; y < MATRIX_HEIGHT; y++) {
            for (int x = 0; x < MATRIX_WIDTH; x++) {
                fb_set(fb, x, y, c);
            }
        }
    } else if (light->effect != DISPLAY_EFFECT_TEMPO) {
        render_smiley(fb, light->effect, brightness_pct, now_us);
    } else if (!tempo->has_data) {
        /* Booting / waiting for initial Wi-Fi & Tempo fetch: smooth breathing 2x2 center */
        float phase = (float)((now_us / 1000LL) % 1600LL) / 1600.0f;
        float wave = 0.25f + 0.75f * (0.5f - 0.5f * cosf(phase * 6.2831853f));
        rgb8_t pulse_col = wifi_connected ? k_col_boot_pulse : k_col_stale_dot;
        rgb8_t scaled = display_scale_rgb(pulse_col, brightness_pct * wave);
        fb_set(fb, 3, 3, scaled);
        fb_set(fb, 4, 3, scaled);
        fb_set(fb, 3, 4, scaled);
        fb_set(fb, 4, 4, scaled);
    } else {
        /* Today arrow + color block */
        fb_draw_pixels(fb, k_today_arrow,
                       sizeof(k_today_arrow) / sizeof(k_today_arrow[0]),
                       display_scale_rgb(k_col_arrow_normal, brightness_pct));

        if (tempo->today != TEMPO_COLOR_UNKNOWN) {
            fb_draw_pixels(fb, k_today_block,
                           sizeof(k_today_block) / sizeof(k_today_block[0]),
                           display_scale_rgb(tempo_to_rgb(tempo->today), brightness_pct));
        } else {
            fb_draw_pixels(fb, k_today_unknown,
                           sizeof(k_today_unknown) / sizeof(k_today_unknown[0]),
                           display_scale_rgb(k_col_unknown_dots, brightness_pct));
        }

        /* Tomorrow arrow + color block (or subtle pending indicator if not announced yet) */
        if (tempo->tomorrow != TEMPO_COLOR_UNKNOWN) {
            fb_draw_pixels(fb, k_tomorrow_arrow,
                           sizeof(k_tomorrow_arrow) / sizeof(k_tomorrow_arrow[0]),
                           display_scale_rgb(k_col_arrow_normal, brightness_pct));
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

        /* Tiny corner status pixel if Wi-Fi dropped or latest API fetch failed */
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
        int ota_copy;
        bool wifi_copy;
        bool fetch_ok_copy;
        float brightness;
        bool animating = false;
        int64_t now_us = esp_timer_get_time();

        xSemaphoreTake(s_disp.lock, portMAX_DELAY);

        /* Advance smooth fade if target differs from current */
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

        bool tempo_booting = (s_disp.ota_progress_pct < 0 &&
                              s_disp.light.effect == DISPLAY_EFFECT_TEMPO &&
                              !s_disp.tempo.has_data);
        bool smiley_anim = (s_disp.ota_progress_pct < 0 &&
                            s_disp.light.power_on &&
                            effect_is_animated(s_disp.light.effect));

        if (s_disp.notify.active || tempo_booting || smiley_anim) {
            animating = true;
            s_disp.dirty = true;
        }

        bool should_render = s_disp.dirty;
        s_disp.dirty = false;
        tempo_copy = s_disp.tempo;
        light_copy = s_disp.light;
        notify_copy = s_disp.notify;
        ota_copy = s_disp.ota_progress_pct;
        wifi_copy = s_disp.wifi_connected;
        fetch_ok_copy = s_disp.fetch_ok;
        brightness = s_disp.cur_brightness;

        xSemaphoreGive(s_disp.lock);

        if (should_render) {
            bool notify_done = false;
            render_frame(&tempo_copy, &light_copy, &notify_copy, ota_copy,
                         wifi_copy, fetch_ok_copy, brightness, now_us, &notify_done);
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
            /* Steady state: 0% CPU until Tempo, Wi-Fi, PIR, HA, or OTA state changes */
            ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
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
    s_disp.ota_progress_pct = -1;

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

    ESP_LOGI(TAG, "WS2812B 8x8 display started on GPIO %d (rot=%d, active=%u%%, dim=%u%%)",
             (int)config->gpio_num, (int)config->rotation,
             config->brightness_active_pct, config->brightness_dim_pct);
    return ESP_OK;
}

void display_set_tempo(const tempo_state_t *state, bool fetch_ok) {
    if (!state || !s_disp.lock) {
        return;
    }
    xSemaphoreTake(s_disp.lock, portMAX_DELAY);
    s_disp.tempo = *state;
    s_disp.fetch_ok = fetch_ok;
    s_disp.dirty = true;
    xSemaphoreGive(s_disp.lock);
    wake_display();
}

void display_set_wifi_connected(bool connected) {
    if (!s_disp.lock) {
        return;
    }
    xSemaphoreTake(s_disp.lock, portMAX_DELAY);
    s_disp.wifi_connected = connected;
    s_disp.dirty = true;
    xSemaphoreGive(s_disp.lock);
    wake_display();
}

void display_set_presence(bool present) {
    if (!s_disp.lock) {
        return;
    }
    xSemaphoreTake(s_disp.lock, portMAX_DELAY);
    s_disp.presence_active = present;
    update_fade_target_locked(present ? s_disp.cfg.fade_in_ms : s_disp.cfg.fade_out_ms);
    xSemaphoreGive(s_disp.lock);
    wake_display();
}

void display_set_brightness_limits(uint8_t active_pct, uint8_t dim_pct) {
    if (!s_disp.lock) {
        return;
    }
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

void display_set_light(const display_light_state_t *light) {
    if (!light || !s_disp.lock) {
        return;
    }
    xSemaphoreTake(s_disp.lock, portMAX_DELAY);
    s_disp.light = *light;
    update_fade_target_locked(350);
    s_disp.dirty = true;
    xSemaphoreGive(s_disp.lock);
    wake_display();
}

void display_get_light(display_light_state_t *out) {
    if (!out || !s_disp.lock) {
        return;
    }
    xSemaphoreTake(s_disp.lock, portMAX_DELAY);
    *out = s_disp.light;
    xSemaphoreGive(s_disp.lock);
}

void display_show_notification(const char *utf8_text,
                               rgb8_t color,
                               display_icon_t icon,
                               uint8_t repeat,
                               uint16_t speed_ms) {
    if (!s_disp.lock) {
        return;
    }
    char normalized[NOTIFY_MAX_TEXT_LEN] = {0};
    if (utf8_text && utf8_text[0] != '\0') {
        font5x7_normalize_utf8(utf8_text, normalized, sizeof(normalized));
    }
    if (normalized[0] == '\0' && icon == DISPLAY_ICON_NONE) {
        return;
    }

    ESP_LOGI(TAG, "Notification: '%s' (icon=%d, rgb=%u,%u,%u, repeat=%u)",
             normalized, (int)icon, color.r, color.g, color.b, repeat);

    xSemaphoreTake(s_disp.lock, portMAX_DELAY);
    strncpy(s_disp.notify.text, normalized, sizeof(s_disp.notify.text) - 1);
    s_disp.notify.text[sizeof(s_disp.notify.text) - 1] = '\0';
    s_disp.notify.color = color;
    s_disp.notify.icon = icon;
    s_disp.notify.repeat = (repeat > 0 && repeat <= 10) ? repeat : 2;
    s_disp.notify.speed_ms = (speed_ms >= 35 && speed_ms <= 300) ? speed_ms : 80;
    s_disp.notify.start_us = esp_timer_get_time();
    s_disp.notify.active = true;
    update_fade_target_locked(250);
    s_disp.dirty = true;
    xSemaphoreGive(s_disp.lock);
    wake_display();
}

void display_set_ota_progress(int pct) {
    if (!s_disp.lock) {
        return;
    }
    xSemaphoreTake(s_disp.lock, portMAX_DELAY);
    s_disp.ota_progress_pct = pct;
    update_fade_target_locked(200);
    s_disp.dirty = true;
    xSemaphoreGive(s_disp.lock);
    wake_display();
}
