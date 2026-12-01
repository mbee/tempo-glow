#include "tempo_client.h"

#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_netif_sntp.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static const char *TAG = "tempo_cli";

#define TEMPO_HTTP_TIMEOUT_MS 10000
#define TEMPO_RESP_BUF_SIZE   512
#define TEMPO_URL_BUF_SIZE    192
#define TEMPO_TASK_STACK_SIZE 6144
#define TEMPO_TASK_PRIO       4

static struct {
    char base_url[160];
    char ntp_server[64];
    tempo_update_cb_t on_update;
    void *cb_ctx;
    TaskHandle_t task_handle;
    atomic_bool wifi_connected;
    bool sntp_started;
} s_tempo = {0};

static bool is_time_synced(void) {
    time_t now = 0;
    time(&now);
    /* Any epoch after 2024-01-01 indicates valid NTP sync */
    return now > 1704067200;
}

static void ensure_sntp_started(void) {
    if (s_tempo.sntp_started) {
        return;
    }
    /* Europe/Paris POSIX TZ rule: CET (UTC+1), CEST (UTC+2) Mar last Sun..Oct last Sun */
    setenv("TZ", "CET-1CEST,M3.5.0,M10.5.0/3", 1);
    tzset();

    esp_sntp_config_t sntp_cfg = ESP_NETIF_SNTP_DEFAULT_CONFIG(s_tempo.ntp_server);
    esp_err_t err = esp_netif_sntp_init(&sntp_cfg);
    if (err == ESP_OK) {
        s_tempo.sntp_started = true;
        ESP_LOGI(TAG, "SNTP initialized (server=%s, TZ=Europe/Paris)", s_tempo.ntp_server);
    } else {
        ESP_LOGW(TAG, "SNTP init returned %s", esp_err_to_name(err));
    }
}

static esp_err_t http_get_body(const char *url, char *body, size_t body_len) {
    esp_http_client_config_t http_cfg = {
        .url = url,
        .method = HTTP_METHOD_GET,
        .timeout_ms = TEMPO_HTTP_TIMEOUT_MS,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .user_agent = "tempo-glow-esp32c6/1.2",
    };

    esp_http_client_handle_t client = esp_http_client_init(&http_cfg);
    if (!client) {
        return ESP_ERR_NO_MEM;
    }

    esp_http_client_set_header(client, "Accept", "application/json");

    esp_err_t err = esp_http_client_open(client, 0);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "HTTP open failed (%s): %s", url, esp_err_to_name(err));
        esp_http_client_cleanup(client);
        return err;
    }

    int64_t content_len = esp_http_client_fetch_headers(client);
    int status = esp_http_client_get_status_code(client);
    if (content_len < 0 || status != 200) {
        ESP_LOGW(TAG, "HTTP unexpected status=%d content_len=%lld (%s)",
                 status, (long long)content_len, url);
        esp_http_client_close(client);
        esp_http_client_cleanup(client);
        return ESP_FAIL;
    }

    size_t total = 0;
    while (total + 1 < body_len) {
        int r = esp_http_client_read(client, body + total, (int)(body_len - 1 - total));
        if (r < 0) {
            ESP_LOGW(TAG, "HTTP read error (%s)", url);
            esp_http_client_close(client);
            esp_http_client_cleanup(client);
            return ESP_FAIL;
        }
        if (r == 0) {
            break;
        }
        total += (size_t)r;
    }
    body[total] = '\0';

    esp_http_client_close(client);
    esp_http_client_cleanup(client);
    return ESP_OK;
}

static esp_err_t fetch_day_endpoint(const char *suffix,
                                    tempo_color_t *out_color,
                                    char *out_date,
                                    size_t out_date_len) {
    char url[TEMPO_URL_BUF_SIZE];
    int n = snprintf(url, sizeof(url), "%s/%s", s_tempo.base_url, suffix);
    if (n <= 0 || (size_t)n >= sizeof(url)) {
        return ESP_ERR_INVALID_SIZE;
    }

    char body[TEMPO_RESP_BUF_SIZE];
    esp_err_t err = http_get_body(url, body, sizeof(body));
    if (err != ESP_OK) {
        return err;
    }

    ESP_LOGD(TAG, "GET /%s -> %s", suffix, body);
    *out_color = tempo_parse_day_json(body, out_date, out_date_len);
    return ESP_OK;
}

static void fetch_stats_endpoint(tempo_state_t *state) {
    /* Derive "<api_root>/stats" from "<api_root>/jourTempo" */
    char url[TEMPO_URL_BUF_SIZE];
    const char *jt = strstr(s_tempo.base_url, "/jourTempo");
    if (jt) {
        size_t root_len = (size_t)(jt - s_tempo.base_url);
        if (root_len + sizeof("/stats") >= sizeof(url)) {
            return;
        }
        memcpy(url, s_tempo.base_url, root_len);
        strcpy(url + root_len, "/stats");
    } else {
        snprintf(url, sizeof(url), "https://www.api-couleur-tempo.fr/api/stats");
    }

    char body[TEMPO_RESP_BUF_SIZE];
    if (http_get_body(url, body, sizeof(body)) == ESP_OK) {
        int16_t b = -1, w = -1, r = -1;
        if (tempo_parse_stats_json(body, &b, &w, &r)) {
            state->blue_remaining = b;
            state->white_remaining = w;
            state->red_remaining = r;
            ESP_LOGI(TAG, "Season remaining: blue=%d, white=%d, red=%d", b, w, r);
        }
    }
}

static void tempo_task(void *arg) {
    (void)arg;

    tempo_state_t state = {
        .blue_remaining = -1,
        .white_remaining = -1,
        .red_remaining = -1,
        .is_hp = true,
    };
    uint8_t consecutive_failures = 0;

    while (true) {
        if (!atomic_load(&s_tempo.wifi_connected)) {
            ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(5000));
            continue;
        }

        ensure_sntp_started();

        if (!is_time_synced()) {
            esp_netif_sntp_sync_wait(pdMS_TO_TICKS(3000));
        }

        tempo_color_t today_c = TEMPO_COLOR_UNKNOWN;
        tempo_color_t tomorrow_c = TEMPO_COLOR_UNKNOWN;
        char today_date[12] = {0};
        char tomorrow_date[12] = {0};

        esp_err_t err_today = fetch_day_endpoint("today", &today_c, today_date, sizeof(today_date));
        esp_err_t err_tomorrow =
            fetch_day_endpoint("tomorrow", &tomorrow_c, tomorrow_date, sizeof(tomorrow_date));

        time_t now = 0;
        struct tm local_now = {0};
        bool synced = is_time_synced();
        if (synced) {
            time(&now);
            localtime_r(&now, &local_now);
            state.is_hp = tempo_is_hp_hour(local_now.tm_hour);
            state.time_synced = true;
        }

        bool ok = (err_today == ESP_OK && err_tomorrow == ESP_OK);
        if (ok) {
            state.today = today_c;
            state.tomorrow = tomorrow_c;
            strncpy(state.today_date, today_date, sizeof(state.today_date) - 1);
            strncpy(state.tomorrow_date, tomorrow_date, sizeof(state.tomorrow_date) - 1);
            state.has_data = true;
            consecutive_failures = 0;

            fetch_stats_endpoint(&state);

            ESP_LOGI(TAG, "Tempo updated: today=%s (%s), tomorrow=%s (%s), period=%s",
                     tempo_color_name(state.today), state.today_date,
                     tempo_color_name(state.tomorrow), state.tomorrow_date,
                     state.is_hp ? "HP" : "HC");
        } else {
            if (consecutive_failures < 255) {
                consecutive_failures++;
            }
            ESP_LOGW(TAG, "Tempo fetch failed (streak=%u, today=%s, tomorrow=%s)",
                     consecutive_failures, esp_err_to_name(err_today),
                     esp_err_to_name(err_tomorrow));
        }

        if (s_tempo.on_update) {
            s_tempo.on_update(&state, ok, s_tempo.cb_ctx);
        }

        uint32_t wait_sec = tempo_next_refresh_seconds(&state, &local_now, synced, consecutive_failures);
        /* Also wake promptly at 22:00 (HC start) if currently HP and close to 22:00 */
        if (synced && state.is_hp) {
            int now_sec = local_now.tm_hour * 3600 + local_now.tm_min * 60 + local_now.tm_sec;
            int hc_sec = 22 * 3600 + 5;
            if (now_sec < hc_sec && (uint32_t)(hc_sec - now_sec) < wait_sec) {
                wait_sec = (uint32_t)(hc_sec - now_sec);
            }
        }
        ESP_LOGI(TAG, "Next Tempo refresh in %lu s (time_synced=%d)",
                 (unsigned long)wait_sec, synced ? 1 : 0);

        ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(wait_sec * 1000U));
    }
}

esp_err_t tempo_client_start(const tempo_client_config_t *config) {
    if (!config || !config->base_url || !config->ntp_server) {
        return ESP_ERR_INVALID_ARG;
    }

    strncpy(s_tempo.base_url, config->base_url, sizeof(s_tempo.base_url) - 1);
    /* Strip trailing slash if present */
    size_t len = strlen(s_tempo.base_url);
    if (len > 0 && s_tempo.base_url[len - 1] == '/') {
        s_tempo.base_url[len - 1] = '\0';
    }
    strncpy(s_tempo.ntp_server, config->ntp_server, sizeof(s_tempo.ntp_server) - 1);
    s_tempo.on_update = config->on_update;
    s_tempo.cb_ctx = config->cb_ctx;
    atomic_store(&s_tempo.wifi_connected, false);

    BaseType_t ok = xTaskCreate(tempo_task,
                                "tempo_task",
                                TEMPO_TASK_STACK_SIZE,
                                NULL,
                                TEMPO_TASK_PRIO,
                                &s_tempo.task_handle);
    return (ok == pdPASS) ? ESP_OK : ESP_ERR_NO_MEM;
}

void tempo_client_set_wifi_connected(bool connected) {
    bool prev = atomic_exchange(&s_tempo.wifi_connected, connected);
    if (connected && !prev && s_tempo.task_handle) {
        xTaskNotifyGive(s_tempo.task_handle);
    }
}
