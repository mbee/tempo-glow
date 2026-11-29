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
#define DISPLAY_FRAME_MS     20                 /* 50 FPS during smooth fades */
#define DISPLAY_TASK_STACK   4096
#define DISPLAY_TASK_PRIO    5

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
static const rgb8_t k_col_unknown_dots  = {90, 65, 15}; /* Soft warm amber-dim */
static const rgb8_t k_col_boot_pulse    = {0, 140, 220};
static const rgb8_t k_col_stale_dot     = {200, 70, 0}; /* Subtle orange corner dot */

static struct {
    display_config_t cfg;
    led_strip_handle_t strip;
    SemaphoreHandle_t lock;
    TaskHandle_t task_handle;

    tempo_state_t tempo;
    bool wifi_connected;
    bool fetch_ok;
    bool presence_active;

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
        case TEMPO_COLOR_BLUE:
            return k_col_blue;
        case TEMPO_COLOR_WHITE:
            return k_col_white;
        case TEMPO_COLOR_RED:
            return k_col_red;
        default:
            return k_col_unknown_dots;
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

static void render_frame(const tempo_state_t *tempo,
                         bool wifi_connected,
                         bool fetch_ok,
                         float brightness_pct,
                         int64_t now_us) {
    rgb8_t fb[MATRIX_LEDS];
    memset(fb, 0, sizeof(fb));

    if (!tempo->has_data) {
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

        if (!s_disp.tempo.has_data) {
            animating = true;
            s_disp.dirty = true;
        }

        bool should_render = s_disp.dirty;
        s_disp.dirty = false;
        tempo_copy = s_disp.tempo;
        wifi_copy = s_disp.wifi_connected;
        fetch_ok_copy = s_disp.fetch_ok;
        brightness = s_disp.cur_brightness;

        xSemaphoreGive(s_disp.lock);

        if (should_render) {
            render_frame(&tempo_copy, wifi_copy, fetch_ok_copy, brightness, now_us);
        }

        if (animating) {
            ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(DISPLAY_FRAME_MS));
        } else {
            /* Steady state: 0% CPU until Tempo, Wi-Fi, or PIR state changes */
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
    s_disp.presence_active = true; /* Start bright at boot for immediate visual feedback */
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
        .mem_block_symbols = 0, /* Use target default (48 on ESP32-C6) */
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
    float new_target = present ? (float)s_disp.cfg.brightness_active_pct
                               : (float)s_disp.cfg.brightness_dim_pct;
    if (fabsf(new_target - s_disp.target_brightness) > 0.05f) {
        s_disp.presence_active = present;
        s_disp.fade_start_brightness = s_disp.cur_brightness;
        s_disp.target_brightness = new_target;
        s_disp.fade_start_us = esp_timer_get_time();
        s_disp.fade_duration_ms = present ? s_disp.cfg.fade_in_ms : s_disp.cfg.fade_out_ms;
        s_disp.dirty = true;
    }
    xSemaphoreGive(s_disp.lock);
    wake_display();
}
