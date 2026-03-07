#pragma once

#include "esp_err.h"
#include "lvgl.h"

/**
 * Initialize the font loader: mmap the "fonts" flash partition and parse
 * the VKFN binary header.  Must be called after LVGL is initialized.
 */
esp_err_t font_loader_init(void);

/**
 * Get a loaded font by index.
 * @param idx  Font index (0 = first font packed, 1 = second, ...)
 * @return     Pointer to lv_font_t, or NULL if idx is out of range.
 */
const lv_font_t *font_loader_get(int idx);
