#include "display.h"
#include "keys.h"
#include "ui.h"
#include "leds.h"
#include "usb_serial.h"

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "main";

void app_main(void)
{
    ESP_LOGI(TAG, "VibeKeyboard starting...");

    /* 1. Display: i8080 + ILI9488 + LVGL */
    ESP_ERROR_CHECK(display_init());

    /* 2. Keys: GPIO polling + debounce (starts scan task) */
    ESP_ERROR_CHECK(keys_init());
    keys_register_callback(ui_on_key_event);

    /* 3. LEDs: WS2816B via RMT (registers key callback) */
    ESP_ERROR_CHECK(leds_init());

    /* 4. USB CDC serial (registers key callback) */
    ESP_ERROR_CHECK(usb_serial_init());

    ESP_LOGI(TAG, "VibeKeyboard ready!");
}
