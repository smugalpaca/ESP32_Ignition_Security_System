// ===== pin_auth.c: salted PIN hash + lockout, stored in NVS =====
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs.h"
#include "esp_random.h"
#include "psa/crypto.h"
#include "app.h"

#define PIN_NS      "pinlock"
#define SALT_LEN    16
#define HASH_LEN    32
#define PIN_MAX     16
#define MAX_TRIES   5

// ===== Hash salt + PIN =====
static void hash_pin(const uint8_t *salt, const char *pin, uint8_t *out)
{
    uint8_t buf[SALT_LEN + PIN_MAX];
    size_t pin_len = strnlen(pin, PIN_MAX);
    size_t out_len = 0;

    memcpy(buf, salt, SALT_LEN);
    memcpy(buf + SALT_LEN, pin, pin_len);

    psa_hash_compute(PSA_ALG_SHA_256, buf, SALT_LEN + pin_len, out, HASH_LEN, &out_len);
    memset(buf, 0, sizeof(buf));
}

// ===== Fail counter (in NVS, so cycling the key doesn't reset it) =====
static uint8_t fails_get(void)
{
    nvs_handle_t h;
    uint8_t fails = 0;

    if (nvs_open(PIN_NS, NVS_READONLY, &h) == ESP_OK)
    {
        nvs_get_u8(h, "fails", &fails);
        nvs_close(h);
    }

    return fails;
}

static void fails_put(uint8_t fails)
{
    nvs_handle_t h;

    if (nvs_open(PIN_NS, NVS_READWRITE, &h) == ESP_OK)
    {
        nvs_set_u8(h, "fails", fails);
        nvs_commit(h);
        nvs_close(h);
    }
}

void auth_add_fail(void)
{
    uint8_t fails = fails_get();

    if (fails < 255)
    {
        fails_put(fails + 1);
    }
}

void auth_clear_fails(void)
{
    fails_put(0);
}

// Locked out: every attempt (PIN or code) waits 30 s first
void auth_wait_if_locked(void)
{
    if (fails_get() >= MAX_TRIES)
    {
        ui_status("Locked out - wait 30 s");
        vTaskDelay(pdMS_TO_TICKS(30000));
    }
}

// ===== Set PIN =====
void pin_set(const char *pin)
{
    uint8_t salt[SALT_LEN];
    uint8_t hash[HASH_LEN];
    nvs_handle_t h;

    esp_fill_random(salt, SALT_LEN);
    hash_pin(salt, pin, hash);

    if (nvs_open(PIN_NS, NVS_READWRITE, &h) != ESP_OK)
    {
        return;
    }

    nvs_set_blob(h, "salt", salt, SALT_LEN);
    nvs_set_blob(h, "hash", hash, HASH_LEN);
    nvs_set_u8(h, "len", (uint8_t)strnlen(pin, PIN_MAX));
    nvs_set_u8(h, "fails", 0);
    nvs_commit(h);
    nvs_close(h);
}

// ===== Is a PIN stored? =====
bool pin_exists(void)
{
    nvs_handle_t h;
    size_t len = 0;
    bool found = false;

    if (nvs_open(PIN_NS, NVS_READONLY, &h) == ESP_OK)
    {
        found = (nvs_get_blob(h, "hash", NULL, &len) == ESP_OK);
        nvs_close(h);
    }

    return found;
}

// ===== Stored PIN length (0 = unknown, e.g. PIN set by older firmware) =====
int pin_length(void)
{
    nvs_handle_t h;
    uint8_t len = 0;

    if (nvs_open(PIN_NS, NVS_READONLY, &h) == ESP_OK)
    {
        nvs_get_u8(h, "len", &len);
        nvs_close(h);
    }

    return len;
}

// ===== Check PIN =====
// A wrong PIN counts as a fail. A right one does NOT clear the count:
// the caller clears it once login is complete (after the 2FA code, if it's on).
bool pin_check(const char *pin)
{
    uint8_t salt[SALT_LEN];
    uint8_t stored[HASH_LEN];
    uint8_t test[HASH_LEN];
    size_t len;
    uint8_t diff = 0;
    nvs_handle_t h;

    auth_wait_if_locked();

    if (nvs_open(PIN_NS, NVS_READONLY, &h) != ESP_OK)
    {
        return false;
    }

    len = SALT_LEN;
    nvs_get_blob(h, "salt", salt, &len);
    len = HASH_LEN;
    nvs_get_blob(h, "hash", stored, &len);
    nvs_close(h);

    hash_pin(salt, pin, test);

    // Constant-time compare
    for (int i = 0; i < HASH_LEN; i++)
    {
        diff |= stored[i] ^ test[i];
    }

    if (diff != 0)
    {
        auth_add_fail();
    }

    return diff == 0;
}
