// ===== ano.c: ANO wheel (PCNT) + center button as an LVGL encoder =====
#include "driver/pulse_cnt.h"
#include "driver/gpio.h"
#include "esp_lvgl_port.h"
#include "app.h"

#define COUNTS_PER_DETENT   2       // set to how much "count=" changes per click
#define PCNT_LIMIT          30000

static pcnt_unit_handle_t pcnt;
static int last_count;
static lv_group_t *ano_grp;
static bool wake_press;   // true until the press that woke the screen is let go

// ===== LVGL read callback (LVGL polls this every ~30 ms) =====
static void ano_read_cb(lv_indev_t *indev, lv_indev_data_t *data)
{
    int count = 0;

    pcnt_unit_get_count(pcnt, &count);

    // A touch (or a long center press) can drop the keys out of edit mode,
    // which makes the wheel do nothing; put it straight back
    if (ano_grp != NULL && !lv_group_get_editing(ano_grp))
    {
        lv_group_set_editing(ano_grp, true);
    }

    int steps = (count - last_count) / COUNTS_PER_DETENT;
    last_count += steps * COUNTS_PER_DETENT;

    // Keep the counter away from its limits, keep the leftover partial step
    if (count > PCNT_LIMIT / 2 || count < -PCNT_LIMIT / 2)
    {
        pcnt_unit_clear_count(pcnt);
        last_count -= count;
    }

    bool center = (gpio_get_level(ANO_CENTER) == 0);

    // ===== Asleep: only a center press does anything (it wakes the screen) =====
    if (ui_asleep())
    {
        if (center)
        {
            ui_wake();
            wake_press = true;
        }

        steps = 0;
    }

    // Don't let the wake press also press a key
    if (wake_press)
    {
        if (!center)
        {
            wake_press = false;
        }

        center = false;
    }

    data->enc_diff = (int16_t)steps;

    if (center)
    {
        data->state = LV_INDEV_STATE_PRESSED;
    }
    else
    {
        data->state = LV_INDEV_STATE_RELEASED;
    }
}

// ===== Direction buttons -> LVGL arrow keys (keypad input) =====
static void ano_keys_read_cb(lv_indev_t *indev, lv_indev_data_t *data)
{
    static uint32_t last_key = LV_KEY_RIGHT;

    // Arrows do nothing while the screen is asleep
    if (ui_asleep())
    {
        data->key = last_key;
        data->state = LV_INDEV_STATE_RELEASED;
        return;
    }

    data->state = LV_INDEV_STATE_PRESSED;

    if (gpio_get_level(ANO_UP) == 0)
    {
        last_key = LV_KEY_UP;
    }
    else if (gpio_get_level(ANO_DOWN) == 0)
    {
        last_key = LV_KEY_DOWN;
    }
    else if (gpio_get_level(ANO_LEFT) == 0)
    {
        last_key = LV_KEY_LEFT;
    }
    else if (gpio_get_level(ANO_RIGHT) == 0)
    {
        last_key = LV_KEY_RIGHT;
    }
    else
    {
        data->state = LV_INDEV_STATE_RELEASED;
    }

    data->key = last_key;
}

lv_group_t *ano_init(void)
{
    // ===== Buttons: inputs with pull-ups (only center is used for now) =====
    gpio_config_t btns = {
        .pin_bit_mask = (1ULL << ANO_CENTER) |
                        (1ULL << ANO_DOWN) |
                        (1ULL << ANO_RIGHT) |
                        (1ULL << ANO_UP) |
                        (1ULL << ANO_LEFT),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    gpio_config(&btns);

    // ===== Wheel: PCNT in quadrature mode =====
    pcnt_unit_config_t unit_cfg = {
        .low_limit = -PCNT_LIMIT,
        .high_limit = PCNT_LIMIT,
    };
    ESP_ERROR_CHECK(pcnt_new_unit(&unit_cfg, &pcnt));

    pcnt_glitch_filter_config_t filt = {
        .max_glitch_ns = 1000,
    };
    ESP_ERROR_CHECK(pcnt_unit_set_glitch_filter(pcnt, &filt));

    pcnt_chan_config_t a_cfg = {
        .edge_gpio_num = ANO_ENCA,
        .level_gpio_num = ANO_ENCB,
    };
    pcnt_chan_config_t b_cfg = {
        .edge_gpio_num = ANO_ENCB,
        .level_gpio_num = ANO_ENCA,
    };
    pcnt_channel_handle_t ch_a;
    pcnt_channel_handle_t ch_b;
    ESP_ERROR_CHECK(pcnt_new_channel(pcnt, &a_cfg, &ch_a));
    ESP_ERROR_CHECK(pcnt_new_channel(pcnt, &b_cfg, &ch_b));

    // Wheel turns the wrong way? swap ANO_ENCA / ANO_ENCB in app.h
    pcnt_channel_set_edge_action(ch_a, PCNT_CHANNEL_EDGE_ACTION_DECREASE, PCNT_CHANNEL_EDGE_ACTION_INCREASE);
    pcnt_channel_set_level_action(ch_a, PCNT_CHANNEL_LEVEL_ACTION_KEEP, PCNT_CHANNEL_LEVEL_ACTION_INVERSE);
    pcnt_channel_set_edge_action(ch_b, PCNT_CHANNEL_EDGE_ACTION_INCREASE, PCNT_CHANNEL_EDGE_ACTION_DECREASE);
    pcnt_channel_set_level_action(ch_b, PCNT_CHANNEL_LEVEL_ACTION_KEEP, PCNT_CHANNEL_LEVEL_ACTION_INVERSE);

    // Wheel contacts pull to GND, so A/B need pull-ups
    gpio_pullup_en(ANO_ENCA);
    gpio_pullup_en(ANO_ENCB);

    ESP_ERROR_CHECK(pcnt_unit_enable(pcnt));
    ESP_ERROR_CHECK(pcnt_unit_clear_count(pcnt));
    ESP_ERROR_CHECK(pcnt_unit_start(pcnt));

    // ===== LVGL encoder input + focus group =====
    lvgl_port_lock(0);

    lv_indev_t *indev = lv_indev_create();
    lv_indev_set_type(indev, LV_INDEV_TYPE_ENCODER);
    lv_indev_set_read_cb(indev, ano_read_cb);

    ano_grp = lv_group_create();
    lv_indev_set_group(indev, ano_grp);

    // Direction buttons share the same group
    lv_indev_t *keys = lv_indev_create();
    lv_indev_set_type(keys, LV_INDEV_TYPE_KEYPAD);
    lv_indev_set_read_cb(keys, ano_keys_read_cb);
    lv_indev_set_group(keys, ano_grp);

    lvgl_port_unlock();

    return ano_grp;
}
