#pragma once

#include "esp_err.h"
#include <stdint.h>
#include <stdbool.h>

#define KEY_COUNT    8
#define ROTARY_LEFT  8
#define ROTARY_RIGHT 9
#define ROTARY_CLICK 10
#define TOTAL_INPUTS 11

typedef enum {
    KEY_EVENT_PRESS,
    KEY_EVENT_RELEASE,
    KEY_EVENT_LONG_PRESS,
} key_event_type_t;

typedef struct {
    uint8_t id;              /* 0-7 for keys, 8-10 for rotary */
    key_event_type_t type;
} key_event_t;

typedef void (*key_event_cb_t)(const key_event_t *event);

/**
 * Initialize key scanning.
 * Starts a FreeRTOS task that polls GPIOs at 10ms intervals.
 */
esp_err_t keys_init(void);

/**
 * Register a callback for key events.
 * Multiple callbacks can be registered (up to 4).
 */
esp_err_t keys_register_callback(key_event_cb_t cb);
