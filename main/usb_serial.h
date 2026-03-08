#pragma once

#include "esp_err.h"
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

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
 * Per-question answer entry for multi-question ask.
 */
typedef struct {
    int sel[8];
    int count;
} usb_ask_answer_t;

/**
 * Send multi-question ask answers back to Bridge.
 */
void usb_serial_send_ask_answers(const char *sid, const char *rid,
                                 const usb_ask_answer_t *answers, int q_count);

/**
 * Send permission answer back to Bridge.
 */
void usb_serial_send_perm_answer(const char *sid, const char *rid, bool approved);

/**
 * Notify bridge of device-side session switch.
 */
void usb_serial_send_session_switch(const char *sid);

/**
 * Notify bridge of device-side permission mode change.
 * mode: "plan", "bypass", "accept", or "default"
 */
void usb_serial_send_mode_change(const char *sid, const char *mode);
