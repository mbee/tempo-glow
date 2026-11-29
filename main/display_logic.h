#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define MATRIX_WIDTH  8
#define MATRIX_HEIGHT 8
#define MATRIX_LEDS   (MATRIX_WIDTH * MATRIX_HEIGHT)

typedef struct {
    uint8_t r;
    uint8_t g;
    uint8_t b;
} rgb8_t;

typedef enum {
    MATRIX_ROT_0 = 0,
    MATRIX_ROT_90 = 1,
    MATRIX_ROT_180 = 2,
    MATRIX_ROT_270 = 3,
} matrix_rotation_t;

/**
 * Map logical (x, y) coordinates on an 8x8 matrix (origin top-left)
 * to a physical WS2812B LED index [0..63], applying rotation and optional
 * serpentine row wiring. Returns -1 if out of bounds.
 */
int display_map_xy(int x, int y, matrix_rotation_t rotation, bool serpentine);

/**
 * Scale an RGB color by a perceptual brightness percentage [0..100]
 * using gamma correction so dimming/undimming looks visually smooth.
 */
rgb8_t display_scale_rgb(rgb8_t color, float brightness_pct);

/**
 * Smoothstep easing function for t in [0.0, 1.0].
 */
float display_ease_in_out(float t);

#ifdef __cplusplus
}
#endif
