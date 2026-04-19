#include "keys.h"

#include "esp_check.h"
#include "driver/gpio.h"
#include "esp_log.h"
#include "soc/io_mux_reg.h"
#include "esp_rom_sys.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "keys";

/* GPIO assignments for 8 mechanical keys */
static const gpio_num_t key_gpios[KEY_COUNT] = {
    GPIO_NUM_8,   /* (1,1) */
    GPIO_NUM_10,  /* (1,2) */
    GPIO_NUM_11,  /* (1,3) */
    GPIO_NUM_12,  /* (1,4) */
    GPIO_NUM_37,  /* (2,1) */
    GPIO_NUM_38,  /* (2,2) */
    GPIO_NUM_35,  /* (2,3) */
    GPIO_NUM_13,  /* (2,4) */
};

/* GPIO assignments for rotary switch */
static const gpio_num_t rotary_gpios[] = {
    GPIO_NUM_34,  /* LEFT */
    GPIO_NUM_39,  /* RIGHT */
    GPIO_NUM_33,  /* CLICK */
};

#define DEBOUNCE_MS       25
#define POLL_INTERVAL_MS  10
#define LONG_PRESS_MS     800

static uint16_t s_rotary_click_hold_ms = 0;
static bool     s_rotary_click_long_fired = false;

#define MAX_CALLBACKS 4
static key_event_cb_t s_callbacks[MAX_CALLBACKS];
static int s_cb_count = 0;

/* Debounce state per input */
static bool s_stable_state[TOTAL_INPUTS];  /* true = pressed */
static uint8_t s_debounce_cnt[TOTAL_INPUTS];

static void notify_callbacks(const key_event_t *event)
{
    for (int i = 0; i < s_cb_count; i++) {
        if (s_callbacks[i]) {
            s_callbacks[i](event);
        }
    }
}

static bool read_input(int id)
{
    gpio_num_t gpio;
    if (id < KEY_COUNT) {
        gpio = key_gpios[id];
    } else {
        gpio = rotary_gpios[id - KEY_COUNT];
    }
    /* Active low: pressed = GPIO level 0 */
    return gpio_get_level(gpio) == 0;
}

static void keys_scan_task(void *arg)
{
    const uint8_t debounce_ticks = DEBOUNCE_MS / POLL_INTERVAL_MS;
    int diag_counter = 0;

    while (1) {
        /* Periodic raw level diagnostics for non-working GPIOs (first 20s, every 2s) */
        if (diag_counter < 2000 && (diag_counter % 200) == 0) {
            ESP_LOGI(TAG, "Raw: G8=%d G10=%d G11=%d G12=%d G13=%d",
                     gpio_get_level(GPIO_NUM_8), gpio_get_level(GPIO_NUM_10),
                     gpio_get_level(GPIO_NUM_11), gpio_get_level(GPIO_NUM_12),
                     gpio_get_level(GPIO_NUM_13));
        }
        diag_counter++;

        for (int i = 0; i < TOTAL_INPUTS; i++) {
            bool raw = read_input(i);

            if (raw != s_stable_state[i]) {
                s_debounce_cnt[i]++;
                if (s_debounce_cnt[i] >= debounce_ticks) {
                    s_stable_state[i] = raw;
                    s_debounce_cnt[i] = 0;

                    if (raw) {
                        if (i < KEY_COUNT) {
                            ESP_LOGI(TAG, "Key press: id=%d pos=(%d,%d) GPIO=%d",
                                     i, i / 4 + 1, i % 4 + 1, key_gpios[i]);
                        } else {
                            ESP_LOGI(TAG, "Rotary: id=%d dir=%s GPIO=%d",
                                     i, i == ROTARY_LEFT ? "left" : i == ROTARY_RIGHT ? "right" : "click",
                                     rotary_gpios[i - KEY_COUNT]);
                        }
                    }

                    /* ROTARY_CLICK release: swallow if long press was fired */
                    if (i == ROTARY_CLICK && !raw) {
                        if (s_rotary_click_long_fired) {
                            s_rotary_click_long_fired = false;
                            s_rotary_click_hold_ms = 0;
                            continue;   /* swallow release */
                        }
                        s_rotary_click_hold_ms = 0;
                    }

                    key_event_t event = {
                        .id = i,
                        .type = raw ? KEY_EVENT_PRESS : KEY_EVENT_RELEASE,
                    };
                    notify_callbacks(&event);
                }
            } else {
                s_debounce_cnt[i] = 0;
            }
        }

        /* ROTARY_CLICK long press detection */
        if (s_stable_state[ROTARY_CLICK] && !s_rotary_click_long_fired) {
            s_rotary_click_hold_ms += POLL_INTERVAL_MS;
            if (s_rotary_click_hold_ms >= LONG_PRESS_MS) {
                ESP_LOGI(TAG, "Rotary click long press");
                s_rotary_click_long_fired = true;
                key_event_t event = {
                    .id = ROTARY_CLICK,
                    .type = KEY_EVENT_LONG_PRESS,
                };
                notify_callbacks(&event);
            }
        }

        vTaskDelay(pdMS_TO_TICKS(POLL_INTERVAL_MS));
    }
}

esp_err_t keys_init(void)
{
    ESP_LOGI(TAG, "Initializing key GPIOs");

    /* Configure mechanical key GPIOs */
    for (int i = 0; i < KEY_COUNT; i++) {
        gpio_config_t cfg = {
            .pin_bit_mask = 1ULL << key_gpios[i],
            .mode = GPIO_MODE_INPUT,
            .pull_up_en = GPIO_PULLUP_ENABLE,
            .pull_down_en = GPIO_PULLDOWN_DISABLE,
            .intr_type = GPIO_INTR_DISABLE,
        };
        ESP_RETURN_ON_ERROR(gpio_config(&cfg), TAG, "Key GPIO %d config failed", key_gpios[i]);
    }

    /* Configure rotary switch GPIOs */
    for (int i = 0; i < 3; i++) {
        gpio_config_t cfg = {
            .pin_bit_mask = 1ULL << rotary_gpios[i],
            .mode = GPIO_MODE_INPUT,
            .pull_up_en = GPIO_PULLUP_ENABLE,
            .pull_down_en = GPIO_PULLDOWN_DISABLE,
            .intr_type = GPIO_INTR_DISABLE,
        };
        ESP_RETURN_ON_ERROR(gpio_config(&cfg), TAG, "Rotary GPIO %d config failed", rotary_gpios[i]);
    }

    /* Initialize debounce state */
    for (int i = 0; i < TOTAL_INPUTS; i++) {
        s_stable_state[i] = false;
        s_debounce_cnt[i] = 0;
    }

    /* === GPIO diagnostic === */
    ESP_LOGI(TAG, "=== GPIO diagnostic ===");
    for (int i = 0; i < KEY_COUNT; i++) {
        ESP_LOGI(TAG, "Key[%d] GPIO%d level=%d", i, key_gpios[i], gpio_get_level(key_gpios[i]));
    }
    for (int i = 0; i < 3; i++) {
        ESP_LOGI(TAG, "Rot[%d] GPIO%d level=%d", i, rotary_gpios[i], gpio_get_level(rotary_gpios[i]));
    }

    /* IO_MUX register check for non-working GPIOs */
    static const uint32_t mux_regs[] = {
        IO_MUX_GPIO8_REG, IO_MUX_GPIO10_REG, IO_MUX_GPIO11_REG,
        IO_MUX_GPIO12_REG, IO_MUX_GPIO13_REG
    };
    static const int mux_gpios[] = {8, 10, 11, 12, 13};
    for (int i = 0; i < 5; i++) {
        uint32_t val = REG_READ(mux_regs[i]);
        ESP_LOGI(TAG, "IO_MUX GPIO%d: 0x%08lx (FUN_SEL=%ld, FUN_IE=%ld, FUN_PU=%ld)",
                 mux_gpios[i], val,
                 (val >> 12) & 0x7,   /* MCU_SEL bits [14:12] */
                 (val >> 9) & 0x1,    /* FUN_IE bit [9] */
                 (val >> 8) & 0x1);   /* FUN_PU bit [8] */
    }
    /* GPIO self-test: briefly drive LOW, read back, restore to input */
    ESP_LOGI(TAG, "=== GPIO self-test ===");
    static const gpio_num_t test_gpios[] = {
        GPIO_NUM_8, GPIO_NUM_10, GPIO_NUM_11, GPIO_NUM_12, GPIO_NUM_13
    };
    for (int i = 0; i < 5; i++) {
        gpio_set_direction(test_gpios[i], GPIO_MODE_INPUT_OUTPUT);
        gpio_set_level(test_gpios[i], 0);
        esp_rom_delay_us(10);
        int level_low = gpio_get_level(test_gpios[i]);

        gpio_set_level(test_gpios[i], 1);
        esp_rom_delay_us(10);
        int level_high = gpio_get_level(test_gpios[i]);

        /* Restore to input with pull-up */
        gpio_config_t cfg = {
            .pin_bit_mask = 1ULL << test_gpios[i],
            .mode = GPIO_MODE_INPUT,
            .pull_up_en = GPIO_PULLUP_ENABLE,
            .pull_down_en = GPIO_PULLDOWN_DISABLE,
            .intr_type = GPIO_INTR_DISABLE,
        };
        gpio_config(&cfg);
        esp_rom_delay_us(100);
        int level_pullup = gpio_get_level(test_gpios[i]);

        ESP_LOGI(TAG, "GPIO%d: drive_low=%d, drive_high=%d, pullup=%d %s",
                 test_gpios[i], level_low, level_high, level_pullup,
                 (level_low == 0 && level_high == 1 && level_pullup == 1) ? "OK" : "FAIL");
    }
    ESP_LOGI(TAG, "=== End self-test ===");

    ESP_LOGI(TAG, "=== End GPIO diagnostic ===");

    /* Start scanning task */
    BaseType_t ret = xTaskCreate(keys_scan_task, "keys_scan", 2048, NULL, 5, NULL);
    if (ret != pdPASS) {
        ESP_LOGE(TAG, "Failed to create key scan task");
        return ESP_FAIL;
    }

    ESP_LOGI(TAG, "Key scanning initialized");
    return ESP_OK;
}

esp_err_t keys_register_callback(key_event_cb_t cb)
{
    if (s_cb_count >= MAX_CALLBACKS) {
        return ESP_ERR_NO_MEM;
    }
    s_callbacks[s_cb_count++] = cb;
    return ESP_OK;
}
