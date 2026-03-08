#pragma once
#include "esp_err.h"
#include "keys.h"
#include <stdbool.h>

/* 初始化终端 UI（须在 display_init 之后调用） */
esp_err_t ui_init(void);

/* 按键事件回调，注册到 keys_register_callback */
void ui_on_key_event(const key_event_t *event);

/* ── Session 管理 ── */

/* 同步 session 列表（来自 bridge cmd:sessions） */
void ui_sync_sessions(const char **sids, const char **names, int count);

/* 切换 session，delta: +1=next, -1=prev */
void ui_switch_session(int delta);

int  ui_get_current_session_idx(void);
const char* ui_get_current_session_sid(void);

/* ── 消息/工具/模式 (带 sid 路由，sid=NULL 路由到当前 session) ── */

void ui_add_message(const char *sid, const char *text,
                    uint32_t color_hex, uint32_t bg_color_hex);

void ui_add_tool_activity(const char *sid, const char *toolname, const char *args,
                          uint32_t badge_color_hex,
                          const char **results, int result_count);

void ui_set_mode(const char *sid, const char *mode_name);

/* Legacy: 仅设置 subtitle 文本 */
void ui_set_session(const char *name);

/* ── Multi-question Ask ── */

#define MAX_ASK_QUESTIONS 4
#define MAX_ASK_OPTIONS   8

typedef struct {
    const char *question;
    const char *options[MAX_ASK_OPTIONS];
    const char *descriptions[MAX_ASK_OPTIONS];
    int opt_count;
    bool multi_select;
} ui_ask_question_t;

void ui_show_ask_questions(const char *sid, const char *rid,
                           const ui_ask_question_t *questions, int q_count);

bool ui_is_ask_active(void);

/* ── Permission request ── */

void ui_show_permission(const char *sid, const char *rid,
                        const char *tool_name, const char *args);

bool ui_is_perm_active(void);
