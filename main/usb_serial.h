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

/**
 * Send ask answer back to Bridge.
 * sel: array of selected option indices, sel_count: number of selections.
 */
void usb_serial_send_ask_answer(const char *rid, const int *sel, int sel_count);
