#pragma once

#include "driver/gpio.h"
#include "esp_err.h"
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef void (*pir_presence_cb_t)(bool present, void *ctx);

typedef struct {
    gpio_num_t gpio_num;
    uint32_t hold_seconds;   /* Keep presence active this long after PIR goes LOW */
    uint32_t warmup_seconds; /* Ignore spurious triggers right after power-on */
    pir_presence_cb_t on_presence_change;
    void *cb_ctx;
} pir_sensor_config_t;

/**
 * Initialize the HC-SR501 PIR sensor on the given GPIO with rising/falling edge
 * interrupts and a non-blocking hold timer.
 */
esp_err_t pir_sensor_start(const pir_sensor_config_t *config);

/**
 * Returns true if presence is currently active (PIR HIGH or within hold timeout).
 */
bool pir_sensor_is_present(void);

/**
 * Update the idle hold timeout at runtime (in seconds).
 */
void pir_sensor_set_hold_seconds(uint32_t hold_seconds);

#ifdef __cplusplus
}
#endif
