#include "app_config.h"
#include "display.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_system.h"
#include "ha_mqtt.h"
#include "ota_manager.h"
#include "pir_sensor.h"
#include "sdkconfig.h"
#include "tempo_client.h"
#include "wifi_manager.h"

static const char *TAG = "tempo_glow";

static matrix_rotation_t configured_rotation(void) {
#if CONFIG_DOMO_LED_ROTATION_90
    return MATRIX_ROT_90;
#elif CONFIG_DOMO_LED_ROTATION_180
    return MATRIX_ROT_180;
#elif CONFIG_DOMO_LED_ROTATION_270
    return MATRIX_ROT_270;
#else
    return MATRIX_ROT_0;
#endif
}

static void sync_ha_display_state(void *ctx) {
    (void)ctx;
    display_light_state_t light;
    display_get_light(&light);
    ha_mqtt_publish_light(&light);
    ha_mqtt_publish_reminder(display_has_reminder());
}

static void on_wifi_status(bool connected, void *ctx) {
    (void)ctx;
    display_set_wifi_connected(connected);
    tempo_client_set_wifi_connected(connected);
    ota_manager_set_wifi_connected(connected);
    ha_mqtt_set_wifi_connected(connected);
    if (connected) {
        ota_manager_confirm_valid();
    }
}

static void on_tempo_update(const tempo_state_t *state, bool fetch_ok, void *ctx) {
    (void)ctx;
    display_set_tempo(state, fetch_ok);
    if (fetch_ok) {
        ha_mqtt_publish_tempo(state);
    }
}

#if CONFIG_DOMO_PIR_ENABLED
static void on_pir_presence(bool present, void *ctx) {
    (void)ctx;
    display_set_presence(present);
    ha_mqtt_publish_motion(present);
}
#endif

static void on_timer_state(const char *state, void *ctx) {
    (void)ctx;
    ha_mqtt_publish_timer_state(state);
}

static void on_ota_status(const ota_status_t *status, void *ctx) {
    (void)ctx;
    ha_mqtt_publish_ota_status(status);
}

static void on_ota_progress(int pct, void *ctx) {
    (void)ctx;
    display_set_ota_progress(pct);
}

static void on_ha_light_cmd(const display_light_state_t *light, void *ctx) {
    (void)ctx;
    display_set_light(light);
}

static void on_ha_notify_cmd(const char *text, rgb8_t color, display_icon_t icon,
                             uint8_t repeat, uint16_t speed_ms, bool sticky, void *ctx) {
    (void)ctx;
    display_show_notification(text, color, icon, repeat, speed_ms, sticky);
}

static void on_ha_clear_reminder(void *ctx) {
    (void)ctx;
    display_clear_reminder();
}

static void on_ha_timer_cmd(uint32_t seconds, rgb8_t color, void *ctx) {
    (void)ctx;
    display_start_timer(seconds, color);
}

static void on_ha_gauge_cmd(int value_pct, bool solar_export, bool switch_to_gauge, void *ctx) {
    (void)ctx;
    display_push_gauge(value_pct, solar_export, switch_to_gauge);
    if (switch_to_gauge) {
        sync_ha_display_state(NULL);
    }
}

static void on_ha_canvas_full(const rgb8_t pixels[MATRIX_LEDS], void *ctx) {
    (void)ctx;
    display_set_canvas(pixels, true);
    sync_ha_display_state(NULL);
}

static void on_ha_canvas_pixel(int x, int y, rgb8_t color, void *ctx) {
    (void)ctx;
    display_set_canvas_pixel(x, y, color, true);
    sync_ha_display_state(NULL);
}

static void on_ha_brightness_cfg(uint8_t active_pct, uint8_t dim_pct, void *ctx) {
    (void)ctx;
    app_config_set_brightness(active_pct, dim_pct);
    display_set_brightness_limits(active_pct, dim_pct);
}

static void on_ha_pir_hold_cfg(uint16_t hold_seconds, void *ctx) {
    (void)ctx;
    app_config_set_pir_hold(hold_seconds);
#if CONFIG_DOMO_PIR_ENABLED
    pir_sensor_set_hold_seconds(hold_seconds);
#endif
}

static void on_ha_night_mode_cfg(bool enabled, void *ctx) {
    (void)ctx;
    app_config_set_night_mode(enabled);
    display_set_night_mode(enabled);
}

static void on_ha_ota_check(void *ctx) {
    (void)ctx;
    ota_manager_check_github();
}

static void on_ha_ota_install(void *ctx) {
    (void)ctx;
    ota_manager_install_github();
}

static void on_ha_reboot(void *ctx) {
    (void)ctx;
    ESP_LOGI(TAG, "Reboot requested via Home Assistant");
    esp_restart();
}

void app_main(void) {
    ESP_LOGI(TAG, "Starting tempo-glow — EDF Tempo 8x8 WS2812B display");

    /* 1. Initialize NVS and core TCP/IP + event loop before any network module */
    ESP_ERROR_CHECK(app_config_init());
    ESP_ERROR_CHECK(esp_netif_init());
    esp_err_t loop_err = esp_event_loop_create_default();
    if (loop_err != ESP_OK && loop_err != ESP_ERR_INVALID_STATE) {
        ESP_ERROR_CHECK(loop_err);
    }

    app_settings_t cfg;
    app_config_get(&cfg);

    /* 2. Start LED matrix immediately for boot/connecting feedback */
    display_config_t disp_cfg = {
        .gpio_num = (gpio_num_t)CONFIG_DOMO_LED_GPIO,
        .rotation = configured_rotation(),
#ifdef CONFIG_DOMO_LED_SERPENTINE
        .serpentine = true,
#else
        .serpentine = false,
#endif
        .brightness_active_pct = cfg.brightness_active,
        .brightness_dim_pct = cfg.brightness_dim,
        .fade_in_ms = (uint32_t)CONFIG_DOMO_LED_FADE_IN_MS,
        .fade_out_ms = (uint32_t)CONFIG_DOMO_LED_FADE_OUT_MS,
        .night_mode = cfg.night_mode,
        .on_timer_state = on_timer_state,
        .cb_ctx = NULL,
    };
    ESP_ERROR_CHECK(display_start(&disp_cfg));

    /* 3. Start OTA manager + Web Pixel Painter + /api/capabilities */
    ota_manager_config_t ota_cfg = {
        .mdns_hostname = CONFIG_DOMO_MDNS_HOSTNAME,
        .github_repo = CONFIG_DOMO_OTA_GITHUB_REPO,
        .check_interval_hours = (uint32_t)CONFIG_DOMO_OTA_CHECK_INTERVAL_HOURS,
        .on_status = on_ota_status,
        .on_progress = on_ota_progress,
        .on_display_changed = sync_ha_display_state,
        .cb_ctx = NULL,
    };
    ESP_ERROR_CHECK(ota_manager_start(&ota_cfg));

    /* 4. Start Tempo polling task (today, tomorrow, season stats, HP/HC) */
    tempo_client_config_t tempo_cfg = {
        .base_url = CONFIG_DOMO_TEMPO_BASE_URL,
        .ntp_server = CONFIG_DOMO_NTP_SERVER,
        .on_update = on_tempo_update,
        .cb_ctx = NULL,
    };
    ESP_ERROR_CHECK(tempo_client_start(&tempo_cfg));

    /* 5. Initialize Home Assistant MQTT Auto-Discovery (starts on Wi-Fi connect) */
    ha_mqtt_config_t mqtt_cfg = {
        .broker_uri = cfg.mqtt_uri,
        .username = cfg.mqtt_username,
        .password = cfg.mqtt_password,
        .topic_prefix = CONFIG_DOMO_MQTT_TOPIC_PREFIX,
        .github_repo = CONFIG_DOMO_OTA_GITHUB_REPO,
        .initial_brightness_active = cfg.brightness_active,
        .initial_brightness_dim = cfg.brightness_dim,
        .initial_pir_hold_sec = cfg.pir_hold_seconds,
        .initial_night_mode = cfg.night_mode,
        .cb = {
            .on_light_cmd = on_ha_light_cmd,
            .on_notify_cmd = on_ha_notify_cmd,
            .on_clear_reminder = on_ha_clear_reminder,
            .on_timer_cmd = on_ha_timer_cmd,
            .on_gauge_cmd = on_ha_gauge_cmd,
            .on_canvas_full = on_ha_canvas_full,
            .on_canvas_pixel = on_ha_canvas_pixel,
            .on_brightness_cfg = on_ha_brightness_cfg,
            .on_pir_hold_cfg = on_ha_pir_hold_cfg,
            .on_night_mode_cfg = on_ha_night_mode_cfg,
            .on_ota_check = on_ha_ota_check,
            .on_ota_install = on_ha_ota_install,
            .on_reboot = on_ha_reboot,
        },
        .cb_ctx = NULL,
    };
    ESP_ERROR_CHECK(ha_mqtt_start(&mqtt_cfg));

    /* 6. Start Wi-Fi STA with automatic exponential-backoff reconnect */
    if (cfg.wifi_ssid[0] != '\0') {
        wifi_manager_config_t wifi_cfg = {
            .ssid = cfg.wifi_ssid,
            .password = cfg.wifi_password,
            .on_status_change = on_wifi_status,
            .cb_ctx = NULL,
        };
        ESP_ERROR_CHECK(wifi_manager_start(&wifi_cfg));
    } else {
        ESP_LOGW(TAG, "No Wi-Fi SSID configured in NVS or menuconfig!");
    }

    /* 7. Start HC-SR501 PIR sensor for smooth dim/undim + sticky reminder replay */
#if CONFIG_DOMO_PIR_ENABLED
    pir_sensor_config_t pir_cfg = {
        .gpio_num = (gpio_num_t)CONFIG_DOMO_PIR_GPIO,
        .hold_seconds = cfg.pir_hold_seconds,
        .warmup_seconds = (uint32_t)CONFIG_DOMO_PIR_WARMUP_SECONDS,
        .on_presence_change = on_pir_presence,
        .cb_ctx = NULL,
    };
    ESP_ERROR_CHECK(pir_sensor_start(&pir_cfg));
#else
    ESP_LOGI(TAG, "PIR sensor disabled; keeping display at active brightness");
    display_set_presence(true);
#endif

    ESP_LOGI(TAG, "Initialization complete");
}
