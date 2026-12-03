// ===== clock.c: time of day for the 2FA codes =====
// Bench (IN_CAR 0): the ESP32's own clock, set from the screen, lost on every reset.
// Car   (IN_CAR 1): the DS3231 keeps UTC on its coin cell and is copied into the
//                   ESP32's clock at boot. Setting the clock writes both.
#include <stdint.h>
#include <stdlib.h>
#include <sys/time.h>
#include "app.h"

#if IN_CAR
#include "driver/i2c_master.h"
#endif

#define CLOCK_MIN_VALID   1767225600   // 2026-01-01 UTC: anything earlier = not set

#if IN_CAR

#define DS3231_ADDR       0x68
#define DS3231_REG_TIME   0x00
#define DS3231_REG_STATUS 0x0F
#define DS3231_OSF        0x80         // oscillator stopped: coin cell died, time is junk

static i2c_master_dev_handle_t rtc;

static uint8_t to_bcd(int v)
{
    return (uint8_t)(((v / 10) << 4) | (v % 10));
}

static int from_bcd(uint8_t b)
{
    return (b >> 4) * 10 + (b & 0x0F);
}

// Days since 1970-01-01 for a calendar date (UTC)
static int64_t days_from_civil(int y, int m, int d)
{
    y -= (m <= 2);

    int era = (y >= 0 ? y : y - 399) / 400;
    int yoe = y - era * 400;
    int doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    int doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;

    return era * 146097LL + doe - 719468;
}

// ===== Copy the DS3231's time into the ESP32 clock =====
static void rtc_load(void)
{
    uint8_t reg = DS3231_REG_STATUS;
    uint8_t status = 0;
    uint8_t t[7];

    // No clock found
    if (i2c_master_transmit_receive(rtc, &reg, 1, &status, 1, 100) != ESP_OK)
    {
        return;
    }

    // Coin cell died at some point: leave the clock "not set"
    if (status & DS3231_OSF)
    {
        return;
    }

    reg = DS3231_REG_TIME;

    if (i2c_master_transmit_receive(rtc, &reg, 1, t, sizeof(t), 100) != ESP_OK)
    {
        return;
    }

    int sec = from_bcd(t[0] & 0x7F);
    int min = from_bcd(t[1] & 0x7F);
    int hour = from_bcd(t[2] & 0x3F);   // stored in 24-hour mode
    int day = from_bcd(t[4] & 0x3F);
    int month = from_bcd(t[5] & 0x1F);
    int year = 2000 + from_bcd(t[6]);

    struct timeval tv = {
        .tv_sec = days_from_civil(year, month, day) * 86400 + hour * 3600 + min * 60 + sec,
    };

    settimeofday(&tv, NULL);
}

#endif

// ===== Setup =====
void clock_init(void)
{
    setenv("TZ", LOCAL_TZ, 1);
    tzset();

#if IN_CAR
    i2c_master_bus_config_t bus_cfg = {
        .i2c_port = I2C_NUM_0,
        .sda_io_num = RTC_SDA,
        .scl_io_num = RTC_SCL,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };
    i2c_master_bus_handle_t bus;
    ESP_ERROR_CHECK(i2c_new_master_bus(&bus_cfg, &bus));

    i2c_device_config_t dev_cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = DS3231_ADDR,
        .scl_speed_hz = 100000,
    };
    ESP_ERROR_CHECK(i2c_master_bus_add_device(bus, &dev_cfg, &rtc));

    rtc_load();
#endif
}

// ===== Has the clock been set? =====
bool clock_valid(void)
{
    return time(NULL) >= CLOCK_MIN_VALID;
}

// ===== Set the clock (t = UTC seconds) =====
void clock_set(time_t t)
{
    struct timeval tv = {
        .tv_sec = t,
    };

    settimeofday(&tv, NULL);

#if IN_CAR
    struct tm u;

    gmtime_r(&t, &u);

    uint8_t buf[8] = {
        DS3231_REG_TIME,
        to_bcd(u.tm_sec),
        to_bcd(u.tm_min),
        to_bcd(u.tm_hour),
        (uint8_t)(u.tm_wday + 1),
        to_bcd(u.tm_mday),
        to_bcd(u.tm_mon + 1),
        to_bcd(u.tm_year - 100),
    };
    i2c_master_transmit(rtc, buf, sizeof(buf), 100);

    // Clear "oscillator stopped" so the time counts as good from now on
    uint8_t clear_osf[2] = {
        DS3231_REG_STATUS,
        0x00,
    };
    i2c_master_transmit(rtc, clear_osf, sizeof(clear_osf), 100);
#endif
}
