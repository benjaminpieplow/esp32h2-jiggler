/*
 * Minimal driver for the single on-board WS2812 LED.
 *
 * The RMT channel is only enabled while a colour is being sent, so it does
 * not hold a power-management lock and the chip can light-sleep in between.
 * The LED is off almost all the time; it only blinks in pairing mode.
 */
#include "status_led.h"
#include "config.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/rmt_tx.h"
#include "esp_log.h"

static const char *TAG = "led";

#define RMT_RES_HZ 10000000 /* 10 MHz -> 0.1 us per tick */

static rmt_channel_handle_t s_chan;
static rmt_encoder_handle_t s_enc;
static TaskHandle_t s_task;
static volatile led_mode_t s_mode = LED_MODE_OFF;
static volatile uint32_t s_flash_rgb;  /* 0x00RRGGBB, 0 = none */
static volatile uint32_t s_flash_ms;

static void led_write(uint8_t r, uint8_t g, uint8_t b)
{
    if (!s_chan) {
        return;
    }
    uint8_t grb[3] = { g, r, b };
    rmt_transmit_config_t tx = { .loop_count = 0 };
    rmt_enable(s_chan);
    rmt_transmit(s_chan, s_enc, grb, sizeof(grb), &tx);
    rmt_tx_wait_all_done(s_chan, 50);
    rmt_disable(s_chan);
}

static inline uint8_t scale(uint8_t v)
{
    return (uint8_t)((v * LED_BRIGHTNESS) / 255);
}

static void led_task(void *arg)
{
    led_write(0, 0, 0);
    for (;;) {
        uint32_t flash = s_flash_rgb;
        if (flash) {
            s_flash_rgb = 0;
            led_write(scale(flash >> 16), scale(flash >> 8), scale(flash));
            vTaskDelay(pdMS_TO_TICKS(s_flash_ms));
            led_write(0, 0, 0);
            continue;
        }

        switch (s_mode) {
        case LED_MODE_PAIRING:
            led_write(0, 0, scale(255));
            vTaskDelay(pdMS_TO_TICKS(60));
            led_write(0, 0, 0);
            ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(940));
            break;
        case LED_MODE_ARMED_PAIR:
            led_write(0, 0, scale(255));
            ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
            break;
        case LED_MODE_ARMED_CLEAR:
            led_write(scale(255), 0, 0);
            ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
            break;
        case LED_MODE_OFF:
        default:
            led_write(0, 0, 0);
            ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
            break;
        }
    }
}

void status_led_init(void)
{
    rmt_tx_channel_config_t cfg = {
        .gpio_num = LED_GPIO,
        .clk_src = RMT_CLK_SRC_DEFAULT,
        .resolution_hz = RMT_RES_HZ,
        .mem_block_symbols = 48,
        .trans_queue_depth = 1,
    };
    if (rmt_new_tx_channel(&cfg, &s_chan) != ESP_OK) {
        ESP_LOGW(TAG, "no RMT channel, LED disabled");
        s_chan = NULL;
        return;
    }
    /* WS2812 timing: 0 = 0.3us high / 0.9us low, 1 = 0.9us high / 0.3us low */
    rmt_bytes_encoder_config_t enc = {
        .bit0 = { .level0 = 1, .duration0 = 3, .level1 = 0, .duration1 = 9 },
        .bit1 = { .level0 = 1, .duration0 = 9, .level1 = 0, .duration1 = 3 },
        .flags.msb_first = 1,
    };
    ESP_ERROR_CHECK(rmt_new_bytes_encoder(&enc, &s_enc));
    xTaskCreate(led_task, "led", 2048, NULL, 3, &s_task);
}

void status_led_set_mode(led_mode_t mode)
{
    s_mode = mode;
    if (s_task) {
        xTaskNotifyGive(s_task);
    }
}

void status_led_flash(uint8_t r, uint8_t g, uint8_t b, uint32_t ms)
{
    s_flash_ms = ms;
    s_flash_rgb = ((uint32_t)r << 16) | ((uint32_t)g << 8) | b;
    if (!s_flash_rgb) {
        return;
    }
    if (s_task) {
        xTaskNotifyGive(s_task);
    }
}
