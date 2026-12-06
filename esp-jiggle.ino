/*
 * esp-jiggle: BLE mouse jiggler for the ESP32-H2 (Arduino core 3.x)
 *
 * Every JIGGLE_INTERVAL_S seconds it sends "1 left" then "1 right" to every
 * connected host, so the cursor ends up where it was.
 *
 * BOOT button:
 *   short press   -> jiggle right now (for testing)
 *   hold >= 3 s   -> LED solid blue; release = pairing mode (LED blinks blue)
 *   hold >= 10 s  -> LED solid red;  release = forget all hosts, then pairing mode
 *
 * The BLE part (ble_mouse.c) talks to ESP-IDF's NimBLE stack directly, which
 * is included in the Arduino core for the H2. No extra library is needed.
 *
 * Tools menu: Board "ESP32H2 Dev Module", Zigbee Mode "Disabled",
 * Partition Scheme "Default 4MB with spiffs" (or "Huge APP").
 */
#include "config.h"
#include "ble_mouse.h"
#include "status_led.h"
#include "esp_bt.h"

/* Tell the Arduino core we use Bluetooth, otherwise it frees the BLE
 * controller memory before setup() runs. */
extern "C" bool btInUse(void) { return true; }

/* ------------------------------------------------------------------------- */
/* Status LED: state set from any task, drawn in loop()                      */
/* ------------------------------------------------------------------------- */
static volatile led_mode_t ledMode = LED_MODE_OFF;
static volatile uint32_t flashRgb = 0;     /* 0x00RRGGBB, 0 = none */
static volatile uint32_t flashMs = 0;
static volatile bool flashRequested = false;

extern "C" void status_led_set_mode(led_mode_t mode) { ledMode = mode; }

extern "C" void status_led_flash(uint8_t r, uint8_t g, uint8_t b, uint32_t ms)
{
    flashMs = ms;
    flashRgb = ((uint32_t)r << 16) | ((uint32_t)g << 8) | b;
    flashRequested = true;
}

static uint8_t scale(uint8_t v) { return (uint8_t)((v * LED_BRIGHTNESS) / 255); }

static void ledShow(uint32_t rgb)
{
    static int32_t last = -1;               /* only write when the colour changes */
    if ((int32_t)rgb == last) return;
    last = rgb;
    rgbLedWrite(LED_GPIO, scale(rgb >> 16), scale(rgb >> 8), scale(rgb));
}

static void ledUpdate(uint32_t now)
{
    static uint32_t flashUntil = 0;
    static uint32_t flashColour = 0;

    if (flashRequested) {
        flashRequested = false;
        flashColour = flashRgb;
        flashUntil = now + flashMs;
    }
    if (flashColour && (int32_t)(now - flashUntil) < 0) {
        ledShow(flashColour);
        return;
    }
    flashColour = 0;

    switch (ledMode) {
    case LED_MODE_PAIRING:     ledShow((now % 1000) < 60 ? 0x0000FF : 0); break;
    case LED_MODE_ARMED_PAIR:  ledShow(0x0000FF); break;
    case LED_MODE_ARMED_CLEAR: ledShow(0xFF0000); break;
    default:                   ledShow(0); break;
    }
}

/* ------------------------------------------------------------------------- */
/* Jiggle                                                                    */
/* ------------------------------------------------------------------------- */
static uint32_t lastJiggle = 0;

static void jiggle(void)
{
    int n = ble_mouse_move(-JIGGLE_PIXELS, 0);
    ble_mouse_move(JIGGLE_PIXELS, 0);
    log_i("jiggle sent to %d host(s)", n);
    lastJiggle = millis();
}

/* ------------------------------------------------------------------------- */
/* BOOT button (polled)                                                      */
/* ------------------------------------------------------------------------- */
static void buttonUpdate(uint32_t now)
{
    enum { NONE, PAIR, CLEAR };
    static bool wasDown = false;
    static uint32_t downSince = 0;
    static int armed = NONE;

    bool down = digitalRead(BUTTON_GPIO) == LOW;

    if (down && !wasDown) {                 /* pressed */
        downSince = now;
        armed = NONE;
    } else if (down) {                      /* held */
        uint32_t held = now - downSince;
        if (held >= CLEAR_BONDS_HOLD_MS && armed != CLEAR) {
            armed = CLEAR;
            status_led_set_mode(LED_MODE_ARMED_CLEAR);
        } else if (held >= PAIRING_HOLD_MS && armed == NONE) {
            armed = PAIR;
            status_led_set_mode(LED_MODE_ARMED_PAIR);
        }
    } else if (wasDown) {                   /* released */
        if (armed == CLEAR) {
            ble_mouse_clear_bonds();
            ble_mouse_start_pairing();
        } else if (armed == PAIR) {
            ble_mouse_start_pairing();
        } else if (now - downSince > 30) {  /* ignore bounces */
            log_i("button: test jiggle");
            jiggle();
        }
    }
    wasDown = down;
}

/* ------------------------------------------------------------------------- */
void setup()
{
    Serial.begin(115200);
#if CPU_FREQ_MHZ
    setCpuFrequencyMhz(CPU_FREQ_MHZ);
#endif
    pinMode(BUTTON_GPIO, INPUT_PULLUP);
    rgbLedWrite(LED_GPIO, 0, 0, 0);

    ble_mouse_init();
    esp_ble_tx_power_set(ESP_BLE_PWR_TYPE_DEFAULT, ESP_PWR_LVL_P3);  /* default is +9 dBm */

    lastJiggle = millis();
    log_i("running: jiggle every %d s", JIGGLE_INTERVAL_S);
}

void loop()
{
    uint32_t now = millis();

    buttonUpdate(now);
    ledUpdate(now);

    if (now - lastJiggle >= (uint32_t)JIGGLE_INTERVAL_S * 1000UL) {
        jiggle();
    }

    delay(20);   /* lets the CPU idle between polls */
}
