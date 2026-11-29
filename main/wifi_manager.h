#pragma once

#include "esp_err.h"
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef void (*wifi_status_cb_t)(bool connected, void *ctx);

typedef struct {
    const char *ssid;
    const char *password;
    wifi_status_cb_t on_status_change;
    void *cb_ctx;
} wifi_manager_config_t;

/**
 * Initialize Wi-Fi in Station (STA) mode with automatic exponential-backoff
 * reconnection. Non-blocking: notifies connection changes via on_status_change.
 */
esp_err_t wifi_manager_start(const wifi_manager_config_t *config);

/**
 * Returns true if the station currently holds an IPv4 address.
 */
bool wifi_manager_is_connected(void);

#ifdef __cplusplus
}
#endif
