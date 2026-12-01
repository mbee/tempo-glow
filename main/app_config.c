#include "app_config.h"

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "sdkconfig.h"
#include <string.h>

static const char *TAG = "app_cfg";
static const char *NVS_NS = "tempo_glow";

static app_settings_t s_cfg;
static SemaphoreHandle_t s_lock;

static bool is_placeholder_wifi(const char *ssid, const char *pass) {
    if (!ssid || ssid[0] == '\0') {
        return true;
    }
    if (strcmp(ssid, "myssid") == 0 && (!pass || strcmp(pass, "mypassword") == 0)) {
        return true;
    }
    return false;
}

static void load_or_seed_str(nvs_handle_t h,
                             const char *key,
                             const char *seed,
                             bool allow_seed,
                             char *dst,
                             size_t dst_len) {
    size_t len = dst_len;
    esp_err_t err = nvs_get_str(h, key, dst, &len);
    if (err == ESP_OK) {
        return;
    }
    if (allow_seed && seed && seed[0] != '\0') {
        strncpy(dst, seed, dst_len - 1);
        dst[dst_len - 1] = '\0';
        if (nvs_set_str(h, key, dst) == ESP_OK) {
            ESP_LOGI(TAG, "Seeded NVS key '%s' from build config", key);
        }
    } else {
        dst[0] = '\0';
    }
}

static uint16_t load_or_default_u16(nvs_handle_t h, const char *key, uint16_t def_val) {
    uint16_t val = def_val;
    if (nvs_get_u16(h, key, &val) == ESP_OK) {
        return val;
    }
    return def_val;
}

esp_err_t app_config_init(void) {
    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_LOGW(TAG, "Erasing NVS partition (%s)", esp_err_to_name(ret));
        ESP_ERROR_CHECK(nvs_flash_erase());
        ret = nvs_flash_init();
    }
    if (ret != ESP_OK) {
        return ret;
    }

    s_lock = xSemaphoreCreateMutex();
    if (!s_lock) {
        return ESP_ERR_NO_MEM;
    }

    memset(&s_cfg, 0, sizeof(s_cfg));

    nvs_handle_t h;
    ret = nvs_open(NVS_NS, NVS_READWRITE, &h);
    if (ret != ESP_OK) {
        return ret;
    }

    bool seed_wifi = !is_placeholder_wifi(CONFIG_DOMO_WIFI_SSID, CONFIG_DOMO_WIFI_PASSWORD);
    load_or_seed_str(h, "wifi_ssid", CONFIG_DOMO_WIFI_SSID, seed_wifi,
                     s_cfg.wifi_ssid, sizeof(s_cfg.wifi_ssid));
    load_or_seed_str(h, "wifi_pass", CONFIG_DOMO_WIFI_PASSWORD, seed_wifi,
                     s_cfg.wifi_password, sizeof(s_cfg.wifi_password));

    load_or_seed_str(h, "mqtt_uri", CONFIG_DOMO_MQTT_URI, true,
                     s_cfg.mqtt_uri, sizeof(s_cfg.mqtt_uri));
    load_or_seed_str(h, "mqtt_user", CONFIG_DOMO_MQTT_USERNAME, true,
                     s_cfg.mqtt_username, sizeof(s_cfg.mqtt_username));
    load_or_seed_str(h, "mqtt_pass", CONFIG_DOMO_MQTT_PASSWORD, true,
                     s_cfg.mqtt_password, sizeof(s_cfg.mqtt_password));

    load_or_seed_str(h, "ota_token", CONFIG_DOMO_OTA_TOKEN, true,
                     s_cfg.ota_token, sizeof(s_cfg.ota_token));

    uint16_t b_act = load_or_default_u16(h, "bright_act", CONFIG_DOMO_LED_BRIGHTNESS_ACTIVE);
    uint16_t b_dim = load_or_default_u16(h, "bright_dim", CONFIG_DOMO_LED_BRIGHTNESS_DIM);
#if CONFIG_DOMO_PIR_ENABLED
    uint16_t hold = load_or_default_u16(h, "pir_hold", CONFIG_DOMO_PIR_HOLD_SECONDS);
#else
    uint16_t hold = load_or_default_u16(h, "pir_hold", 20);
#endif

    s_cfg.brightness_active = (b_act >= 5 && b_act <= 100) ? (uint8_t)b_act : 45;
    s_cfg.brightness_dim = (b_dim <= 100) ? (uint8_t)b_dim : 6;
    s_cfg.pir_hold_seconds = (hold >= 5 && hold <= 600) ? hold : 20;
    s_cfg.night_mode = (load_or_default_u16(h, "night_mode", 1) != 0);

    nvs_commit(h);
    nvs_close(h);

    ESP_LOGI(TAG,
             "Config loaded from NVS: wifi='%s' (%s), mqtt='%s' (auth=%s), ota_token=%s, "
             "bright=%u%%/%u%%, hold=%us, night=%s",
             s_cfg.wifi_ssid[0] ? s_cfg.wifi_ssid : "<unset>",
             s_cfg.wifi_password[0] ? "pass set" : "open",
             s_cfg.mqtt_uri[0] ? s_cfg.mqtt_uri : "<disabled>",
             s_cfg.mqtt_username[0] ? "yes" : "no",
             s_cfg.ota_token[0] ? "<set>" : "<unset>",
             s_cfg.brightness_active, s_cfg.brightness_dim, s_cfg.pir_hold_seconds,
             s_cfg.night_mode ? "on" : "off");
    return ESP_OK;
}

void app_config_get(app_settings_t *out) {
    if (!out || !s_lock) {
        return;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    *out = s_cfg;
    xSemaphoreGive(s_lock);
}

esp_err_t app_config_set_brightness(uint8_t active_pct, uint8_t dim_pct) {
    if (active_pct < 5 || active_pct > 100 || dim_pct > 100) {
        return ESP_ERR_INVALID_ARG;
    }
    nvs_handle_t h;
    esp_err_t err = nvs_open(NVS_NS, NVS_READWRITE, &h);
    if (err != ESP_OK) {
        return err;
    }
    err = nvs_set_u16(h, "bright_act", active_pct);
    if (err == ESP_OK) {
        err = nvs_set_u16(h, "bright_dim", dim_pct);
    }
    if (err == ESP_OK) {
        err = nvs_commit(h);
    }
    nvs_close(h);

    if (err == ESP_OK && s_lock) {
        xSemaphoreTake(s_lock, portMAX_DELAY);
        s_cfg.brightness_active = active_pct;
        s_cfg.brightness_dim = dim_pct;
        xSemaphoreGive(s_lock);
    }
    return err;
}

esp_err_t app_config_set_pir_hold(uint16_t hold_seconds) {
    if (hold_seconds < 5 || hold_seconds > 600) {
        return ESP_ERR_INVALID_ARG;
    }
    nvs_handle_t h;
    esp_err_t err = nvs_open(NVS_NS, NVS_READWRITE, &h);
    if (err != ESP_OK) {
        return err;
    }
    err = nvs_set_u16(h, "pir_hold", hold_seconds);
    if (err == ESP_OK) {
        err = nvs_commit(h);
    }
    nvs_close(h);

    if (err == ESP_OK && s_lock) {
        xSemaphoreTake(s_lock, portMAX_DELAY);
        s_cfg.pir_hold_seconds = hold_seconds;
        xSemaphoreGive(s_lock);
    }
    return err;
}

esp_err_t app_config_set_night_mode(bool enabled) {
    nvs_handle_t h;
    esp_err_t err = nvs_open(NVS_NS, NVS_READWRITE, &h);
    if (err != ESP_OK) {
        return err;
    }
    err = nvs_set_u16(h, "night_mode", enabled ? 1 : 0);
    if (err == ESP_OK) {
        err = nvs_commit(h);
    }
    nvs_close(h);

    if (err == ESP_OK && s_lock) {
        xSemaphoreTake(s_lock, portMAX_DELAY);
        s_cfg.night_mode = enabled;
        xSemaphoreGive(s_lock);
    }
    return err;
}

static esp_err_t save_opt_str(nvs_handle_t h,
                              const char *key,
                              const char *val,
                              char *dst,
                              size_t dst_len) {
    if (!val) {
        return ESP_OK;
    }
    esp_err_t err = nvs_set_str(h, key, val);
    if (err == ESP_OK) {
        strncpy(dst, val, dst_len - 1);
        dst[dst_len - 1] = '\0';
    }
    return err;
}

esp_err_t app_config_update_credentials(const char *wifi_ssid,
                                        const char *wifi_password,
                                        const char *mqtt_uri,
                                        const char *mqtt_username,
                                        const char *mqtt_password,
                                        const char *ota_token) {
    nvs_handle_t h;
    esp_err_t err = nvs_open(NVS_NS, NVS_READWRITE, &h);
    if (err != ESP_OK) {
        return err;
    }

    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (err == ESP_OK) err = save_opt_str(h, "wifi_ssid", wifi_ssid, s_cfg.wifi_ssid, sizeof(s_cfg.wifi_ssid));
    if (err == ESP_OK) err = save_opt_str(h, "wifi_pass", wifi_password, s_cfg.wifi_password, sizeof(s_cfg.wifi_password));
    if (err == ESP_OK) err = save_opt_str(h, "mqtt_uri", mqtt_uri, s_cfg.mqtt_uri, sizeof(s_cfg.mqtt_uri));
    if (err == ESP_OK) err = save_opt_str(h, "mqtt_user", mqtt_username, s_cfg.mqtt_username, sizeof(s_cfg.mqtt_username));
    if (err == ESP_OK) err = save_opt_str(h, "mqtt_pass", mqtt_password, s_cfg.mqtt_password, sizeof(s_cfg.mqtt_password));
    if (err == ESP_OK) err = save_opt_str(h, "ota_token", ota_token, s_cfg.ota_token, sizeof(s_cfg.ota_token));
    if (err == ESP_OK) {
        err = nvs_commit(h);
    }
    xSemaphoreGive(s_lock);
    nvs_close(h);

    if (err == ESP_OK) {
        ESP_LOGI(TAG, "Updated NVS credentials");
    }
    return err;
}
