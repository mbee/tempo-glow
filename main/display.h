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
} display_config_t;

typedef enum {
    DISPLAY_EFFECT_TEMPO = 0,
    DISPLAY_EFFECT_SOLID,
    DISPLAY_EFFECT_SMILE,
    DISPLAY_EFFECT_WINK,
    DISPLAY_EFFECT_LOVE,
    DISPLAY_EFFECT_COOL,
    DISPLAY_EFFECT_PARTY,
} display_effect_t;

typedef struct {
    bool power_on;          /* HA Light ON/OFF */
    display_effect_t effect;
    uint8_t ha_brightness;  /* 0..255 (used in Solid / Smiley effects) */
    rgb8_t solid_color;
} display_light_state_t;

/**
 * Convert between display_effect_t and its Home Assistant effect name.
 */
const char *display_effect_name(display_effect_t effect);
bool display_effect_from_name(const char *name, display_effect_t *out);

/**
 * Initialize the 8x8 WS2812B LED matrix and start the smooth renderer task.
 */
esp_err_t display_start(const display_config_t *config);

/**
 * Update the Tempo colors and fetch health status shown on the matrix.
 */
void display_set_tempo(const tempo_state_t *state, bool fetch_ok);

/**
 * Update Wi-Fi connectivity status (affects boot animation / offline indicator).
 */
void display_set_wifi_connected(bool connected);

/**
 * Smoothly transition between active (undimmed) and idle (dimmed) brightness.
 */
void display_set_presence(bool present);

/**
 * Update active & idle brightness limits at runtime (e.g. from Home Assistant).
 */
void display_set_brightness_limits(uint8_t active_pct, uint8_t dim_pct);

/**
 * Control the matrix from Home Assistant's Light entity (power, Solid RGB vs Tempo).
 */
void display_set_light(const display_light_state_t *light);

/**
 * Query the current HA Light state.
 */
void display_get_light(display_light_state_t *out);

/**
 * Display a temporary notification (scrolling text and/or 8x8 icon) at active brightness,
 * then automatically return to the normal Tempo/Light display.
 */
void display_show_notification(const char *utf8_text,
                               rgb8_t color,
                               display_icon_t icon,
                               uint8_t repeat,
                               uint16_t speed_ms);

/**
 * Show an OTA flashing progress bar on the 8x8 matrix (pct in 0..100),
 * or pass -1 to exit OTA overlay and return to normal display.
 */
void display_set_ota_progress(int pct);

#ifdef __cplusplus
}
#endif
