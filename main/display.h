#pragma once

#include "display_logic.h"
#include "driver/gpio.h"
#include "esp_err.h"
#include "font5x7.h"
#include "tempo_logic.h"
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    gpio_num_t gpio_num;
    matrix_rotation_t rotation;
    bool serpentine;
    uint8_t brightness_active_pct; /* Brightness when someone is nearby (5..100) */
    uint8_t brightness_dim_pct;    /* Brightness when idle (0..100; 0 = off) */
    uint32_t fade_in_ms;           /* Smooth undim transition duration */
    uint32_t fade_out_ms;          /* Smooth dim transition duration */
    bool night_mode;               /* Smart quiet night mode (23:00-06:30) */
    void (*on_timer_state)(const char *state, void *ctx); /* "running"/"done"/"idle" */
    void *cb_ctx;
} display_config_t;

typedef enum {
    DISPLAY_EFFECT_TEMPO = 0,
    DISPLAY_EFFECT_SOLID,
    DISPLAY_EFFECT_SMILE,
    DISPLAY_EFFECT_WINK,
    DISPLAY_EFFECT_LOVE,
    DISPLAY_EFFECT_COOL,
    DISPLAY_EFFECT_PARTY,
    DISPLAY_EFFECT_FIRE,
    DISPLAY_EFFECT_MATRIX,
    DISPLAY_EFFECT_PLASMA,
    DISPLAY_EFFECT_LIFE,
    DISPLAY_EFFECT_RAIN,
    DISPLAY_EFFECT_GAUGE,
    DISPLAY_EFFECT_CANVAS,
} display_effect_t;

typedef struct {
    bool power_on;         /* HA Light ON/OFF */
    display_effect_t effect;
    uint8_t ha_brightness; /* 0..255 (used in non-Tempo effects) */
    rgb8_t solid_color;
} display_light_state_t;

const char *display_effect_name(display_effect_t effect);
bool display_effect_from_name(const char *name, display_effect_t *out);

esp_err_t display_start(const display_config_t *config);

void display_set_tempo(const tempo_state_t *state, bool fetch_ok);
void display_set_wifi_connected(bool connected);
void display_set_presence(bool present);
void display_set_brightness_limits(uint8_t active_pct, uint8_t dim_pct);
void display_set_night_mode(bool enabled);

void display_set_light(const display_light_state_t *light);
void display_get_light(display_light_state_t *out);

/**
 * Show a scrolling text and/or 8x8 icon notification.
 * If sticky is true, the notification is saved as a presence-gated reminder that
 * replays automatically whenever someone walks past the PIR sensor until cleared.
 */
void display_show_notification(const char *utf8_text,
                               rgb8_t color,
                               display_icon_t icon,
                               uint8_t repeat,
                               uint16_t speed_ms,
                               bool sticky);

/**
 * Dismiss any active sticky reminder.
 */
void display_clear_reminder(void);
bool display_has_reminder(void);

/**
 * Start or cancel the 64-LED visual hourglass timer (duration_sec == 0 cancels).
 */
void display_start_timer(uint32_t duration_sec, rgb8_t color);

/**
 * Push a new sample (0..100, or negative for solar export) to the 8-column power/solar gauge.
 * If switch_to_gauge is true, switches the display effect to Gauge.
 */
void display_push_gauge(int value_pct, bool solar_export, bool switch_to_gauge);

/**
 * Update the 64-pixel custom canvas (row-major 8x8 RGB) and optionally switch to Canvas effect.
 */
void display_set_canvas(const rgb8_t pixels[MATRIX_LEDS], bool activate_canvas);
void display_set_canvas_pixel(int x, int y, rgb8_t color, bool activate_canvas);
void display_get_canvas(rgb8_t out_pixels[MATRIX_LEDS]);

/**
 * Show an OTA flashing progress bar (0..100), or -1 to exit OTA overlay.
 */
void display_set_ota_progress(int pct);

#ifdef __cplusplus
}
#endif
