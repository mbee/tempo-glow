#include "ota_manager.h"

#include "app_config.h"
#include "cJSON.h"
#include "display.h"
#include "esp_app_desc.h"
#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "esp_http_server.h"
#include "esp_https_ota.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "mdns.h"
#include "ota_logic.h"
#include "web_ui.h"
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *TAG = "ota_mgr";

#define OTA_TASK_STACK         8192
#define OTA_TASK_PRIO          4
#define OTA_BUF_SIZE           4096
#define GITHUB_JSON_MAX_BYTES  24576

#define NOTIFY_CHECK_BIT   (1U << 0)
#define NOTIFY_INSTALL_BIT (1U << 1)
#define NOTIFY_WIFI_BIT    (1U << 2)

static struct {
    char hostname[32];
    char github_repo[96];
    uint32_t check_interval_hours;
    ota_status_cb_t on_status;
    ota_progress_cb_t on_progress;
    ota_light_sync_cb_t on_display_changed;
    void *cb_ctx;

    SemaphoreHandle_t lock;
    TaskHandle_t task_handle;
    httpd_handle_t server;
    atomic_bool wifi_connected;
    bool mdns_started;

    ota_status_t status;
    char latest_bin_url[320];
} s_ota = {0};

static void notify_status(void) {
    ota_status_t copy;
    xSemaphoreTake(s_ota.lock, portMAX_DELAY);
    copy = s_ota.status;
    xSemaphoreGive(s_ota.lock);
    if (s_ota.on_status) {
        s_ota.on_status(&copy, s_ota.cb_ctx);
    }
}

static void report_progress(int pct) {
    xSemaphoreTake(s_ota.lock, portMAX_DELAY);
    s_ota.status.in_progress = (pct >= 0);
    s_ota.status.progress_pct = pct;
    xSemaphoreGive(s_ota.lock);
    if (s_ota.on_progress) {
        s_ota.on_progress(pct, s_ota.cb_ctx);
    }
}

static void reboot_timer_cb(void *arg) {
    (void)arg;
    ESP_LOGI(TAG, "Rebooting now...");
    esp_restart();
}

static void schedule_reboot(uint32_t delay_ms) {
    esp_timer_handle_t t = NULL;
    const esp_timer_create_args_t args = {
        .callback = reboot_timer_cb,
        .name = "ota_reboot",
    };
    if (esp_timer_create(&args, &t) == ESP_OK) {
        esp_timer_start_once(t, (uint64_t)delay_ms * 1000ULL);
    } else {
        esp_restart();
    }
}

void ota_manager_confirm_valid(void) {
    const esp_partition_t *running = esp_ota_get_running_partition();
    esp_ota_img_states_t state;
    if (running && esp_ota_get_state_partition(running, &state) == ESP_OK) {
        if (state == ESP_OTA_IMG_PENDING_VERIFY) {
            ESP_LOGI(TAG, "Confirming new OTA image on partition '%s' as valid", running->label);
            esp_ota_mark_app_valid_cancel_rollback();
        }
    }
}

/* ---------- Auth helper for local HTTP endpoints ---------- */

static bool check_http_token(httpd_req_t *req) {
    app_settings_t cfg;
    app_config_get(&cfg);
    if (cfg.ota_token[0] == '\0') {
        return true; /* No token configured */
    }

    char hdr[96] = {0};
    if (httpd_req_get_hdr_value_str(req, "X-OTA-Token", hdr, sizeof(hdr)) == ESP_OK) {
        return strcmp(hdr, cfg.ota_token) == 0;
    }

    if (httpd_req_get_hdr_value_str(req, "Authorization", hdr, sizeof(hdr)) == ESP_OK) {
        if (strncmp(hdr, "Bearer ", 7) == 0) {
            return strcmp(hdr + 7, cfg.ota_token) == 0;
        }
    }
    return false;
}

/* ---------- Local HTTP endpoints ---------- */

static esp_err_t http_health_handler(httpd_req_t *req) {
    ota_status_t st;
    ota_manager_get_status(&st);

    const esp_partition_t *running = esp_ota_get_running_partition();
    int64_t uptime_s = esp_timer_get_time() / 1000000LL;

    char resp[320];
    int len = snprintf(resp, sizeof(resp),
                       "{\"app\":\"tempo-glow\",\"version\":\"%s\",\"latest_version\":\"%s\","
                       "\"update_available\":%s,\"partition\":\"%s\",\"uptime_s\":%lld}\n",
                       st.installed_version,
                       st.latest_version[0] ? st.latest_version : st.installed_version,
                       st.update_available ? "true" : "false",
                       running ? running->label : "unknown",
                       (long long)uptime_s);

    httpd_resp_set_type(req, "application/json");
    return httpd_resp_send(req, resp, len);
}

static esp_err_t http_ota_push_handler(httpd_req_t *req) {
    if (!check_http_token(req)) {
        ESP_LOGW(TAG, "Rejected unauthorized POST /ota");
        httpd_resp_send_err(req, HTTPD_401_UNAUTHORIZED, "Invalid or missing X-OTA-Token");
        return ESP_FAIL;
    }

    if (req->content_len <= 0) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Empty firmware body");
        return ESP_FAIL;
    }

    const esp_partition_t *update_part = esp_ota_get_next_update_partition(NULL);
    if (!update_part) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "No OTA partition available");
        return ESP_FAIL;
    }

    ESP_LOGI(TAG, "Local HTTP OTA started: %d bytes -> partition '%s'",
             req->content_len, update_part->label);

    esp_ota_handle_t ota_handle = 0;
    esp_err_t err = esp_ota_begin(update_part, OTA_WITH_SEQUENTIAL_WRITES, &ota_handle);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_ota_begin failed: %s", esp_err_to_name(err));
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "esp_ota_begin failed");
        return ESP_FAIL;
    }

    uint8_t *buf = malloc(OTA_BUF_SIZE);
    if (!buf) {
        esp_ota_abort(ota_handle);
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Out of memory");
        return ESP_FAIL;
    }

    report_progress(0);
    int remaining = req->content_len;
    int received_total = 0;
    int last_pct = -1;

    while (remaining > 0) {
        int to_read = remaining < OTA_BUF_SIZE ? remaining : OTA_BUF_SIZE;
        int r = httpd_req_recv(req, (char *)buf, to_read);
        if (r == HTTPD_SOCK_ERR_TIMEOUT) {
            continue;
        }
        if (r <= 0) {
            ESP_LOGE(TAG, "HTTP OTA recv failed (%d)", r);
            err = ESP_FAIL;
            break;
        }
        err = esp_ota_write(ota_handle, buf, (size_t)r);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "esp_ota_write failed: %s", esp_err_to_name(err));
            break;
        }
        remaining -= r;
        received_total += r;

        int pct = (int)((int64_t)received_total * 100LL / (int64_t)req->content_len);
        if (pct != last_pct) {
            last_pct = pct;
            report_progress(pct);
        }
    }

    free(buf);

    if (err != ESP_OK) {
        esp_ota_abort(ota_handle);
        report_progress(-1);
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "OTA write failed");
        return ESP_FAIL;
    }

    err = esp_ota_end(ota_handle);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_ota_end failed: %s", esp_err_to_name(err));
        report_progress(-1);
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid firmware image");
        return ESP_FAIL;
    }

    err = esp_ota_set_boot_partition(update_part);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_ota_set_boot_partition failed: %s", esp_err_to_name(err));
        report_progress(-1);
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Set boot partition failed");
        return ESP_FAIL;
    }

    ESP_LOGI(TAG, "Local HTTP OTA succeeded (%d bytes). Rebooting into '%s'...",
             received_total, update_part->label);
    httpd_resp_set_type(req, "application/json");
    httpd_resp_sendstr(req, "{\"status\":\"ok\",\"message\":\"OTA applied, rebooting\"}\n");
    schedule_reboot(1000);
    return ESP_OK;
}

static esp_err_t http_ota_github_handler(httpd_req_t *req) {
    if (!check_http_token(req)) {
        httpd_resp_send_err(req, HTTPD_401_UNAUTHORIZED, "Invalid or missing X-OTA-Token");
        return ESP_FAIL;
    }
    ota_manager_install_github();
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(req, "{\"status\":\"ok\",\"message\":\"GitHub OTA triggered\"}\n");
}

static const char *json_opt_str(cJSON *root, const char *key) {
    cJSON *item = cJSON_GetObjectItemCaseSensitive(root, key);
    return cJSON_IsString(item) ? item->valuestring : NULL;
}

static esp_err_t http_config_handler(httpd_req_t *req) {
    if (!check_http_token(req)) {
        ESP_LOGW(TAG, "Rejected unauthorized POST /config");
        httpd_resp_send_err(req, HTTPD_401_UNAUTHORIZED, "Invalid or missing X-OTA-Token");
        return ESP_FAIL;
    }

    if (req->content_len <= 0 || req->content_len > 1024) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid config payload size");
        return ESP_FAIL;
    }

    char body[1025];
    int total = 0;
    while (total < req->content_len) {
        int r = httpd_req_recv(req, body + total, req->content_len - total);
        if (r == HTTPD_SOCK_ERR_TIMEOUT) {
            continue;
        }
        if (r <= 0) {
            httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Failed to read body");
            return ESP_FAIL;
        }
        total += r;
    }
    body[total] = '\0';

    cJSON *root = cJSON_Parse(body);
    if (!root || !cJSON_IsObject(root)) {
        cJSON_Delete(root);
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid JSON");
        return ESP_FAIL;
    }

    esp_err_t err = app_config_update_credentials(
        json_opt_str(root, "wifi_ssid"),
        json_opt_str(root, "wifi_password"),
        json_opt_str(root, "mqtt_uri"),
        json_opt_str(root, "mqtt_username"),
        json_opt_str(root, "mqtt_password"),
        json_opt_str(root, "ota_token"));

    bool do_reboot = true;
    cJSON *rb = cJSON_GetObjectItemCaseSensitive(root, "reboot");
    if (cJSON_IsBool(rb)) {
        do_reboot = cJSON_IsTrue(rb);
    }
    cJSON_Delete(root);

    if (err != ESP_OK) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Failed to persist config");
        return ESP_FAIL;
    }

    httpd_resp_set_type(req, "application/json");
    httpd_resp_sendstr(req, do_reboot
                                ? "{\"status\":\"ok\",\"message\":\"Config saved, rebooting\"}\n"
                                : "{\"status\":\"ok\",\"message\":\"Config saved\"}\n");
    if (do_reboot) {
        schedule_reboot(1000);
    }
    return ESP_OK;
}

static bool parse_hex_rgb(const char *hex, rgb8_t *out) {
    if (!hex || !out) return false;
    if (*hex == '#') hex++;
    if (strlen(hex) < 6) return false;
    char tmp[7];
    memcpy(tmp, hex, 6);
    tmp[6] = '\0';
    char *end = NULL;
    unsigned long v = strtoul(tmp, &end, 16);
    if (!end || *end != '\0') return false;
    out->r = (uint8_t)((v >> 16) & 0xFF);
    out->g = (uint8_t)((v >> 8) & 0xFF);
    out->b = (uint8_t)(v & 0xFF);
    return true;
}

static bool recv_small_body(httpd_req_t *req, char *buf, size_t max_len) {
    if (req->content_len <= 0 || (size_t)req->content_len >= max_len) {
        return false;
    }
    int total = 0;
    while (total < req->content_len) {
        int r = httpd_req_recv(req, buf + total, req->content_len - total);
        if (r == HTTPD_SOCK_ERR_TIMEOUT) continue;
        if (r <= 0) return false;
        total += r;
    }
    buf[total] = '\0';
    return true;
}

static esp_err_t http_web_ui_handler(httpd_req_t *req) {
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    return httpd_resp_send(req, k_web_ui_html, HTTPD_RESP_USE_STRLEN);
}

static esp_err_t http_capabilities_handler(httpd_req_t *req) {
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_send(req, k_capabilities_json, HTTPD_RESP_USE_STRLEN);
}

static esp_err_t http_canvas_get_handler(httpd_req_t *req) {
    rgb8_t px[MATRIX_LEDS];
    display_get_canvas(px);
    char resp[420];
    int pos = snprintf(resp, sizeof(resp), "{\"pixels\":\"");
    for (int i = 0; i < MATRIX_LEDS && pos + 8 < (int)sizeof(resp); i++) {
        pos += snprintf(resp + pos, sizeof(resp) - (size_t)pos, "%02x%02x%02x",
                        px[i].r, px[i].g, px[i].b);
    }
    pos += snprintf(resp + pos, sizeof(resp) - (size_t)pos, "\"}\n");
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_send(req, resp, pos);
}

static esp_err_t http_canvas_post_handler(httpd_req_t *req) {
    char body[640];
    if (!recv_small_body(req, body, sizeof(body))) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid body");
        return ESP_FAIL;
    }
    cJSON *root = cJSON_Parse(body);
    if (!root || !cJSON_IsObject(root)) {
        cJSON_Delete(root);
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid JSON");
        return ESP_FAIL;
    }

    cJSON *pxs = cJSON_GetObjectItemCaseSensitive(root, "pixels");
    cJSON *jx = cJSON_GetObjectItemCaseSensitive(root, "x");
    cJSON *jy = cJSON_GetObjectItemCaseSensitive(root, "y");
    cJSON *jc = cJSON_GetObjectItemCaseSensitive(root, "color");

    if (cJSON_IsString(pxs) && strlen(pxs->valuestring) >= MATRIX_LEDS * 6) {
        rgb8_t buf[MATRIX_LEDS];
        for (int i = 0; i < MATRIX_LEDS; i++) {
            buf[i] = (rgb8_t){0, 0, 0};
            parse_hex_rgb(pxs->valuestring + i * 6, &buf[i]);
        }
        display_set_canvas(buf, true);
    } else if (cJSON_IsNumber(jx) && cJSON_IsNumber(jy) && cJSON_IsString(jc)) {
        rgb8_t col = {0, 0, 0};
        if (parse_hex_rgb(jc->valuestring, &col)) {
            display_set_canvas_pixel(jx->valueint, jy->valueint, col, true);
        }
    }
    cJSON_Delete(root);

    if (s_ota.on_display_changed) {
        s_ota.on_display_changed(s_ota.cb_ctx);
    }
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(req, "{\"status\":\"ok\"}\n");
}

static esp_err_t http_effect_post_handler(httpd_req_t *req) {
    char body[256];
    if (!recv_small_body(req, body, sizeof(body))) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid body");
        return ESP_FAIL;
    }
    cJSON *root = cJSON_Parse(body);
    cJSON *eff = root ? cJSON_GetObjectItemCaseSensitive(root, "effect") : NULL;
    display_effect_t parsed;
    if (!cJSON_IsString(eff) || !display_effect_from_name(eff->valuestring, &parsed)) {
        cJSON_Delete(root);
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Unknown effect");
        return ESP_FAIL;
    }
    cJSON_Delete(root);

    display_light_state_t light;
    display_get_light(&light);
    light.power_on = true;
    light.effect = parsed;
    display_set_light(&light);
    if (s_ota.on_display_changed) {
        s_ota.on_display_changed(s_ota.cb_ctx);
    }
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(req, "{\"status\":\"ok\"}\n");
}

static esp_err_t http_notify_post_handler(httpd_req_t *req) {
    char body[384];
    if (!recv_small_body(req, body, sizeof(body))) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid body");
        return ESP_FAIL;
    }
    cJSON *root = cJSON_Parse(body);
    if (!root || !cJSON_IsObject(root)) {
        cJSON_Delete(root);
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid JSON");
        return ESP_FAIL;
    }

    cJSON *clr = cJSON_GetObjectItemCaseSensitive(root, "clear_reminder");
    if (cJSON_IsTrue(clr)) {
        display_clear_reminder();
        cJSON_Delete(root);
        if (s_ota.on_display_changed) s_ota.on_display_changed(s_ota.cb_ctx);
        httpd_resp_set_type(req, "application/json");
        return httpd_resp_sendstr(req, "{\"status\":\"ok\"}\n");
    }

    const char *txt = json_opt_str(root, "text");
    rgb8_t col = {0, 220, 255};
    const char *cstr = json_opt_str(root, "color");
    if (cstr) parse_hex_rgb(cstr, &col);
    display_icon_t ico = font5x7_parse_icon(json_opt_str(root, "icon"));
    cJSON *rep = cJSON_GetObjectItemCaseSensitive(root, "repeat");
    cJSON *spd = cJSON_GetObjectItemCaseSensitive(root, "speed_ms");
    cJSON *stk = cJSON_GetObjectItemCaseSensitive(root, "sticky");
    uint8_t repeat = (cJSON_IsNumber(rep) && rep->valueint >= 1 && rep->valueint <= 10)
                         ? (uint8_t)rep->valueint : 2;
    uint16_t speed = (cJSON_IsNumber(spd) && spd->valueint >= 35 && spd->valueint <= 300)
                         ? (uint16_t)spd->valueint : 80;
    bool sticky = cJSON_IsTrue(stk);

    display_show_notification(txt ? txt : "", col, ico, repeat, speed, sticky);
    cJSON_Delete(root);
    if (s_ota.on_display_changed) s_ota.on_display_changed(s_ota.cb_ctx);
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(req, "{\"status\":\"ok\"}\n");
}

static esp_err_t http_timer_post_handler(httpd_req_t *req) {
    char body[256];
    if (!recv_small_body(req, body, sizeof(body))) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid body");
        return ESP_FAIL;
    }
    cJSON *root = cJSON_Parse(body);
    cJSON *sec = root ? cJSON_GetObjectItemCaseSensitive(root, "seconds") : NULL;
    if (!cJSON_IsNumber(sec) || sec->valueint < 0 || sec->valueint > 86400) {
        cJSON_Delete(root);
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid seconds");
        return ESP_FAIL;
    }
    rgb8_t col = {0, 220, 180};
    const char *cstr = json_opt_str(root, "color");
    if (cstr) parse_hex_rgb(cstr, &col);
    uint32_t dur = (uint32_t)sec->valueint;
    cJSON_Delete(root);

    display_start_timer(dur, col);
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(req, "{\"status\":\"ok\"}\n");
}

static void start_http_server(void) {
    if (s_ota.server) {
        return;
    }
    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.stack_size = 6144;
    cfg.max_uri_handlers = 14;
    cfg.recv_wait_timeout = 15;
    cfg.send_wait_timeout = 10;

    if (httpd_start(&s_ota.server, &cfg) != ESP_OK) {
        ESP_LOGE(TAG, "Failed to start local HTTP server");
        return;
    }

    static const httpd_uri_t uris[] = {
        {.uri = "/",                 .method = HTTP_GET,  .handler = http_web_ui_handler},
        {.uri = "/health",           .method = HTTP_GET,  .handler = http_health_handler},
        {.uri = "/api/capabilities", .method = HTTP_GET,  .handler = http_capabilities_handler},
        {.uri = "/api/canvas",       .method = HTTP_GET,  .handler = http_canvas_get_handler},
        {.uri = "/api/canvas",       .method = HTTP_POST, .handler = http_canvas_post_handler},
        {.uri = "/api/effect",       .method = HTTP_POST, .handler = http_effect_post_handler},
        {.uri = "/api/notify",       .method = HTTP_POST, .handler = http_notify_post_handler},
        {.uri = "/api/timer",        .method = HTTP_POST, .handler = http_timer_post_handler},
        {.uri = "/ota",              .method = HTTP_POST, .handler = http_ota_push_handler},
        {.uri = "/ota/github",       .method = HTTP_POST, .handler = http_ota_github_handler},
        {.uri = "/config",           .method = HTTP_POST, .handler = http_config_handler},
    };
    for (size_t i = 0; i < sizeof(uris) / sizeof(uris[0]); i++) {
        httpd_register_uri_handler(s_ota.server, &uris[i]);
    }
    ESP_LOGI(TAG, "Local HTTP Web UI, API & OTA server running on port %d", cfg.server_port);
}

static void start_mdns_once(void) {
    if (s_ota.mdns_started || s_ota.hostname[0] == '\0') {
        return;
    }
    if (mdns_init() == ESP_OK) {
        mdns_hostname_set(s_ota.hostname);
        mdns_instance_name_set("Tempo Glow LED Matrix");
        mdns_service_add("Tempo Glow", "_http", "_tcp", 80, NULL, 0);
        s_ota.mdns_started = true;
        ESP_LOGI(TAG, "mDNS advertising http://%s.local", s_ota.hostname);
    }
}

/* ---------- GitHub Releases HTTPS check & install ---------- */

static esp_err_t check_github_latest(void) {
    if (s_ota.github_repo[0] == '\0') {
        return ESP_OK;
    }

    char url[192];
    snprintf(url, sizeof(url), "https://api.github.com/repos/%s/releases/latest", s_ota.github_repo);
    ESP_LOGI(TAG, "Checking GitHub latest release: %s", url);

    esp_http_client_config_t http_cfg = {
        .url = url,
        .method = HTTP_METHOD_GET,
        .timeout_ms = 12000,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .user_agent = "tempo-glow-esp32c6",
        .buffer_size = 2048,
    };

    esp_http_client_handle_t client = esp_http_client_init(&http_cfg);
    if (!client) {
        return ESP_ERR_NO_MEM;
    }
    esp_http_client_set_header(client, "Accept", "application/vnd.github+json");

    esp_err_t err = esp_http_client_open(client, 0);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "GitHub API open failed: %s", esp_err_to_name(err));
        esp_http_client_cleanup(client);
        return err;
    }

    esp_http_client_fetch_headers(client);
    int status = esp_http_client_get_status_code(client);
    if (status == 404) {
        ESP_LOGI(TAG, "No GitHub Releases published yet for %s", s_ota.github_repo);
        esp_http_client_close(client);
        esp_http_client_cleanup(client);
        notify_status();
        return ESP_OK;
    }
    if (status != 200) {
        ESP_LOGW(TAG, "GitHub API returned HTTP %d", status);
        esp_http_client_close(client);
        esp_http_client_cleanup(client);
        return ESP_FAIL;
    }

    char *body = malloc(GITHUB_JSON_MAX_BYTES);
    if (!body) {
        esp_http_client_close(client);
        esp_http_client_cleanup(client);
        return ESP_ERR_NO_MEM;
    }

    size_t total = 0;
    while (total + 1 < GITHUB_JSON_MAX_BYTES) {
        int r = esp_http_client_read(client, body + total,
                                     (int)(GITHUB_JSON_MAX_BYTES - 1 - total));
        if (r <= 0) {
            break;
        }
        total += (size_t)r;
    }
    body[total] = '\0';

    esp_http_client_close(client);
    esp_http_client_cleanup(client);

    char latest_ver[24] = {0};
    char bin_url[320] = {0};
    if (ota_parse_github_release(body, latest_ver, sizeof(latest_ver), bin_url, sizeof(bin_url))) {
        xSemaphoreTake(s_ota.lock, portMAX_DELAY);
        strncpy(s_ota.status.latest_version, latest_ver, sizeof(s_ota.status.latest_version) - 1);
        strncpy(s_ota.latest_bin_url, bin_url, sizeof(s_ota.latest_bin_url) - 1);
        s_ota.status.update_available =
            (ota_compare_semver(s_ota.status.installed_version, latest_ver) < 0);
        bool avail = s_ota.status.update_available;
        xSemaphoreGive(s_ota.lock);

        ESP_LOGI(TAG, "GitHub release: latest=%s installed=%s (update_available=%s)",
                 latest_ver, s_ota.status.installed_version, avail ? "yes" : "no");
        notify_status();
    } else {
        ESP_LOGW(TAG, "Could not find .bin asset in GitHub latest release");
    }

    free(body);
    return ESP_OK;
}

static void perform_github_ota(void) {
    /* Refresh release metadata first if URL is not cached yet */
    char bin_url[320] = {0};
    xSemaphoreTake(s_ota.lock, portMAX_DELAY);
    strncpy(bin_url, s_ota.latest_bin_url, sizeof(bin_url) - 1);
    xSemaphoreGive(s_ota.lock);

    if (bin_url[0] == '\0') {
        if (check_github_latest() != ESP_OK) {
            return;
        }
        xSemaphoreTake(s_ota.lock, portMAX_DELAY);
        strncpy(bin_url, s_ota.latest_bin_url, sizeof(bin_url) - 1);
        xSemaphoreGive(s_ota.lock);
    }

    if (bin_url[0] == '\0') {
        ESP_LOGW(TAG, "No GitHub firmware URL available to install");
        return;
    }

    ESP_LOGI(TAG, "Starting GitHub HTTPS OTA from %s", bin_url);
    report_progress(0);
    notify_status();

    esp_http_client_config_t http_cfg = {
        .url = bin_url,
        .timeout_ms = 20000,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .user_agent = "tempo-glow-esp32c6",
        .buffer_size = 4096,
        .buffer_size_tx = 2048, /* GitHub S3 redirect URLs can be long */
        .max_redirection_count = 5,
        .keep_alive_enable = true,
    };

    esp_https_ota_config_t ota_cfg = {
        .http_config = &http_cfg,
    };

    esp_https_ota_handle_t handle = NULL;
    esp_err_t err = esp_https_ota_begin(&ota_cfg, &handle);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_https_ota_begin failed: %s", esp_err_to_name(err));
        report_progress(-1);
        notify_status();
        return;
    }

    int total_size = esp_https_ota_get_image_size(handle);
    int last_pct = -1;

    while (true) {
        err = esp_https_ota_perform(handle);
        if (err != ESP_ERR_HTTPS_OTA_IN_PROGRESS) {
            break;
        }
        int read_len = esp_https_ota_get_image_len_read(handle);
        int pct = (total_size > 0) ? (int)((int64_t)read_len * 100LL / (int64_t)total_size) : 50;
        if (pct > 99) pct = 99;
        if (pct != last_pct) {
            last_pct = pct;
            report_progress(pct);
        }
    }

    if (err != ESP_OK || !esp_https_ota_is_complete_data_received(handle)) {
        ESP_LOGE(TAG, "GitHub HTTPS OTA failed: %s", esp_err_to_name(err));
        esp_https_ota_abort(handle);
        report_progress(-1);
        notify_status();
        return;
    }

    err = esp_https_ota_finish(handle);
    if (err == ESP_OK) {
        report_progress(100);
        notify_status();
        ESP_LOGI(TAG, "GitHub HTTPS OTA complete! Rebooting...");
        vTaskDelay(pdMS_TO_TICKS(800));
        esp_restart();
    } else {
        ESP_LOGE(TAG, "esp_https_ota_finish failed: %s", esp_err_to_name(err));
        report_progress(-1);
        notify_status();
    }
}

static void ota_task(void *arg) {
    (void)arg;
    bool initial_check_done = false;

    while (true) {
        uint32_t bits = 0;
        TickType_t wait_ticks = portMAX_DELAY;
        if (atomic_load(&s_ota.wifi_connected) && s_ota.check_interval_hours > 0 &&
            s_ota.github_repo[0] != '\0') {
            uint64_t wait_ms = (uint64_t)s_ota.check_interval_hours * 3600ULL * 1000ULL;
            if (!initial_check_done) {
                wait_ms = 15000ULL; /* First check 15s after Wi-Fi comes up */
            }
            wait_ticks = pdMS_TO_TICKS(wait_ms);
        }

        xTaskNotifyWait(0, 0xFFFFFFFFU, &bits, wait_ticks);

        if (!atomic_load(&s_ota.wifi_connected)) {
            continue;
        }

        start_mdns_once();
        start_http_server();

        if (bits & NOTIFY_INSTALL_BIT) {
            perform_github_ota();
        } else if ((bits & NOTIFY_CHECK_BIT) || (bits == 0 && s_ota.github_repo[0] != '\0')) {
            initial_check_done = true;
            check_github_latest();
        }
    }
}

esp_err_t ota_manager_start(const ota_manager_config_t *config) {
    if (!config) {
        return ESP_ERR_INVALID_ARG;
    }

    memset(&s_ota, 0, sizeof(s_ota));
    if (config->mdns_hostname) {
        strncpy(s_ota.hostname, config->mdns_hostname, sizeof(s_ota.hostname) - 1);
    }
    if (config->github_repo) {
        strncpy(s_ota.github_repo, config->github_repo, sizeof(s_ota.github_repo) - 1);
    }
    s_ota.check_interval_hours = config->check_interval_hours;
    s_ota.on_status = config->on_status;
    s_ota.on_progress = config->on_progress;
    s_ota.on_display_changed = config->on_display_changed;
    s_ota.cb_ctx = config->cb_ctx;
    s_ota.status.progress_pct = -1;

    const esp_app_desc_t *desc = esp_app_get_description();
    ota_normalize_version(desc ? desc->version : "1.0.0",
                          s_ota.status.installed_version,
                          sizeof(s_ota.status.installed_version));
    strncpy(s_ota.status.latest_version, s_ota.status.installed_version,
            sizeof(s_ota.status.latest_version) - 1);

    s_ota.lock = xSemaphoreCreateMutex();
    if (!s_ota.lock) {
        return ESP_ERR_NO_MEM;
    }

    BaseType_t ok = xTaskCreate(ota_task,
                                "ota_task",
                                OTA_TASK_STACK,
                                NULL,
                                OTA_TASK_PRIO,
                                &s_ota.task_handle);
    if (ok != pdPASS) {
        return ESP_ERR_NO_MEM;
    }

    ESP_LOGI(TAG, "OTA manager initialized (installed v%s, repo='%s')",
             s_ota.status.installed_version,
             s_ota.github_repo[0] ? s_ota.github_repo : "<disabled>");
    return ESP_OK;
}

void ota_manager_set_wifi_connected(bool connected) {
    bool prev = atomic_exchange(&s_ota.wifi_connected, connected);
    if (connected && !prev && s_ota.task_handle) {
        xTaskNotify(s_ota.task_handle, NOTIFY_WIFI_BIT, eSetBits);
    }
}

void ota_manager_check_github(void) {
    if (s_ota.task_handle) {
        xTaskNotify(s_ota.task_handle, NOTIFY_CHECK_BIT, eSetBits);
    }
}

void ota_manager_install_github(void) {
    if (s_ota.task_handle) {
        xTaskNotify(s_ota.task_handle, NOTIFY_INSTALL_BIT, eSetBits);
    }
}

void ota_manager_get_status(ota_status_t *out) {
    if (!out || !s_ota.lock) {
        return;
    }
    xSemaphoreTake(s_ota.lock, portMAX_DELAY);
    *out = s_ota.status;
    xSemaphoreGive(s_ota.lock);
}
