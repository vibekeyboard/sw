#pragma once
#include "esp_err.h"
#include "keys.h"
#include <stdbool.h>

/* 初始化终端 UI（须在 display_init 之后调用） */
esp_err_t ui_init(void);

/* 向终端添加一行带颜色的消息
 * bg_color_hex: 背景色，0 表示无背景（透明）
 */
void ui_add_message(const char *text, uint32_t color_hex, uint32_t bg_color_hex);

/* 按键事件回调，注册到 keys_register_callback */
void ui_on_key_event(const key_event_t *event);

/* 设置当前 session 名称（更新 header subtitle） */
void ui_set_session(const char *name);

/* 添加 tool call activity 到屏幕
 * toolname: 工具名，如 "Bash"
 * args: 参数，如 "idf.py build"
 * badge_color_hex: bullet 颜色，6位 hex，如 0x4EC9B0
 * results: 结果行数组
 * result_count: 结果行数量
 */
void ui_add_tool_activity(const char *toolname, const char *args,
                          uint32_t badge_color_hex,
                          const char **results, int result_count);

/* 设置 Claude Code 权限模式（由 Bridge 同步）
 * mode_name: "plan" / "bypass" / "accept" / "none"
 */
void ui_set_mode(const char *mode_name);

/* 显示 AskUserQuestion 交互界面
 * q_index: 当前问题索引 (0-based)
 * q_total: 问题总数 (>=1)
 */
void ui_show_ask(const char *rid, const char *question,
                 const char **options, int opt_count, bool multi_select,
                 int q_index, int q_total);

/* 查询当前是否处于 ask 模式 */
bool ui_is_ask_active(void);
