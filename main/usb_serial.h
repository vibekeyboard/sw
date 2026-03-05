#pragma once

#include "esp_err.h"
#include <stdint.h>
#include <stddef.h>

/**
 * Initialize USB CDC serial.
 * Also registers a key callback for event reporting.
 */
esp_err_t usb_serial_init(void);

/**
 * Send a string over USB CDC.
 */
esp_err_t usb_serial_send(const char *data, size_t len);
