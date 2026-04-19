/**
 * X (Twitter) logo 16×16, ARGB8888 format for LVGL 9.x
 * White "X" shape on transparent background.
 */
#include "lvgl.h"

#define __ 0x00,0x00,0x00,0x00
#define FF 0xff,0xff,0xff,0xff
#define C0 0xc0,0xff,0xff,0xff
#define A0 0xa0,0xff,0xff,0xff
#define _6 0x60,0xff,0xff,0xff

static const uint8_t img_x_data[] = {
    /* Row 0  */ __, __, FF, FF, FF, __, __, __, __, __, __, FF, FF, FF, __, __,
    /* Row 1  */ __, __, __, FF, FF, FF, __, __, __, __, FF, FF, FF, __, __, __,
    /* Row 2  */ __, __, __, __, FF, FF, FF, __, __, FF, FF, FF, __, __, __, __,
    /* Row 3  */ __, __, __, __, __, FF, FF, FF, FF, FF, FF, __, __, __, __, __,
    /* Row 4  */ __, __, __, __, __, __, FF, FF, FF, FF, __, __, __, __, __, __,
    /* Row 5  */ __, __, __, __, __, __, FF, FF, FF, FF, __, __, __, __, __, __,
    /* Row 6  */ __, __, __, __, __, FF, FF, FF, FF, FF, FF, __, __, __, __, __,
    /* Row 7  */ __, __, __, __, FF, FF, FF, __, __, FF, FF, FF, __, __, __, __,
    /* Row 8  */ __, __, __, FF, FF, FF, __, __, __, __, FF, FF, FF, __, __, __,
    /* Row 9  */ __, __, FF, FF, FF, __, __, __, __, __, __, FF, FF, FF, __, __,
    /* Row 10 */ __, FF, FF, FF, __, __, __, __, __, __, __, __, FF, FF, FF, __,
    /* Row 11 */ FF, FF, FF, __, __, __, __, __, __, __, __, __, __, FF, FF, FF,
    /* Row 12 */ __, __, __, __, __, __, __, __, __, __, __, __, __, __, __, __,
    /* Row 13 */ __, __, __, __, __, __, __, __, __, __, __, __, __, __, __, __,
    /* Row 14 */ __, __, __, __, __, __, __, __, __, __, __, __, __, __, __, __,
    /* Row 15 */ __, __, __, __, __, __, __, __, __, __, __, __, __, __, __, __,
};

const lv_image_dsc_t img_x = {
    .header = {
        .magic = LV_IMAGE_HEADER_MAGIC,
        .cf = LV_COLOR_FORMAT_ARGB8888,
        .w = 16,
        .h = 16,
    },
    .data_size = 16 * 16 * 4,
    .data = img_x_data,
};
