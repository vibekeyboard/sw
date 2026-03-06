#pragma once
#include "esp_err.h"
#include "keys.h"

/* 初始化终端 UI（须在 display_init 之后调用） */
esp_err_t ui_init(void);

/* 向终端添加一行带颜色的消息 */
void ui_add_message(const char *text, uint32_t color_hex);

/* 按键事件回调，注册到 keys_register_callback */
void ui_on_key_event(const key_event_t *event);
