#include "wifi_manager.h"

#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include <stdatomic.h>
#include <string.h>

static const char *TAG = "wifi_mgr";

#define RECONNECT_MIN_MS 1000
#define RECONNECT_MAX_MS 30000

static struct {
    wifi_status_cb_t cb;
    void *cb_ctx;
    esp_timer_handle_t reconnect_timer;
    uint32_t backoff_ms;
    atomic_bool connected;
} s_wifi = {
    .backoff_ms = RECONNECT_MIN_MS,
    .connected = false,
};

static void reconnect_timer_cb(void *arg) {
    (void)arg;
    ESP_LOGI(TAG, "Reconnecting to Wi-Fi...");
    esp_err_t err = esp_wifi_connect();
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "esp_wifi_connect failed: %s", esp_err_to_name(err));
    }
}

static void schedule_reconnect(void) {
    uint32_t delay_ms = s_wifi.backoff_ms;
    if (s_wifi.backoff_ms < RECONNECT_MAX_MS) {
        s_wifi.backoff_ms *= 2;
        if (s_wifi.backoff_ms > RECONNECT_MAX_MS) {
            s_wifi.backoff_ms = RECONNECT_MAX_MS;
        }
    }
    ESP_LOGW(TAG, "Scheduling Wi-Fi reconnect in %lu ms", (unsigned long)delay_ms);
    esp_timer_stop(s_wifi.reconnect_timer);
    ESP_ERROR_CHECK_WITHOUT_ABORT(
        esp_timer_start_once(s_wifi.reconnect_timer, (uint64_t)delay_ms * 1000ULL));
}

static void wifi_event_handler(void *arg,
                               esp_event_base_t event_base,
                               int32_t event_id,
                               void *event_data) {
    (void)arg;

    if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_START) {
        ESP_LOGI(TAG, "STA started, connecting...");
        esp_wifi_connect();
    } else if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_DISCONNECTED) {
        wifi_event_sta_disconnected_t *disc = (wifi_event_sta_disconnected_t *)event_data;
        ESP_LOGW(TAG, "Disconnected (reason=%d)", disc ? disc->reason : -1);
        bool was_connected = atomic_exchange(&s_wifi.connected, false);
        if (was_connected && s_wifi.cb) {
            s_wifi.cb(false, s_wifi.cb_ctx);
        }
        schedule_reconnect();
    } else if (event_base == IP_EVENT && event_id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *event = (ip_event_got_ip_t *)event_data;
        ESP_LOGI(TAG, "Connected, IP=" IPSTR, IP2STR(&event->ip_info.ip));
        s_wifi.backoff_ms = RECONNECT_MIN_MS;
        esp_timer_stop(s_wifi.reconnect_timer);
        atomic_store(&s_wifi.connected, true);
        if (s_wifi.cb) {
            s_wifi.cb(true, s_wifi.cb_ctx);
        }
    }
}

esp_err_t wifi_manager_start(const wifi_manager_config_t *config) {
    if (!config || !config->ssid || config->ssid[0] == '\0') {
        return ESP_ERR_INVALID_ARG;
    }

    s_wifi.cb = config->on_status_change;
    s_wifi.cb_ctx = config->cb_ctx;
    s_wifi.backoff_ms = RECONNECT_MIN_MS;
    atomic_store(&s_wifi.connected, false);

    const esp_timer_create_args_t timer_args = {
        .callback = reconnect_timer_cb,
        .name = "wifi_reconn",
    };
    esp_err_t err = esp_timer_create(&timer_args, &s_wifi.reconnect_timer);
    if (err != ESP_OK) {
        return err;
    }

    ESP_ERROR_CHECK(esp_netif_init());
    err = esp_event_loop_create_default();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        return err;
    }

    esp_netif_t *sta_netif = esp_netif_create_default_wifi_sta();
    if (!sta_netif) {
        return ESP_FAIL;
    }

    wifi_init_config_t init_cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&init_cfg));

    ESP_ERROR_CHECK(esp_event_handler_instance_register(
        WIFI_EVENT, ESP_EVENT_ANY_ID, wifi_event_handler, NULL, NULL));
    ESP_ERROR_CHECK(esp_event_handler_instance_register(
        IP_EVENT, IP_EVENT_STA_GOT_IP, wifi_event_handler, NULL, NULL));

    wifi_config_t wifi_cfg = {0};
    strncpy((char *)wifi_cfg.sta.ssid, config->ssid, sizeof(wifi_cfg.sta.ssid) - 1);
    if (config->password && config->password[0] != '\0') {
        strncpy((char *)wifi_cfg.sta.password, config->password, sizeof(wifi_cfg.sta.password) - 1);
        wifi_cfg.sta.threshold.authmode = WIFI_AUTH_WPA2_PSK;
    } else {
        wifi_cfg.sta.threshold.authmode = WIFI_AUTH_OPEN;
    }
    wifi_cfg.sta.sae_pwe_h2e = WPA3_SAE_PWE_BOTH;

    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &wifi_cfg));
    ESP_ERROR_CHECK(esp_wifi_start());

    ESP_LOGI(TAG, "Wi-Fi manager initialized for SSID '%s'", config->ssid);
    return ESP_OK;
}

bool wifi_manager_is_connected(void) {
    return atomic_load(&s_wifi.connected);
}
