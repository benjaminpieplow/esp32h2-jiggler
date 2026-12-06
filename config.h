#pragma once

/* ---- Behaviour ---- */
#define JIGGLE_INTERVAL_S        180     /* move the mouse every 3 minutes            */
#define JIGGLE_PIXELS            2       /* counts left, then the same back right      */

#define PAIRING_HOLD_MS          3000    /* hold BOOT this long -> pairing mode         */
#define CLEAR_BONDS_HOLD_MS      10000   /* hold BOOT this long -> forget all hosts     */
#define PAIRING_WINDOW_S         120     /* pairing mode times out after this           */

#define DEVICE_NAME              "sus-mouse"
#define DEVICE_MANUFACTURER      "Espressif"

/* ---- Board pins (ESP32-H2-DevKitM-1; same on C6/C3 DevKits) ---- */
#define BUTTON_GPIO              9       /* BOOT button, active low                     */
#define LED_GPIO                 8       /* on-board WS2812 RGB LED                     */
#define LED_BRIGHTNESS           12      /* 0..255, keep low                            */

/* CPU clock in MHz. 0 = leave the core default (96). 48 or 32 saves a few mA
 * but is untested with BLE on this core; try it if you want. */
#define CPU_FREQ_MHZ             0

/* ---- BLE connection parameters requested after the host is set up ----
 * Units of 1.25 ms. 90-120 ms interval, slave latency 4, 6 s supervision timeout.
 * Slow but valid for Windows, macOS/iOS and Android; minimises radio wake-ups. */
#define CONN_ITVL_MIN            72
#define CONN_ITVL_MAX            96
#define CONN_LATENCY             4
#define CONN_SUPERVISION_TMO     600     /* units of 10 ms */
#define CONN_PARAM_DELAY_MS      8000    /* let the host finish discovery first */
