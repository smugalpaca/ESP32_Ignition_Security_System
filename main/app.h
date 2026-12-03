#pragma once

#include <stdbool.h>
#include <time.h>
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "lvgl.h"

// ===== Bench or car =====
// 0 = bench: no DS3231 (set the clock from the screen after every reset),
//            tach input ignored (no jumper needed on GPIO 34), touch logging on
// 1 = car:   DS3231 keeps the time, tach input on, touch logging off
#define IN_CAR          0

// Local time zone for showing/setting the clock (US Eastern with DST)
#define LOCAL_TZ        "EST5EDT,M3.2.0,M11.1.0"

// ===== Pin map =====

// Screen: ST7796S on SPI3 (VSPI)
#define LCD_SCK         18
#define LCD_MOSI        23
#define LCD_CS          5
#define LCD_DC          17
#define LCD_RST         4

// Touch: XPT2046 on the screen's SPI bus (T_CLK=18, T_DIN=23, T_IRQ unused)
#define TOUCH_MISO      19   // T_DO
#define TOUCH_CS        22   // T_CS

// ANO encoder: COMA and COMB go to GND
#define ANO_ENCA        33
#define ANO_ENCB        32
#define ANO_CENTER      27   // SW1
#define ANO_DOWN        26   // SW2
#define ANO_RIGHT       25   // SW3
#define ANO_UP          14   // SW4
#define ANO_LEFT        13   // SW5

// Start system
#define CRANK_GPIO      16   // MOSFET gate -> crank relay
#define START_BTN_GPIO  21   // start button to GND
#define TACH_GPIO       34   // PC817 output, external 10k pull-up to 3.3 V

// DS3231 clock (car only). SCL on GPIO 0 is safe: only the ESP32 drives it.
#define RTC_SDA         15
#define RTC_SCL         0

// ===== Requests from the screen to the start-control task =====
typedef enum
{
    REQ_CHECK_PIN,
    REQ_CHECK_CODE,
    REQ_SET_PIN,
    REQ_ARM,
    REQ_DISARM,
} req_type_t;

typedef struct
{
    req_type_t type;
    char pin[17];   // PIN or 6-digit code
} ui_req_t;

extern QueueHandle_t req_q;

// display.c
void display_init(void);

// ano.c
lv_group_t *ano_init(void);

// pin_auth.c
void pin_set(const char *pin);
bool pin_exists(void);
bool pin_check(const char *pin);
int pin_length(void);
void auth_wait_if_locked(void);
void auth_add_fail(void);
void auth_clear_fails(void);

// clock.c
void clock_init(void);
bool clock_valid(void);
void clock_set(time_t t);

// totp.c
bool totp_enabled(void);
bool totp_check(const char *code);
void totp_new_pending(void);
const char *totp_pending_uri(void);
bool totp_confirm_pending(const char *code);
void totp_disable(void);

// ui.c (ui_status / ui_pin_result / ui_code_result are safe to call from any task)
void ui_init(lv_group_t *grp);
void ui_status(const char *msg);
void ui_pin_result(bool ok);
void ui_code_result(bool ok);
bool ui_asleep(void);
void ui_wake(void);

// start_ctrl.c
void start_ctrl_init(void);
void start_ctrl_task(void *arg);
bool start_is_armed(void);
int engine_rpm(void);
