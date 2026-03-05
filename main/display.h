#pragma once

#include "esp_err.h"

/**
 * Initialize ILI9488 display over i8080 bus and start LVGL demo.
 */
esp_err_t display_init(void);
