#include "display.h"
#include "esp_log.h"
#include "nvs_flash.h"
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

static void on_wifi_status(bool connected, void *ctx) {
    (void)ctx;
    display_set_wifi_connected(connected);
    tempo_client_set_wifi_connected(connected);
}

static void on_tempo_update(const tempo_state_t *state, bool fetch_ok, void *ctx) {
    (void)ctx;
    display_set_tempo(state, fetch_ok);
}

#if CONFIG_DOMO_PIR_ENABLED
static void on_pir_presence(bool present, void *ctx) {
    (void)ctx;
    display_set_presence(present);
}
#endif

static void init_nvs(void) {
    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ret = nvs_flash_init();
    }
    ESP_ERROR_CHECK(ret);
}

void app_main(void) {
    ESP_LOGI(TAG, "Starting tempo-glow — EDF Tempo 8x8 WS2812B display");

    init_nvs();

    /* 1. Start LED matrix immediately so boot/connecting feedback is visible */
    display_config_t disp_cfg = {
        .gpio_num = (gpio_num_t)CONFIG_DOMO_LED_GPIO,
        .rotation = configured_rotation(),
#ifdef CONFIG_DOMO_LED_SERPENTINE
        .serpentine = true,
#else
        .serpentine = false,
#endif
        .brightness_active_pct = (uint8_t)CONFIG_DOMO_LED_BRIGHTNESS_ACTIVE,
        .brightness_dim_pct = (uint8_t)CONFIG_DOMO_LED_BRIGHTNESS_DIM,
        .fade_in_ms = (uint32_t)CONFIG_DOMO_LED_FADE_IN_MS,
        .fade_out_ms = (uint32_t)CONFIG_DOMO_LED_FADE_OUT_MS,
    };
    ESP_ERROR_CHECK(display_start(&disp_cfg));

    /* 2. Start Tempo polling task (waits for Wi-Fi connection event) */
    tempo_client_config_t tempo_cfg = {
        .base_url = CONFIG_DOMO_TEMPO_BASE_URL,
        .ntp_server = CONFIG_DOMO_NTP_SERVER,
        .on_update = on_tempo_update,
        .cb_ctx = NULL,
    };
    ESP_ERROR_CHECK(tempo_client_start(&tempo_cfg));

    /* 3. Start Wi-Fi STA with automatic reconnect */
    wifi_manager_config_t wifi_cfg = {
        .ssid = CONFIG_DOMO_WIFI_SSID,
        .password = CONFIG_DOMO_WIFI_PASSWORD,
        .on_status_change = on_wifi_status,
        .cb_ctx = NULL,
    };
    ESP_ERROR_CHECK(wifi_manager_start(&wifi_cfg));

    /* 4. Start HC-SR501 PIR sensor for smooth dim/undim on presence */
#if CONFIG_DOMO_PIR_ENABLED
    pir_sensor_config_t pir_cfg = {
        .gpio_num = (gpio_num_t)CONFIG_DOMO_PIR_GPIO,
        .hold_seconds = (uint32_t)CONFIG_DOMO_PIR_HOLD_SECONDS,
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
