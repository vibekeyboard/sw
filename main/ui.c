#include "ui.h"

#include "esp_log.h"
#include "esp_lvgl_port.h"
#include "lvgl.h"

#include <stdio.h>
#include <string.h>
#include "esp_random.h"

static const char *TAG = "ui";

/* Supplemental fonts (em-dash, en-dash, ellipsis only) */
LV_FONT_DECLARE(font_extra_12);
LV_FONT_DECLARE(font_extra_14);

/* Chinese fonts (3000 common chars, 4bpp) */
LV_FONT_DECLARE(font_chinese_12);
LV_FONT_DECLARE(font_chinese_14);

/* Runtime-writable copies with fallback chain */
static lv_font_t s_font_12;
static lv_font_t s_font_14;
static lv_font_t s_font_extra_12;
static lv_font_t s_font_extra_14;

#define MAX_MESSAGES 30

/* Color palette – Claude Code dark theme */
#define COLOR_BG          0x000000  /* pure black */
#define COLOR_BRAND       0xD77757  /* Claude terracotta */
#define COLOR_TEXT         0xFFFFFF  /* white */
#define COLOR_KEY_EVENT   0xFFC107  /* amber */
#define COLOR_DIM         0x888888  /* dim gray */
#define COLOR_SEPARATOR   0x505050  /* separator line */
#define COLOR_SUCCESS     0x4EC9B0  /* teal green, Claude Code style */
#define COLOR_FAILURE     0xF44747  /* VS Code error red */
#define COLOR_MODE_PLAN   0x4EC9B0  /* green */
#define COLOR_MODE_BYPASS 0xF44747  /* red */
#define COLOR_MODE_ACCEPT 0xBB86FC  /* purple */

/* Claude Code mode cycling (Key 1 = id 0) */
typedef enum {
    MODE_PLAN = 0,
    MODE_BYPASS,
    MODE_ACCEPT,
    MODE_NONE,
    MODE_COUNT,
} cc_mode_t;

static cc_mode_t s_current_mode = MODE_PLAN;

static lv_obj_t *s_content = NULL;
static lv_obj_t *s_subtitle = NULL;
static lv_obj_t *s_footer_label = NULL;
static lv_obj_t *s_key_toast = NULL;
static lv_timer_t *s_toast_timer = NULL;

/* Claude Code-style fake activity messages */
typedef struct {
    const char *tool_text;    /* tool name, without bullet */
    const char *result_line;  /* result line, dash prefix */
    bool success;             /* true=green, false=red */
} fake_activity_t;

/* ── Per-session fake activity data ── */
static const fake_activity_t s_session0_acts[] = {
    {"Read(main/ui.c)",                  "  - Read 287 lines",       true},
    {"Edit(main/ui.c)",                  "  - +12 -3 lines",         true},
    {"Bash(idf.py build)",               "  - Build passed",         true},
    {"Grep(\"LV_FLEX\", main/*.c)",      "  - Found 8 matches",      true},
    {"Read(sdkconfig.defaults)",          "  - Read 34 lines",        true},
};

static const fake_activity_t s_session1_acts[] = {
    {"Read(main/leds.c)",                "  - Read 98 lines",        true},
    {"Grep(\"WS2816\", main/*.c)",       "  - Found 4 matches",      true},
    {"Edit(main/leds.c)",                "  - +5 -1 lines",          true},
    {"Bash(idf.py build)",               "  - Build failed: 1 error", false},
};

static const fake_activity_t s_session2_acts[] = {
    {"Read(main/usb_serial.c)",          "  - Read 156 lines",       true},
    {"Grep(\"CDC\", main/*.c)",          "  - Found 6 matches",      true},
    {"Edit(main/usb_serial.c)",          "  - +8 -2 lines",          true},
    {"Bash(idf.py build)",               "  - Build passed",         true},
};

static const fake_activity_t s_session3_acts[] = {
    {"Read(src/auth/jwt.ts)",            "  - Read 234 lines",       true},
    {"Grep(\"token\", src/**/*.ts)",     "  - Found 18 matches",     true},
    {"Bash(npm test)",                   "  - 2 tests failed",       false},
    {"Edit(src/auth/jwt.ts)",            "  - +15 -4 lines",         true},
};

typedef struct {
    const char *name;
    const fake_activity_t *activities;
    uint8_t activity_count;
} fake_session_t;

#define SESSION_COUNT 4
static const fake_session_t s_sessions[SESSION_COUNT] = {
    {"vibekeyboard \xe2\x80\x94 UI layout",     s_session0_acts, sizeof(s_session0_acts)/sizeof(s_session0_acts[0])},
    {"vibekeyboard \xe2\x80\x94 LED driver",     s_session1_acts, sizeof(s_session1_acts)/sizeof(s_session1_acts[0])},
    {"vibekeyboard \xe2\x80\x94 USB protocol",   s_session2_acts, sizeof(s_session2_acts)/sizeof(s_session2_acts[0])},
    {"api-server \xe2\x80\x94 auth module",      s_session3_acts, sizeof(s_session3_acts)/sizeof(s_session3_acts[0])},
};
static int s_current_session = 0;

static lv_color_t hex_to_color(uint32_t hex)
{
    return lv_color_make((hex >> 16) & 0xFF, (hex >> 8) & 0xFF, hex & 0xFF);
}

static void ui_update_mode_display(void)
{
    if (!s_footer_label) return;

    static const char *mode_texts[MODE_COUNT] = {
        LV_SYMBOL_PAUSE " plan mode on (press key 1 to cycle)",
        LV_SYMBOL_PLAY LV_SYMBOL_PLAY " bypass permissions on (press key 1 to cycle)",
        LV_SYMBOL_PLAY LV_SYMBOL_PLAY " accept edits on (press key 1 to cycle)",
        "",
    };
    static const uint32_t mode_colors[MODE_COUNT] = {
        COLOR_MODE_PLAN,
        COLOR_MODE_BYPASS,
        COLOR_MODE_ACCEPT,
        COLOR_DIM,
    };

    lv_label_set_text(s_footer_label, mode_texts[s_current_mode]);
    lv_obj_set_style_text_color(s_footer_label, hex_to_color(mode_colors[s_current_mode]), 0);
}

static void toast_timer_cb(lv_timer_t *timer)
{
    lv_label_set_text(s_key_toast, "");
    s_toast_timer = NULL;
    lv_timer_delete(timer);
}

static void ui_add_activity(const fake_activity_t *act)
{
    if (!s_content) return;
    if (lvgl_port_lock(0)) {
        /* Remove oldest children if over limit (activity = 2 children: row + result) */
        while (lv_obj_get_child_count(s_content) >= MAX_MESSAGES - 1) {
            lv_obj_delete(lv_obj_get_child(s_content, 0));
        }

        /* Row container for bullet + tool text */
        lv_obj_t *row = lv_obj_create(s_content);
        lv_obj_set_width(row, LV_PCT(100));
        lv_obj_set_height(row, LV_SIZE_CONTENT);
        lv_obj_set_layout(row, LV_LAYOUT_FLEX);
        lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_START);
        /* Strip default container styling */
        lv_obj_set_style_bg_opa(row, LV_OPA_TRANSP, 0);
        lv_obj_set_style_border_width(row, 0, 0);
        lv_obj_set_style_pad_all(row, 0, 0);
        lv_obj_set_style_pad_gap(row, 2, 0);

        /* Bullet: • */
        lv_obj_t *bullet = lv_label_create(row);
        lv_label_set_text(bullet, "\xe2\x80\xa2");
        lv_obj_set_style_text_font(bullet, &lv_font_montserrat_22, 0);
        uint32_t bullet_color = act->success ? COLOR_SUCCESS : COLOR_FAILURE;
        lv_obj_set_style_text_color(bullet, hex_to_color(bullet_color), 0);

        /* Tool text */
        lv_obj_t *text = lv_label_create(row);
        lv_label_set_text(text, act->tool_text);
        lv_obj_set_style_text_font(text, &s_font_14, 0);
        lv_obj_set_style_text_color(text, hex_to_color(COLOR_TEXT), 0);

        /* Result line */
        lv_obj_t *result = lv_label_create(s_content);
        lv_label_set_text(result, act->result_line);
        lv_obj_set_width(result, LV_PCT(100));
        lv_obj_set_style_text_font(result, &s_font_14, 0);
        lv_obj_set_style_text_color(result, hex_to_color(COLOR_DIM), 0);

        lv_obj_scroll_to_y(s_content, LV_COORD_MAX, LV_ANIM_ON);
        lvgl_port_unlock();
    }
}

static void ui_switch_session(int direction)
{
    s_current_session = (s_current_session + direction + SESSION_COUNT) % SESSION_COUNT;
    const fake_session_t *sess = &s_sessions[s_current_session];

    if (lvgl_port_lock(0)) {
        /* Update header subtitle */
        lv_label_set_text(s_subtitle, sess->name);

        /* Clear content area */
        lv_obj_clean(s_content);

        /* Session title */
        lv_obj_t *title = lv_label_create(s_content);
        char title_buf[64];
        snprintf(title_buf, sizeof(title_buf), "* Session: %s", sess->name);
        lv_label_set_text(title, title_buf);
        lv_obj_set_width(title, LV_PCT(100));
        lv_label_set_long_mode(title, LV_LABEL_LONG_WRAP);
        lv_obj_set_style_text_color(title, hex_to_color(COLOR_BRAND), 0);
        lv_obj_set_style_text_font(title, &s_font_14, 0);

        lvgl_port_unlock();
    }

    /* Add session activities */
    for (int i = 0; i < sess->activity_count; i++) {
        ui_add_activity(&sess->activities[i]);
    }
}

esp_err_t ui_init(void)
{
    /* Build fallback chain: Montserrat → extra (em-dash etc.) → Chinese */
    s_font_extra_12 = font_extra_12;
    s_font_extra_12.fallback = &font_chinese_12;

    s_font_extra_14 = font_extra_14;
    s_font_extra_14.fallback = &font_chinese_14;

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

    /* ── Header: 48px (dual-line) ── */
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

    s_subtitle = lv_label_create(header);
    lv_label_set_text(s_subtitle, s_sessions[s_current_session].name);
    lv_obj_set_style_text_color(s_subtitle, hex_to_color(COLOR_DIM), 0);
    lv_obj_set_style_text_font(s_subtitle, &s_font_12, 0);

    /* ── Separator: header ↔ content ── */
    lv_obj_t *sep1 = lv_obj_create(scr);
    lv_obj_set_size(sep1, LV_PCT(100), 1);
    lv_obj_set_style_bg_color(sep1, hex_to_color(COLOR_SEPARATOR), 0);
    lv_obj_set_style_bg_opa(sep1, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(sep1, 0, 0);
    lv_obj_set_style_radius(sep1, 0, 0);
    lv_obj_set_style_pad_all(sep1, 0, 0);
    lv_obj_set_flex_grow(sep1, 0);

    /* ── Content: fills remaining space ── */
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
    lv_obj_add_flag(s_content, LV_OBJ_FLAG_SCROLL_MOMENTUM);

    /* ── Separator: content ↔ footer ── */
    lv_obj_t *sep2 = lv_obj_create(scr);
    lv_obj_set_size(sep2, LV_PCT(100), 1);
    lv_obj_set_style_bg_color(sep2, hex_to_color(COLOR_SEPARATOR), 0);
    lv_obj_set_style_bg_opa(sep2, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(sep2, 0, 0);
    lv_obj_set_style_radius(sep2, 0, 0);
    lv_obj_set_style_pad_all(sep2, 0, 0);
    lv_obj_set_flex_grow(sep2, 0);

    /* ── Footer: 24px, horizontal flex ── */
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

    /* Left: status label */
    s_footer_label = lv_label_create(footer);
    lv_obj_set_style_text_font(s_footer_label, &s_font_12, 0);
    ui_update_mode_display();
    lv_obj_set_flex_grow(s_footer_label, 1);

    /* Right: key toast label */
    s_key_toast = lv_label_create(footer);
    lv_label_set_text(s_key_toast, "");
    lv_obj_set_style_text_color(s_key_toast, hex_to_color(COLOR_KEY_EVENT), 0);
    lv_obj_set_style_text_font(s_key_toast, &s_font_12, 0);
    lv_obj_set_flex_grow(s_key_toast, 0);

    /* Show default session content (lock already held by caller) */
    {
        const fake_session_t *sess = &s_sessions[s_current_session];
        lv_obj_t *stitle = lv_label_create(s_content);
        char sbuf[64];
        snprintf(sbuf, sizeof(sbuf), "* Session: %s", sess->name);
        lv_label_set_text(stitle, sbuf);
        lv_obj_set_width(stitle, LV_PCT(100));
        lv_label_set_long_mode(stitle, LV_LABEL_LONG_WRAP);
        lv_obj_set_style_text_color(stitle, hex_to_color(COLOR_BRAND), 0);
        lv_obj_set_style_text_font(stitle, &s_font_14, 0);

        for (int i = 0; i < sess->activity_count; i++) {
            const fake_activity_t *act = &sess->activities[i];

            /* Row container for bullet + tool text */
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
            uint32_t bullet_color = act->success ? COLOR_SUCCESS : COLOR_FAILURE;
            lv_obj_set_style_text_color(bullet, hex_to_color(bullet_color), 0);

            lv_obj_t *text = lv_label_create(row);
            lv_label_set_text(text, act->tool_text);
            lv_obj_set_style_text_font(text, &s_font_14, 0);
            lv_obj_set_style_text_color(text, hex_to_color(COLOR_TEXT), 0);

            lv_obj_t *result = lv_label_create(s_content);
            lv_label_set_text(result, act->result_line);
            lv_obj_set_width(result, LV_PCT(100));
            lv_obj_set_style_text_font(result, &s_font_14, 0);
            lv_obj_set_style_text_color(result, hex_to_color(COLOR_DIM), 0);
        }
    }

    ESP_LOGI(TAG, "Terminal UI initialized");
    return ESP_OK;
}

void ui_add_message(const char *text, uint32_t color_hex)
{
    if (s_content == NULL) {
        return;
    }

    if (lvgl_port_lock(0)) {
        /* Remove oldest if over limit */
        if (lv_obj_get_child_count(s_content) >= MAX_MESSAGES) {
            lv_obj_delete(lv_obj_get_child(s_content, 0));
        }

        lv_obj_t *label = lv_label_create(s_content);
        lv_label_set_text(label, text);
        lv_obj_set_width(label, LV_PCT(100));
        lv_label_set_long_mode(label, LV_LABEL_LONG_WRAP);
        lv_obj_set_style_text_color(label, hex_to_color(color_hex), 0);
        lv_obj_set_style_text_font(label, &s_font_14, 0);

        lv_obj_scroll_to_y(s_content, LV_COORD_MAX, LV_ANIM_ON);

        lvgl_port_unlock();
    }
}

void ui_set_session(const char *name)
{
    if (!s_subtitle || !name) return;
    if (lvgl_port_lock(0)) {
        lv_label_set_text(s_subtitle, name);
        lvgl_port_unlock();
    }
}

void ui_add_tool_activity(const char *toolname, const char *args,
                          uint32_t badge_color_hex,
                          const char **results, int result_count)
{
    if (!s_content) return;
    if (lvgl_port_lock(0)) {
        /* Remove oldest children if over limit */
        while (lv_obj_get_child_count(s_content) >= MAX_MESSAGES - 1) {
            lv_obj_delete(lv_obj_get_child(s_content, 0));
        }

        /* Row container for bullet + tool text */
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

        /* Bullet */
        lv_obj_t *bullet = lv_label_create(row);
        lv_label_set_text(bullet, "\xe2\x80\xa2");
        lv_obj_set_style_text_font(bullet, &lv_font_montserrat_22, 0);
        lv_obj_set_style_text_color(bullet, hex_to_color(badge_color_hex), 0);

        /* Tool text: "Bash(idf.py build)" */
        char tool_buf[256];
        snprintf(tool_buf, sizeof(tool_buf), "%s(%s)", toolname, args ? args : "");
        lv_obj_t *text = lv_label_create(row);
        lv_label_set_text(text, tool_buf);
        lv_obj_set_style_text_font(text, &s_font_14, 0);
        lv_obj_set_style_text_color(text, hex_to_color(COLOR_TEXT), 0);

        /* Result lines */
        for (int i = 0; i < result_count && results && results[i]; i++) {
            /* Remove oldest if over limit */
            while (lv_obj_get_child_count(s_content) >= MAX_MESSAGES - 1) {
                lv_obj_delete(lv_obj_get_child(s_content, 0));
            }
            char result_buf[256];
            snprintf(result_buf, sizeof(result_buf), "  - %s", results[i]);
            lv_obj_t *result = lv_label_create(s_content);
            lv_label_set_text(result, result_buf);
            lv_obj_set_width(result, LV_PCT(100));
            lv_obj_set_style_text_font(result, &s_font_14, 0);
            lv_obj_set_style_text_color(result, hex_to_color(COLOR_DIM), 0);
        }

        lv_obj_scroll_to_y(s_content, LV_COORD_MAX, LV_ANIM_ON);
        lvgl_port_unlock();
    }
}

void ui_set_mode(const char *mode_name)
{
    if (!mode_name) return;

    cc_mode_t mode;
    if (strcmp(mode_name, "plan") == 0)        mode = MODE_PLAN;
    else if (strcmp(mode_name, "bypass") == 0)  mode = MODE_BYPASS;
    else if (strcmp(mode_name, "accept") == 0)  mode = MODE_ACCEPT;
    else                                        mode = MODE_NONE;

    s_current_mode = mode;
    if (lvgl_port_lock(0)) {
        ui_update_mode_display();
        lvgl_port_unlock();
    }
}

void ui_on_key_event(const key_event_t *event)
{
    /* Rotary left/right → switch session (press event only) */
    if (event->id == ROTARY_LEFT && event->type == KEY_EVENT_PRESS) {
        ui_switch_session(-1);
        return;
    }
    if (event->id == ROTARY_RIGHT && event->type == KEY_EVENT_PRESS) {
        ui_switch_session(+1);
        return;
    }

    /* Key 1 (id=0) → cycle Claude Code mode */
    if (event->id == 0 && event->type == KEY_EVENT_PRESS) {
        s_current_mode = (s_current_mode + 1) % MODE_COUNT;
        if (lvgl_port_lock(0)) {
            ui_update_mode_display();
            lvgl_port_unlock();
        }
        return;
    }

    /* Build toast text for other events */
    char buf[48];
    const char *action = (event->type == KEY_EVENT_PRESS) ? "pressed" : "released";

    if (event->id < KEY_COUNT) {
        snprintf(buf, sizeof(buf), "Key %d %s", event->id, action);
    } else if (event->id == ROTARY_CLICK) {
        snprintf(buf, sizeof(buf), "Rotary click %s", action);
    } else {
        return;
    }

    /* Show key toast in footer (with 1s auto-clear timer) */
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

    /* Show random activity from current session on mechanical key press */
    if (event->type == KEY_EVENT_PRESS && event->id < KEY_COUNT) {
        const fake_session_t *sess = &s_sessions[s_current_session];
        uint32_t idx = esp_random() % sess->activity_count;
        ui_add_activity(&sess->activities[idx]);
    }
}
