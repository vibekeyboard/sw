#include "usb_serial.h"
#include "keys.h"
#include "leds.h"
#include "ui.h"

#include "esp_check.h"
#include "tinyusb.h"
#include "tinyusb_default_config.h"
#include "tinyusb_cdc_acm.h"
#include "esp_log.h"
#include "cJSON.h"

#include <stdio.h>
#include <string.h>
#include <stdlib.h>

static const char *TAG = "usb_serial";

#define RX_BUF_SIZE 1024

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

static void handle_cmd_led(cJSON *root)
{
    int id = -1, r = 0, g = 0, b = 0;
    cJSON *j;

    j = cJSON_GetObjectItem(root, "id");
    if (cJSON_IsNumber(j)) id = j->valueint;

    j = cJSON_GetObjectItem(root, "r");
    if (cJSON_IsNumber(j)) r = j->valueint;

    j = cJSON_GetObjectItem(root, "g");
    if (cJSON_IsNumber(j)) g = j->valueint;

    j = cJSON_GetObjectItem(root, "b");
    if (cJSON_IsNumber(j)) b = j->valueint;

    if (id >= 0 && id < LED_COUNT) {
        ESP_LOGI(TAG, "LED cmd: id=%d r=%d g=%d b=%d", id, r, g, b);
        leds_set_color(id, r, g, b);
        leds_refresh();
    }
}

static void handle_cmd_tool(cJSON *root)
{
    cJSON *j_sid   = cJSON_GetObjectItem(root, "sid");
    cJSON *j_color = cJSON_GetObjectItem(root, "color");
    cJSON *j_name  = cJSON_GetObjectItem(root, "name");
    cJSON *j_args  = cJSON_GetObjectItem(root, "args");
    cJSON *j_res   = cJSON_GetObjectItem(root, "results");

    if (!cJSON_IsString(j_name)) {
        ESP_LOGW(TAG, "tool cmd missing 'name'");
        return;
    }

    /* Update session if provided */
    if (cJSON_IsString(j_sid) && j_sid->valuestring[0]) {
        ui_set_session(j_sid->valuestring);
    }

    /* Parse color: "4EC9B0" → 0x4EC9B0 */
    uint32_t color = 0x4EC9B0; /* default teal */
    if (cJSON_IsString(j_color) && j_color->valuestring[0]) {
        color = (uint32_t)strtoul(j_color->valuestring, NULL, 16);
    }

    const char *name = j_name->valuestring;
    const char *args = cJSON_IsString(j_args) ? j_args->valuestring : "";

    /* Collect results array */
    const char *results[16];
    int result_count = 0;
    if (cJSON_IsArray(j_res)) {
        cJSON *item;
        cJSON_ArrayForEach(item, j_res) {
            if (cJSON_IsString(item) && result_count < 16) {
                results[result_count++] = item->valuestring;
            }
        }
    }

    ESP_LOGI(TAG, "Tool cmd: %s(%s) color=0x%06lX results=%d",
             name, args, (unsigned long)color, result_count);
    ui_add_tool_activity(name, args, color, results, result_count);
}

static void handle_cmd_mode(cJSON *root)
{
    cJSON *j_mode = cJSON_GetObjectItem(root, "mode");
    if (cJSON_IsString(j_mode)) {
        ESP_LOGI(TAG, "Mode cmd: %s", j_mode->valuestring);
        ui_set_mode(j_mode->valuestring);
    }
}

static void handle_rx_data(const uint8_t *data, size_t len)
{
    char buf[RX_BUF_SIZE];
    size_t copy_len = len < sizeof(buf) - 1 ? len : sizeof(buf) - 1;
    memcpy(buf, data, copy_len);
    buf[copy_len] = '\0';

    cJSON *root = cJSON_Parse(buf);
    if (!root) {
        ESP_LOGD(TAG, "JSON parse failed: %s", buf);
        return;
    }

    cJSON *cmd = cJSON_GetObjectItem(root, "cmd");
    if (cJSON_IsString(cmd)) {
        if (strcmp(cmd->valuestring, "led") == 0) {
            handle_cmd_led(root);
        } else if (strcmp(cmd->valuestring, "tool") == 0) {
            handle_cmd_tool(root);
        } else if (strcmp(cmd->valuestring, "mode") == 0) {
            handle_cmd_mode(root);
        } else {
            ESP_LOGD(TAG, "Unknown cmd: %s", cmd->valuestring);
        }
    }

    cJSON_Delete(root);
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
