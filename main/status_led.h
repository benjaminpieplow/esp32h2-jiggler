#pragma once
#include <stdint.h>

typedef enum {
    LED_MODE_OFF = 0,
    LED_MODE_PAIRING,        /* short blue blink every second   */
    LED_MODE_ARMED_PAIR,     /* solid blue: release to pair     */
    LED_MODE_ARMED_CLEAR,    /* solid red: release to clear     */
} led_mode_t;

void status_led_init(void);
void status_led_set_mode(led_mode_t mode);
void status_led_flash(uint8_t r, uint8_t g, uint8_t b, uint32_t ms);
