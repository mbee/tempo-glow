#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define FONT5X7_WIDTH  5
#define FONT5X7_HEIGHT 7
#define FONT5X7_ADVANCE 6 /* 5 pixel columns + 1 spacing column */
#define FONT5X7_DEGREE_CHAR 0x7F

typedef enum {
    DISPLAY_ICON_NONE = 0,
    DISPLAY_ICON_BELL,
    DISPLAY_ICON_MAIL,
    DISPLAY_ICON_WARN,
    DISPLAY_ICON_CHECK,
    DISPLAY_ICON_HEART,
    DISPLAY_ICON_WASHER,
    DISPLAY_ICON_RAIN,
    DISPLAY_ICON_SUN,
    DISPLAY_ICON_TRASH,
    DISPLAY_ICON_DOOR,
    DISPLAY_ICON_MOON,
    DISPLAY_ICON_BOLT,
} display_icon_t;

/**
 * Normalize UTF-8 text (including French accents & degree symbol) to uppercase
 * printable ASCII + FONT5X7_DEGREE_CHAR for crisp 5x7 LED rendering.
 */
void font5x7_normalize_utf8(const char *utf8_in, char *out, size_t out_len);

/**
 * Get the 5-column bitmap for a normalized character (bit 0 = top row, bit 6 = bottom row).
 */
const uint8_t *font5x7_glyph(uint8_t ch);

/**
 * Parse an icon name ("bell", "mail", "warn", "check", "heart", "washer") case-insensitively.
 */
display_icon_t font5x7_parse_icon(const char *name);

/**
 * Return the 8-byte row bitmap (bit 7 = leftmost x=0, bit 0 = rightmost x=7) for an icon,
 * or NULL for DISPLAY_ICON_NONE.
 */
const uint8_t *font5x7_icon_bitmap(display_icon_t icon);

#ifdef __cplusplus
}
#endif
