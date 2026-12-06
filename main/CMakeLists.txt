idf_component_register(
    SRCS "main.c" "ble_mouse.c" "status_led.c"
    INCLUDE_DIRS "."
    PRIV_REQUIRES bt nvs_flash esp_driver_gpio esp_driver_rmt esp_pm esp_timer
)
