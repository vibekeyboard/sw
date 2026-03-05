#include "usb_serial.h"
#include "keys.h"
#include "leds.h"

#include "esp_check.h"
#include "tinyusb.h"
#include "tinyusb_default_config.h"
#include "tinyusb_cdc_acm.h"
#include "esp_log.h"

#include <stdio.h>
#include <string.h>
#include <stdlib.h>

static const char *TAG = "usb_serial";

#define RX_BUF_SIZE 256

static uint8_t s_rx_buf[RX_BUF_SIZE];
static bool s_cdc_connected = false;

static const char *rotary_dir_str(uint8_t id)
{
    switch (id) {
    case ROTARY_LEFT:  return "left";
    case ROTARY_RIGHT: return "right";
    case ROTARY_CLICK: return "click";
    default:           return "unknown";
    }
}

static void key_usb_callback(const key_event_t *event)
{
    char json[128];
    int len;

    if (event->id < KEY_COUNT) {
        len = snprintf(json, sizeof(json),
                       "{\"type\":\"key\",\"id\":%d,\"state\":\"%s\"}\n",
                       event->id,
                       event->type == KEY_EVENT_PRESS ? "press" : "release");
    } else {
        /* Only report press for rotary */
        if (event->type != KEY_EVENT_PRESS) return;
        len = snprintf(json, sizeof(json),
                       "{\"type\":\"rotary\",\"dir\":\"%s\"}\n",
                       rotary_dir_str(event->id));
    }

    if (len > 0) {
        usb_serial_send(json, len);
    }
}

/* Parse simple LED command: {"cmd":"led","id":N,"r":R,"g":G,"b":B} */
static void handle_rx_data(const uint8_t *data, size_t len)
{
    /* Simple parser: look for cmd:led pattern */
    char buf[RX_BUF_SIZE];
    size_t copy_len = len < sizeof(buf) - 1 ? len : sizeof(buf) - 1;
    memcpy(buf, data, copy_len);
    buf[copy_len] = '\0';

    /* Check if it's a LED command */
    if (strstr(buf, "\"cmd\":\"led\"") == NULL) {
        ESP_LOGD(TAG, "Unknown command: %s", buf);
        return;
    }

    /* Extract values using sscanf-compatible parsing */
    int id = -1, r = 0, g = 0, b = 0;
    char *p;

    p = strstr(buf, "\"id\":");
    if (p) id = atoi(p + 5);

    p = strstr(buf, "\"r\":");
    if (p) r = atoi(p + 4);

    p = strstr(buf, "\"g\":");
    if (p) g = atoi(p + 4);

    p = strstr(buf, "\"b\":");
    if (p) b = atoi(p + 4);

    if (id >= 0 && id < LED_COUNT) {
        ESP_LOGI(TAG, "LED cmd: id=%d r=%d g=%d b=%d", id, r, g, b);
        leds_set_color(id, r, g, b);
        leds_refresh();
    }
}

static void cdc_rx_callback(int itf, cdcacm_event_t *event)
{
    size_t rx_size = 0;
    esp_err_t ret = tinyusb_cdcacm_read(itf, s_rx_buf, sizeof(s_rx_buf) - 1, &rx_size);
    if (ret == ESP_OK && rx_size > 0) {
        handle_rx_data(s_rx_buf, rx_size);
    }
}

static void cdc_line_state_callback(int itf, cdcacm_event_t *event)
{
    int dtr = event->line_state_changed_data.dtr;
    int rts = event->line_state_changed_data.rts;
    s_cdc_connected = (dtr != 0);
    ESP_LOGI(TAG, "Line state: DTR=%d RTS=%d connected=%d", dtr, rts, s_cdc_connected);
}

esp_err_t usb_serial_init(void)
{
    ESP_LOGI(TAG, "Initializing USB CDC");

    const tinyusb_config_t tusb_cfg = TINYUSB_DEFAULT_CONFIG();
    ESP_RETURN_ON_ERROR(tinyusb_driver_install(&tusb_cfg), TAG, "TinyUSB driver install failed");

    tinyusb_config_cdcacm_t acm_cfg = {
        .cdc_port = TINYUSB_CDC_ACM_0,
        .callback_rx = &cdc_rx_callback,
        .callback_rx_wanted_char = NULL,
        .callback_line_state_changed = &cdc_line_state_callback,
        .callback_line_coding_changed = NULL,
    };
    ESP_RETURN_ON_ERROR(tinyusb_cdcacm_init(&acm_cfg), TAG, "CDC ACM init failed");

    /* Register key event callback for USB reporting */
    ESP_RETURN_ON_ERROR(keys_register_callback(key_usb_callback), TAG, "USB callback register failed");

    ESP_LOGI(TAG, "USB CDC initialized");
    return ESP_OK;
}

esp_err_t usb_serial_send(const char *data, size_t len)
{
    if (!s_cdc_connected) {
        return ESP_OK;
    }
    tinyusb_cdcacm_write_queue(TINYUSB_CDC_ACM_0, (const uint8_t *)data, len);
    return tinyusb_cdcacm_write_flush(TINYUSB_CDC_ACM_0, pdMS_TO_TICKS(100));
}
