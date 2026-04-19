#pragma once

#include "esp_err.h"
#include <stdint.h>
#include <stdbool.h>

#define LED_COUNT    8
#define LED_MODE_KEY 0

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

/**
 * Set/clear ask mode — suppresses default key-press LED effect.
 */
void leds_set_ask_mode(bool active);

/**
 * Update LEDs for ask mode: show selection state per option.
 */
void leds_ask_show(int opt_count, const bool *selected, int cursor);

/**
 * Set the base color for the mode key LED.
 * Takes effect immediately (unless in ask mode).
 */
void leds_set_mode_color(uint8_t r, uint8_t g, uint8_t b);

/**
 * Set the base color for any LED by index.
 * Takes effect immediately (unless in ask mode).
 */
void leds_set_base_color(uint8_t led_id, uint8_t r, uint8_t g, uint8_t b);
