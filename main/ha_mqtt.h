#pragma once

#include "display.h"
#include "esp_err.h"
#include "ota_manager.h"
#include "tempo_logic.h"
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    void (*on_light_cmd)(const display_light_state_t *light, void *ctx);
    void (*on_notify_cmd)(const char *text, rgb8_t color, display_icon_t icon,
                          uint8_t repeat, uint16_t speed_ms, void *ctx);
    void (*on_brightness_cfg)(uint8_t active_pct, uint8_t dim_pct, void *ctx);
    void (*on_pir_hold_cfg)(uint16_t hold_seconds, void *ctx);
    void (*on_ota_check)(void *ctx);
    void (*on_ota_install)(void *ctx);
    void (*on_reboot)(void *ctx);
} ha_mqtt_callbacks_t;

typedef struct {
    const char *broker_uri;   /* Empty string disables MQTT cleanly */
    const char *username;
    const char *password;
    const char *topic_prefix; /* e.g. "tempo-glow" */
    const char *github_repo;  /* e.g. "mbee/tempo-glow" for HA release_url */
    uint8_t initial_brightness_active;
    uint8_t initial_brightness_dim;
    uint16_t initial_pir_hold_sec;
    ha_mqtt_callbacks_t cb;
    void *cb_ctx;
} ha_mqtt_config_t;

/**
 * Initialize the Home Assistant MQTT client with automatic HA MQTT Discovery.
 * If broker_uri is empty, returns ESP_OK and stays dormant (standalone mode).
 * Call ha_mqtt_set_wifi_connected(true) once Wi-Fi has an IP to connect.
 */
esp_err_t ha_mqtt_start(const ha_mqtt_config_t *config);

/**
 * Notify MQTT client when Wi-Fi connects/disconnects.
 * Starts the MQTT client on first Wi-Fi connection so lwIP/netif is ready.
 */
void ha_mqtt_set_wifi_connected(bool connected);

/**
 * Publish updated device states to Home Assistant.
 */
void ha_mqtt_publish_tempo(const tempo_state_t *state);
void ha_mqtt_publish_motion(bool present);
void ha_mqtt_publish_light(const display_light_state_t *light);
void ha_mqtt_publish_ota_status(const ota_status_t *status);

#ifdef __cplusplus
}
#endif
