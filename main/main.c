/*
 * esp-jiggle: BLE mouse jiggler for ESP32-H2
 *
 * Every JIGGLE_INTERVAL_S seconds it sends "1 left" then "1 right" to every
 * connected host, so the cursor ends up where it was.
 *
 * BOOT button:
 *   short press       -> jiggle right now (handy for testing)
 *   hold >= 3 s       -> LED solid blue; release = pairing mode (LED blinks blue)
 *   hold >= 10 s      -> LED solid red;  release = forget all hosts, then pairing mode
 *
 * Power: automatic light sleep between radio events keeps the BLE link alive.
 * Deep sleep would drop the connection, so it isn't used.
 */
#include "config.h"
#include "ble_mouse.h"
#include "status_led.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/gpio.h"
#include "esp_sleep.h"
#include "esp_pm.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "nvs_flash.h"

static const char *TAG = "jiggle";

static TaskHandle_t s_jiggle_task;
static TaskHandle_t s_button_task;

/* ------------------------------------------------------------------------- */
/* Jiggler                                                                   */
/* ------------------------------------------------------------------------- */
static void jiggle_task(void *arg)
{
    for (;;) {
        /* Wake on the interval, or early when the button asks for a test jiggle */
        ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(JIGGLE_INTERVAL_S * 1000));
        int n = ble_mouse_move(-JIGGLE_PIXELS, 0);
        ble_mouse_move(JIGGLE_PIXELS, 0);
        ESP_LOGI(TAG, "jiggle sent to %d host(s)", n);
    }
}

/* ------------------------------------------------------------------------- */
/* BOOT button                                                               */
/* ------------------------------------------------------------------------- */
static void IRAM_ATTR button_isr(void *arg)
{
    BaseType_t woken = pdFALSE;
    gpio_intr_disable(BUTTON_GPIO);          /* level interrupt: mask until handled */
    vTaskNotifyGiveFromISR(s_button_task, &woken);
    portYIELD_FROM_ISR(woken);
}

static inline bool button_down(void)
{
    return gpio_get_level(BUTTON_GPIO) == 0;
}

static void button_task(void *arg)
{
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);

        vTaskDelay(pdMS_TO_TICKS(30));       /* debounce */
        if (!button_down()) {
            gpio_intr_enable(BUTTON_GPIO);
            continue;
        }

        int64_t t0 = esp_timer_get_time();
        enum { NONE, PAIR, CLEAR } armed = NONE;

        while (button_down()) {
            int64_t held_ms = (esp_timer_get_time() - t0) / 1000;
            if (held_ms >= CLEAR_BONDS_HOLD_MS && armed != CLEAR) {
                armed = CLEAR;
                status_led_set_mode(LED_MODE_ARMED_CLEAR);
            } else if (held_ms >= PAIRING_HOLD_MS && armed == NONE) {
                armed = PAIR;
                status_led_set_mode(LED_MODE_ARMED_PAIR);
            }
            vTaskDelay(pdMS_TO_TICKS(50));
        }

        switch (armed) {
        case CLEAR:
            ble_mouse_clear_bonds();
            ble_mouse_start_pairing();
            break;
        case PAIR:
            ble_mouse_start_pairing();
            break;
        default:
            ESP_LOGI(TAG, "button: test jiggle");
            xTaskNotifyGive(s_jiggle_task);
            break;
        }

        vTaskDelay(pdMS_TO_TICKS(30));       /* debounce release */
        gpio_intr_enable(BUTTON_GPIO);
    }
}

static void button_init(void)
{
    gpio_config_t io = {
        .pin_bit_mask = 1ULL << BUTTON_GPIO,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_LOW_LEVEL,
    };
    ESP_ERROR_CHECK(gpio_config(&io));

    /* Allow the button to wake the chip from light sleep */
    ESP_ERROR_CHECK(gpio_wakeup_enable(BUTTON_GPIO, GPIO_INTR_LOW_LEVEL));
    ESP_ERROR_CHECK(esp_sleep_enable_gpio_wakeup());

    ESP_ERROR_CHECK(gpio_install_isr_service(0));
    ESP_ERROR_CHECK(gpio_isr_handler_add(BUTTON_GPIO, button_isr, NULL));
}

/* ------------------------------------------------------------------------- */
void app_main(void)
{
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(err);

#if CONFIG_PM_ENABLE
    esp_pm_config_t pm = {
        .max_freq_mhz = CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ,
        .min_freq_mhz = 32,                  /* XTAL frequency on the H2 */
        .light_sleep_enable = true,
    };
    ESP_ERROR_CHECK(esp_pm_configure(&pm));
#endif

    status_led_init();

    xTaskCreate(jiggle_task, "jiggle", 3072, NULL, 4, &s_jiggle_task);
    xTaskCreate(button_task, "button", 3072, NULL, 5, &s_button_task);
    button_init();

    ble_mouse_init();
    ESP_LOGI(TAG, "running: jiggle every %d s", JIGGLE_INTERVAL_S);
}
