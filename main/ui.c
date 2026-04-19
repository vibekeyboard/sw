#include "ui.h"
#include "leds.h"
#include "usb_serial.h"

#include "esp_log.h"
#include "esp_lvgl_port.h"
#include "lvgl.h"

#include <stdio.h>
#include <string.h>
#include <stdlib.h>

static const char *TAG = "ui";

/* Supplemental fonts (em-dash, en-dash, ellipsis only) */
LV_FONT_DECLARE(font_extra_12);
LV_FONT_DECLARE(font_extra_14);

/* Chinese fonts loaded from flash partition */
#include "font_loader.h"
#include "gift.h"

/* Runtime-writable copies with fallback chain */
static lv_font_t s_font_12;
static lv_font_t s_font_14;
static lv_font_t s_font_extra_12;
static lv_font_t s_font_extra_14;

/* Color palette – Claude Code dark theme */
#define COLOR_BG          0x000000
#define COLOR_BRAND       0xD77757
#define COLOR_TEXT         0xFFFFFF
#define COLOR_KEY_EVENT   0xFFC107
#define COLOR_DIM         0x888888
#define COLOR_SEPARATOR   0x505050
#define COLOR_SUCCESS     0x4EC9B0
#define COLOR_FAILURE     0xF44747
#define COLOR_MODE_PLAN   0x4EC9B0
#define COLOR_MODE_BYPASS 0xF44747
#define COLOR_MODE_ACCEPT 0xBB86FC

/* ── Mode enum ── */
typedef enum {
    CC_MODE_PLAN = 0,
    CC_MODE_BYPASS,
    CC_MODE_ACCEPT,
    CC_MODE_NONE,
    CC_MODE_COUNT,
} cc_mode_t;

/* ── Session data structures ── */
#define MAX_SESSIONS     8
#define MSGS_PER_SESSION 10
#define MAX_LVGL_MSGS    30

#define MSG_TEXT 0
#define MSG_TOOL 1

typedef struct {
    uint32_t color;
    uint32_t bg_color;
    uint8_t  type;       /* MSG_TEXT or MSG_TOOL */
    char     text[120];
} stored_msg_t;

typedef struct {
    char sid[12];
    char name[48];
    bool active;
    bool has_unread;
    cc_mode_t mode;
    stored_msg_t msgs[MSGS_PER_SESSION];
    int msg_count;
    int msg_head;        /* ring buffer write position */
} session_slot_t;

static session_slot_t s_sessions[MAX_SESSIONS];
static int s_session_count = 0;
static int s_current_session_idx = -1;

/* ── LVGL objects ── */
static lv_obj_t *s_content = NULL;
static lv_obj_t *s_subtitle = NULL;
static lv_obj_t *s_session_idx_label = NULL;
static lv_obj_t *s_footer_label = NULL;
static lv_obj_t *s_key_toast = NULL;
static lv_timer_t *s_toast_timer = NULL;
static lv_obj_t *s_welcome = NULL;

/* ── Ask multi-question state ── */
typedef struct {
    char question[128];
    char opts[MAX_ASK_OPTIONS][48];
    char descs[MAX_ASK_OPTIONS][64];
    int opt_count;
    bool multi;
    int cursor;
    bool selected[MAX_ASK_OPTIONS];
    bool answered;
} ask_question_state_t;

static bool s_ask_active = false;
static lv_obj_t *s_ask_panel = NULL;
static char s_ask_sid[12];
static char s_ask_rid[64];
static ask_question_state_t s_ask_questions[MAX_ASK_QUESTIONS];
static int s_ask_q_count = 0;
static int s_ask_q_current = 0;

static lv_obj_t *s_ask_opt_labels[MAX_ASK_OPTIONS];
static lv_obj_t *s_ask_opt_rows[MAX_ASK_OPTIONS];

/* ── Permission state ── */
static bool s_perm_active = false;
static lv_obj_t *s_perm_panel = NULL;
static char s_perm_sid[12];
static char s_perm_rid[64];
static char s_perm_tool[32];
static char s_perm_args[120];
static int  s_perm_cursor = 0;  /* 0=Allow, 1=Deny */
static lv_obj_t *s_perm_opt_labels[2];

/* ── Settings state ── */
static bool      s_settings_active = false;
static lv_obj_t *s_settings_panel = NULL;
static int       s_language = 0;            /* 0=English, 1=Simplified Chinese (saved value) */
static bool      s_lang_editing = false;    /* inline edit mode */
static int       s_lang_preview = 0;        /* preview value while editing */
static lv_obj_t *s_lang_badge = NULL;       /* badge container */
static lv_obj_t *s_lang_label = NULL;       /* label inside badge */

/* Ask-mode indicator styles */
static lv_style_t s_style_cb;
static lv_style_t s_style_cb_chk;
static lv_style_t s_style_radio;
static lv_style_t s_style_radio_chk;

/* Forward declarations */
static void ui_ask_refresh_highlight(void);
static void ui_ask_submit(void);
static void ui_dismiss_ask_remote(void);
static void ui_dismiss_perm_remote(void);
static void ui_ask_handle_input(const key_event_t *event);
static void ui_ask_rebuild_panel(void);
static void ui_perm_handle_input(const key_event_t *event);
static void ui_rebuild_content(void);
static void ui_update_subtitle(void);
static void ui_update_mode_display(void);
static void ui_settings_show(void);
static void ui_settings_hide(void);
static void ui_settings_handle_input(const key_event_t *event);

/* ── Helpers ── */

static lv_color_t hex_to_color(uint32_t hex)
{
    return lv_color_make((hex >> 16) & 0xFF, (hex >> 8) & 0xFF, hex & 0xFF);
}

static int find_session_idx(const char *sid)
{
    if (!sid || !sid[0]) return s_current_session_idx;
    for (int i = 0; i < s_session_count; i++) {
        if (strcmp(s_sessions[i].sid, sid) == 0) return i;
    }
    return -1;
}

static int find_or_create_session(const char *sid)
{
    if (!sid || !sid[0]) return s_current_session_idx;
    int idx = find_session_idx(sid);
    if (idx >= 0) return idx;
    if (s_session_count < MAX_SESSIONS) {
        idx = s_session_count++;
        memset(&s_sessions[idx], 0, sizeof(session_slot_t));
        strncpy(s_sessions[idx].sid, sid, sizeof(s_sessions[idx].sid) - 1);
        snprintf(s_sessions[idx].name, sizeof(s_sessions[idx].name), "%s", sid);
        s_sessions[idx].active = true;
        s_sessions[idx].mode = CC_MODE_NONE;
        if (s_current_session_idx < 0) s_current_session_idx = idx;
        return idx;
    }
    return s_current_session_idx;
}

static void session_store_msg(session_slot_t *s, uint8_t type,
                              const char *text, uint32_t color, uint32_t bg_color)
{
    stored_msg_t *m = &s->msgs[s->msg_head];
    m->type = type;
    m->color = color;
    m->bg_color = bg_color;
    strncpy(m->text, text, sizeof(m->text) - 1);
    m->text[sizeof(m->text) - 1] = '\0';
    s->msg_head = (s->msg_head + 1) % MSGS_PER_SESSION;
    if (s->msg_count < MSGS_PER_SESSION) s->msg_count++;
}

/* Create a single message label in s_content (LVGL only, no ring buffer write) */
static void ui_create_msg_label(const char *text, uint32_t color, uint32_t bg_color)
{
    if (!s_content) return;

    lv_obj_t *parent = s_content;
    if (bg_color != 0) {
        lv_obj_t *box = lv_obj_create(s_content);
        lv_obj_set_width(box, LV_PCT(100));
        lv_obj_set_height(box, LV_SIZE_CONTENT);
        lv_obj_set_style_bg_color(box, hex_to_color(bg_color), 0);
        lv_obj_set_style_bg_opa(box, LV_OPA_COVER, 0);
        lv_obj_set_style_radius(box, 4, 0);
        lv_obj_set_style_pad_all(box, 4, 0);
        lv_obj_set_style_border_width(box, 0, 0);
        lv_obj_clear_flag(box, LV_OBJ_FLAG_SCROLLABLE);
        parent = box;
    }

    lv_obj_t *label = lv_label_create(parent);
    lv_label_set_text(label, text);
    lv_obj_set_width(label, LV_PCT(100));
    lv_label_set_long_mode(label, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_color(label, hex_to_color(color), 0);
    lv_obj_set_style_text_font(label, &s_font_14, 0);
}

/* Create a tool header row: bullet + text */
static void ui_create_tool_row(const char *text, uint32_t bullet_color)
{
    if (!s_content) return;

    lv_obj_t *row = lv_obj_create(s_content);
    lv_obj_set_width(row, LV_PCT(100));
    lv_obj_set_height(row, LV_SIZE_CONTENT);
    lv_obj_set_layout(row, LV_LAYOUT_FLEX);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_START);
    lv_obj_set_style_bg_opa(row, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(row, 0, 0);
    lv_obj_set_style_pad_all(row, 0, 0);
    lv_obj_set_style_pad_gap(row, 2, 0);

    lv_obj_t *bullet = lv_label_create(row);
    lv_label_set_text(bullet, "\xe2\x80\xa2");
    lv_obj_set_style_text_font(bullet, &lv_font_montserrat_22, 0);
    lv_obj_set_style_text_color(bullet, hex_to_color(bullet_color), 0);

    lv_obj_t *txt = lv_label_create(row);
    lv_label_set_text(txt, text);
    lv_obj_set_style_text_font(txt, &s_font_14, 0);
    lv_obj_set_style_text_color(txt, hex_to_color(COLOR_TEXT), 0);
}

/* Limit number of LVGL children in content area */
static void ui_limit_content_children(int reserve)
{
    while (lv_obj_get_child_count(s_content) >= (uint32_t)(MAX_LVGL_MSGS - reserve)) {
        lv_obj_delete(lv_obj_get_child(s_content, 0));
    }
}

/* ── Welcome screen ── */

static void ui_dismiss_welcome(void)
{
    if (!s_welcome) return;
    lv_obj_delete(s_welcome);
    s_welcome = NULL;
    lv_obj_set_flex_align(s_content,
        LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
}

/* ── Rebuild content from session ring buffer ── */

static void ui_rebuild_content(void)
{
    if (!s_content) return;

    lv_obj_clean(s_content);
    s_welcome = NULL;

    if (s_current_session_idx < 0) return;

    session_slot_t *s = &s_sessions[s_current_session_idx];
    if (s->msg_count == 0) return;

    int start = (s->msg_head - s->msg_count + MSGS_PER_SESSION) % MSGS_PER_SESSION;
    for (int i = 0; i < s->msg_count; i++) {
        int pos = (start + i) % MSGS_PER_SESSION;
        stored_msg_t *m = &s->msgs[pos];
        if (m->type == MSG_TOOL) {
            ui_create_tool_row(m->text, m->color);
        } else {
            ui_create_msg_label(m->text, m->color, m->bg_color);
        }
    }

    lv_obj_scroll_to_y(s_content, LV_COORD_MAX, LV_ANIM_OFF);
}

/* ── Mode display ── */

static const char *s_mode_texts[CC_MODE_COUNT] = {
    LV_SYMBOL_PAUSE " plan mode (key 1 to cycle)",
    LV_SYMBOL_PLAY LV_SYMBOL_PLAY " bypass (key 1 to cycle)",
    LV_SYMBOL_PLAY LV_SYMBOL_PLAY " accept edits (key 1 to cycle)",
    "",
};

static const uint32_t s_mode_colors[CC_MODE_COUNT] = {
    COLOR_MODE_PLAN,
    COLOR_MODE_BYPASS,
    COLOR_MODE_ACCEPT,
    COLOR_DIM,
};

static void ui_update_mode_display(void)
{
    if (!s_footer_label) return;
    cc_mode_t mode = CC_MODE_NONE;
    if (s_current_session_idx >= 0) {
        mode = s_sessions[s_current_session_idx].mode;
    }
    lv_label_set_text(s_footer_label, s_mode_texts[mode]);
    lv_obj_set_style_text_color(s_footer_label, hex_to_color(s_mode_colors[mode]), 0);

    /* Update mode key LED color */
    uint32_t c = s_mode_colors[mode];
    leds_set_mode_color((c >> 16) & 0xFF, (c >> 8) & 0xFF, c & 0xFF);
}

/* ── Subtitle ── */

static void ui_update_subtitle(void)
{
    if (!s_subtitle) return;
    if (s_session_count == 0 || s_current_session_idx < 0) {
        lv_label_set_text(s_subtitle, "");
        lv_label_set_text(s_session_idx_label, "");
        return;
    }

    session_slot_t *s = &s_sessions[s_current_session_idx];

    bool any_unread = false;
    for (int i = 0; i < s_session_count; i++) {
        if (i != s_current_session_idx && s_sessions[i].has_unread) {
            any_unread = true;
            break;
        }
    }

    /* Left: session name + unread dot */
    char buf[64];
    snprintf(buf, sizeof(buf), "%s%s",
             s->name, any_unread ? " \xe2\x97\x8f" : "");
    lv_label_set_text(s_subtitle, buf);

    /* Right: [n/total] in white (only when >1 session) */
    if (s_session_count > 1) {
        char idx_buf[32];
        snprintf(idx_buf, sizeof(idx_buf), "[%d/%d]",
                 s_current_session_idx + 1, s_session_count);
        lv_label_set_text(s_session_idx_label, idx_buf);
    } else {
        lv_label_set_text(s_session_idx_label, "");
    }
}

/* ── Toast ── */

static void toast_timer_cb(lv_timer_t *timer)
{
    lv_label_set_text(s_key_toast, "");
    s_toast_timer = NULL;
    lv_timer_delete(timer);
}

/* ══════════════════════════════════════════════════════════════ */
/* ── ui_init ──                                                */
/* ══════════════════════════════════════════════════════════════ */

esp_err_t ui_init(void)
{
    /* Load Chinese fonts from flash partition */
    esp_err_t flerr = font_loader_init();
    if (flerr != ESP_OK) {
        ESP_LOGE(TAG, "font_loader_init failed: %s", esp_err_to_name(flerr));
    }

    /* Build fallback chain: Montserrat → extra (em-dash etc.) → Chinese (mmap) */
    s_font_extra_12 = font_extra_12;
    s_font_extra_12.fallback = font_loader_get(0);

    s_font_extra_14 = font_extra_14;
    s_font_extra_14.fallback = font_loader_get(1);

    s_font_12 = lv_font_montserrat_12;
    s_font_12.fallback = &s_font_extra_12;

    s_font_14 = lv_font_montserrat_14;
    s_font_14.fallback = &s_font_extra_14;

    lv_obj_t *scr = lv_screen_active();
    lv_obj_set_style_bg_color(scr, hex_to_color(COLOR_BG), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(scr, 0, 0);

    /* Root flex column */
    lv_obj_set_layout(scr, LV_LAYOUT_FLEX);
    lv_obj_set_flex_flow(scr, LV_FLEX_FLOW_COLUMN);

    /* ── Header: 48px ── */
    lv_obj_t *header = lv_obj_create(scr);
    lv_obj_set_size(header, LV_PCT(100), 48);
    lv_obj_set_style_bg_color(header, hex_to_color(COLOR_BG), 0);
    lv_obj_set_style_bg_opa(header, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(header, 0, 0);
    lv_obj_set_style_radius(header, 0, 0);
    lv_obj_set_style_pad_left(header, 8, 0);
    lv_obj_set_style_pad_ver(header, 4, 0);
    lv_obj_set_style_pad_gap(header, 2, 0);
    lv_obj_set_flex_grow(header, 0);
    lv_obj_clear_flag(header, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_layout(header, LV_LAYOUT_FLEX);
    lv_obj_set_flex_flow(header, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(header, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);

    lv_obj_t *title = lv_label_create(header);
    lv_label_set_text(title, "* VibeKeyboard");
    lv_obj_set_style_text_color(title, hex_to_color(COLOR_BRAND), 0);
    lv_obj_set_style_text_font(title, &lv_font_unscii_16, 0);

    /* Subtitle row: session name (left) + index indicator (right) */
    lv_obj_t *sub_row = lv_obj_create(header);
    lv_obj_set_width(sub_row, LV_PCT(100));
    lv_obj_set_height(sub_row, LV_SIZE_CONTENT);
    lv_obj_set_layout(sub_row, LV_LAYOUT_FLEX);
    lv_obj_set_flex_flow(sub_row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(sub_row, LV_FLEX_ALIGN_SPACE_BETWEEN,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_bg_opa(sub_row, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(sub_row, 0, 0);
    lv_obj_set_style_pad_all(sub_row, 0, 0);
    lv_obj_clear_flag(sub_row, LV_OBJ_FLAG_SCROLLABLE);

    s_subtitle = lv_label_create(sub_row);
    lv_label_set_text(s_subtitle, "");
    lv_obj_set_style_text_color(s_subtitle, hex_to_color(COLOR_DIM), 0);
    lv_obj_set_style_text_font(s_subtitle, &s_font_12, 0);

    s_session_idx_label = lv_label_create(sub_row);
    lv_label_set_text(s_session_idx_label, "");
    lv_obj_set_style_text_color(s_session_idx_label, hex_to_color(COLOR_TEXT), 0);
    lv_obj_set_style_text_font(s_session_idx_label, &s_font_12, 0);

    /* ── Separator ── */
    lv_obj_t *sep1 = lv_obj_create(scr);
    lv_obj_set_size(sep1, LV_PCT(100), 1);
    lv_obj_set_style_bg_color(sep1, hex_to_color(COLOR_SEPARATOR), 0);
    lv_obj_set_style_bg_opa(sep1, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(sep1, 0, 0);
    lv_obj_set_style_radius(sep1, 0, 0);
    lv_obj_set_style_pad_all(sep1, 0, 0);
    lv_obj_set_flex_grow(sep1, 0);

    /* ── Content ── */
    s_content = lv_obj_create(scr);
    lv_obj_set_width(s_content, LV_PCT(100));
    lv_obj_set_flex_grow(s_content, 1);
    lv_obj_set_layout(s_content, LV_LAYOUT_FLEX);
    lv_obj_set_flex_flow(s_content, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_bg_color(s_content, hex_to_color(COLOR_BG), 0);
    lv_obj_set_style_bg_opa(s_content, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(s_content, 0, 0);
    lv_obj_set_style_radius(s_content, 0, 0);
    lv_obj_set_style_pad_left(s_content, 8, 0);
    lv_obj_set_style_pad_right(s_content, 4, 0);
    lv_obj_set_style_pad_ver(s_content, 4, 0);
    lv_obj_set_style_pad_gap(s_content, 2, 0);
    lv_obj_remove_flag(s_content, LV_OBJ_FLAG_SCROLL_MOMENTUM);

    /* ── Separator ── */
    lv_obj_t *sep2 = lv_obj_create(scr);
    lv_obj_set_size(sep2, LV_PCT(100), 1);
    lv_obj_set_style_bg_color(sep2, hex_to_color(COLOR_SEPARATOR), 0);
    lv_obj_set_style_bg_opa(sep2, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(sep2, 0, 0);
    lv_obj_set_style_radius(sep2, 0, 0);
    lv_obj_set_style_pad_all(sep2, 0, 0);
    lv_obj_set_flex_grow(sep2, 0);

    /* ── Footer ── */
    lv_obj_t *footer = lv_obj_create(scr);
    lv_obj_set_size(footer, LV_PCT(100), 24);
    lv_obj_set_style_bg_color(footer, hex_to_color(COLOR_BG), 0);
    lv_obj_set_style_bg_opa(footer, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(footer, 0, 0);
    lv_obj_set_style_radius(footer, 0, 0);
    lv_obj_set_style_pad_left(footer, 8, 0);
    lv_obj_set_style_pad_right(footer, 8, 0);
    lv_obj_set_style_pad_ver(footer, 0, 0);
    lv_obj_set_flex_grow(footer, 0);
    lv_obj_clear_flag(footer, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_layout(footer, LV_LAYOUT_FLEX);
    lv_obj_set_flex_flow(footer, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(footer, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

    s_footer_label = lv_label_create(footer);
    lv_obj_set_style_text_font(s_footer_label, &s_font_12, 0);
    ui_update_mode_display();
    lv_obj_set_flex_grow(s_footer_label, 1);

    s_key_toast = lv_label_create(footer);
    lv_label_set_text(s_key_toast, "");
    lv_obj_set_style_text_color(s_key_toast, hex_to_color(COLOR_KEY_EVENT), 0);
    lv_obj_set_style_text_font(s_key_toast, &s_font_12, 0);
    lv_obj_set_flex_grow(s_key_toast, 0);

    /* ── Welcome splash ── */
    lv_obj_set_flex_align(s_content,
        LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

    s_welcome = lv_obj_create(s_content);
    lv_obj_set_size(s_welcome, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_layout(s_welcome, LV_LAYOUT_FLEX);
    lv_obj_set_flex_flow(s_welcome, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(s_welcome,
        LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_bg_opa(s_welcome, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(s_welcome, 0, 0);
    lv_obj_set_style_pad_all(s_welcome, 0, 0);
    lv_obj_set_style_pad_gap(s_welcome, 12, 0);

    lv_obj_t *wtitle = lv_label_create(s_welcome);
    lv_label_set_text(wtitle, "READY TO VIBE?");
    lv_obj_set_style_text_font(wtitle, &lv_font_unscii_16, 0);
    lv_obj_set_style_text_color(wtitle, hex_to_color(COLOR_BRAND), 0);

    lv_obj_t *badge = lv_obj_create(s_welcome);
    lv_obj_set_size(badge, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_style_bg_color(badge, hex_to_color(COLOR_BRAND), 0);
    lv_obj_set_style_bg_opa(badge, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(badge, 4, 0);
    lv_obj_set_style_pad_hor(badge, 8, 0);
    lv_obj_set_style_pad_ver(badge, 3, 0);
    lv_obj_set_style_border_width(badge, 0, 0);

    lv_obj_t *wsub = lv_label_create(badge);
    lv_label_set_text(wsub, "Waiting for connection...");
    lv_obj_set_style_text_font(wsub, &s_font_12, 0);
    lv_obj_set_style_text_color(wsub, hex_to_color(COLOR_BG), 0);

    gift_info_t gift_info;
    gift_init(&gift_info);
    if (gift_info.enabled) {
        lv_obj_t *gift_label = lv_label_create(s_welcome);
        char gift_text[64];
        snprintf(gift_text, sizeof(gift_text), "Special gift for %s", gift_info.name);
        lv_label_set_text(gift_label, gift_text);
        lv_obj_set_style_text_font(gift_label, &s_font_12, 0);
        lv_obj_set_style_text_color(gift_label, hex_to_color(COLOR_DIM), 0);
    }

    /* Ask mode indicator styles */
    lv_style_init(&s_style_cb);
    lv_style_set_border_color(&s_style_cb, hex_to_color(COLOR_DIM));
    lv_style_set_border_width(&s_style_cb, 2);
    lv_style_set_radius(&s_style_cb, 2);
    lv_style_set_pad_all(&s_style_cb, 3);
    lv_style_set_bg_opa(&s_style_cb, LV_OPA_TRANSP);

    lv_style_init(&s_style_cb_chk);
    lv_style_set_bg_color(&s_style_cb_chk, hex_to_color(COLOR_SUCCESS));
    lv_style_set_bg_opa(&s_style_cb_chk, LV_OPA_COVER);
    lv_style_set_border_color(&s_style_cb_chk, hex_to_color(COLOR_SUCCESS));

    lv_style_init(&s_style_radio);
    lv_style_set_border_color(&s_style_radio, hex_to_color(COLOR_DIM));
    lv_style_set_border_width(&s_style_radio, 2);
    lv_style_set_radius(&s_style_radio, LV_RADIUS_CIRCLE);
    lv_style_set_pad_all(&s_style_radio, 3);
    lv_style_set_bg_opa(&s_style_radio, LV_OPA_TRANSP);

    lv_style_init(&s_style_radio_chk);
    lv_style_set_bg_color(&s_style_radio_chk, hex_to_color(COLOR_SUCCESS));
    lv_style_set_bg_opa(&s_style_radio_chk, LV_OPA_COVER);
    lv_style_set_border_color(&s_style_radio_chk, hex_to_color(COLOR_SUCCESS));
    lv_style_set_bg_image_src(&s_style_radio_chk, NULL);

    /* Initialize session array */
    memset(s_sessions, 0, sizeof(s_sessions));

    ESP_LOGI(TAG, "Terminal UI initialized");
    return ESP_OK;
}

/* ══════════════════════════════════════════════════════════════ */
/* ── Session management                                        */
/* ══════════════════════════════════════════════════════════════ */

void ui_sync_sessions(const char **sids, const char **names, int count)
{
    if (count > MAX_SESSIONS) count = MAX_SESSIONS;

    /* Mark all existing as inactive */
    for (int i = 0; i < s_session_count; i++) {
        s_sessions[i].active = false;
    }

    /* Update or add sessions */
    for (int i = 0; i < count; i++) {
        int idx = find_session_idx(sids[i]);
        if (idx >= 0) {
            s_sessions[idx].active = true;
            strncpy(s_sessions[idx].name, names[i], sizeof(s_sessions[idx].name) - 1);
            s_sessions[idx].name[sizeof(s_sessions[idx].name) - 1] = '\0';
        } else if (s_session_count < MAX_SESSIONS) {
            idx = s_session_count++;
            memset(&s_sessions[idx], 0, sizeof(session_slot_t));
            strncpy(s_sessions[idx].sid, sids[i], sizeof(s_sessions[idx].sid) - 1);
            strncpy(s_sessions[idx].name, names[i], sizeof(s_sessions[idx].name) - 1);
            s_sessions[idx].active = true;
            s_sessions[idx].mode = CC_MODE_NONE;
        }
    }

    /* Set current if not set */
    if (s_current_session_idx < 0 && s_session_count > 0) {
        s_current_session_idx = 0;
    }

    if (lvgl_port_lock(1000)) {
        ui_dismiss_welcome();
        ui_update_subtitle();
        ui_update_mode_display();
        lvgl_port_unlock();
    }

    ESP_LOGI(TAG, "Sessions synced: %d sessions, current=%d", s_session_count, s_current_session_idx);
}

void ui_switch_session(int delta)
{
    if (s_perm_active || s_ask_active) return;  /* Can't switch during perm/ask */
    if (s_session_count <= 1) return;

    int new_idx = (s_current_session_idx + delta + s_session_count) % s_session_count;
    if (new_idx == s_current_session_idx) return;

    s_current_session_idx = new_idx;
    s_sessions[new_idx].has_unread = false;

    if (lvgl_port_lock(1000)) {
        ui_rebuild_content();
        ui_update_subtitle();
        ui_update_mode_display();
        lvgl_port_unlock();
    }

    usb_serial_send_session_switch(s_sessions[new_idx].sid);
    ESP_LOGI(TAG, "Switched to session %d: %s", new_idx, s_sessions[new_idx].name);
}

int ui_get_current_session_idx(void)
{
    return s_current_session_idx;
}

const char* ui_get_current_session_sid(void)
{
    if (s_current_session_idx < 0) return "";
    return s_sessions[s_current_session_idx].sid;
}

/* ══════════════════════════════════════════════════════════════ */
/* ── Content functions (with session routing)                  */
/* ══════════════════════════════════════════════════════════════ */

void ui_add_message(const char *sid, const char *text,
                    uint32_t color_hex, uint32_t bg_color_hex)
{
    int idx = find_or_create_session(sid);
    if (idx < 0) return;

    session_slot_t *s = &s_sessions[idx];
    session_store_msg(s, MSG_TEXT, text, color_hex, bg_color_hex);

    if (idx == s_current_session_idx) {
        if (lvgl_port_lock(1000)) {
            /* Auto-dismiss interactive panels if answered remotely */
            ui_dismiss_ask_remote();
            ui_dismiss_perm_remote();

            ui_dismiss_welcome();
            ui_limit_content_children(1);
            ui_create_msg_label(text, color_hex, bg_color_hex);
            lv_obj_scroll_to_y(s_content, LV_COORD_MAX, LV_ANIM_OFF);
            lvgl_port_unlock();
        }
    } else {
        s->has_unread = true;
        if (lvgl_port_lock(0)) {
            ui_update_subtitle();
            lvgl_port_unlock();
        }
    }
}

void ui_add_tool_activity(const char *sid, const char *toolname, const char *args,
                          uint32_t badge_color_hex,
                          const char **results, int result_count)
{
    int idx = find_or_create_session(sid);
    if (idx < 0) return;

    session_slot_t *s = &s_sessions[idx];

    /* Store tool header in ring buffer */
    char tool_buf[160];
    snprintf(tool_buf, sizeof(tool_buf), "%s(%s)", toolname, args ? args : "");
    session_store_msg(s, MSG_TOOL, tool_buf, badge_color_hex, 0);

    /* Store result lines */
    for (int i = 0; i < result_count && results && results[i]; i++) {
        char result_buf[160];
        snprintf(result_buf, sizeof(result_buf), "  - %s", results[i]);
        session_store_msg(s, MSG_TEXT, result_buf, COLOR_DIM, 0);
    }

    if (idx == s_current_session_idx) {
        if (lvgl_port_lock(1000)) {
            /* Auto-dismiss interactive panels if answered remotely */
            ui_dismiss_ask_remote();
            ui_dismiss_perm_remote();

            ui_dismiss_welcome();
            ui_limit_content_children(1 + result_count);

            /* Create tool row with bullet */
            ui_create_tool_row(tool_buf, badge_color_hex);

            /* Result lines */
            for (int i = 0; i < result_count && results && results[i]; i++) {
                ui_limit_content_children(1);
                char rbuf[256];
                snprintf(rbuf, sizeof(rbuf), "  - %s", results[i]);
                lv_obj_t *rlabel = lv_label_create(s_content);
                lv_label_set_text(rlabel, rbuf);
                lv_obj_set_width(rlabel, LV_PCT(100));
                lv_obj_set_style_text_font(rlabel, &s_font_14, 0);
                lv_obj_set_style_text_color(rlabel, hex_to_color(COLOR_DIM), 0);
            }

            lv_obj_scroll_to_y(s_content, LV_COORD_MAX, LV_ANIM_OFF);
            lvgl_port_unlock();
        }
    } else {
        s->has_unread = true;
        if (lvgl_port_lock(0)) {
            ui_update_subtitle();
            lvgl_port_unlock();
        }
    }
}

/* Guard flag: set when Key0 locally changes mode, cleared on feedback */
static bool s_local_mode_change = false;

void ui_set_mode(const char *sid, const char *mode_name)
{
    if (!mode_name) return;

    int idx = find_or_create_session(sid);
    if (idx < 0) return;

    cc_mode_t mode;
    if (strcmp(mode_name, "plan") == 0)        mode = CC_MODE_PLAN;
    else if (strcmp(mode_name, "bypass") == 0)  mode = CC_MODE_BYPASS;
    else if (strcmp(mode_name, "accept") == 0)  mode = CC_MODE_ACCEPT;
    else                                        mode = CC_MODE_NONE;

    /* If this is feedback from our own Key0 press, ignore if mode matches */
    if (s_local_mode_change && idx == s_current_session_idx &&
        s_sessions[idx].mode == mode) {
        s_local_mode_change = false;
        return;
    }
    s_local_mode_change = false;

    s_sessions[idx].mode = mode;

    if (idx == s_current_session_idx) {
        if (lvgl_port_lock(1000)) {
            ui_dismiss_welcome();
            ui_update_mode_display();
            lvgl_port_unlock();
        }
    }
}

void ui_set_session(const char *name)
{
    /* Legacy: set subtitle text only */
    if (!s_subtitle || !name) return;
    if (lvgl_port_lock(1000)) {
        ui_dismiss_welcome();
        lv_label_set_text(s_subtitle, name);
        lvgl_port_unlock();
    }
}

/* ══════════════════════════════════════════════════════════════ */
/* ── Key event handling                                        */
/* ══════════════════════════════════════════════════════════════ */

void ui_on_key_event(const key_event_t *event)
{
    /* Permission mode intercept (highest priority) */
    if (s_perm_active) {
        ui_perm_handle_input(event);
        return;
    }

    /* Ask mode intercept */
    if (s_ask_active) {
        ui_ask_handle_input(event);
        return;
    }

    /* Settings toggle via long press on rotary click */
    if (event->id == ROTARY_CLICK && event->type == KEY_EVENT_LONG_PRESS) {
        if (lvgl_port_lock(0)) {
            if (s_settings_active) {
                ui_settings_hide();
            } else {
                ui_settings_show();
            }
            lvgl_port_unlock();
        }
        return;
    }

    /* Settings mode intercept */
    if (s_settings_active) {
        ui_settings_handle_input(event);
        return;
    }

    if (event->type != KEY_EVENT_PRESS) return;

    switch (event->id) {
    case 0: {
        /* Key0: cycle current session's mode and notify bridge */
        static const char *mode_strings[CC_MODE_COUNT] = {
            "plan", "bypass", "accept", "default",
        };
        if (s_current_session_idx >= 0) {
            session_slot_t *s = &s_sessions[s_current_session_idx];
            s->mode = (s->mode + 1) % CC_MODE_COUNT;
            s_local_mode_change = true;
            usb_serial_send_mode_change(s->sid, mode_strings[s->mode]);
            if (lvgl_port_lock(0)) {
                ui_update_mode_display();
                lvgl_port_unlock();
            }
        }
        return;
    }

    case ROTARY_LEFT:
        ui_switch_session(-1);
        return;

    case ROTARY_RIGHT:
        ui_switch_session(1);
        return;

    default:
        break;
    }

    /* Show key toast for other keys */
    char buf[48];
    if (event->id < KEY_COUNT) {
        snprintf(buf, sizeof(buf), "Key %d pressed", event->id);
    } else if (event->id == ROTARY_CLICK) {
        snprintf(buf, sizeof(buf), "Rotary click");
    } else {
        return;
    }

    if (lvgl_port_lock(0)) {
        if (s_toast_timer) {
            lv_timer_delete(s_toast_timer);
            s_toast_timer = NULL;
        }
        lv_label_set_text(s_key_toast, buf);
        s_toast_timer = lv_timer_create(toast_timer_cb, 1000, NULL);
        lv_timer_set_repeat_count(s_toast_timer, 1);
        lvgl_port_unlock();
    }
}

/* ══════════════════════════════════════════════════════════════ */
/* ── Settings UI                                               */
/* ══════════════════════════════════════════════════════════════ */

LV_IMAGE_DECLARE(img_github);
LV_IMAGE_DECLARE(img_x);

#define SETTINGS_LANG_COUNT 2
static const char *s_lang_names[SETTINGS_LANG_COUNT] = { "English", "\xe7\xae\x80\xe4\xbd\x93\xe4\xb8\xad\xe6\x96\x87" };

static void ui_settings_refresh(void)
{
    if (!s_lang_badge || !s_lang_label) return;

    if (s_lang_editing) {
        /* Editing: brand-color badge with arrow hints */
        lv_obj_set_style_bg_color(s_lang_badge, hex_to_color(COLOR_BRAND), 0);
        char buf[64];
        snprintf(buf, sizeof(buf), LV_SYMBOL_LEFT " %s " LV_SYMBOL_RIGHT, s_lang_names[s_lang_preview]);
        lv_label_set_text(s_lang_label, buf);
        lv_obj_set_style_text_color(s_lang_label, hex_to_color(COLOR_TEXT), 0);
    } else {
        /* Normal: dim badge */
        lv_obj_set_style_bg_color(s_lang_badge, hex_to_color(COLOR_SEPARATOR), 0);
        lv_label_set_text(s_lang_label, s_lang_names[s_language]);
        lv_obj_set_style_text_color(s_lang_label, hex_to_color(COLOR_TEXT), 0);
    }
}

static void ui_settings_show(void)
{
    if (!s_content) return;
    s_settings_active = true;
    s_lang_editing = false;

    lv_obj_clean(s_content);
    s_welcome = NULL;

    /* Reset flex align for top-down layout */
    lv_obj_set_flex_align(s_content,
        LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);

    /* ── Title ── */
    lv_obj_t *title = lv_label_create(s_content);
    lv_label_set_text(title, LV_SYMBOL_SETTINGS " Settings");
    lv_obj_set_style_text_color(title, hex_to_color(COLOR_BRAND), 0);
    lv_obj_set_style_text_font(title, &lv_font_montserrat_14, 0);
    lv_obj_set_style_pad_bottom(title, 6, 0);

    /* ── Language row: left label + right badge ── */
    lv_obj_t *lang_row = lv_obj_create(s_content);
    lv_obj_set_width(lang_row, LV_PCT(100));
    lv_obj_set_height(lang_row, LV_SIZE_CONTENT);
    lv_obj_set_layout(lang_row, LV_LAYOUT_FLEX);
    lv_obj_set_flex_flow(lang_row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(lang_row, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_bg_opa(lang_row, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(lang_row, 0, 0);
    lv_obj_set_style_pad_ver(lang_row, 4, 0);
    lv_obj_set_style_pad_hor(lang_row, 4, 0);
    lv_obj_clear_flag(lang_row, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *lang_lbl = lv_label_create(lang_row);
    lv_label_set_text(lang_lbl, "Language");
    lv_obj_set_style_text_color(lang_lbl, hex_to_color(COLOR_DIM), 0);
    lv_obj_set_style_text_font(lang_lbl, &s_font_14, 0);

    /* Badge (rounded rect with label inside) */
    s_lang_badge = lv_obj_create(lang_row);
    lv_obj_set_height(s_lang_badge, LV_SIZE_CONTENT);
    lv_obj_set_width(s_lang_badge, LV_SIZE_CONTENT);
    lv_obj_set_style_bg_opa(s_lang_badge, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(s_lang_badge, hex_to_color(COLOR_SEPARATOR), 0);
    lv_obj_set_style_radius(s_lang_badge, 6, 0);
    lv_obj_set_style_border_width(s_lang_badge, 0, 0);
    lv_obj_set_style_pad_ver(s_lang_badge, 3, 0);
    lv_obj_set_style_pad_hor(s_lang_badge, 10, 0);
    lv_obj_clear_flag(s_lang_badge, LV_OBJ_FLAG_SCROLLABLE);

    s_lang_label = lv_label_create(s_lang_badge);
    lv_obj_set_style_text_color(s_lang_label, hex_to_color(COLOR_TEXT), 0);
    lv_obj_set_style_text_font(s_lang_label, &s_font_14, 0);

    /* ── Separator ── */
    lv_obj_t *sep = lv_obj_create(s_content);
    lv_obj_set_size(sep, LV_PCT(100), 1);
    lv_obj_set_style_bg_color(sep, hex_to_color(COLOR_SEPARATOR), 0);
    lv_obj_set_style_bg_opa(sep, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(sep, 0, 0);
    lv_obj_set_style_pad_all(sep, 0, 0);
    lv_obj_set_style_margin_top(sep, 4, 0);
    lv_obj_set_style_margin_bottom(sep, 4, 0);

    /* ── About section ── */
    lv_obj_t *about_hdr = lv_label_create(s_content);
    lv_label_set_text(about_hdr, "About");
    lv_obj_set_style_text_color(about_hdr, hex_to_color(COLOR_DIM), 0);
    lv_obj_set_style_text_font(about_hdr, &s_font_12, 0);

    lv_obj_t *author = lv_label_create(s_content);
    lv_label_set_text(author, "  Author: latyas");
    lv_obj_set_style_text_color(author, hex_to_color(COLOR_TEXT), 0);
    lv_obj_set_style_text_font(author, &s_font_14, 0);

    /* GitHub row */
    lv_obj_t *gh_row = lv_obj_create(s_content);
    lv_obj_set_width(gh_row, LV_PCT(100));
    lv_obj_set_height(gh_row, LV_SIZE_CONTENT);
    lv_obj_set_layout(gh_row, LV_LAYOUT_FLEX);
    lv_obj_set_flex_flow(gh_row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(gh_row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_bg_opa(gh_row, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(gh_row, 0, 0);
    lv_obj_set_style_pad_all(gh_row, 2, 0);
    lv_obj_set_style_pad_left(gh_row, 8, 0);
    lv_obj_set_style_pad_gap(gh_row, 6, 0);
    lv_obj_clear_flag(gh_row, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *gh_img = lv_image_create(gh_row);
    lv_image_set_src(gh_img, &img_github);

    lv_obj_t *gh_lbl = lv_label_create(gh_row);
    lv_label_set_text(gh_lbl, "github.com/ly0");
    lv_obj_set_style_text_color(gh_lbl, hex_to_color(COLOR_TEXT), 0);
    lv_obj_set_style_text_font(gh_lbl, &s_font_12, 0);

    /* X row */
    lv_obj_t *x_row = lv_obj_create(s_content);
    lv_obj_set_width(x_row, LV_PCT(100));
    lv_obj_set_height(x_row, LV_SIZE_CONTENT);
    lv_obj_set_layout(x_row, LV_LAYOUT_FLEX);
    lv_obj_set_flex_flow(x_row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(x_row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_bg_opa(x_row, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(x_row, 0, 0);
    lv_obj_set_style_pad_all(x_row, 2, 0);
    lv_obj_set_style_pad_left(x_row, 8, 0);
    lv_obj_set_style_pad_gap(x_row, 6, 0);
    lv_obj_clear_flag(x_row, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *x_img = lv_image_create(x_row);
    lv_image_set_src(x_img, &img_x);

    lv_obj_t *x_lbl = lv_label_create(x_row);
    lv_label_set_text(x_lbl, "@latyasobaka");
    lv_obj_set_style_text_color(x_lbl, hex_to_color(COLOR_TEXT), 0);
    lv_obj_set_style_text_font(x_lbl, &s_font_12, 0);

    /* ── Footer hint ── */
    lv_obj_t *hint = lv_label_create(s_content);
    lv_label_set_text(hint, "(Key0 to go back)");
    lv_obj_set_style_text_color(hint, hex_to_color(COLOR_DIM), 0);
    lv_obj_set_style_text_font(hint, &s_font_12, 0);
    lv_obj_set_style_pad_top(hint, 8, 0);

    ui_settings_refresh();

    /* Key 0 LED → red to indicate "back" */
    leds_set_base_color(0, 255, 0, 0);
}

static void ui_settings_hide(void)
{
    s_settings_active = false;
    s_settings_panel = NULL;
    s_lang_editing = false;
    s_lang_badge = NULL;
    s_lang_label = NULL;

    /* Restore mode key LED color */
    ui_update_mode_display();

    if (!s_content) return;
    lv_obj_clean(s_content);
    s_welcome = NULL;

    /* Restore content flex alignment */
    if (s_current_session_idx >= 0 && s_sessions[s_current_session_idx].msg_count > 0) {
        lv_obj_set_flex_align(s_content,
            LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    }

    ui_rebuild_content();
}

static void ui_settings_handle_input(const key_event_t *event)
{
    if (event->type != KEY_EVENT_PRESS) return;

    bool need_refresh = false;

    if (!s_lang_editing) {
        /* ── Main settings view ── */
        switch (event->id) {
        case 0:  /* KEY0 = Back */
            ui_settings_hide();
            return;
        case ROTARY_CLICK:
        case 4:  /* KEY4 = Enter */
            s_lang_editing = true;
            s_lang_preview = s_language;
            need_refresh = true;
            break;
        default:
            break;
        }
    } else {
        /* ── Language inline editing ── */
        switch (event->id) {
        case 0:  /* KEY0 = Cancel editing */
            s_lang_editing = false;
            need_refresh = true;
            break;

        case ROTARY_LEFT:
        case 7:  /* KEY7 = Left */
            s_lang_preview = (s_lang_preview + SETTINGS_LANG_COUNT - 1) % SETTINGS_LANG_COUNT;
            need_refresh = true;
            break;

        case ROTARY_RIGHT:
        case 5:  /* KEY5 = Right */
            s_lang_preview = (s_lang_preview + 1) % SETTINGS_LANG_COUNT;
            need_refresh = true;
            break;

        case ROTARY_CLICK:
        case 4:  /* KEY4 = Enter → confirm */
            s_language = s_lang_preview;
            s_lang_editing = false;
            need_refresh = true;
            ESP_LOGI(TAG, "Language set to: %s", s_lang_names[s_language]);
            break;

        default:
            break;
        }
    }

    if (need_refresh && lvgl_port_lock(0)) {
        ui_settings_refresh();
        lvgl_port_unlock();
    }
}

/* ══════════════════════════════════════════════════════════════ */
/* ── AskUserQuestion — multi-question implementation           */
/* ══════════════════════════════════════════════════════════════ */

bool ui_is_ask_active(void)
{
    return s_ask_active;
}

static void ui_ask_cleanup(void)
{
    s_ask_q_count = 0;
    s_ask_q_current = 0;
    memset(s_ask_questions, 0, sizeof(s_ask_questions));
}

static void ui_ask_refresh_highlight(void)
{
    ask_question_state_t *q = &s_ask_questions[s_ask_q_current];

    for (int i = 0; i < q->opt_count; i++) {
        lv_obj_t *cb = s_ask_opt_labels[i];
        if (!cb) continue;

        if (q->selected[i]) {
            lv_obj_add_state(cb, LV_STATE_CHECKED);
            lv_obj_set_style_text_color(cb, hex_to_color(COLOR_SUCCESS), LV_PART_MAIN);
        } else {
            lv_obj_remove_state(cb, LV_STATE_CHECKED);
            lv_obj_set_style_text_color(cb, hex_to_color(COLOR_TEXT), LV_PART_MAIN);
        }

        if (i == q->cursor) {
            lv_obj_set_style_bg_color(s_ask_opt_rows[i], hex_to_color(0x1A1210), 0);
            lv_obj_set_style_bg_opa(s_ask_opt_rows[i], LV_OPA_COVER, 0);
        } else {
            lv_obj_set_style_bg_opa(s_ask_opt_rows[i], LV_OPA_TRANSP, 0);
        }
    }

    leds_ask_show(q->opt_count, q->selected, q->cursor);
}

static void ui_ask_rebuild_panel(void)
{
    if (!s_content) return;

    ask_question_state_t *q = &s_ask_questions[s_ask_q_current];

    /* Delete existing panel */
    if (s_ask_panel) {
        lv_obj_delete(s_ask_panel);
        s_ask_panel = NULL;
    }

    /* Clear label/row pointers */
    memset(s_ask_opt_labels, 0, sizeof(s_ask_opt_labels));
    memset(s_ask_opt_rows, 0, sizeof(s_ask_opt_rows));

    /* Create overlay panel */
    s_ask_panel = lv_obj_create(s_content);
    lv_obj_remove_flag(s_ask_panel, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(s_ask_panel, LV_PCT(100), LV_PCT(100));
    lv_obj_set_pos(s_ask_panel, 0, 0);
    lv_obj_add_flag(s_ask_panel, LV_OBJ_FLAG_FLOATING);
    lv_obj_set_style_bg_color(s_ask_panel, hex_to_color(COLOR_BG), 0);
    lv_obj_set_style_bg_opa(s_ask_panel, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(s_ask_panel, 0, 0);
    lv_obj_set_style_radius(s_ask_panel, 0, 0);
    lv_obj_set_style_pad_all(s_ask_panel, 6, 0);
    lv_obj_set_style_pad_gap(s_ask_panel, 3, 0);
    lv_obj_set_layout(s_ask_panel, LV_LAYOUT_FLEX);
    lv_obj_set_flex_flow(s_ask_panel, LV_FLEX_FLOW_COLUMN);

    /* Question label with progress */
    lv_obj_t *q_label = lv_label_create(s_ask_panel);
    if (s_ask_q_count > 1) {
        char q_buf[256];
        snprintf(q_buf, sizeof(q_buf), "[%d/%d] %s",
                 s_ask_q_current + 1, s_ask_q_count, q->question);
        lv_label_set_text(q_label, q_buf);
    } else {
        lv_label_set_text(q_label, q->question);
    }
    lv_obj_set_width(q_label, LV_PCT(100));
    lv_label_set_long_mode(q_label, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_color(q_label, hex_to_color(COLOR_BRAND), 0);
    lv_obj_set_style_text_font(q_label, &s_font_14, 0);

    /* Answered indicator for previous questions */
    if (s_ask_q_count > 1) {
        char progress[64] = "";
        int off = 0;
        for (int i = 0; i < s_ask_q_count && off < (int)sizeof(progress) - 4; i++) {
            if (i == s_ask_q_current) {
                progress[off++] = '[';
                progress[off++] = '>';
                progress[off++] = ']';
            } else if (s_ask_questions[i].answered) {
                progress[off++] = '[';
                progress[off++] = 'v';
                progress[off++] = ']';
            } else {
                progress[off++] = '[';
                progress[off++] = ' ';
                progress[off++] = ']';
            }
        }
        progress[off] = '\0';

        lv_obj_t *prog_label = lv_label_create(s_ask_panel);
        lv_label_set_text(prog_label, progress);
        lv_obj_set_style_text_color(prog_label, hex_to_color(COLOR_DIM), 0);
        lv_obj_set_style_text_font(prog_label, &s_font_12, 0);
    }

    /* Option rows */
    for (int i = 0; i < q->opt_count; i++) {
        lv_obj_t *row = lv_obj_create(s_ask_panel);
        lv_obj_set_width(row, LV_PCT(100));
        lv_obj_set_height(row, LV_SIZE_CONTENT);
        lv_obj_set_style_bg_opa(row, LV_OPA_TRANSP, 0);
        lv_obj_set_style_border_width(row, 0, 0);
        lv_obj_set_style_radius(row, 3, 0);
        lv_obj_set_style_pad_all(row, 2, 0);
        lv_obj_set_style_pad_gap(row, 0, 0);
        lv_obj_set_layout(row, LV_LAYOUT_FLEX);
        lv_obj_set_flex_flow(row, LV_FLEX_FLOW_COLUMN);
        lv_obj_clear_flag(row, LV_OBJ_FLAG_SCROLLABLE);
        s_ask_opt_rows[i] = row;

        lv_obj_t *cb = lv_checkbox_create(row);
        char buf[128];
        snprintf(buf, sizeof(buf), "%d. %s", i + 1, q->opts[i]);
        lv_checkbox_set_text(cb, buf);
        lv_obj_set_style_text_color(cb, hex_to_color(COLOR_TEXT), LV_PART_MAIN);
        lv_obj_set_style_text_font(cb, &s_font_12, LV_PART_MAIN);

        if (q->multi) {
            lv_obj_add_style(cb, &s_style_cb, LV_PART_INDICATOR);
            lv_obj_add_style(cb, &s_style_cb_chk, LV_PART_INDICATOR | LV_STATE_CHECKED);
        } else {
            lv_obj_add_style(cb, &s_style_radio, LV_PART_INDICATOR);
            lv_obj_add_style(cb, &s_style_radio_chk, LV_PART_INDICATOR | LV_STATE_CHECKED);
        }

        s_ask_opt_labels[i] = cb;

        if (q->descs[i][0]) {
            lv_obj_t *desc_lbl = lv_label_create(row);
            lv_label_set_text(desc_lbl, q->descs[i]);
            lv_obj_set_width(desc_lbl, LV_PCT(100));
            lv_label_set_long_mode(desc_lbl, LV_LABEL_LONG_WRAP);
            lv_obj_set_style_text_color(desc_lbl, hex_to_color(COLOR_DIM), 0);
            lv_obj_set_style_text_font(desc_lbl, &s_font_12, 0);
            lv_obj_set_style_pad_left(desc_lbl, 22, 0);
        }
    }

    /* Hint label */
    lv_obj_t *hint = lv_label_create(s_ask_panel);
    if (q->multi) {
        lv_label_set_text(hint, "Up/Down move | Enter toggle | Right confirm");
    } else {
        lv_label_set_text(hint, "Up/Down move | Enter select");
    }
    if (s_ask_q_count > 1) {
        char hint_buf[80];
        snprintf(hint_buf, sizeof(hint_buf), "%s | Left/Right switch Q",
                 q->multi ? "Up/Down | Enter toggle" : "Up/Down | Enter select");
        lv_label_set_text(hint, hint_buf);
    }
    lv_obj_set_width(hint, LV_PCT(100));
    lv_obj_set_style_text_color(hint, hex_to_color(COLOR_DIM), 0);
    lv_obj_set_style_text_font(hint, &s_font_12, 0);

    /* Apply highlight */
    ui_ask_refresh_highlight();
}

/* Dismiss ask panel when the question was answered remotely (PC-side).
 * Caller must already hold LVGL lock. Does NOT send answer to bridge. */
static void ui_dismiss_ask_remote(void)
{
    if (!s_ask_active) return;
    s_ask_active = false;

    if (s_ask_panel) {
        lv_obj_delete(s_ask_panel);
        s_ask_panel = NULL;
    }

    /* Brief indicator in content */
    lv_obj_t *label = lv_label_create(s_content);
    lv_label_set_text(label, "Q: Answered remotely");
    lv_obj_set_width(label, LV_PCT(100));
    lv_obj_set_style_text_color(label, hex_to_color(COLOR_DIM), 0);
    lv_obj_set_style_text_font(label, &s_font_12, 0);

    if (s_current_session_idx >= 0) {
        session_store_msg(&s_sessions[s_current_session_idx], MSG_TEXT,
                          "Q: Answered remotely", COLOR_DIM, 0);
    }

    ui_ask_cleanup();

    leds_set_ask_mode(false);
    leds_clear();
    leds_refresh();

    ESP_LOGI(TAG, "Ask dismissed (remote)");
}

static void ui_ask_submit(void)
{
    /* Build answer arrays */
    usb_ask_answer_t answers[MAX_ASK_QUESTIONS];

    for (int q = 0; q < s_ask_q_count; q++) {
        answers[q].count = 0;
        for (int i = 0; i < s_ask_questions[q].opt_count; i++) {
            if (s_ask_questions[q].selected[i]) {
                answers[q].sel[answers[q].count++] = i;
            }
        }
    }

    /* Save before cleanup */
    char rid_copy[64];
    char sid_copy[12];
    memcpy(rid_copy, s_ask_rid, sizeof(rid_copy));
    memcpy(sid_copy, s_ask_sid, sizeof(sid_copy));

    s_ask_active = false;

    if (lvgl_port_lock(0)) {
        if (s_ask_panel) {
            lv_obj_delete(s_ask_panel);
            s_ask_panel = NULL;
        }

        /* Show per-question summary in content */
        for (int q = 0; q < s_ask_q_count; q++) {
            /* Build answer part: selected option labels joined by ", " */
            char ans_part[160] = "";
            int aoff = 0;
            for (int i = 0; i < s_ask_questions[q].opt_count; i++) {
                if (s_ask_questions[q].selected[i]) {
                    if (aoff > 0 && aoff < (int)sizeof(ans_part) - 2) {
                        ans_part[aoff++] = ',';
                        ans_part[aoff++] = ' ';
                    }
                    int n = snprintf(ans_part + aoff, sizeof(ans_part) - aoff, "%s",
                                     s_ask_questions[q].opts[i]);
                    if (n > 0) aoff += n;
                }
            }

            /* Build full line: "Q: {question} -> {answer}" */
            char msg_buf[384];
            snprintf(msg_buf, sizeof(msg_buf), "Q: %.120s -> %s",
                     s_ask_questions[q].question, ans_part);

            lv_obj_t *label = lv_label_create(s_content);
            lv_label_set_text(label, msg_buf);
            lv_obj_set_width(label, LV_PCT(100));
            lv_label_set_long_mode(label, LV_LABEL_LONG_WRAP);
            lv_obj_set_style_text_color(label, hex_to_color(COLOR_SUCCESS), 0);
            lv_obj_set_style_text_font(label, &s_font_12, 0);

            /* Store in ring buffer */
            if (s_current_session_idx >= 0) {
                char rbuf[160];
                snprintf(rbuf, sizeof(rbuf), "Q: %.60s -> %.80s",
                         s_ask_questions[q].question, ans_part);
                session_store_msg(&s_sessions[s_current_session_idx], MSG_TEXT,
                                  rbuf, COLOR_SUCCESS, 0);
            }
        }

        lv_obj_scroll_to_y(s_content, LV_COORD_MAX, LV_ANIM_OFF);
        lvgl_port_unlock();
    }

    leds_set_ask_mode(false);
    leds_clear();
    leds_refresh();

    int q_count = s_ask_q_count;
    ui_ask_cleanup();

    /* Send answers to bridge */
    usb_serial_send_ask_answers(sid_copy, rid_copy, answers, q_count);
}

static void ui_ask_confirm_current(void)
{
    ask_question_state_t *q = &s_ask_questions[s_ask_q_current];

    if (q->multi) {
        /* Multi-select: toggle current item */
        q->selected[q->cursor] = !q->selected[q->cursor];
        if (lvgl_port_lock(0)) {
            ui_ask_refresh_highlight();
            lvgl_port_unlock();
        }
    } else {
        /* Single-select: select current item → mark answered → advance */
        memset(q->selected, 0, sizeof(q->selected));
        q->selected[q->cursor] = true;
        q->answered = true;

        if (lvgl_port_lock(0)) {
            ui_ask_refresh_highlight();
            lvgl_port_unlock();
        }

        /* Auto-advance or submit */
        if (s_ask_q_current + 1 < s_ask_q_count) {
            s_ask_q_current++;
            if (lvgl_port_lock(0)) {
                ui_ask_rebuild_panel();
                lvgl_port_unlock();
            }
        } else {
            ui_ask_submit();
        }
    }
}

static void ui_ask_advance_question(int delta)
{
    int new_idx = s_ask_q_current + delta;
    if (new_idx < 0 || new_idx >= s_ask_q_count) return;

    ask_question_state_t *q = &s_ask_questions[s_ask_q_current];

    /* Going forward: for multi-select, require at least one selection */
    if (delta > 0 && q->multi) {
        bool has_sel = false;
        for (int i = 0; i < q->opt_count; i++) {
            if (q->selected[i]) { has_sel = true; break; }
        }
        if (!has_sel) return;
        q->answered = true;
    }

    /* If advancing past last question → submit */
    if (new_idx >= s_ask_q_count) {
        /* Check all questions answered */
        bool all_done = true;
        for (int i = 0; i < s_ask_q_count; i++) {
            if (!s_ask_questions[i].answered) { all_done = false; break; }
        }
        if (all_done) {
            ui_ask_submit();
        }
        return;
    }

    s_ask_q_current = new_idx;
    if (lvgl_port_lock(0)) {
        ui_ask_rebuild_panel();
        lvgl_port_unlock();
    }
}

static void ui_ask_handle_input(const key_event_t *event)
{
    if (event->type != KEY_EVENT_PRESS) return;
    if (s_ask_q_count <= 0) return;

    ask_question_state_t *q = &s_ask_questions[s_ask_q_current];
    if (q->opt_count <= 0) return;  /* guard against divide-by-zero */

    switch (event->id) {
    case 2:             /* Up (id=2, KEY2) */
    case ROTARY_LEFT:
        q->cursor = (q->cursor - 1 + q->opt_count) % q->opt_count;
        if (lvgl_port_lock(0)) {
            ui_ask_refresh_highlight();
            lvgl_port_unlock();
        }
        break;

    case 6:             /* Down (id=6, KEY6) */
    case ROTARY_RIGHT:
        q->cursor = (q->cursor + 1) % q->opt_count;
        if (lvgl_port_lock(0)) {
            ui_ask_refresh_highlight();
            lvgl_port_unlock();
        }
        break;

    case 7:             /* Left (id=7, KEY7): previous question */
        ui_ask_advance_question(-1);
        break;

    case 5:             /* Right (id=5, KEY5): next question / confirm multi-select */
        if (s_ask_q_count > 1) {
            ui_ask_advance_question(1);
        } else if (q->multi) {
            /* Single question multi-select: Right confirms */
            bool has_sel = false;
            for (int i = 0; i < q->opt_count; i++) {
                if (q->selected[i]) { has_sel = true; break; }
            }
            if (has_sel) {
                q->answered = true;
                ui_ask_submit();
            }
        }
        break;

    case 4:             /* Enter (id=4, KEY4) */
    case ROTARY_CLICK:
        ui_ask_confirm_current();
        break;

    default:
        break;
    }
}

void ui_show_ask_questions(const char *sid, const char *rid,
                           const ui_ask_question_t *questions, int q_count)
{
    if (!s_content || q_count <= 0 || q_count > MAX_ASK_QUESTIONS) return;

    /* Ignore new ask if one is already active */
    if (s_ask_active) {
        ESP_LOGW(TAG, "Ask already active, ignoring new ask");
        return;
    }

    /* Auto-switch to asking session if needed */
    if (sid && sid[0]) {
        int target = find_or_create_session(sid);
        if (target >= 0 && target != s_current_session_idx) {
            s_current_session_idx = target;
            s_sessions[target].has_unread = false;
            if (lvgl_port_lock(1000)) {
                ui_rebuild_content();
                ui_update_subtitle();
                ui_update_mode_display();
                lvgl_port_unlock();
            }
        }
    }

    /* Store ask state */
    if (sid) {
        strncpy(s_ask_sid, sid, sizeof(s_ask_sid) - 1);
        s_ask_sid[sizeof(s_ask_sid) - 1] = '\0';
    } else {
        s_ask_sid[0] = '\0';
    }
    strncpy(s_ask_rid, rid, sizeof(s_ask_rid) - 1);
    s_ask_rid[sizeof(s_ask_rid) - 1] = '\0';

    s_ask_q_count = q_count;
    s_ask_q_current = 0;

    /* Copy question data (strings may be freed after this function returns) */
    for (int qi = 0; qi < q_count; qi++) {
        ask_question_state_t *qs = &s_ask_questions[qi];
        strncpy(qs->question, questions[qi].question, sizeof(qs->question) - 1);
        qs->question[sizeof(qs->question) - 1] = '\0';
        qs->opt_count = questions[qi].opt_count;
        qs->multi = questions[qi].multi_select;
        qs->cursor = 0;
        qs->answered = false;
        memset(qs->selected, 0, sizeof(qs->selected));

        for (int oi = 0; oi < qs->opt_count && oi < MAX_ASK_OPTIONS; oi++) {
            strncpy(qs->opts[oi], questions[qi].options[oi], sizeof(qs->opts[oi]) - 1);
            qs->opts[oi][sizeof(qs->opts[oi]) - 1] = '\0';
            if (questions[qi].descriptions[oi] && questions[qi].descriptions[oi][0]) {
                strncpy(qs->descs[oi], questions[qi].descriptions[oi], sizeof(qs->descs[oi]) - 1);
                qs->descs[oi][sizeof(qs->descs[oi]) - 1] = '\0';
            } else {
                qs->descs[oi][0] = '\0';
            }
        }
    }

    if (!lvgl_port_lock(1000)) return;
    ui_dismiss_welcome();

    /* Build ask panel for first question */
    ui_ask_rebuild_panel();

    lvgl_port_unlock();

    s_ask_active = true;
    leds_set_ask_mode(true);
    leds_ask_show(s_ask_questions[0].opt_count, s_ask_questions[0].selected,
                  s_ask_questions[0].cursor);

    ESP_LOGI(TAG, "Ask shown: %d questions, rid=%s", q_count, rid);
}

/* ══════════════════════════════════════════════════════════════ */
/* ── Permission request UI                                     */
/* ══════════════════════════════════════════════════════════════ */

#define COLOR_PERM_WARN   0xFFC107  /* yellow for permission title */

bool ui_is_perm_active(void)
{
    return s_perm_active;
}

static void ui_perm_refresh_highlight(void)
{
    for (int i = 0; i < 2; i++) {
        if (!s_perm_opt_labels[i]) continue;
        if (i == s_perm_cursor) {
            uint32_t color = (i == 0) ? COLOR_SUCCESS : COLOR_FAILURE;
            lv_obj_set_style_bg_color(s_perm_opt_labels[i], hex_to_color(color), 0);
            lv_obj_set_style_bg_opa(s_perm_opt_labels[i], LV_OPA_COVER, 0);
            lv_obj_set_style_text_color(
                lv_obj_get_child(s_perm_opt_labels[i], 0),
                hex_to_color(COLOR_BG), 0);
        } else {
            lv_obj_set_style_bg_opa(s_perm_opt_labels[i], LV_OPA_TRANSP, 0);
            uint32_t color = (i == 0) ? COLOR_SUCCESS : COLOR_FAILURE;
            lv_obj_set_style_text_color(
                lv_obj_get_child(s_perm_opt_labels[i], 0),
                hex_to_color(color), 0);
        }
    }

    /* LED feedback: show 2 options on LEDs */
    bool sel[2] = {s_perm_cursor == 0, s_perm_cursor == 1};
    leds_ask_show(2, sel, s_perm_cursor);
}

static void ui_perm_rebuild_panel(void)
{
    if (!s_content) return;

    if (s_perm_panel) {
        lv_obj_delete(s_perm_panel);
        s_perm_panel = NULL;
    }
    memset(s_perm_opt_labels, 0, sizeof(s_perm_opt_labels));

    /* Overlay panel */
    s_perm_panel = lv_obj_create(s_content);
    lv_obj_remove_flag(s_perm_panel, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(s_perm_panel, LV_PCT(100), LV_PCT(100));
    lv_obj_set_pos(s_perm_panel, 0, 0);
    lv_obj_add_flag(s_perm_panel, LV_OBJ_FLAG_FLOATING);
    lv_obj_set_style_bg_color(s_perm_panel, hex_to_color(COLOR_BG), 0);
    lv_obj_set_style_bg_opa(s_perm_panel, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(s_perm_panel, 0, 0);
    lv_obj_set_style_radius(s_perm_panel, 0, 0);
    lv_obj_set_style_pad_all(s_perm_panel, 6, 0);
    lv_obj_set_style_pad_gap(s_perm_panel, 4, 0);
    lv_obj_set_layout(s_perm_panel, LV_LAYOUT_FLEX);
    lv_obj_set_flex_flow(s_perm_panel, LV_FLEX_FLOW_COLUMN);

    /* Title: "Permission Required" in yellow */
    lv_obj_t *title = lv_label_create(s_perm_panel);
    lv_label_set_text(title, LV_SYMBOL_WARNING " Permission Required");
    lv_obj_set_style_text_color(title, hex_to_color(COLOR_PERM_WARN), 0);
    lv_obj_set_style_text_font(title, &s_font_14, 0);

    /* Tool name badge */
    lv_obj_t *badge = lv_obj_create(s_perm_panel);
    lv_obj_set_size(badge, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    uint32_t badge_color = COLOR_BRAND;
    if (strcmp(s_perm_tool, "Bash") == 0)       badge_color = 0xDCDCAA;
    else if (strcmp(s_perm_tool, "Agent") == 0)  badge_color = 0xBB86FC;
    else if (strcmp(s_perm_tool, "Read") == 0 || strcmp(s_perm_tool, "Edit") == 0
          || strcmp(s_perm_tool, "Write") == 0)  badge_color = 0x4EC9B0;
    lv_obj_set_style_bg_color(badge, hex_to_color(badge_color), 0);
    lv_obj_set_style_bg_opa(badge, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(badge, 4, 0);
    lv_obj_set_style_pad_hor(badge, 8, 0);
    lv_obj_set_style_pad_ver(badge, 2, 0);
    lv_obj_set_style_border_width(badge, 0, 0);
    lv_obj_clear_flag(badge, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *badge_lbl = lv_label_create(badge);
    lv_label_set_text(badge_lbl, s_perm_tool);
    lv_obj_set_style_text_font(badge_lbl, &s_font_12, 0);
    lv_obj_set_style_text_color(badge_lbl, hex_to_color(COLOR_BG), 0);

    /* Args summary */
    if (s_perm_args[0]) {
        lv_obj_t *args_lbl = lv_label_create(s_perm_panel);
        lv_label_set_text(args_lbl, s_perm_args);
        lv_obj_set_width(args_lbl, LV_PCT(100));
        lv_label_set_long_mode(args_lbl, LV_LABEL_LONG_WRAP);
        lv_obj_set_style_text_color(args_lbl, hex_to_color(COLOR_TEXT), 0);
        lv_obj_set_style_text_font(args_lbl, &s_font_12, 0);
    }

    /* Options row: Allow / Deny */
    lv_obj_t *opts_row = lv_obj_create(s_perm_panel);
    lv_obj_set_width(opts_row, LV_PCT(100));
    lv_obj_set_height(opts_row, LV_SIZE_CONTENT);
    lv_obj_set_layout(opts_row, LV_LAYOUT_FLEX);
    lv_obj_set_flex_flow(opts_row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(opts_row, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_bg_opa(opts_row, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(opts_row, 0, 0);
    lv_obj_set_style_pad_all(opts_row, 4, 0);
    lv_obj_set_style_pad_gap(opts_row, 16, 0);
    lv_obj_clear_flag(opts_row, LV_OBJ_FLAG_SCROLLABLE);

    static const char *opt_texts[2] = {"  Allow  ", "  Deny  "};
    for (int i = 0; i < 2; i++) {
        lv_obj_t *btn = lv_obj_create(opts_row);
        lv_obj_set_size(btn, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
        lv_obj_set_style_radius(btn, 4, 0);
        lv_obj_set_style_pad_hor(btn, 12, 0);
        lv_obj_set_style_pad_ver(btn, 4, 0);
        lv_obj_set_style_border_width(btn, 1, 0);
        lv_obj_set_style_border_color(btn,
            hex_to_color(i == 0 ? COLOR_SUCCESS : COLOR_FAILURE), 0);
        lv_obj_clear_flag(btn, LV_OBJ_FLAG_SCROLLABLE);

        lv_obj_t *lbl = lv_label_create(btn);
        lv_label_set_text(lbl, opt_texts[i]);
        lv_obj_set_style_text_font(lbl, &s_font_14, 0);
        s_perm_opt_labels[i] = btn;
    }

    /* Hint */
    lv_obj_t *hint = lv_label_create(s_perm_panel);
    lv_label_set_text(hint, "Up/Down move | Enter confirm");
    lv_obj_set_width(hint, LV_PCT(100));
    lv_obj_set_style_text_color(hint, hex_to_color(COLOR_DIM), 0);
    lv_obj_set_style_text_font(hint, &s_font_12, 0);

    ui_perm_refresh_highlight();
}

/* Dismiss perm panel when the permission was handled remotely (PC-side).
 * Caller must already hold LVGL lock. Does NOT send answer to bridge. */
static void ui_dismiss_perm_remote(void)
{
    if (!s_perm_active) return;
    s_perm_active = false;

    if (s_perm_panel) {
        lv_obj_delete(s_perm_panel);
        s_perm_panel = NULL;
    }

    char msg_buf[80];
    snprintf(msg_buf, sizeof(msg_buf), "%s: Handled remotely", s_perm_tool);

    lv_obj_t *label = lv_label_create(s_content);
    lv_label_set_text(label, msg_buf);
    lv_obj_set_width(label, LV_PCT(100));
    lv_obj_set_style_text_color(label, hex_to_color(COLOR_DIM), 0);
    lv_obj_set_style_text_font(label, &s_font_12, 0);

    if (s_current_session_idx >= 0) {
        session_store_msg(&s_sessions[s_current_session_idx], MSG_TEXT,
                          msg_buf, COLOR_DIM, 0);
    }

    leds_set_ask_mode(false);
    leds_clear();
    leds_refresh();

    ESP_LOGI(TAG, "Perm dismissed (remote): %s", s_perm_tool);
}

static void ui_perm_submit(bool approved)
{
    char rid_copy[64];
    char sid_copy[12];
    memcpy(rid_copy, s_perm_rid, sizeof(rid_copy));
    memcpy(sid_copy, s_perm_sid, sizeof(sid_copy));

    s_perm_active = false;

    if (lvgl_port_lock(0)) {
        if (s_perm_panel) {
            lv_obj_delete(s_perm_panel);
            s_perm_panel = NULL;
        }

        /* Show result summary in content */
        char msg_buf[160];
        snprintf(msg_buf, sizeof(msg_buf), "%s: %s",
                 s_perm_tool, approved ? "Allowed" : "Denied");

        lv_obj_t *label = lv_label_create(s_content);
        lv_label_set_text(label, msg_buf);
        lv_obj_set_width(label, LV_PCT(100));
        lv_label_set_long_mode(label, LV_LABEL_LONG_WRAP);
        lv_obj_set_style_text_color(label,
            hex_to_color(approved ? COLOR_SUCCESS : COLOR_FAILURE), 0);
        lv_obj_set_style_text_font(label, &s_font_12, 0);

        /* Store in ring buffer */
        if (s_current_session_idx >= 0) {
            session_store_msg(&s_sessions[s_current_session_idx], MSG_TEXT,
                              msg_buf, approved ? COLOR_SUCCESS : COLOR_FAILURE, 0);
        }

        lv_obj_scroll_to_y(s_content, LV_COORD_MAX, LV_ANIM_OFF);
        lvgl_port_unlock();
    }

    leds_set_ask_mode(false);
    leds_clear();
    leds_refresh();

    usb_serial_send_perm_answer(sid_copy, rid_copy, approved);
}

static void ui_perm_handle_input(const key_event_t *event)
{
    if (event->type != KEY_EVENT_PRESS) return;

    switch (event->id) {
    case 2:             /* Up */
    case ROTARY_LEFT:
    case 6:             /* Down */
    case ROTARY_RIGHT:
        s_perm_cursor = 1 - s_perm_cursor;
        if (lvgl_port_lock(0)) {
            ui_perm_refresh_highlight();
            lvgl_port_unlock();
        }
        break;

    case 4:             /* Enter */
    case ROTARY_CLICK:
        ui_perm_submit(s_perm_cursor == 0);
        break;

    default:
        break;
    }
}

void ui_show_permission(const char *sid, const char *rid,
                        const char *tool_name, const char *args)
{
    if (!s_content) return;

    /* Ignore if already active */
    if (s_perm_active) {
        ESP_LOGW(TAG, "Perm already active, ignoring new perm");
        return;
    }

    /* Auto-switch to requesting session */
    if (sid && sid[0]) {
        int target = find_or_create_session(sid);
        if (target >= 0 && target != s_current_session_idx) {
            s_current_session_idx = target;
            s_sessions[target].has_unread = false;
            if (lvgl_port_lock(1000)) {
                ui_rebuild_content();
                ui_update_subtitle();
                ui_update_mode_display();
                lvgl_port_unlock();
            }
        }
    }

    /* Store state */
    if (sid) {
        strncpy(s_perm_sid, sid, sizeof(s_perm_sid) - 1);
        s_perm_sid[sizeof(s_perm_sid) - 1] = '\0';
    } else {
        s_perm_sid[0] = '\0';
    }
    strncpy(s_perm_rid, rid, sizeof(s_perm_rid) - 1);
    s_perm_rid[sizeof(s_perm_rid) - 1] = '\0';
    strncpy(s_perm_tool, tool_name, sizeof(s_perm_tool) - 1);
    s_perm_tool[sizeof(s_perm_tool) - 1] = '\0';
    strncpy(s_perm_args, args, sizeof(s_perm_args) - 1);
    s_perm_args[sizeof(s_perm_args) - 1] = '\0';
    s_perm_cursor = 0;  /* Default to Allow */

    if (!lvgl_port_lock(1000)) return;
    ui_dismiss_welcome();
    ui_perm_rebuild_panel();
    lvgl_port_unlock();

    s_perm_active = true;
    leds_set_ask_mode(true);
    bool sel[2] = {true, false};
    leds_ask_show(2, sel, 0);

    ESP_LOGI(TAG, "Perm shown: tool=%s rid=%s", tool_name, rid);
}
