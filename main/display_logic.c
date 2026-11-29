#include "display_logic.h"

#include <math.h>

int display_map_xy(int x, int y, matrix_rotation_t rotation, bool serpentine) {
    if (x < 0 || x >= MATRIX_WIDTH || y < 0 || y >= MATRIX_HEIGHT) {
        return -1;
    }

    int rx = x;
    int ry = y;
    switch (rotation) {
        case MATRIX_ROT_0:
            rx = x;
            ry = y;
            break;
        case MATRIX_ROT_90:
            rx = (MATRIX_WIDTH - 1) - y;
            ry = x;
            break;
        case MATRIX_ROT_180:
            rx = (MATRIX_WIDTH - 1) - x;
            ry = (MATRIX_HEIGHT - 1) - y;
            break;
        case MATRIX_ROT_270:
            rx = y;
            ry = (MATRIX_HEIGHT - 1) - x;
            break;
        default:
            return -1;
    }

    if (serpentine && (ry % 2 == 1)) {
        rx = (MATRIX_WIDTH - 1) - rx;
    }

    return ry * MATRIX_WIDTH + rx;
}

static uint8_t scale_channel(uint8_t value, float factor, bool preserve_nonzero) {
    if (value == 0 || factor <= 0.0f) {
        return 0;
    }
    float scaled = (float)value * factor;
    int rounded = (int)(scaled + 0.5f);
    if (rounded > 255) {
        rounded = 255;
    }
    /* Keep strong color channels visible (>= 1) at very low non-zero dim levels */
    if (rounded == 0 && preserve_nonzero && value >= 64) {
        rounded = 1;
    }
    return (uint8_t)rounded;
}

rgb8_t display_scale_rgb(rgb8_t color, float brightness_pct) {
    if (brightness_pct <= 0.0f) {
        return (rgb8_t){0, 0, 0};
    }
    if (brightness_pct >= 100.0f) {
        return color;
    }

    /* Perceptual gamma ~1.8 gives smooth low-end dimming on WS2812B LEDs */
    float norm = brightness_pct / 100.0f;
    float factor = powf(norm, 1.8f);
    bool preserve = (brightness_pct >= 1.0f);

    return (rgb8_t){
        .r = scale_channel(color.r, factor, preserve),
        .g = scale_channel(color.g, factor, preserve),
        .b = scale_channel(color.b, factor, preserve),
    };
}

float display_ease_in_out(float t) {
    if (t <= 0.0f) {
        return 0.0f;
    }
    if (t >= 1.0f) {
        return 1.0f;
    }
    return t * t * (3.0f - 2.0f * t);
}
