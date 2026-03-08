#include "usb_serial.h"
#include "keys.h"
#include "leds.h"
#include "ui.h"

#include "esp_check.h"
#include "tinyusb.h"
#include "tusb.h"
#include "tinyusb_default_config.h"
#include "tinyusb_cdc_acm.h"
#include "esp_log.h"
#include "cJSON.h"
#include "freertos/semphr.h"
#include "freertos/stream_buffer.h"
#include "freertos/timers.h"

#include <stdio.h>
#include <string.h>
#include <stdlib.h>

static const char *TAG = "usb_serial";

static SemaphoreHandle_t s_send_mutex = NULL;

#define RX_BUF_SIZE      256      /* CDC read temp buffer */
#define LINE_BUF_SIZE    5120     /* JSON line accumulator */
#define STREAM_BUF_SIZE  8192     /* StreamBuffer capacity */
#define RX_TASK_STACK    4096     /* rx_process_task stack */

static uint8_t s_rx_buf[RX_BUF_SIZE];
static StreamBufferHandle_t s_rx_stream;
static bool    s_cdc_connected = false;

static void heartbeat_timer_cb(TimerHandle_t timer)
{
    ESP_LOGI(TAG, "HB: cdc_conn=%d heap=%lu",
             s_cdc_connected, (unsigned long)esp_get_free_heap_size());

    if (s_cdc_connected) {
        const char *hb = "{\"type\":\"heartbeat\"}\n";
        usb_serial_send(hb, strlen(hb));
    }
}

static const char *rotary_dir_str(uint8_t id)
{
    switch (id) {
    case ROTARY_LEFT:  return "left";
    case ROTARY_RIGHT: return "right";
    case ROTARY_CLICK: return "click";
    default:           return "unknown";
    }
}

static void key_usb_callback(const key_event_t *event)
{
    char json[128];
    int len;

    if (event->id < KEY_COUNT) {
        len = snprintf(json, sizeof(json),
                       "{\"type\":\"key\",\"id\":%d,\"state\":\"%s\"}\n",
                       event->id,
                       event->type == KEY_EVENT_PRESS ? "press" : "release");
    } else {
        /* Only report press for rotary */
        if (event->type != KEY_EVENT_PRESS) return;
        len = snprintf(json, sizeof(json),
                       "{\"type\":\"rotary\",\"dir\":\"%s\"}\n",
                       rotary_dir_str(event->id));
    }

    if (len > 0) {
        usb_serial_send(json, len);
    }
}

/* ── Helper: extract optional "sid" string from JSON ── */
static const char *get_sid(cJSON *root)
{
    cJSON *j = cJSON_GetObjectItem(root, "sid");
    if (cJSON_IsString(j) && j->valuestring[0]) {
        return j->valuestring;
    }
    return NULL;
}

static void handle_cmd_led(cJSON *root)
{
    int id = -1, r = 0, g = 0, b = 0;
    cJSON *j;

    j = cJSON_GetObjectItem(root, "id");
    if (cJSON_IsNumber(j)) id = j->valueint;

    j = cJSON_GetObjectItem(root, "r");
    if (cJSON_IsNumber(j)) r = j->valueint;

    j = cJSON_GetObjectItem(root, "g");
    if (cJSON_IsNumber(j)) g = j->valueint;

    j = cJSON_GetObjectItem(root, "b");
    if (cJSON_IsNumber(j)) b = j->valueint;

    if (id >= 0 && id < LED_COUNT) {
        ESP_LOGI(TAG, "LED cmd: id=%d r=%d g=%d b=%d", id, r, g, b);
        leds_set_color(id, r, g, b);
        leds_refresh();
    }
}

static void handle_cmd_tool(cJSON *root)
{
    const char *sid = get_sid(root);
    cJSON *j_color = cJSON_GetObjectItem(root, "color");
    cJSON *j_name  = cJSON_GetObjectItem(root, "name");
    cJSON *j_args  = cJSON_GetObjectItem(root, "args");
    cJSON *j_res   = cJSON_GetObjectItem(root, "results");

    if (!cJSON_IsString(j_name)) {
        ESP_LOGW(TAG, "tool cmd missing 'name'");
        return;
    }

    /* Parse color: "4EC9B0" → 0x4EC9B0 */
    uint32_t color = 0x4EC9B0; /* default teal */
    if (cJSON_IsString(j_color) && j_color->valuestring[0]) {
        color = (uint32_t)strtoul(j_color->valuestring, NULL, 16);
    }

    const char *name = j_name->valuestring;
    const char *args = cJSON_IsString(j_args) ? j_args->valuestring : "";

    /* Collect results array */
    const char *results[16];
    int result_count = 0;
    if (cJSON_IsArray(j_res)) {
        cJSON *item;
        cJSON_ArrayForEach(item, j_res) {
            if (cJSON_IsString(item) && result_count < 16) {
                results[result_count++] = item->valuestring;
            }
        }
    }

    ESP_LOGI(TAG, "Tool cmd: sid=%s %s(%s) color=0x%06lX results=%d",
             sid ? sid : "-", name, args, (unsigned long)color, result_count);
    ui_add_tool_activity(sid, name, args, color, results, result_count);
}

static void handle_cmd_msg(cJSON *root)
{
    const char *sid = get_sid(root);
    cJSON *j_text  = cJSON_GetObjectItem(root, "text");
    cJSON *j_color = cJSON_GetObjectItem(root, "color");
    cJSON *j_bg    = cJSON_GetObjectItem(root, "bg");

    if (!cJSON_IsString(j_text) || !j_text->valuestring[0]) {
        ESP_LOGW(TAG, "msg cmd missing or empty 'text'");
        return;
    }

    uint32_t color = 0xFFFFFF; /* default white */
    if (cJSON_IsString(j_color) && j_color->valuestring[0]) {
        color = (uint32_t)strtoul(j_color->valuestring, NULL, 16);
    }

    uint32_t bg_color = 0; /* 0 = no background */
    if (cJSON_IsString(j_bg) && j_bg->valuestring[0]) {
        bg_color = (uint32_t)strtoul(j_bg->valuestring, NULL, 16);
    }

    ESP_LOGI(TAG, "Msg cmd: sid=%s color=0x%06lX text=%.40s",
             sid ? sid : "-", (unsigned long)color, j_text->valuestring);
    ui_add_message(sid, j_text->valuestring, color, bg_color);
}

static void handle_cmd_ask(cJSON *root)
{
    const char *sid   = get_sid(root);
    cJSON *j_rid      = cJSON_GetObjectItem(root, "rid");
    cJSON *j_questions = cJSON_GetObjectItem(root, "questions");

    /* New multi-question format: {"cmd":"ask","sid":"...","rid":"...","questions":[...]} */
    if (cJSON_IsString(j_rid) && cJSON_IsArray(j_questions)) {
        int q_count = cJSON_GetArraySize(j_questions);
        if (q_count <= 0 || q_count > MAX_ASK_QUESTIONS) {
            ESP_LOGW(TAG, "ask: invalid question count %d", q_count);
            return;
        }

        ui_ask_question_t questions[MAX_ASK_QUESTIONS];

        int qi = 0;
        cJSON *jq;
        cJSON_ArrayForEach(jq, j_questions) {
            if (qi >= MAX_ASK_QUESTIONS) break;

            cJSON *jqt = cJSON_GetObjectItem(jq, "q");
            cJSON *jopts = cJSON_GetObjectItem(jq, "opts");
            cJSON *jmulti = cJSON_GetObjectItem(jq, "multi");

            questions[qi].question = cJSON_IsString(jqt) ? jqt->valuestring : "";
            questions[qi].multi_select = cJSON_IsTrue(jmulti);
            questions[qi].opt_count = 0;

            if (cJSON_IsArray(jopts)) {
                cJSON *opt_item;
                cJSON_ArrayForEach(opt_item, jopts) {
                    if (cJSON_IsString(opt_item) && questions[qi].opt_count < MAX_ASK_OPTIONS) {
                        questions[qi].options[questions[qi].opt_count] = opt_item->valuestring;
                        questions[qi].opt_count++;
                    }
                }
            }

            /* Parse optional descriptions array */
            cJSON *jdescs = cJSON_GetObjectItem(jq, "descs");
            if (cJSON_IsArray(jdescs)) {
                int di = 0;
                cJSON *desc_item;
                cJSON_ArrayForEach(desc_item, jdescs) {
                    if (di < questions[qi].opt_count) {
                        questions[qi].descriptions[di] = cJSON_IsString(desc_item) ? desc_item->valuestring : "";
                        di++;
                    }
                }
                for (; di < questions[qi].opt_count; di++) {
                    questions[qi].descriptions[di] = "";
                }
            } else {
                for (int di = 0; di < questions[qi].opt_count; di++) {
                    questions[qi].descriptions[di] = "";
                }
            }
            qi++;
        }

        ESP_LOGI(TAG, "Ask cmd (multi): sid=%s rid=%s q_count=%d",
                 sid ? sid : "-", j_rid->valuestring, qi);
        ui_show_ask_questions(sid, j_rid->valuestring, questions, qi);
        return;
    }

    ESP_LOGW(TAG, "ask cmd: unrecognized format");
}

static void handle_cmd_perm(cJSON *root)
{
    const char *sid  = get_sid(root);
    cJSON *j_rid     = cJSON_GetObjectItem(root, "rid");
    cJSON *j_tool    = cJSON_GetObjectItem(root, "tool");
    cJSON *j_args    = cJSON_GetObjectItem(root, "args");

    if (!cJSON_IsString(j_rid) || !cJSON_IsString(j_tool)) {
        ESP_LOGW(TAG, "perm cmd missing 'rid' or 'tool'");
        return;
    }

    const char *args = cJSON_IsString(j_args) ? j_args->valuestring : "";

    ESP_LOGI(TAG, "Perm cmd: sid=%s rid=%s tool=%s args=%.40s",
             sid ? sid : "-", j_rid->valuestring, j_tool->valuestring, args);
    ui_show_permission(sid, j_rid->valuestring, j_tool->valuestring, args);
}

static void handle_cmd_mode(cJSON *root)
{
    const char *sid = get_sid(root);
    cJSON *j_mode = cJSON_GetObjectItem(root, "mode");
    if (cJSON_IsString(j_mode)) {
        ESP_LOGI(TAG, "Mode cmd: sid=%s mode=%s", sid ? sid : "-", j_mode->valuestring);
        ui_set_mode(sid, j_mode->valuestring);
    }
}

static void handle_cmd_session(cJSON *root)
{
    /* Legacy single-session command */
    cJSON *j_name = cJSON_GetObjectItem(root, "name");
    if (cJSON_IsString(j_name) && j_name->valuestring[0]) {
        ESP_LOGI(TAG, "Session cmd (legacy): %s", j_name->valuestring);
        ui_set_session(j_name->valuestring);
    }
}

static void handle_cmd_sessions(cJSON *root)
{
    cJSON *j_list = cJSON_GetObjectItem(root, "list");
    if (!cJSON_IsArray(j_list)) {
        ESP_LOGW(TAG, "sessions cmd missing 'list' array");
        return;
    }

    int count = cJSON_GetArraySize(j_list);
    if (count <= 0) return;
    if (count > 8) count = 8;

    const char *sids[8];
    const char *names[8];
    int i = 0;
    cJSON *item;
    cJSON_ArrayForEach(item, j_list) {
        if (i >= count) break;
        cJSON *js = cJSON_GetObjectItem(item, "sid");
        cJSON *jn = cJSON_GetObjectItem(item, "name");
        sids[i]  = cJSON_IsString(js) ? js->valuestring : "";
        names[i] = cJSON_IsString(jn) ? jn->valuestring : "";
        i++;
    }

    ESP_LOGI(TAG, "Sessions cmd: %d sessions", i);
    ui_sync_sessions(sids, names, i);
}

static void handle_rx_data(const char *line)
{
    cJSON *root = cJSON_Parse(line);
    if (!root) {
        ESP_LOGW(TAG, "JSON parse failed: %s", line);
        return;
    }

    cJSON *cmd = cJSON_GetObjectItem(root, "cmd");
    if (cJSON_IsString(cmd)) {
        if (strcmp(cmd->valuestring, "led") == 0) {
            handle_cmd_led(root);
        } else if (strcmp(cmd->valuestring, "tool") == 0) {
            handle_cmd_tool(root);
        } else if (strcmp(cmd->valuestring, "msg") == 0) {
            handle_cmd_msg(root);
        } else if (strcmp(cmd->valuestring, "mode") == 0) {
            handle_cmd_mode(root);
        } else if (strcmp(cmd->valuestring, "session") == 0) {
            handle_cmd_session(root);
        } else if (strcmp(cmd->valuestring, "sessions") == 0) {
            handle_cmd_sessions(root);
        } else if (strcmp(cmd->valuestring, "ask") == 0) {
            handle_cmd_ask(root);
        } else if (strcmp(cmd->valuestring, "perm") == 0) {
            handle_cmd_perm(root);
        } else if (strcmp(cmd->valuestring, "ping") == 0) {
            ESP_LOGI(TAG, "Ping received, cdc_connected=%d", s_cdc_connected);
            const char *resp = "{\"type\":\"pong\",\"device\":\"vibekeyboard\"}\n";
            esp_err_t ret = usb_serial_send(resp, strlen(resp));
            ESP_LOGI(TAG, "Pong send result: %s", esp_err_to_name(ret));
        } else {
            ESP_LOGD(TAG, "Unknown cmd: %s", cmd->valuestring);
        }
    }

    cJSON_Delete(root);
}

/* CDC callback: only read bytes and forward to stream buffer (fast, no locks) */
static void cdc_rx_callback(int itf, cdcacm_event_t *event)
{
    size_t rx_size = 0;
    esp_err_t ret = tinyusb_cdcacm_read(itf, s_rx_buf, sizeof(s_rx_buf), &rx_size);
    if (ret != ESP_OK || rx_size == 0) return;
    s_cdc_connected = true;   /* Mark connected on any received data */
    size_t sent = xStreamBufferSend(s_rx_stream, s_rx_buf, rx_size, 0);
    if (sent < rx_size) {
        ESP_LOGW(TAG, "StreamBuffer overflow: %d/%d bytes dropped",
                 (int)(rx_size - sent), (int)rx_size);
    }
}

/* Processing task: line buffering + JSON parse + UI update on its own stack */
static void rx_process_task(void *arg)
{
    static char line_buf[LINE_BUF_SIZE];
    size_t line_len = 0;
    uint8_t tmp[256];
    int msg_count = 0;

    ESP_LOGI(TAG, "rx_process_task started");

    while (1) {
        size_t n = xStreamBufferReceive(s_rx_stream, tmp, sizeof(tmp), pdMS_TO_TICKS(2000));
        if (n == 0) {
            /* Timeout: check if CDC FIFO has data the callback missed */
            if (tud_mounted() && tud_cdc_n_available(0) > 0) {
                ESP_LOGW(TAG, "Fallback: reading stale CDC FIFO data");
                while (tud_cdc_n_available(0) > 0) {
                    uint32_t rd = tud_cdc_n_read(0, tmp, sizeof(tmp));
                    if (rd > 0) xStreamBufferSend(s_rx_stream, tmp, rd, 0);
                }
            }
            continue;
        }
        for (size_t i = 0; i < n; i++) {
            char c = (char)tmp[i];
            if (c == '\n') {
                if (line_len > 0 && line_len < LINE_BUF_SIZE) {
                    line_buf[line_len] = '\0';
                    handle_rx_data(line_buf);
                    if (++msg_count % 10 == 0) {
                        ESP_LOGI(TAG, "rx_proc stack HWM: %d bytes free",
                                 (int)(uxTaskGetStackHighWaterMark(NULL) * sizeof(StackType_t)));
                    }
                }
                line_len = 0;
            } else {
                if (line_len < LINE_BUF_SIZE - 1) {
                    line_buf[line_len++] = c;
                } else if (line_len == LINE_BUF_SIZE - 1) {
                    ESP_LOGW(TAG, "Line overflow, discarding");
                    line_len = LINE_BUF_SIZE;
                }
            }
        }
    }
}

static void cdc_line_state_callback(int itf, cdcacm_event_t *event)
{
    int dtr = event->line_state_changed_data.dtr;
    int rts = event->line_state_changed_data.rts;
    s_cdc_connected = (dtr != 0);
    ESP_LOGI(TAG, "Line state: DTR=%d RTS=%d connected=%d", dtr, rts, s_cdc_connected);
}

esp_err_t usb_serial_init(void)
{
    ESP_LOGI(TAG, "Initializing USB CDC");

    /* Create send mutex for thread-safe USB writes */
    s_send_mutex = xSemaphoreCreateMutex();
    assert(s_send_mutex);

    /* Create stream buffer for CDC RX decoupling */
    s_rx_stream = xStreamBufferCreate(STREAM_BUF_SIZE, 1);
    assert(s_rx_stream);

    const tinyusb_config_t tusb_cfg = TINYUSB_DEFAULT_CONFIG();
    ESP_RETURN_ON_ERROR(tinyusb_driver_install(&tusb_cfg), TAG, "TinyUSB driver install failed");

    tinyusb_config_cdcacm_t acm_cfg = {
        .cdc_port = TINYUSB_CDC_ACM_0,
        .callback_rx = &cdc_rx_callback,
        .callback_rx_wanted_char = NULL,
        .callback_line_state_changed = &cdc_line_state_callback,
        .callback_line_coding_changed = NULL,
    };
    ESP_RETURN_ON_ERROR(tinyusb_cdcacm_init(&acm_cfg), TAG, "CDC ACM init failed");

    /* Spawn RX processing task (priority 4, below TinyUSB's 5) */
    BaseType_t ret_task = xTaskCreate(rx_process_task, "rx_proc", RX_TASK_STACK, NULL, 4, NULL);
    if (ret_task != pdPASS) {
        ESP_LOGE(TAG, "Failed to create rx_process_task! free heap=%lu",
                 (unsigned long)esp_get_free_heap_size());
    }

    /* Register key event callback for USB reporting */
    ESP_RETURN_ON_ERROR(keys_register_callback(key_usb_callback), TAG, "USB callback register failed");

    /* Heartbeat timer: send periodic JSON when CDC connected (diagnostic) */
    TimerHandle_t hb_timer = xTimerCreate("hb", pdMS_TO_TICKS(2000), pdTRUE, NULL, heartbeat_timer_cb);
    xTimerStart(hb_timer, 0);

    ESP_LOGI(TAG, "USB CDC initialized");
    return ESP_OK;
}

esp_err_t usb_serial_send(const char *data, size_t len)
{
    if (!s_cdc_connected) {
        ESP_LOGD(TAG, "Send skipped: not connected");
        return ESP_OK;
    }
    if (s_send_mutex && xSemaphoreTake(s_send_mutex, pdMS_TO_TICKS(500)) != pdTRUE) {
        ESP_LOGW(TAG, "Send mutex timeout");
        return ESP_ERR_TIMEOUT;
    }
    size_t queued = tinyusb_cdcacm_write_queue(TINYUSB_CDC_ACM_0, (const uint8_t *)data, len);
    if (queued < len) {
        ESP_LOGW(TAG, "Write queue partial: %d/%d bytes", (int)queued, (int)len);
    }
    esp_err_t ret = tinyusb_cdcacm_write_flush(TINYUSB_CDC_ACM_0, pdMS_TO_TICKS(200));
    if (ret != ESP_OK) {
        ESP_LOGW(TAG, "Write flush failed: %s", esp_err_to_name(ret));
    }
    if (s_send_mutex) xSemaphoreGive(s_send_mutex);
    return ret;
}

void usb_serial_send_ask_answers(const char *sid, const char *rid,
                                 const usb_ask_answer_t *answers, int q_count)
{
    cJSON *root = cJSON_CreateObject();
    if (!root) return;
    cJSON_AddStringToObject(root, "type", "ask_answer");
    if (sid && sid[0]) {
        cJSON_AddStringToObject(root, "sid", sid);
    }
    cJSON_AddStringToObject(root, "rid", rid);

    cJSON *arr = cJSON_AddArrayToObject(root, "answers");
    for (int q = 0; q < q_count; q++) {
        cJSON *entry = cJSON_CreateObject();
        cJSON *sel = cJSON_AddArrayToObject(entry, "sel");
        for (int i = 0; i < answers[q].count; i++) {
            cJSON_AddItemToArray(sel, cJSON_CreateNumber(answers[q].sel[i]));
        }
        cJSON_AddItemToArray(arr, entry);
    }

    char *json_str = cJSON_PrintUnformatted(root);
    if (json_str) {
        size_t len = strlen(json_str);
        char *buf = malloc(len + 2);
        if (buf) {
            memcpy(buf, json_str, len);
            buf[len] = '\n';
            buf[len + 1] = '\0';
            usb_serial_send(buf, len + 1);
            free(buf);
        }
        cJSON_free(json_str);
    }
    cJSON_Delete(root);
}

void usb_serial_send_perm_answer(const char *sid, const char *rid, bool approved)
{
    cJSON *root = cJSON_CreateObject();
    if (!root) return;
    cJSON_AddStringToObject(root, "type", "perm_answer");
    if (sid && sid[0]) {
        cJSON_AddStringToObject(root, "sid", sid);
    }
    cJSON_AddStringToObject(root, "rid", rid);
    cJSON_AddBoolToObject(root, "approved", approved);

    char *json_str = cJSON_PrintUnformatted(root);
    if (json_str) {
        size_t len = strlen(json_str);
        char *buf = malloc(len + 2);
        if (buf) {
            memcpy(buf, json_str, len);
            buf[len] = '\n';
            buf[len + 1] = '\0';
            usb_serial_send(buf, len + 1);
            free(buf);
        }
        cJSON_free(json_str);
    }
    cJSON_Delete(root);
}

void usb_serial_send_session_switch(const char *sid)
{
    cJSON *root = cJSON_CreateObject();
    if (!root) return;
    cJSON_AddStringToObject(root, "type", "session_switch");
    cJSON_AddStringToObject(root, "sid", sid ? sid : "");

    char *json_str = cJSON_PrintUnformatted(root);
    if (json_str) {
        size_t len = strlen(json_str);
        char *buf = malloc(len + 2);
        if (buf) {
            memcpy(buf, json_str, len);
            buf[len] = '\n';
            buf[len + 1] = '\0';
            usb_serial_send(buf, len + 1);
            free(buf);
        }
        cJSON_free(json_str);
    }
    cJSON_Delete(root);
}

void usb_serial_send_mode_change(const char *sid, const char *mode)
{
    cJSON *root = cJSON_CreateObject();
    if (!root) return;
    cJSON_AddStringToObject(root, "type", "mode_change");
    cJSON_AddStringToObject(root, "sid", sid ? sid : "");
    cJSON_AddStringToObject(root, "mode", mode ? mode : "default");

    char *json_str = cJSON_PrintUnformatted(root);
    if (json_str) {
        size_t len = strlen(json_str);
        char *buf = malloc(len + 2);
        if (buf) {
            memcpy(buf, json_str, len);
            buf[len] = '\n';
            buf[len + 1] = '\0';
            usb_serial_send(buf, len + 1);
            free(buf);
        }
        cJSON_free(json_str);
    }
    cJSON_Delete(root);
}
