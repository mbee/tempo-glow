#include "ha_mqtt.h"

#include "cJSON.h"
#include "esp_app_desc.h"
#include "esp_crt_bundle.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "mqtt_client.h"
#include "ota_logic.h"
#include "web_ui.h"
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *TAG = "ha_mqtt";

static struct {
    bool enabled;
    bool client_started;
    atomic_bool connected;
    esp_mqtt_client_handle_t client;

    char dev_id[32];
    char prefix[40];
    char github_repo[96];
    char sw_version[24];

    char topic_avail[88];
    char topic_caps[88];
    char topic_pir[88];
    char topic_tempo_today[88];
    char topic_tempo_tomorrow[88];
    char topic_tempo_period[88];
    char topic_red_rem[88];
    char topic_white_rem[88];
    char topic_light_state[88];
    char topic_light_set[88];
    char topic_bright_act[88];
    char topic_bright_act_set[88];
    char topic_bright_dim[88];
    char topic_bright_dim_set[88];
    char topic_pir_hold[88];
    char topic_pir_hold_set[88];
    char topic_night_mode[88];
    char topic_night_mode_set[88];
    char topic_notify[88];
    char topic_notify_last[88];
    char topic_reminder_state[88];
    char topic_reminder_clear[88];
    char topic_timer_cmd[88];
    char topic_timer_min_set[88];
    char topic_timer_state[88];
    char topic_gauge_cmd[88];
    char topic_gauge_state[88];
    char topic_canvas_cmd[88];
    char topic_ota_state[88];
    char topic_ota_install[88];
    char topic_ota_check[88];
    char topic_reboot[88];

    uint8_t bright_act;
    uint8_t bright_dim;
    uint16_t pir_hold_sec;
    bool night_mode;
    int last_gauge_val;
    tempo_state_t last_tempo;
    bool last_motion;
    bool last_reminder;
    char last_timer_state[16];
    display_light_state_t last_light;
    ota_status_t last_ota;

    ha_mqtt_callbacks_t cb;
    void *cb_ctx;
} s_ha = {0};

static void pub_str(const char *topic, const char *payload, bool retain) {
    if (!s_ha.enabled || !atomic_load(&s_ha.connected) || !s_ha.client) {
        return;
    }
    esp_mqtt_client_publish(s_ha.client, topic, payload, 0, 1, retain ? 1 : 0);
}

static void add_device_block(cJSON *root) {
    cJSON *dev = cJSON_AddObjectToObject(root, "dev");
    cJSON *ids = cJSON_AddArrayToObject(dev, "ids");
    cJSON_AddItemToArray(ids, cJSON_CreateString(s_ha.dev_id));
    cJSON_AddStringToObject(dev, "name", "Tempo Glow");
    cJSON_AddStringToObject(dev, "mf", "DIY");
    cJSON_AddStringToObject(dev, "mdl", "ESP32-C6 WS2812B 8x8 + HC-SR501");
    cJSON_AddStringToObject(dev, "sw", s_ha.sw_version);
    cJSON_AddStringToObject(dev, "cu", "http://tempo-glow.local/");

    cJSON_AddStringToObject(root, "avty_t", s_ha.topic_avail);
    cJSON_AddStringToObject(root, "pl_avail", "online");
    cJSON_AddStringToObject(root, "pl_not_avail", "offline");
}

static void publish_discovery_entity(const char *component, const char *obj_id, cJSON *cfg) {
    char topic[128];
    char uid[64];
    snprintf(topic, sizeof(topic), "homeassistant/%s/%s/%s/config", component, s_ha.dev_id, obj_id);
    snprintf(uid, sizeof(uid), "%s_%s", s_ha.dev_id, obj_id);
    cJSON_AddStringToObject(cfg, "uniq_id", uid);
    add_device_block(cfg);

    char *json = cJSON_PrintUnformatted(cfg);
    if (json) {
        pub_str(topic, json, true);
        free(json);
    }
    cJSON_Delete(cfg);
}

static void publish_all_discovery(void) {
    /* 1. PIR Motion Binary Sensor */
    {
        cJSON *c = cJSON_CreateObject();
        cJSON_AddStringToObject(c, "name", "Motion");
        cJSON_AddStringToObject(c, "dev_cla", "motion");
        cJSON_AddStringToObject(c, "stat_t", s_ha.topic_pir);
        cJSON_AddStringToObject(c, "pl_on", "ON");
        cJSON_AddStringToObject(c, "pl_off", "OFF");
        publish_discovery_entity("binary_sensor", "motion", c);
    }
    /* 2. Sticky Reminder Active Binary Sensor */
    {
        cJSON *c = cJSON_CreateObject();
        cJSON_AddStringToObject(c, "name", "Reminder Pending");
        cJSON_AddStringToObject(c, "stat_t", s_ha.topic_reminder_state);
        cJSON_AddStringToObject(c, "pl_on", "ON");
        cJSON_AddStringToObject(c, "pl_off", "OFF");
        cJSON_AddStringToObject(c, "ic", "mdi:bell-badge");
        publish_discovery_entity("binary_sensor", "reminder_pending", c);
    }
    /* 3. Tempo Today / Tomorrow / Period / Remaining Days Sensors */
    {
        cJSON *c = cJSON_CreateObject();
        cJSON_AddStringToObject(c, "name", "Tempo Today");
        cJSON_AddStringToObject(c, "stat_t", s_ha.topic_tempo_today);
        cJSON_AddStringToObject(c, "ic", "mdi:flash");
        publish_discovery_entity("sensor", "tempo_today", c);
    }
    {
        cJSON *c = cJSON_CreateObject();
        cJSON_AddStringToObject(c, "name", "Tempo Tomorrow");
        cJSON_AddStringToObject(c, "stat_t", s_ha.topic_tempo_tomorrow);
        cJSON_AddStringToObject(c, "ic", "mdi:flash-outline");
        publish_discovery_entity("sensor", "tempo_tomorrow", c);
    }
    {
        cJSON *c = cJSON_CreateObject();
        cJSON_AddStringToObject(c, "name", "Tempo Period");
        cJSON_AddStringToObject(c, "stat_t", s_ha.topic_tempo_period);
        cJSON_AddStringToObject(c, "ic", "mdi:clock-time-four-outline");
        publish_discovery_entity("sensor", "tempo_period", c);
    }
    {
        cJSON *c = cJSON_CreateObject();
        cJSON_AddStringToObject(c, "name", "Tempo Red Days Left");
        cJSON_AddStringToObject(c, "stat_t", s_ha.topic_red_rem);
        cJSON_AddStringToObject(c, "unit_of_meas", "d");
        cJSON_AddStringToObject(c, "ic", "mdi:calendar-alert");
        publish_discovery_entity("sensor", "red_remaining", c);
    }
    {
        cJSON *c = cJSON_CreateObject();
        cJSON_AddStringToObject(c, "name", "Tempo White Days Left");
        cJSON_AddStringToObject(c, "stat_t", s_ha.topic_white_rem);
        cJSON_AddStringToObject(c, "unit_of_meas", "d");
        cJSON_AddStringToObject(c, "ic", "mdi:calendar-blank");
        publish_discovery_entity("sensor", "white_remaining", c);
    }
    {
        cJSON *c = cJSON_CreateObject();
        cJSON_AddStringToObject(c, "name", "Visual Timer State");
        cJSON_AddStringToObject(c, "stat_t", s_ha.topic_timer_state);
        cJSON_AddStringToObject(c, "ic", "mdi:timer-sand");
        publish_discovery_entity("sensor", "timer_state", c);
    }
    /* 4. LED Matrix Light (JSON schema: RGB + brightness + all 14 effects) */
    {
        cJSON *c = cJSON_CreateObject();
        cJSON_AddStringToObject(c, "name", "Matrix");
        cJSON_AddStringToObject(c, "schema", "json");
        cJSON_AddStringToObject(c, "stat_t", s_ha.topic_light_state);
        cJSON_AddStringToObject(c, "cmd_t", s_ha.topic_light_set);
        cJSON_AddBoolToObject(c, "brightness", true);
        cJSON *modes = cJSON_AddArrayToObject(c, "supported_color_modes");
        cJSON_AddItemToArray(modes, cJSON_CreateString("rgb"));
        cJSON_AddBoolToObject(c, "effect", true);
        cJSON *effects = cJSON_AddArrayToObject(c, "effect_list");
        static const char *k_effects[] = {
            "Tempo", "Solid", "Smile", "Wink", "Love", "Cool", "Party",
            "Fire", "Matrix", "Plasma", "Life", "Rain", "Gauge", "Canvas"
        };
        for (size_t i = 0; i < sizeof(k_effects) / sizeof(k_effects[0]); i++) {
            cJSON_AddItemToArray(effects, cJSON_CreateString(k_effects[i]));
        }
        publish_discovery_entity("light", "matrix", c);
    }
    /* 5. Smart Night Mode Switch */
    {
        cJSON *c = cJSON_CreateObject();
        cJSON_AddStringToObject(c, "name", "Smart Night Mode");
        cJSON_AddStringToObject(c, "stat_t", s_ha.topic_night_mode);
        cJSON_AddStringToObject(c, "cmd_t", s_ha.topic_night_mode_set);
        cJSON_AddStringToObject(c, "pl_on", "ON");
        cJSON_AddStringToObject(c, "pl_off", "OFF");
        cJSON_AddStringToObject(c, "ent_cat", "config");
        cJSON_AddStringToObject(c, "ic", "mdi:weather-night");
        publish_discovery_entity("switch", "night_mode", c);
    }
    /* 6. Active Brightness / Dim Brightness / PIR Hold / Timer / Power Gauge Numbers */
    {
        cJSON *c = cJSON_CreateObject();
        cJSON_AddStringToObject(c, "name", "Active Brightness");
        cJSON_AddStringToObject(c, "stat_t", s_ha.topic_bright_act);
        cJSON_AddStringToObject(c, "cmd_t", s_ha.topic_bright_act_set);
        cJSON_AddNumberToObject(c, "min", 5);
        cJSON_AddNumberToObject(c, "max", 100);
        cJSON_AddStringToObject(c, "unit_of_meas", "%");
        cJSON_AddStringToObject(c, "ent_cat", "config");
        cJSON_AddStringToObject(c, "ic", "mdi:brightness-7");
        publish_discovery_entity("number", "brightness_active", c);
    }
    {
        cJSON *c = cJSON_CreateObject();
        cJSON_AddStringToObject(c, "name", "Dim Brightness");
        cJSON_AddStringToObject(c, "stat_t", s_ha.topic_bright_dim);
        cJSON_AddStringToObject(c, "cmd_t", s_ha.topic_bright_dim_set);
        cJSON_AddNumberToObject(c, "min", 0);
        cJSON_AddNumberToObject(c, "max", 100);
        cJSON_AddStringToObject(c, "unit_of_meas", "%");
        cJSON_AddStringToObject(c, "ent_cat", "config");
        cJSON_AddStringToObject(c, "ic", "mdi:brightness-4");
        publish_discovery_entity("number", "brightness_dim", c);
    }
    {
        cJSON *c = cJSON_CreateObject();
        cJSON_AddStringToObject(c, "name", "PIR Hold Timeout");
        cJSON_AddStringToObject(c, "stat_t", s_ha.topic_pir_hold);
        cJSON_AddStringToObject(c, "cmd_t", s_ha.topic_pir_hold_set);
        cJSON_AddNumberToObject(c, "min", 5);
        cJSON_AddNumberToObject(c, "max", 600);
        cJSON_AddStringToObject(c, "unit_of_meas", "s");
        cJSON_AddStringToObject(c, "ent_cat", "config");
        cJSON_AddStringToObject(c, "ic", "mdi:timer-outline");
        publish_discovery_entity("number", "pir_hold", c);
    }
    {
        cJSON *c = cJSON_CreateObject();
        cJSON_AddStringToObject(c, "name", "Start Visual Timer");
        cJSON_AddStringToObject(c, "cmd_t", s_ha.topic_timer_min_set);
        cJSON_AddNumberToObject(c, "min", 0);
        cJSON_AddNumberToObject(c, "max", 180);
        cJSON_AddStringToObject(c, "unit_of_meas", "min");
        cJSON_AddStringToObject(c, "mode", "box");
        cJSON_AddStringToObject(c, "ic", "mdi:timer-play-outline");
        publish_discovery_entity("number", "timer_minutes", c);
    }
    {
        cJSON *c = cJSON_CreateObject();
        cJSON_AddStringToObject(c, "name", "Power Solar Gauge");
        cJSON_AddStringToObject(c, "stat_t", s_ha.topic_gauge_state);
        cJSON_AddStringToObject(c, "cmd_t", s_ha.topic_gauge_cmd);
        cJSON_AddNumberToObject(c, "min", -100);
        cJSON_AddNumberToObject(c, "max", 100);
        cJSON_AddStringToObject(c, "unit_of_meas", "%");
        cJSON_AddStringToObject(c, "ic", "mdi:solar-power");
        publish_discovery_entity("number", "power_gauge", c);
    }
    /* 7. Send Message Text & Clear Reminder Button */
    {
        cJSON *c = cJSON_CreateObject();
        cJSON_AddStringToObject(c, "name", "Send Message");
        cJSON_AddStringToObject(c, "stat_t", s_ha.topic_notify_last);
        cJSON_AddStringToObject(c, "cmd_t", s_ha.topic_notify);
        cJSON_AddNumberToObject(c, "max", 240);
        cJSON_AddStringToObject(c, "ic", "mdi:message-text");
        publish_discovery_entity("text", "notify", c);
    }
    {
        cJSON *c = cJSON_CreateObject();
        cJSON_AddStringToObject(c, "name", "Clear Reminder");
        cJSON_AddStringToObject(c, "cmd_t", s_ha.topic_reminder_clear);
        cJSON_AddStringToObject(c, "ic", "mdi:bell-check");
        publish_discovery_entity("button", "clear_reminder", c);
    }
    /* 8. Firmware Update & Diagnostic Buttons */
    {
        cJSON *c = cJSON_CreateObject();
        cJSON_AddStringToObject(c, "name", "Firmware");
        cJSON_AddStringToObject(c, "stat_t", s_ha.topic_ota_state);
        cJSON_AddStringToObject(c, "cmd_t", s_ha.topic_ota_install);
        cJSON_AddStringToObject(c, "pl_inst", "INSTALL");
        cJSON_AddStringToObject(c, "ent_cat", "config");
        publish_discovery_entity("update", "firmware", c);
    }
    {
        cJSON *c = cJSON_CreateObject();
        cJSON_AddStringToObject(c, "name", "Check for Updates");
        cJSON_AddStringToObject(c, "cmd_t", s_ha.topic_ota_check);
        cJSON_AddStringToObject(c, "ent_cat", "diagnostic");
        cJSON_AddStringToObject(c, "ic", "mdi:cloud-refresh");
        publish_discovery_entity("button", "check_update", c);
    }
    {
        cJSON *c = cJSON_CreateObject();
        cJSON_AddStringToObject(c, "name", "Reboot");
        cJSON_AddStringToObject(c, "cmd_t", s_ha.topic_reboot);
        cJSON_AddStringToObject(c, "dev_cla", "restart");
        cJSON_AddStringToObject(c, "ent_cat", "diagnostic");
        publish_discovery_entity("button", "reboot", c);
    }
}

static void publish_config_states(void) {
    char buf[16];
    snprintf(buf, sizeof(buf), "%u", s_ha.bright_act);
    pub_str(s_ha.topic_bright_act, buf, true);
    snprintf(buf, sizeof(buf), "%u", s_ha.bright_dim);
    pub_str(s_ha.topic_bright_dim, buf, true);
    snprintf(buf, sizeof(buf), "%u", s_ha.pir_hold_sec);
    pub_str(s_ha.topic_pir_hold, buf, true);
    pub_str(s_ha.topic_night_mode, s_ha.night_mode ? "ON" : "OFF", true);
    snprintf(buf, sizeof(buf), "%d", s_ha.last_gauge_val);
    pub_str(s_ha.topic_gauge_state, buf, true);
}

static bool parse_hex_color(const char *hex, rgb8_t *out) {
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

static void handle_light_cmd(const char *data) {
    cJSON *root = cJSON_Parse(data);
    if (!root || !cJSON_IsObject(root)) {
        cJSON_Delete(root);
        return;
    }

    display_light_state_t next = s_ha.last_light;

    cJSON *st = cJSON_GetObjectItemCaseSensitive(root, "state");
    if (cJSON_IsString(st)) {
        next.power_on = (strcmp(st->valuestring, "ON") == 0);
    }
    cJSON *br = cJSON_GetObjectItemCaseSensitive(root, "brightness");
    if (cJSON_IsNumber(br)) {
        int v = br->valueint;
        if (v < 0) v = 0;
        if (v > 255) v = 255;
        next.ha_brightness = (uint8_t)v;
        if (next.effect == DISPLAY_EFFECT_TEMPO) {
            next.effect = DISPLAY_EFFECT_SOLID;
        }
    }
    cJSON *col = cJSON_GetObjectItemCaseSensitive(root, "color");
    if (cJSON_IsObject(col)) {
        cJSON *r = cJSON_GetObjectItemCaseSensitive(col, "r");
        cJSON *g = cJSON_GetObjectItemCaseSensitive(col, "g");
        cJSON *b = cJSON_GetObjectItemCaseSensitive(col, "b");
        if (cJSON_IsNumber(r) && cJSON_IsNumber(g) && cJSON_IsNumber(b)) {
            next.solid_color.r = (uint8_t)r->valueint;
            next.solid_color.g = (uint8_t)g->valueint;
            next.solid_color.b = (uint8_t)b->valueint;
            next.effect = DISPLAY_EFFECT_SOLID;
        }
    }
    cJSON *eff = cJSON_GetObjectItemCaseSensitive(root, "effect");
    if (cJSON_IsString(eff)) {
        display_effect_t parsed;
        if (display_effect_from_name(eff->valuestring, &parsed)) {
            next.effect = parsed;
        }
    }
    cJSON_Delete(root);

    s_ha.last_light = next;
    if (s_ha.cb.on_light_cmd) {
        s_ha.cb.on_light_cmd(&next, s_ha.cb_ctx);
    }
    ha_mqtt_publish_light(&next);
}

static void handle_notify_cmd(const char *data) {
    if (!data || data[0] == '\0') return;

    char text[96] = {0};
    rgb8_t color = {0, 220, 255};
    display_icon_t icon = DISPLAY_ICON_NONE;
    uint8_t repeat = 2;
    uint16_t speed_ms = 80;
    bool sticky = false;

    if (data[0] == '{') {
        cJSON *root = cJSON_Parse(data);
        if (root && cJSON_IsObject(root)) {
            cJSON *t = cJSON_GetObjectItemCaseSensitive(root, "text");
            if (cJSON_IsString(t)) strncpy(text, t->valuestring, sizeof(text) - 1);
            cJSON *c = cJSON_GetObjectItemCaseSensitive(root, "color");
            if (cJSON_IsString(c)) {
                parse_hex_color(c->valuestring, &color);
            } else if (cJSON_IsObject(c)) {
                cJSON *r = cJSON_GetObjectItemCaseSensitive(c, "r");
                cJSON *g = cJSON_GetObjectItemCaseSensitive(c, "g");
                cJSON *b = cJSON_GetObjectItemCaseSensitive(c, "b");
                if (cJSON_IsNumber(r) && cJSON_IsNumber(g) && cJSON_IsNumber(b)) {
                    color = (rgb8_t){(uint8_t)r->valueint, (uint8_t)g->valueint, (uint8_t)b->valueint};
                }
            }
            cJSON *ic = cJSON_GetObjectItemCaseSensitive(root, "icon");
            if (cJSON_IsString(ic)) icon = font5x7_parse_icon(ic->valuestring);
            cJSON *rep = cJSON_GetObjectItemCaseSensitive(root, "repeat");
            if (cJSON_IsNumber(rep) && rep->valueint >= 1 && rep->valueint <= 10) {
                repeat = (uint8_t)rep->valueint;
            }
            cJSON *spd = cJSON_GetObjectItemCaseSensitive(root, "speed_ms");
            if (cJSON_IsNumber(spd) && spd->valueint >= 35 && spd->valueint <= 300) {
                speed_ms = (uint16_t)spd->valueint;
            }
            cJSON *stk = cJSON_GetObjectItemCaseSensitive(root, "sticky");
            if (cJSON_IsBool(stk)) sticky = cJSON_IsTrue(stk);
            cJSON_Delete(root);
        } else {
            cJSON_Delete(root);
            strncpy(text, data, sizeof(text) - 1);
        }
    } else {
        strncpy(text, data, sizeof(text) - 1);
    }

    if (s_ha.cb.on_notify_cmd) {
        s_ha.cb.on_notify_cmd(text, color, icon, repeat, speed_ms, sticky, s_ha.cb_ctx);
    }
    pub_str(s_ha.topic_notify_last, text[0] ? text : "(icon)", false);
    if (sticky) {
        ha_mqtt_publish_reminder(true);
    }
}

static void handle_timer_cmd(const char *data, bool is_minutes) {
    uint32_t seconds = 0;
    rgb8_t col = {0, 220, 180};

    if (data[0] == '{') {
        cJSON *root = cJSON_Parse(data);
        if (root && cJSON_IsObject(root)) {
            cJSON *s = cJSON_GetObjectItemCaseSensitive(root, "seconds");
            cJSON *m = cJSON_GetObjectItemCaseSensitive(root, "minutes");
            if (cJSON_IsNumber(s) && s->valueint >= 0) seconds = (uint32_t)s->valueint;
            else if (cJSON_IsNumber(m) && m->valueint >= 0) seconds = (uint32_t)m->valueint * 60U;
            cJSON *c = cJSON_GetObjectItemCaseSensitive(root, "color");
            if (cJSON_IsString(c)) parse_hex_color(c->valuestring, &col);
        }
        cJSON_Delete(root);
    } else {
        int v = atoi(data);
        if (v > 0) {
            seconds = is_minutes ? ((uint32_t)v * 60U) : (uint32_t)v;
        }
    }

    if (s_ha.cb.on_timer_cmd) {
        s_ha.cb.on_timer_cmd(seconds, col, s_ha.cb_ctx);
    }
}

static void handle_gauge_cmd(const char *data) {
    int val = 0;
    bool solar = false;
    bool show = true;

    if (data[0] == '{') {
        cJSON *root = cJSON_Parse(data);
        if (root && cJSON_IsObject(root)) {
            cJSON *jv = cJSON_GetObjectItemCaseSensitive(root, "value");
            if (cJSON_IsNumber(jv)) val = jv->valueint;
            cJSON *js = cJSON_GetObjectItemCaseSensitive(root, "solar");
            if (cJSON_IsBool(js)) solar = cJSON_IsTrue(js);
            cJSON *jsh = cJSON_GetObjectItemCaseSensitive(root, "show");
            if (cJSON_IsBool(jsh)) show = cJSON_IsTrue(jsh);
        }
        cJSON_Delete(root);
    } else {
        val = atoi(data);
    }

    if (val < -100) val = -100;
    if (val > 100) val = 100;
    s_ha.last_gauge_val = val;
    if (val < 0) solar = true;

    if (s_ha.cb.on_gauge_cmd) {
        s_ha.cb.on_gauge_cmd(val, solar, show, s_ha.cb_ctx);
    }
    publish_config_states();
}

static void handle_canvas_cmd(const char *data) {
    if (!data || data[0] == '\0') return;
    if (data[0] == '{') {
        cJSON *root = cJSON_Parse(data);
        if (root && cJSON_IsObject(root)) {
            cJSON *pxs = cJSON_GetObjectItemCaseSensitive(root, "pixels");
            cJSON *jx = cJSON_GetObjectItemCaseSensitive(root, "x");
            cJSON *jy = cJSON_GetObjectItemCaseSensitive(root, "y");
            cJSON *jc = cJSON_GetObjectItemCaseSensitive(root, "color");
            if (cJSON_IsString(pxs) && strlen(pxs->valuestring) >= MATRIX_LEDS * 6 &&
                s_ha.cb.on_canvas_full) {
                rgb8_t buf[MATRIX_LEDS];
                for (int i = 0; i < MATRIX_LEDS; i++) {
                    buf[i] = (rgb8_t){0, 0, 0};
                    parse_hex_color(pxs->valuestring + i * 6, &buf[i]);
                }
                s_ha.cb.on_canvas_full(buf, s_ha.cb_ctx);
            } else if (cJSON_IsNumber(jx) && cJSON_IsNumber(jy) && cJSON_IsString(jc) &&
                       s_ha.cb.on_canvas_pixel) {
                rgb8_t c = {0, 0, 0};
                if (parse_hex_color(jc->valuestring, &c)) {
                    s_ha.cb.on_canvas_pixel(jx->valueint, jy->valueint, c, s_ha.cb_ctx);
                }
            }
        }
        cJSON_Delete(root);
    } else if (strlen(data) >= MATRIX_LEDS * 6 && s_ha.cb.on_canvas_full) {
        rgb8_t buf[MATRIX_LEDS];
        for (int i = 0; i < MATRIX_LEDS; i++) {
            buf[i] = (rgb8_t){0, 0, 0};
            parse_hex_color(data + i * 6, &buf[i]);
        }
        s_ha.cb.on_canvas_full(buf, s_ha.cb_ctx);
    }
}

static void mqtt_event_handler(void *handler_args,
                               esp_event_base_t base,
                               int32_t event_id,
                               void *event_data) {
    (void)handler_args;
    (void)base;
    esp_mqtt_event_handle_t evt = (esp_mqtt_event_handle_t)event_data;

    switch ((esp_mqtt_event_id_t)event_id) {
        case MQTT_EVENT_CONNECTED:
            ESP_LOGI(TAG, "Connected to MQTT broker");
            atomic_store(&s_ha.connected, true);

            esp_mqtt_client_subscribe(s_ha.client, s_ha.topic_light_set, 1);
            esp_mqtt_client_subscribe(s_ha.client, s_ha.topic_bright_act_set, 1);
            esp_mqtt_client_subscribe(s_ha.client, s_ha.topic_bright_dim_set, 1);
            esp_mqtt_client_subscribe(s_ha.client, s_ha.topic_pir_hold_set, 1);
            esp_mqtt_client_subscribe(s_ha.client, s_ha.topic_night_mode_set, 1);
            esp_mqtt_client_subscribe(s_ha.client, s_ha.topic_notify, 1);
            esp_mqtt_client_subscribe(s_ha.client, s_ha.topic_reminder_clear, 1);
            esp_mqtt_client_subscribe(s_ha.client, s_ha.topic_timer_cmd, 1);
            esp_mqtt_client_subscribe(s_ha.client, s_ha.topic_timer_min_set, 1);
            esp_mqtt_client_subscribe(s_ha.client, s_ha.topic_gauge_cmd, 1);
            esp_mqtt_client_subscribe(s_ha.client, s_ha.topic_canvas_cmd, 1);
            esp_mqtt_client_subscribe(s_ha.client, s_ha.topic_ota_install, 1);
            esp_mqtt_client_subscribe(s_ha.client, s_ha.topic_ota_check, 1);
            esp_mqtt_client_subscribe(s_ha.client, s_ha.topic_reboot, 1);

            publish_all_discovery();
            pub_str(s_ha.topic_avail, "online", true);
            pub_str(s_ha.topic_caps, k_capabilities_json, true);
            publish_config_states();
            ha_mqtt_publish_tempo(&s_ha.last_tempo);
            ha_mqtt_publish_motion(s_ha.last_motion);
            ha_mqtt_publish_reminder(s_ha.last_reminder);
            ha_mqtt_publish_timer_state(s_ha.last_timer_state[0] ? s_ha.last_timer_state : "idle");
            ha_mqtt_publish_light(&s_ha.last_light);
            ha_mqtt_publish_ota_status(&s_ha.last_ota);
            break;

        case MQTT_EVENT_DISCONNECTED:
            ESP_LOGW(TAG, "Disconnected from MQTT broker");
            atomic_store(&s_ha.connected, false);
            break;

        case MQTT_EVENT_DATA: {
            if (!evt->topic || evt->topic_len <= 0 || evt->data_len < 0) break;

            char topic[96];
            size_t tlen = (size_t)evt->topic_len < sizeof(topic) - 1
                              ? (size_t)evt->topic_len : sizeof(topic) - 1;
            memcpy(topic, evt->topic, tlen);
            topic[tlen] = '\0';

            char data[512];
            size_t dlen = (size_t)evt->data_len < sizeof(data) - 1
                              ? (size_t)evt->data_len : sizeof(data) - 1;
            if (dlen > 0 && evt->data) memcpy(data, evt->data, dlen);
            data[dlen] = '\0';

            if (strcmp(topic, s_ha.topic_light_set) == 0) {
                handle_light_cmd(data);
            } else if (strcmp(topic, s_ha.topic_notify) == 0) {
                handle_notify_cmd(data);
            } else if (strcmp(topic, s_ha.topic_reminder_clear) == 0) {
                if (s_ha.cb.on_clear_reminder) s_ha.cb.on_clear_reminder(s_ha.cb_ctx);
                ha_mqtt_publish_reminder(false);
            } else if (strcmp(topic, s_ha.topic_timer_cmd) == 0) {
                handle_timer_cmd(data, false);
            } else if (strcmp(topic, s_ha.topic_timer_min_set) == 0) {
                handle_timer_cmd(data, true);
            } else if (strcmp(topic, s_ha.topic_gauge_cmd) == 0) {
                handle_gauge_cmd(data);
            } else if (strcmp(topic, s_ha.topic_canvas_cmd) == 0) {
                handle_canvas_cmd(data);
            } else if (strcmp(topic, s_ha.topic_night_mode_set) == 0) {
                bool on = (strcmp(data, "ON") == 0 || strcmp(data, "1") == 0 || strcmp(data, "true") == 0);
                s_ha.night_mode = on;
                if (s_ha.cb.on_night_mode_cfg) s_ha.cb.on_night_mode_cfg(on, s_ha.cb_ctx);
                publish_config_states();
            } else if (strcmp(topic, s_ha.topic_bright_act_set) == 0) {
                int v = atoi(data);
                if (v >= 5 && v <= 100) {
                    s_ha.bright_act = (uint8_t)v;
                    if (s_ha.cb.on_brightness_cfg) {
                        s_ha.cb.on_brightness_cfg(s_ha.bright_act, s_ha.bright_dim, s_ha.cb_ctx);
                    }
                    publish_config_states();
                }
            } else if (strcmp(topic, s_ha.topic_bright_dim_set) == 0) {
                int v = atoi(data);
                if (v >= 0 && v <= 100) {
                    s_ha.bright_dim = (uint8_t)v;
                    if (s_ha.cb.on_brightness_cfg) {
                        s_ha.cb.on_brightness_cfg(s_ha.bright_act, s_ha.bright_dim, s_ha.cb_ctx);
                    }
                    publish_config_states();
                }
            } else if (strcmp(topic, s_ha.topic_pir_hold_set) == 0) {
                int v = atoi(data);
                if (v >= 5 && v <= 600) {
                    s_ha.pir_hold_sec = (uint16_t)v;
                    if (s_ha.cb.on_pir_hold_cfg) s_ha.cb.on_pir_hold_cfg(s_ha.pir_hold_sec, s_ha.cb_ctx);
                    publish_config_states();
                }
            } else if (strcmp(topic, s_ha.topic_ota_install) == 0) {
                if (s_ha.cb.on_ota_install) s_ha.cb.on_ota_install(s_ha.cb_ctx);
            } else if (strcmp(topic, s_ha.topic_ota_check) == 0) {
                if (s_ha.cb.on_ota_check) s_ha.cb.on_ota_check(s_ha.cb_ctx);
            } else if (strcmp(topic, s_ha.topic_reboot) == 0) {
                if (s_ha.cb.on_reboot) s_ha.cb.on_reboot(s_ha.cb_ctx);
            }
            break;
        }
        default:
            break;
    }
}

esp_err_t ha_mqtt_start(const ha_mqtt_config_t *config) {
    if (!config) return ESP_ERR_INVALID_ARG;
    memset(&s_ha, 0, sizeof(s_ha));

    if (!config->broker_uri || config->broker_uri[0] == '\0') {
        ESP_LOGI(TAG, "MQTT URI empty — running in standalone mode");
        return ESP_OK;
    }

    uint8_t mac[6] = {0};
    esp_efuse_mac_get_default(mac);
    snprintf(s_ha.dev_id, sizeof(s_ha.dev_id), "tempo_glow_%02x%02x%02x", mac[3], mac[4], mac[5]);

    const char *pfx = (config->topic_prefix && config->topic_prefix[0]) ? config->topic_prefix : "tempo-glow";
    strncpy(s_ha.prefix, pfx, sizeof(s_ha.prefix) - 1);
    if (config->github_repo) strncpy(s_ha.github_repo, config->github_repo, sizeof(s_ha.github_repo) - 1);

    const esp_app_desc_t *desc = esp_app_get_description();
    ota_normalize_version(desc ? desc->version : "1.2.0", s_ha.sw_version, sizeof(s_ha.sw_version));

    snprintf(s_ha.topic_avail, sizeof(s_ha.topic_avail), "%s/availability", s_ha.prefix);
    snprintf(s_ha.topic_caps, sizeof(s_ha.topic_caps), "%s/capabilities", s_ha.prefix);
    snprintf(s_ha.topic_pir, sizeof(s_ha.topic_pir), "%s/pir", s_ha.prefix);
    snprintf(s_ha.topic_tempo_today, sizeof(s_ha.topic_tempo_today), "%s/tempo/today", s_ha.prefix);
    snprintf(s_ha.topic_tempo_tomorrow, sizeof(s_ha.topic_tempo_tomorrow), "%s/tempo/tomorrow", s_ha.prefix);
    snprintf(s_ha.topic_tempo_period, sizeof(s_ha.topic_tempo_period), "%s/tempo/period", s_ha.prefix);
    snprintf(s_ha.topic_red_rem, sizeof(s_ha.topic_red_rem), "%s/tempo/red_remaining", s_ha.prefix);
    snprintf(s_ha.topic_white_rem, sizeof(s_ha.topic_white_rem), "%s/tempo/white_remaining", s_ha.prefix);
    snprintf(s_ha.topic_light_state, sizeof(s_ha.topic_light_state), "%s/light/state", s_ha.prefix);
    snprintf(s_ha.topic_light_set, sizeof(s_ha.topic_light_set), "%s/light/set", s_ha.prefix);
    snprintf(s_ha.topic_bright_act, sizeof(s_ha.topic_bright_act), "%s/cfg/brightness_active", s_ha.prefix);
    snprintf(s_ha.topic_bright_act_set, sizeof(s_ha.topic_bright_act_set), "%s/cfg/brightness_active/set", s_ha.prefix);
    snprintf(s_ha.topic_bright_dim, sizeof(s_ha.topic_bright_dim), "%s/cfg/brightness_dim", s_ha.prefix);
    snprintf(s_ha.topic_bright_dim_set, sizeof(s_ha.topic_bright_dim_set), "%s/cfg/brightness_dim/set", s_ha.prefix);
    snprintf(s_ha.topic_pir_hold, sizeof(s_ha.topic_pir_hold), "%s/cfg/pir_hold", s_ha.prefix);
    snprintf(s_ha.topic_pir_hold_set, sizeof(s_ha.topic_pir_hold_set), "%s/cfg/pir_hold/set", s_ha.prefix);
    snprintf(s_ha.topic_night_mode, sizeof(s_ha.topic_night_mode), "%s/cfg/night_mode", s_ha.prefix);
    snprintf(s_ha.topic_night_mode_set, sizeof(s_ha.topic_night_mode_set), "%s/cfg/night_mode/set", s_ha.prefix);
    snprintf(s_ha.topic_notify, sizeof(s_ha.topic_notify), "%s/notify", s_ha.prefix);
    snprintf(s_ha.topic_notify_last, sizeof(s_ha.topic_notify_last), "%s/notify/last", s_ha.prefix);
    snprintf(s_ha.topic_reminder_state, sizeof(s_ha.topic_reminder_state), "%s/reminder/state", s_ha.prefix);
    snprintf(s_ha.topic_reminder_clear, sizeof(s_ha.topic_reminder_clear), "%s/reminder/clear", s_ha.prefix);
    snprintf(s_ha.topic_timer_cmd, sizeof(s_ha.topic_timer_cmd), "%s/timer", s_ha.prefix);
    snprintf(s_ha.topic_timer_min_set, sizeof(s_ha.topic_timer_min_set), "%s/timer/minutes/set", s_ha.prefix);
    snprintf(s_ha.topic_timer_state, sizeof(s_ha.topic_timer_state), "%s/timer/state", s_ha.prefix);
    snprintf(s_ha.topic_gauge_cmd, sizeof(s_ha.topic_gauge_cmd), "%s/gauge", s_ha.prefix);
    snprintf(s_ha.topic_gauge_state, sizeof(s_ha.topic_gauge_state), "%s/gauge/state", s_ha.prefix);
    snprintf(s_ha.topic_canvas_cmd, sizeof(s_ha.topic_canvas_cmd), "%s/canvas", s_ha.prefix);
    snprintf(s_ha.topic_ota_state, sizeof(s_ha.topic_ota_state), "%s/ota/state", s_ha.prefix);
    snprintf(s_ha.topic_ota_install, sizeof(s_ha.topic_ota_install), "%s/ota/install", s_ha.prefix);
    snprintf(s_ha.topic_ota_check, sizeof(s_ha.topic_ota_check), "%s/ota/check", s_ha.prefix);
    snprintf(s_ha.topic_reboot, sizeof(s_ha.topic_reboot), "%s/cmd/reboot", s_ha.prefix);

    s_ha.bright_act = config->initial_brightness_active;
    s_ha.bright_dim = config->initial_brightness_dim;
    s_ha.pir_hold_sec = config->initial_pir_hold_sec;
    s_ha.night_mode = config->initial_night_mode;
    s_ha.last_tempo.red_remaining = -1;
    s_ha.last_tempo.white_remaining = -1;
    s_ha.last_tempo.blue_remaining = -1;
    strcpy(s_ha.last_timer_state, "idle");

    s_ha.last_light.power_on = true;
    s_ha.last_light.effect = DISPLAY_EFFECT_TEMPO;
    s_ha.last_light.ha_brightness = (uint8_t)((s_ha.bright_act * 255U) / 100U);
    s_ha.last_light.solid_color = (rgb8_t){255, 255, 255};
    strncpy(s_ha.last_ota.installed_version, s_ha.sw_version, sizeof(s_ha.last_ota.installed_version) - 1);
    strncpy(s_ha.last_ota.latest_version, s_ha.sw_version, sizeof(s_ha.last_ota.latest_version) - 1);
    s_ha.last_ota.progress_pct = -1;

    s_ha.cb = config->cb;
    s_ha.cb_ctx = config->cb_ctx;
    s_ha.enabled = true;

    esp_mqtt_client_config_t mqtt_cfg = {
        .broker.address.uri = config->broker_uri,
        .credentials.client_id = s_ha.dev_id,
        .credentials.username = (config->username && config->username[0]) ? config->username : NULL,
        .credentials.authentication.password =
            (config->password && config->password[0]) ? config->password : NULL,
        .session.last_will = {
            .topic = s_ha.topic_avail,
            .msg = "offline",
            .msg_len = 7,
            .qos = 1,
            .retain = 1,
        },
        .buffer.size = 1024,
        .buffer.out_size = 2048,
    };
    if (strncmp(config->broker_uri, "mqtts://", 8) == 0) {
        mqtt_cfg.broker.verification.crt_bundle_attach = esp_crt_bundle_attach;
    }

    s_ha.client = esp_mqtt_client_init(&mqtt_cfg);
    if (!s_ha.client) {
        s_ha.enabled = false;
        return ESP_ERR_NO_MEM;
    }

    esp_mqtt_client_register_event(s_ha.client, ESP_EVENT_ANY_ID, mqtt_event_handler, NULL);
    ESP_LOGI(TAG, "MQTT client initialized (id=%s, prefix=%s, waiting for Wi-Fi)",
             s_ha.dev_id, s_ha.prefix);
    return ESP_OK;
}

void ha_mqtt_set_wifi_connected(bool connected) {
    if (!s_ha.enabled || !s_ha.client) return;
    if (connected) {
        if (!s_ha.client_started) {
            esp_err_t err = esp_mqtt_client_start(s_ha.client);
            if (err == ESP_OK) {
                s_ha.client_started = true;
                ESP_LOGI(TAG, "MQTT client started");
            } else {
                ESP_LOGE(TAG, "esp_mqtt_client_start failed: %s", esp_err_to_name(err));
            }
        } else if (!atomic_load(&s_ha.connected)) {
            esp_mqtt_client_reconnect(s_ha.client);
        }
    }
}

void ha_mqtt_publish_tempo(const tempo_state_t *state) {
    if (!state) return;
    s_ha.last_tempo = *state;
    pub_str(s_ha.topic_tempo_today, tempo_color_name(state->today), true);
    pub_str(s_ha.topic_tempo_tomorrow, tempo_color_name(state->tomorrow), true);
    if (state->time_synced) {
        pub_str(s_ha.topic_tempo_period, state->is_hp ? "HP" : "HC", true);
    }
    char buf[16];
    if (state->red_remaining >= 0) {
        snprintf(buf, sizeof(buf), "%d", state->red_remaining);
        pub_str(s_ha.topic_red_rem, buf, true);
    }
    if (state->white_remaining >= 0) {
        snprintf(buf, sizeof(buf), "%d", state->white_remaining);
        pub_str(s_ha.topic_white_rem, buf, true);
    }
}

void ha_mqtt_publish_motion(bool present) {
    s_ha.last_motion = present;
    pub_str(s_ha.topic_pir, present ? "ON" : "OFF", false);
}

void ha_mqtt_publish_reminder(bool active) {
    s_ha.last_reminder = active;
    pub_str(s_ha.topic_reminder_state, active ? "ON" : "OFF", true);
}

void ha_mqtt_publish_timer_state(const char *state) {
    if (!state) return;
    strncpy(s_ha.last_timer_state, state, sizeof(s_ha.last_timer_state) - 1);
    pub_str(s_ha.topic_timer_state, state, true);
}

void ha_mqtt_publish_light(const display_light_state_t *light) {
    if (!light) return;
    s_ha.last_light = *light;
    char buf[160];
    snprintf(buf, sizeof(buf),
             "{\"state\":\"%s\",\"brightness\":%u,\"color\":{\"r\":%u,\"g\":%u,\"b\":%u},"
             "\"color_mode\":\"rgb\",\"effect\":\"%s\"}",
             light->power_on ? "ON" : "OFF",
             light->ha_brightness,
             light->solid_color.r, light->solid_color.g, light->solid_color.b,
             display_effect_name(light->effect));
    pub_str(s_ha.topic_light_state, buf, true);
}

void ha_mqtt_publish_ota_status(const ota_status_t *status) {
    if (!status) return;
    s_ha.last_ota = *status;
    cJSON *root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "installed_version",
                            status->installed_version[0] ? status->installed_version : s_ha.sw_version);
    cJSON_AddStringToObject(root, "latest_version",
                            status->latest_version[0] ? status->latest_version : s_ha.sw_version);
    cJSON_AddBoolToObject(root, "in_progress", status->in_progress);
    if (status->in_progress && status->progress_pct >= 0) {
        cJSON_AddNumberToObject(root, "update_percentage", status->progress_pct);
    }
    if (s_ha.github_repo[0] != '\0') {
        char url[160];
        snprintf(url, sizeof(url), "https://github.com/%s/releases/latest", s_ha.github_repo);
        cJSON_AddStringToObject(root, "release_url", url);
    }

    char *json = cJSON_PrintUnformatted(root);
    if (json) {
        pub_str(s_ha.topic_ota_state, json, true);
        free(json);
    }
    cJSON_Delete(root);
}
