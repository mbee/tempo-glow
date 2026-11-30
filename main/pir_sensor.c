#include "pir_sensor.h"

#include "esp_attr.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <stdatomic.h>

static const char *TAG = "pir";

#define PIR_TASK_STACK_SIZE 3072
#define PIR_TASK_PRIO       5

static struct {
    gpio_num_t gpio_num;
    atomic_uint_fast32_t hold_ms;
    uint32_t warmup_ms;
    pir_presence_cb_t cb;
    void *cb_ctx;
    TaskHandle_t task_handle;
    atomic_bool present;
} s_pir = {0};

static void IRAM_ATTR pir_gpio_isr(void *arg) {
    (void)arg;
    BaseType_t woken = pdFALSE;
    if (s_pir.task_handle) {
        vTaskNotifyGiveFromISR(s_pir.task_handle, &woken);
        if (woken == pdTRUE) {
            portYIELD_FROM_ISR();
        }
    }
}

static void set_present(bool active) {
    bool prev = atomic_exchange(&s_pir.present, active);
    if (prev != active) {
        ESP_LOGI(TAG, "Presence -> %s", active ? "DETECTED (undim)" : "IDLE (dim)");
        if (s_pir.cb) {
            s_pir.cb(active, s_pir.cb_ctx);
        }
    }
}

static void pir_task(void *arg) {
    (void)arg;

    if (s_pir.warmup_ms > 0) {
        ESP_LOGI(TAG, "PIR warming up for %lu ms...", (unsigned long)s_pir.warmup_ms);
        vTaskDelay(pdMS_TO_TICKS(s_pir.warmup_ms));
        /* Discard any notifications accumulated during warm-up */
        ulTaskNotifyTake(pdTRUE, 0);
    }

    int last_level = gpio_get_level(s_pir.gpio_num);
    uint32_t cur_hold_ms = (uint32_t)atomic_load(&s_pir.hold_ms);
    ESP_LOGI(TAG, "PIR ready on GPIO %d (level=%d, dimming after %lus idle)",
             (int)s_pir.gpio_num, last_level, (unsigned long)(cur_hold_ms / 1000U));

    /* Display starts bright at boot; arm the initial hold countdown so it dims
     * even if no motion occurs after power-on. */
    int64_t hold_deadline_us = esp_timer_get_time() + (int64_t)cur_hold_ms * 1000LL;

    while (true) {
        int level = gpio_get_level(s_pir.gpio_num);
        int64_t now_us = esp_timer_get_time();
        cur_hold_ms = (uint32_t)atomic_load(&s_pir.hold_ms);

        if (level != last_level) {
            if (level == 1) {
                ESP_LOGI(TAG, "PIR GPIO %d -> HIGH (motion detected)", (int)s_pir.gpio_num);
            } else {
                ESP_LOGI(TAG, "PIR GPIO %d -> LOW (dimming in %lus)",
                         (int)s_pir.gpio_num, (unsigned long)(cur_hold_ms / 1000U));
            }
            last_level = level;
        }

        if (level == 1) {
            /* Motion active right now: stay bright and push hold deadline forward */
            set_present(true);
            hold_deadline_us = now_us + (int64_t)cur_hold_ms * 1000LL;
            /* Wait for next edge (falling edge when HC-SR501 output drops LOW) */
            ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(1000));
        } else {
            /* PIR output is LOW: either counting down hold time or idle */
            if (hold_deadline_us > 0) {
                int64_t remaining_us = hold_deadline_us - now_us;
                if (remaining_us <= 0) {
                    hold_deadline_us = 0;
                    set_present(false);
                } else {
                    uint32_t wait_ms = (uint32_t)((remaining_us + 999LL) / 1000LL);
                    if (wait_ms < 20) {
                        wait_ms = 20;
                    }
                    ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(wait_ms));
                }
            } else {
                set_present(false);
                /* Completely idle: block until rising edge interrupt wakes us */
                ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
            }
        }
    }
}

esp_err_t pir_sensor_start(const pir_sensor_config_t *config) {
    if (!config || !GPIO_IS_VALID_GPIO(config->gpio_num)) {
        return ESP_ERR_INVALID_ARG;
    }

    s_pir.gpio_num = config->gpio_num;
    atomic_store(&s_pir.hold_ms, config->hold_seconds * 1000U);
    s_pir.warmup_ms = config->warmup_seconds * 1000U;
    s_pir.cb = config->on_presence_change;
    s_pir.cb_ctx = config->cb_ctx;
    /* Match display's initial bright state at boot so initial timeout fires IDLE */
    atomic_store(&s_pir.present, true);

    gpio_config_t io_cfg = {
        .pin_bit_mask = (1ULL << config->gpio_num),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_ENABLE, /* HC-SR501 drives active-HIGH 3.3V */
        .intr_type = GPIO_INTR_ANYEDGE,
    };
    esp_err_t err = gpio_config(&io_cfg);
    if (err != ESP_OK) {
        return err;
    }

    BaseType_t ok = xTaskCreate(pir_task,
                                "pir_task",
                                PIR_TASK_STACK_SIZE,
                                NULL,
                                PIR_TASK_PRIO,
                                &s_pir.task_handle);
    if (ok != pdPASS) {
        return ESP_ERR_NO_MEM;
    }

    err = gpio_install_isr_service(0);
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        return err;
    }

    err = gpio_isr_handler_add(config->gpio_num, pir_gpio_isr, NULL);
    if (err != ESP_OK) {
        return err;
    }

    ESP_LOGI(TAG, "HC-SR501 configured on GPIO %d (hold=%lus, warmup=%lus)",
             (int)config->gpio_num,
             (unsigned long)config->hold_seconds,
             (unsigned long)config->warmup_seconds);
    return ESP_OK;
}

bool pir_sensor_is_present(void) {
    return atomic_load(&s_pir.present);
}

void pir_sensor_set_hold_seconds(uint32_t hold_seconds) {
    if (hold_seconds < 5) hold_seconds = 5;
    if (hold_seconds > 600) hold_seconds = 600;
    atomic_store(&s_pir.hold_ms, hold_seconds * 1000U);
    ESP_LOGI(TAG, "PIR hold timeout updated to %lus", (unsigned long)hold_seconds);
}
