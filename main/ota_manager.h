#pragma once

#include "esp_err.h"
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    char installed_version[24];
    char latest_version[24];
    bool update_available;
    bool in_progress;
    int progress_pct; /* -1 when idle, 0..100 during OTA */
} ota_status_t;

typedef void (*ota_status_cb_t)(const ota_status_t *status, void *ctx);
typedef void (*ota_progress_cb_t)(int pct, void *ctx); /* -1 = ended/idle, 0..100 = flashing */
typedef void (*ota_light_sync_cb_t)(void *ctx);

typedef struct {
    const char *mdns_hostname;
    const char *github_repo;        /* e.g. "mbee/tempo-glow", or "" to disable */
    uint32_t check_interval_hours;  /* 0 = manual only */
    ota_status_cb_t on_status;
    ota_progress_cb_t on_progress;
    ota_light_sync_cb_t on_display_changed; /* Notify HA when Web UI changes mode/canvas */
    void *cb_ctx;
} ota_manager_config_t;

/**
 * Mark the running OTA image as valid (cancels bootloader automatic rollback).
 * Call after core hardware + Wi-Fi initialization succeed.
 */
void ota_manager_confirm_valid(void);

/**
 * Start the OTA manager (local HTTP push server + mDNS + GitHub Releases checker).
 */
esp_err_t ota_manager_start(const ota_manager_config_t *config);

/**
 * Notify OTA manager when Wi-Fi connects/disconnects.
 */
void ota_manager_set_wifi_connected(bool connected);

/**
 * Trigger an asynchronous check against GitHub Releases latest.
 */
void ota_manager_check_github(void);

/**
 * Trigger an asynchronous OTA download & flash from the latest GitHub Release.
 */
void ota_manager_install_github(void);

/**
 * Copy the latest known OTA status.
 */
void ota_manager_get_status(ota_status_t *out);

#ifdef __cplusplus
}
#endif
