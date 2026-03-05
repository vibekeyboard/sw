#include "display.h"

#include "esp_check.h"
#include "esp_log.h"
#include "driver/gpio.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_ili9488.h"
#include "esp_lvgl_port.h"
#include "lvgl.h"

static const char *TAG = "display";

/* ILI9488 resolution (landscape) */
#define LCD_H_RES 480
#define LCD_V_RES 320

/* i8080 bus GPIO mapping */
#define PIN_DB0 9
#define PIN_DB1 7
#define PIN_DB2 6
#define PIN_DB3 5
#define PIN_DB4 4
#define PIN_DB5 3
#define PIN_DB6 2
#define PIN_DB7 1
#define PIN_RST 18
#define PIN_DC  17
#define PIN_WR  16
#define PIN_BL  14

/* Partial refresh buffer: 20 lines to save SRAM on ESP32-S2 */
#define LVGL_BUF_LINES 20

esp_err_t display_init(void)
{
    ESP_LOGI(TAG, "Initializing i8080 bus");

    esp_lcd_i80_bus_handle_t i80_bus = NULL;
    esp_lcd_i80_bus_config_t bus_config = {
        .clk_src = LCD_CLK_SRC_DEFAULT,
        .dc_gpio_num = PIN_DC,
        .wr_gpio_num = PIN_WR,
        .data_gpio_nums = {
            PIN_DB0, PIN_DB1, PIN_DB2, PIN_DB3,
            PIN_DB4, PIN_DB5, PIN_DB6, PIN_DB7,
        },
        .bus_width = 8,
        .max_transfer_bytes = LCD_H_RES * LVGL_BUF_LINES * sizeof(uint16_t),
        .dma_burst_size = 64,
    };
    ESP_RETURN_ON_ERROR(esp_lcd_new_i80_bus(&bus_config, &i80_bus), TAG, "i80 bus init failed");

    ESP_LOGI(TAG, "Creating panel IO");

    esp_lcd_panel_io_handle_t io_handle = NULL;
    esp_lcd_panel_io_i80_config_t io_config = {
        .cs_gpio_num = GPIO_NUM_NC, /* /CS tied low on PCB */
        .pclk_hz = 8 * 1000 * 1000,
        .trans_queue_depth = 10,
        .dc_levels = {
            .dc_idle_level = 0,
            .dc_cmd_level = 0,
            .dc_dummy_level = 0,
            .dc_data_level = 1,
        },
        .lcd_cmd_bits = 8,
        .lcd_param_bits = 8,
    };
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_io_i80(i80_bus, &io_config, &io_handle), TAG, "panel IO init failed");

    ESP_LOGI(TAG, "Creating ILI9488 panel");

    esp_lcd_panel_handle_t panel_handle = NULL;
    esp_lcd_panel_dev_config_t panel_config = {
        .reset_gpio_num = PIN_RST,
        .bits_per_pixel = 16,
        .color_space = ESP_LCD_COLOR_SPACE_BGR,
    };
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_ili9488(io_handle, &panel_config, 0, &panel_handle), TAG, "ILI9488 init failed");

    ESP_ERROR_CHECK(esp_lcd_panel_reset(panel_handle));
    ESP_ERROR_CHECK(esp_lcd_panel_init(panel_handle));

    /* Turn on backlight (GPIO14 → S8055 → LEDK to GND) */
    gpio_config_t bl_cfg = {
        .pin_bit_mask = 1ULL << PIN_BL,
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_ERROR_CHECK(gpio_config(&bl_cfg));
    ESP_ERROR_CHECK(gpio_set_level(PIN_BL, 1));

    ESP_ERROR_CHECK(esp_lcd_panel_disp_on_off(panel_handle, true));

    ESP_LOGI(TAG, "Initializing LVGL port");

    const lvgl_port_cfg_t lvgl_cfg = ESP_LVGL_PORT_INIT_CONFIG();
    ESP_RETURN_ON_ERROR(lvgl_port_init(&lvgl_cfg), TAG, "LVGL port init failed");

    const lvgl_port_display_cfg_t disp_cfg = {
        .io_handle = io_handle,
        .panel_handle = panel_handle,
        .buffer_size = LCD_H_RES * LVGL_BUF_LINES,
        .double_buffer = false, /* single buffer to save SRAM */
        .hres = LCD_H_RES,
        .vres = LCD_V_RES,
        .monochrome = false,
        .color_format = LV_COLOR_FORMAT_RGB565,
        .rotation = {
            .swap_xy = true,
            .mirror_x = true,
            .mirror_y = false,
        },
        .flags = {
            .buff_dma = true,
            .buff_spiram = false,
            .sw_rotate = false,
            .swap_bytes = true,
            .full_refresh = false,
            .direct_mode = false,
        },
    };

    lv_display_t *disp = lvgl_port_add_disp(&disp_cfg);
    if (disp == NULL) {
        ESP_LOGE(TAG, "Failed to add LVGL display");
        return ESP_FAIL;
    }

    /* Diagnostic test screen: red background + white text */
    if (lvgl_port_lock(0)) {
        lv_obj_t *scr = lv_screen_active();
        lv_obj_set_style_bg_color(scr, lv_color_make(255, 0, 0), 0);
        lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);

        lv_obj_t *label = lv_label_create(scr);
        lv_label_set_text(label, "VibeKeyboard");
        lv_obj_set_style_text_color(label, lv_color_white(), 0);
        lv_obj_set_style_text_font(label, &lv_font_montserrat_14, 0);
        lv_obj_align(label, LV_ALIGN_CENTER, 0, 0);
        lvgl_port_unlock();
    }

    ESP_LOGI(TAG, "Display initialized successfully");
    return ESP_OK;
}
