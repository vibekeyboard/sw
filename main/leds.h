#pragma once

#include "esp_err.h"
#include <stdint.h>

#define LED_COUNT 8

/**
 * Initialize LED strip (WS2816B on GPIO36, 8 LEDs).
 * Also registers a key callback for press-to-light effect.
 */
esp_err_t leds_init(void);

/**
 * Set a single LED color.
 */
esp_err_t leds_set_color(uint8_t led_id, uint8_t r, uint8_t g, uint8_t b);

/**
 * Push current LED colors to hardware.
 */
esp_err_t leds_refresh(void);

/**
 * Turn off all LEDs.
 */
esp_err_t leds_clear(void);
