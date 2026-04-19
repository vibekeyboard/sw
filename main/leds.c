#include "leds.h"
#include "keys.h"

#include "esp_check.h"
#include "led_strip.h"
#include "esp_log.h"

static const char *TAG = "leds";

#define LED_GPIO 36

static led_strip_handle_t s_strip = NULL;

/* Brand color: #D77757 */
#define BRAND_R 215
#define BRAND_G 119
#define BRAND_B  87

/* Base color for each LED (restored on key release) */
static uint8_t s_base_colors[LED_COUNT][3];

static bool s_ask_mode = false;

static void key_led_callback(const key_event_t *event)
{
    /* Suppress default effect while in ask mode */
    if (s_ask_mode) return;

    /* Only react to mechanical keys (0-7) */
    if (event->id >= LED_COUNT) {
        return;
    }

    if (event->type == KEY_EVENT_PRESS) {
        led_strip_set_pixel(s_strip, event->id, 255, 255, 255);
    } else {
        /* Restore base color on release */
        const uint8_t *c = s_base_colors[event->id];
        led_strip_set_pixel(s_strip, event->id, c[0], c[1], c[2]);
    }
    led_strip_refresh(s_strip);
}

esp_err_t leds_init(void)
{
    ESP_LOGI(TAG, "Initializing WS2813 LED strip");

    led_strip_config_t strip_config = {
        .strip_gpio_num = LED_GPIO,
        .max_leds = LED_COUNT,
        .led_model = LED_MODEL_WS2812,
        .color_component_format = LED_STRIP_COLOR_COMPONENT_FMT_GRB,
        .flags = {
            .invert_out = false,
        },
    };

    led_strip_rmt_config_t rmt_config = {
        .clk_src = RMT_CLK_SRC_DEFAULT,
        .resolution_hz = 10 * 1000 * 1000, /* 10 MHz */
        .mem_block_symbols = 0,             /* auto */
        .flags = {
            .with_dma = false, /* ESP32-S2 RMT has no DMA */
        },
    };

    ESP_RETURN_ON_ERROR(led_strip_new_rmt_device(&strip_config, &rmt_config, &s_strip), TAG, "LED strip init failed");

    /* All LEDs off by default (s_base_colors is zero-initialized) */
    led_strip_clear(s_strip);

    /* Register key press callback */
    ESP_RETURN_ON_ERROR(keys_register_callback(key_led_callback), TAG, "LED callback register failed");

    ESP_LOGI(TAG, "LED strip initialized");
    return ESP_OK;
}

esp_err_t leds_set_color(uint8_t led_id, uint8_t r, uint8_t g, uint8_t b)
{
    if (led_id >= LED_COUNT) {
        return ESP_ERR_INVALID_ARG;
    }
    return led_strip_set_pixel(s_strip, led_id, r, g, b);
}

esp_err_t leds_refresh(void)
{
    return led_strip_refresh(s_strip);
}

esp_err_t leds_clear(void)
{
    return led_strip_clear(s_strip);
}

void leds_set_ask_mode(bool active)
{
    s_ask_mode = active;
    if (!active) {
        /* Restore all base colors when leaving ask mode */
        for (int i = 0; i < LED_COUNT; i++) {
            const uint8_t *c = s_base_colors[i];
            led_strip_set_pixel(s_strip, i, c[0], c[1], c[2]);
        }
        led_strip_refresh(s_strip);
    }
}

void leds_set_mode_color(uint8_t r, uint8_t g, uint8_t b)
{
    if (!s_strip) return;
    s_base_colors[LED_MODE_KEY][0] = r;
    s_base_colors[LED_MODE_KEY][1] = g;
    s_base_colors[LED_MODE_KEY][2] = b;
    if (!s_ask_mode) {
        led_strip_set_pixel(s_strip, LED_MODE_KEY, r, g, b);
        led_strip_refresh(s_strip);
    }
}

void leds_set_base_color(uint8_t led_id, uint8_t r, uint8_t g, uint8_t b)
{
    if (!s_strip || led_id >= LED_COUNT) return;
    s_base_colors[led_id][0] = r;
    s_base_colors[led_id][1] = g;
    s_base_colors[led_id][2] = b;
    if (!s_ask_mode) {
        led_strip_set_pixel(s_strip, led_id, r, g, b);
        led_strip_refresh(s_strip);
    }
}

void leds_ask_show(int opt_count, const bool *selected, int cursor)
{
    for (int i = 0; i < LED_COUNT; i++) {
        if (i < opt_count) {
            if (selected[i]) {
                led_strip_set_pixel(s_strip, i, 0, 80, 0);       /* green = selected */
            } else if (i == cursor) {
                led_strip_set_pixel(s_strip, i, 80, 30, 20);     /* terracotta = cursor */
            } else {
                led_strip_set_pixel(s_strip, i, 15, 8, 5);       /* dim = available */
            }
        } else {
            led_strip_set_pixel(s_strip, i, 0, 0, 0);
        }
    }
    led_strip_refresh(s_strip);
}
