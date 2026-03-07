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

static cc_mode_t s_current_mode = MODE_NONE;

static lv_obj_t *s_content = NULL;
static lv_obj_t *s_subtitle = NULL;
static lv_obj_t *s_footer_label = NULL;
static lv_obj_t *s_key_toast = NULL;
static lv_timer_t *s_toast_timer = NULL;
static lv_obj_t *s_welcome = NULL;

/* ── Ask mode state ── */
static bool s_ask_active = false;
static lv_obj_t *s_ask_panel = NULL;
static char s_ask_rid[64];
static char *s_ask_opts[8];
static int s_ask_count = 0;
static bool s_ask_multi = false;
static int s_ask_cursor = 0;
static bool s_ask_selected[8];
static lv_obj_t *s_ask_opt_labels[8];   /* checkbox objects */
static lv_obj_t *s_ask_opt_rows[8];
static char *s_ask_question = NULL;

/* Ask-mode indicator styles (checkbox / radio) */
static lv_style_t s_style_cb;
static lv_style_t s_style_cb_chk;
static lv_style_t s_style_radio;
static lv_style_t s_style_radio_chk;

static void ui_ask_refresh_highlight(void);
static void ui_ask_submit(void);
static void ui_ask_handle_input(const key_event_t *event);

static void ui_dismiss_welcome(void)
{
    if (!s_welcome) return;
    lv_obj_delete(s_welcome);
    s_welcome = NULL;
    lv_obj_set_flex_align(s_content,
        LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
}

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

esp_err_t ui_init(void)
{
    /* Load Chinese fonts from flash partition (mmap, zero-copy) */
    esp_err_t flerr = font_loader_init();
    if (flerr != ESP_OK) {
        ESP_LOGE(TAG, "font_loader_init failed: %s", esp_err_to_name(flerr));
    }

    /* Build fallback chain: Montserrat → extra (em-dash etc.) → Chinese (mmap) */
    s_font_extra_12 = font_extra_12;
    s_font_extra_12.fallback = font_loader_get(0);  /* 12px */

    s_font_extra_14 = font_extra_14;
    s_font_extra_14.fallback = font_loader_get(1);  /* 14px */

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
    lv_label_set_text(s_subtitle, "");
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
    lv_obj_remove_flag(s_content, LV_OBJ_FLAG_SCROLL_MOMENTUM);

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

    /* ── Welcome splash: centered in content ── */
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

    /* Main title */
    lv_obj_t *wtitle = lv_label_create(s_welcome);
    lv_label_set_text(wtitle, "READY TO VIBE?");
    lv_obj_set_style_text_font(wtitle, &lv_font_unscii_16, 0);
    lv_obj_set_style_text_color(wtitle, hex_to_color(COLOR_BRAND), 0);

    /* Subtitle badge */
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

    /* Ask mode indicator styles (initialized once) */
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

    ESP_LOGI(TAG, "Terminal UI initialized");
    return ESP_OK;
}

void ui_add_message(const char *text, uint32_t color_hex, uint32_t bg_color_hex)
{
    if (s_content == NULL) {
        return;
    }

    if (lvgl_port_lock(1000)) {
        ui_dismiss_welcome();
        /* Remove oldest if over limit */
        if (lv_obj_get_child_count(s_content) >= MAX_MESSAGES) {
            lv_obj_delete(lv_obj_get_child(s_content, 0));
        }

        lv_obj_t *parent = s_content;

        if (bg_color_hex != 0) {
            /* Create a background container for user messages */
            lv_obj_t *box = lv_obj_create(s_content);
            lv_obj_set_width(box, LV_PCT(100));
            lv_obj_set_height(box, LV_SIZE_CONTENT);
            lv_obj_set_style_bg_color(box, hex_to_color(bg_color_hex), 0);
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
        lv_obj_set_style_text_color(label, hex_to_color(color_hex), 0);
        lv_obj_set_style_text_font(label, &s_font_14, 0);

        lv_obj_scroll_to_y(s_content, LV_COORD_MAX, LV_ANIM_OFF);

        lvgl_port_unlock();
    }
}

void ui_set_session(const char *name)
{
    if (!s_subtitle || !name) return;
    if (lvgl_port_lock(1000)) {
        ui_dismiss_welcome();
        lv_label_set_text(s_subtitle, name);
        lvgl_port_unlock();
    }
}

void ui_add_tool_activity(const char *toolname, const char *args,
                          uint32_t badge_color_hex,
                          const char **results, int result_count)
{
    if (!s_content) return;
    if (lvgl_port_lock(1000)) {
        ui_dismiss_welcome();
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

        lv_obj_scroll_to_y(s_content, LV_COORD_MAX, LV_ANIM_OFF);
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
    if (lvgl_port_lock(1000)) {
        ui_dismiss_welcome();
        ui_update_mode_display();
        lvgl_port_unlock();
    }
}

void ui_on_key_event(const key_event_t *event)
{
    /* Ask mode intercept — all input goes to ask handler */
    if (s_ask_active) {
        ui_ask_handle_input(event);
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

}

/* ── AskUserQuestion implementation ── */

bool ui_is_ask_active(void)
{
    return s_ask_active;
}

static void ui_ask_cleanup(void)
{
    for (int i = 0; i < s_ask_count; i++) {
        free(s_ask_opts[i]);
        s_ask_opts[i] = NULL;
        s_ask_opt_labels[i] = NULL;
        s_ask_opt_rows[i] = NULL;
    }
    free(s_ask_question);
    s_ask_question = NULL;
    s_ask_count = 0;
}

static void ui_ask_refresh_highlight(void)
{
    for (int i = 0; i < s_ask_count; i++) {
        lv_obj_t *cb = s_ask_opt_labels[i];

        /* Checked state via LVGL state flag */
        if (s_ask_selected[i]) {
            lv_obj_add_state(cb, LV_STATE_CHECKED);
            lv_obj_set_style_text_color(cb, hex_to_color(COLOR_SUCCESS), LV_PART_MAIN);
        } else {
            lv_obj_remove_state(cb, LV_STATE_CHECKED);
            lv_obj_set_style_text_color(cb, hex_to_color(COLOR_TEXT), LV_PART_MAIN);
        }

        /* Cursor row highlight */
        if (i == s_ask_cursor) {
            lv_obj_set_style_bg_color(s_ask_opt_rows[i], hex_to_color(0x1A1210), 0);
            lv_obj_set_style_bg_opa(s_ask_opt_rows[i], LV_OPA_COVER, 0);
        } else {
            lv_obj_set_style_bg_opa(s_ask_opt_rows[i], LV_OPA_TRANSP, 0);
        }
    }

    leds_ask_show(s_ask_count, s_ask_selected, s_ask_cursor);
}

static void ui_ask_submit(void)
{
    int sel[8];
    int sel_count = 0;
    char answer_buf[256] = "";
    int off = 0;

    for (int i = 0; i < s_ask_count; i++) {
        if (s_ask_selected[i]) {
            sel[sel_count++] = i;
            if (off > 0 && off < (int)sizeof(answer_buf) - 2) {
                answer_buf[off++] = ',';
                answer_buf[off++] = ' ';
            }
            int n = snprintf(answer_buf + off, sizeof(answer_buf) - off, "%s", s_ask_opts[i]);
            if (n > 0) off += n;
        }
    }

    /* Save rid locally before cleanup overwrites s_ask_rid */
    char rid_copy[64];
    memcpy(rid_copy, s_ask_rid, sizeof(rid_copy));

    s_ask_active = false;

    if (lvgl_port_lock(0)) {
        /* Remove ask panel */
        if (s_ask_panel) {
            lv_obj_delete(s_ask_panel);
            s_ask_panel = NULL;
        }

        /* Show summary in content */
        char summary[320];
        snprintf(summary, sizeof(summary), "Q: %s -> %s",
                 s_ask_question ? s_ask_question : "?", answer_buf);

        lv_obj_t *label = lv_label_create(s_content);
        lv_label_set_text(label, summary);
        lv_obj_set_width(label, LV_PCT(100));
        lv_label_set_long_mode(label, LV_LABEL_LONG_WRAP);
        lv_obj_set_style_text_color(label, hex_to_color(COLOR_SUCCESS), 0);
        lv_obj_set_style_text_font(label, &s_font_12, 0);

        lv_obj_scroll_to_y(s_content, LV_COORD_MAX, LV_ANIM_OFF);
        lvgl_port_unlock();
    }

    /* Restore LEDs */
    leds_set_ask_mode(false);
    leds_clear();
    leds_refresh();

    ui_ask_cleanup();

    /* Send answer last — this triggers bridge to send next question */
    usb_serial_send_ask_answer(rid_copy, sel, sel_count);
}

static void ui_ask_handle_input(const key_event_t *event)
{
    if (event->type != KEY_EVENT_PRESS) return;
    if (s_ask_count <= 0) return;

    bool need_lock = false;

    if (event->id == ROTARY_LEFT) {
        s_ask_cursor = (s_ask_cursor - 1 + s_ask_count) % s_ask_count;
        need_lock = true;
    } else if (event->id == ROTARY_RIGHT) {
        s_ask_cursor = (s_ask_cursor + 1) % s_ask_count;
        need_lock = true;
    } else if (event->id == ROTARY_CLICK) {
        if (s_ask_multi) {
            s_ask_selected[s_ask_cursor] = !s_ask_selected[s_ask_cursor];
            need_lock = true;
        } else {
            s_ask_selected[s_ask_cursor] = true;
            if (lvgl_port_lock(0)) {
                ui_ask_refresh_highlight();
                lvgl_port_unlock();
            }
            ui_ask_submit();
            return;
        }
    } else if (event->id < KEY_COUNT) {
        int opt_idx = event->id;
        /* Multi-select: Key 8 (id=7) submits if opt_count < 8 */
        if (s_ask_multi && opt_idx == 7 && s_ask_count < 8) {
            ui_ask_submit();
            return;
        }
        if (opt_idx < s_ask_count) {
            if (s_ask_multi) {
                s_ask_selected[opt_idx] = !s_ask_selected[opt_idx];
                s_ask_cursor = opt_idx;
                need_lock = true;
            } else {
                s_ask_selected[opt_idx] = true;
                s_ask_cursor = opt_idx;
                if (lvgl_port_lock(0)) {
                    ui_ask_refresh_highlight();
                    lvgl_port_unlock();
                }
                ui_ask_submit();
                return;
            }
        }
    }

    if (need_lock && lvgl_port_lock(0)) {
        ui_ask_refresh_highlight();
        lvgl_port_unlock();
    }
}

void ui_show_ask(const char *rid, const char *question,
                 const char **options, int opt_count, bool multi_select,
                 int q_index, int q_total)
{
    if (!s_content || opt_count <= 0 || opt_count > 8) return;

    /* Clean up any previous ask */
    if (s_ask_active) {
        s_ask_active = false;
        ui_ask_cleanup();
        if (s_ask_panel && lvgl_port_lock(1000)) {
            lv_obj_delete(s_ask_panel);
            s_ask_panel = NULL;
            lvgl_port_unlock();
        }
    }

    /* Store state */
    strncpy(s_ask_rid, rid, sizeof(s_ask_rid) - 1);
    s_ask_rid[sizeof(s_ask_rid) - 1] = '\0';
    s_ask_count = opt_count;
    s_ask_multi = multi_select;
    s_ask_cursor = 0;
    s_ask_question = strdup(question);
    memset(s_ask_selected, 0, sizeof(s_ask_selected));

    for (int i = 0; i < opt_count; i++) {
        s_ask_opts[i] = strdup(options[i]);
    }

    if (!lvgl_port_lock(1000)) return;

    ui_dismiss_welcome();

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

    /* Question label with progress indicator */
    lv_obj_t *q_label = lv_label_create(s_ask_panel);
    if (q_total > 1) {
        char q_buf[256];
        snprintf(q_buf, sizeof(q_buf), "[%d/%d] %s", q_index + 1, q_total, question);
        lv_label_set_text(q_label, q_buf);
    } else {
        lv_label_set_text(q_label, question);
    }
    lv_obj_set_width(q_label, LV_PCT(100));
    lv_label_set_long_mode(q_label, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_color(q_label, hex_to_color(COLOR_BRAND), 0);
    lv_obj_set_style_text_font(q_label, &s_font_14, 0);

    /* Option rows with LVGL checkbox/radio */
    for (int i = 0; i < opt_count; i++) {
        lv_obj_t *row = lv_obj_create(s_ask_panel);
        lv_obj_set_width(row, LV_PCT(100));
        lv_obj_set_height(row, LV_SIZE_CONTENT);
        lv_obj_set_style_bg_opa(row, LV_OPA_TRANSP, 0);
        lv_obj_set_style_border_width(row, 0, 0);
        lv_obj_set_style_radius(row, 3, 0);
        lv_obj_set_style_pad_all(row, 2, 0);
        lv_obj_clear_flag(row, LV_OBJ_FLAG_SCROLLABLE);
        s_ask_opt_rows[i] = row;

        lv_obj_t *cb = lv_checkbox_create(row);
        char buf[128];
        snprintf(buf, sizeof(buf), "%d. %s", i + 1, options[i]);
        lv_checkbox_set_text(cb, buf);
        lv_obj_set_style_text_color(cb, hex_to_color(COLOR_TEXT), LV_PART_MAIN);
        lv_obj_set_style_text_font(cb, &s_font_12, LV_PART_MAIN);

        if (multi_select) {
            lv_obj_add_style(cb, &s_style_cb, LV_PART_INDICATOR);
            lv_obj_add_style(cb, &s_style_cb_chk, LV_PART_INDICATOR | LV_STATE_CHECKED);
        } else {
            lv_obj_add_style(cb, &s_style_radio, LV_PART_INDICATOR);
            lv_obj_add_style(cb, &s_style_radio_chk, LV_PART_INDICATOR | LV_STATE_CHECKED);
        }

        s_ask_opt_labels[i] = cb;
    }

    /* Hint label */
    lv_obj_t *hint = lv_label_create(s_ask_panel);
    if (multi_select) {
        if (opt_count < 8) {
            lv_label_set_text(hint, "Key toggle | Rotary select | Key 8 submit");
        } else {
            lv_label_set_text(hint, "Key toggle | Rotary click submit");
        }
    } else {
        lv_label_set_text(hint, "Key/Rotary click = select & submit");
    }
    lv_obj_set_width(hint, LV_PCT(100));
    lv_obj_set_style_text_color(hint, hex_to_color(COLOR_DIM), 0);
    lv_obj_set_style_text_font(hint, &s_font_12, 0);

    /* Highlight cursor row */
    ui_ask_refresh_highlight();

    lvgl_port_unlock();

    /* Activate ask mode */
    s_ask_active = true;
    leds_set_ask_mode(true);
    leds_ask_show(opt_count, s_ask_selected, s_ask_cursor);

    ESP_LOGI(TAG, "Ask shown: %s (%d opts, multi=%d)", question, opt_count, multi_select);
}
