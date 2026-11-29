#pragma once

#include "esp_err.h"
#include "tempo_logic.h"
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef void (*tempo_update_cb_t)(const tempo_state_t *state, bool fetch_ok, void *ctx);

typedef struct {
    const char *base_url;   /* e.g. "https://www.api-couleur-tempo.fr/api/jourTempo" */
    const char *ntp_server; /* e.g. "fr.pool.ntp.org" */
    tempo_update_cb_t on_update;
    void *cb_ctx;
} tempo_client_config_t;

/**
 * Start the Tempo background task and configure SNTP with France timezone (Europe/Paris).
 */
esp_err_t tempo_client_start(const tempo_client_config_t *config);

/**
 * Notify the Tempo task of Wi-Fi connectivity changes.
 * Triggers an immediate fetch when Wi-Fi comes up.
 */
void tempo_client_set_wifi_connected(bool connected);

#ifdef __cplusplus
}
#endif
