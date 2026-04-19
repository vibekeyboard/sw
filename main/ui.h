#pragma once
#include "esp_err.h"
#include "keys.h"
#include <stdbool.h>

/* Initialize terminal UI (must be called after display_init) */
esp_err_t ui_init(void);

/* Key event callback, register with keys_register_callback */
void ui_on_key_event(const key_event_t *event);

/* ── Session management ── */

/* Sync session list (from bridge cmd:sessions) */
void ui_sync_sessions(const char **sids, const char **names, int count);

/* Switch session, delta: +1=next, -1=prev */
void ui_switch_session(int delta);

int  ui_get_current_session_idx(void);
const char* ui_get_current_session_sid(void);

/* ── Message/Tool/Mode (with sid routing; sid=NULL routes to current session) ── */

void ui_add_message(const char *sid, const char *text,
                    uint32_t color_hex, uint32_t bg_color_hex);

void ui_add_tool_activity(const char *sid, const char *toolname, const char *args,
                          uint32_t badge_color_hex,
                          const char **results, int result_count);

void ui_set_mode(const char *sid, const char *mode_name);

/* Legacy: only set subtitle text */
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
