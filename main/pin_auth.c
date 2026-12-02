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

// ===== Check PIN (fail count lives in NVS, so cycling the key doesn't reset it) =====
bool pin_check(const char *pin)
{
    uint8_t salt[SALT_LEN];
    uint8_t stored[HASH_LEN];
    uint8_t test[HASH_LEN];
    size_t len;
    uint8_t fails = 0;
    uint8_t diff = 0;
    nvs_handle_t h;

    if (nvs_open(PIN_NS, NVS_READWRITE, &h) != ESP_OK)
    {
        return false;
    }

    nvs_get_u8(h, "fails", &fails);

    // Locked out: every attempt waits 30 s first
    if (fails >= MAX_TRIES)
    {
        ui_status("Locked out - wait 30 s");
        vTaskDelay(pdMS_TO_TICKS(30000));
    }

    len = SALT_LEN;
    nvs_get_blob(h, "salt", salt, &len);
    len = HASH_LEN;
    nvs_get_blob(h, "hash", stored, &len);

    hash_pin(salt, pin, test);

    // Constant-time compare
    for (int i = 0; i < HASH_LEN; i++)
    {
        diff |= stored[i] ^ test[i];
    }

    if (diff == 0)
    {
        fails = 0;
    }
    else if (fails < 255)
    {
        fails++;
    }

    nvs_set_u8(h, "fails", fails);
    nvs_commit(h);
    nvs_close(h);

    return diff == 0;
}
