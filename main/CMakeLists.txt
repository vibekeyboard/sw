idf_component_register(
    SRCS "main.c" "display.c" "keys.c" "leds.c" "usb_serial.c" "ui.c"
         "font_extra_12.c" "font_extra_14.c" "font_chinese_12.c" "font_chinese_14.c"
    INCLUDE_DIRS "."
    PRIV_REQUIRES json
)
