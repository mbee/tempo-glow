#pragma once

#include "display_logic.h"
#include "driver/gpio.h"
#include "esp_err.h"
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
    uint8_t brightness_active_pct; /* Brightness when someone is nearby (0..100) */
    uint8_t brightness_dim_pct;    /* Brightness when idle (0..100; 0 = off) */
    uint32_t fade_in_ms;           /* Smooth undim transition duration */
    uint32_t fade_out_ms;          /* Smooth dim transition duration */
} display_config_t;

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

#ifdef __cplusplus
}
#endif
