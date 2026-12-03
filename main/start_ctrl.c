// ===== start_ctrl.c: PIN check, arming, crank relay, tach =====
#include <stdint.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/gpio.h"
#include "esp_timer.h"
#include "app.h"

#define ARM_TIMEOUT_MS        60000
#define CRANK_MAX_MS          5000
#define RUN_PERIOD_US         40000   // tach period < 40 ms = above ~375 rpm
#define TACH_PULSES_PER_REV   4       // V8 HEI: 4 sparks per crank turn

QueueHandle_t req_q;

static volatile int64_t armed_until;
static volatile int64_t tach_last_us;
static volatile int64_t tach_period_us = INT64_MAX;

// ===== Tach =====
#if IN_CAR
static void IRAM_ATTR tach_isr(void *arg)
{
    int64_t now = esp_timer_get_time();

    // Ignore ringing on the coil signal (<2 ms apart)
    if (now - tach_last_us < 2000)
    {
        return;
    }

    tach_period_us = now - tach_last_us;
    tach_last_us = now;
}
#endif

static bool engine_running(void)
{
    int64_t age = esp_timer_get_time() - tach_last_us;

    return (age < 200000) && (tach_period_us < RUN_PERIOD_US);
}

int engine_rpm(void)
{
    int64_t age = esp_timer_get_time() - tach_last_us;
    int64_t period = tach_period_us;

    // No pulses lately = stopped
    if (age > 200000 || period > 1000000)
    {
        return 0;
    }

    return (int)(60000000LL / (period * TACH_PULSES_PER_REV));
}

bool start_is_armed(void)
{
    return esp_timer_get_time() < armed_until;
}

// ===== GPIO setup =====
void start_ctrl_init(void)
{
    // Crank output: low before it becomes an output
    gpio_set_level(CRANK_GPIO, 0);

    gpio_config_t out = {
        .pin_bit_mask = 1ULL << CRANK_GPIO,
        .mode = GPIO_MODE_OUTPUT,
    };
    gpio_config(&out);

    gpio_config_t btn = {
        .pin_bit_mask = 1ULL << START_BTN_GPIO,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    gpio_config(&btn);

#if IN_CAR
    // Tach: on the bench this stays off, so the engine always reads "not running"
    gpio_config_t tach = {
        .pin_bit_mask = 1ULL << TACH_GPIO,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,   // GPIO34 has no pull-up, use external 10k
        .intr_type = GPIO_INTR_NEGEDGE,
    };
    gpio_config(&tach);

    gpio_install_isr_service(0);
    gpio_isr_handler_add(TACH_GPIO, tach_isr, NULL);
#endif

    req_q = xQueueCreate(4, sizeof(ui_req_t));

    // First boot: default PIN, change it right away
    if (!pin_exists())
    {
        pin_set("0000");
    }
}

// ===== Task =====
void start_ctrl_task(void *arg)
{
    ui_req_t req;
    bool was_armed = false;

    while (1)
    {
        // ===== Requests from the screen =====
        if (xQueueReceive(req_q, &req, pdMS_TO_TICKS(20)) == pdTRUE)
        {
            switch (req.type)
            {
                case REQ_CHECK_PIN:
                {
                    bool ok = pin_check(req.pin);

                    // With 2FA on, fails only clear once the code is right too
                    if (ok && !totp_enabled())
                    {
                        auth_clear_fails();
                    }

                    ui_pin_result(ok);
                    break;
                }

                case REQ_CHECK_CODE:
                {
                    auth_wait_if_locked();

                    bool ok = totp_check(req.pin);

                    if (ok)
                    {
                        auth_clear_fails();
                    }
                    else
                    {
                        auth_add_fail();
                    }

                    ui_code_result(ok);
                    break;
                }

                case REQ_SET_PIN:
                    pin_set(req.pin);
                    break;

                case REQ_ARM:
                    armed_until = esp_timer_get_time() + ARM_TIMEOUT_MS * 1000LL;
                    break;

                case REQ_DISARM:
                    armed_until = 0;
                    break;
            }

            memset(&req, 0, sizeof(req));
        }

        bool armed = start_is_armed();
        bool pressed = (gpio_get_level(START_BTN_GPIO) == 0);

        // Arm window ran out
        if (was_armed && !armed)
        {
            ui_status("Starter disarmed");
        }
        was_armed = armed;

        // ===== Crank only if armed, button held, engine not running =====
        if (armed && pressed && !engine_running())
        {
            int64_t crank_end = esp_timer_get_time() + CRANK_MAX_MS * 1000LL;

            gpio_set_level(CRANK_GPIO, 1);

            while (gpio_get_level(START_BTN_GPIO) == 0 &&
                   esp_timer_get_time() < crank_end &&
                   !engine_running())
            {
                vTaskDelay(pdMS_TO_TICKS(10));
            }

            gpio_set_level(CRANK_GPIO, 0);

            // One press = one crank
            while (gpio_get_level(START_BTN_GPIO) == 0)
            {
                vTaskDelay(pdMS_TO_TICKS(10));
            }
        }
    }
}
