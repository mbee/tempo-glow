#pragma once

#include "esp_err.h"
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    char wifi_ssid[33];
    char wifi_password[65];

    char mqtt_uri[128];
    char mqtt_username[65];
    char mqtt_password[65];

    char ota_token[65];

    uint8_t brightness_active;
    uint8_t brightness_dim;
    uint16_t pir_hold_seconds;
    bool night_mode;
} app_settings_t;

/**
 * Initialize NVS flash and load runtime settings.
 * Any missing keys are automatically seeded from Kconfig defaults (ignoring
 * placeholder Wi-Fi defaults "myssid"/"mypassword" so generic GitHub Release
 * binaries never overwrite existing NVS credentials).
 */
esp_err_t app_config_init(void);

/**
 * Copy the current runtime settings into out.
 */
void app_config_get(app_settings_t *out);

/**
 * Persist updated display/PIR preferences to NVS.
 */
esp_err_t app_config_set_brightness(uint8_t active_pct, uint8_t dim_pct);
esp_err_t app_config_set_pir_hold(uint16_t hold_seconds);
esp_err_t app_config_set_night_mode(bool enabled);

/**
 * Persist updated network / security credentials to NVS.
 * Passing NULL for a field leaves that field unchanged.
 */
esp_err_t app_config_update_credentials(const char *wifi_ssid,
                                        const char *wifi_password,
                                        const char *mqtt_uri,
                                        const char *mqtt_username,
                                        const char *mqtt_password,
                                        const char *ota_token);

#ifdef __cplusplus
}
#endif
