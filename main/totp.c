// ===== totp.c: authenticator-app codes (RFC 6238: SHA-1, 6 digits, 30 s) =====
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "nvs.h"
#include "esp_random.h"
#include "psa/crypto.h"
#include "app.h"

#define TOTP_NS       "totp"
#define SECRET_LEN    20      // 160-bit secret, the usual size
#define STEP_S        30
#define WINDOW        1       // also accept the code just before/after (clock drift)

static uint8_t pending[SECRET_LEN];
static char pending_uri[128];
static int64_t last_step;     // stops the same code being used twice

// ===== One code for one time step (HMAC-SHA1, dynamic truncation) =====
static int32_t hotp(const uint8_t *key, int64_t counter)
{
    uint8_t msg[8];
    uint8_t mac[20];
    size_t mac_len = 0;
    psa_key_id_t id;
    psa_key_attributes_t attr = PSA_KEY_ATTRIBUTES_INIT;

    // Counter as 8 bytes, big-endian
    for (int i = 7; i >= 0; i--)
    {
        msg[i] = (uint8_t)(counter & 0xFF);
        counter >>= 8;
    }

    psa_set_key_type(&attr, PSA_KEY_TYPE_HMAC);
    psa_set_key_algorithm(&attr, PSA_ALG_HMAC(PSA_ALG_SHA_1));
    psa_set_key_usage_flags(&attr, PSA_KEY_USAGE_SIGN_MESSAGE);

    if (psa_import_key(&attr, key, SECRET_LEN, &id) != PSA_SUCCESS)
    {
        return -1;
    }

    psa_status_t st = psa_mac_compute(id, PSA_ALG_HMAC(PSA_ALG_SHA_1), msg, sizeof(msg), mac, sizeof(mac), &mac_len);
    psa_destroy_key(id);

    if (st != PSA_SUCCESS)
    {
        return -1;
    }

    int off = mac[19] & 0x0F;
    uint32_t bin = ((uint32_t)(mac[off] & 0x7F) << 24) |
                   ((uint32_t)mac[off + 1] << 16) |
                   ((uint32_t)mac[off + 2] << 8) |
                   (uint32_t)mac[off + 3];

    return (int32_t)(bin % 1000000);
}

// ===== Does the code match the current time (+/- WINDOW steps)? =====
static bool code_matches(const uint8_t *key, const char *code)
{
    if (strlen(code) != 6 || !clock_valid())
    {
        return false;
    }

    int32_t want = (int32_t)strtol(code, NULL, 10);
    int64_t step = (int64_t)time(NULL) / STEP_S;

    for (int d = -WINDOW; d <= WINDOW; d++)
    {
        // Already used
        if (step + d <= last_step)
        {
            continue;
        }

        if (hotp(key, step + d) == want)
        {
            last_step = step + d;

            // Phone and clock are a step apart: pull the clock toward the phone
            if (d != 0)
            {
                clock_set(time(NULL) + d * STEP_S);
            }

            return true;
        }
    }

    return false;
}

// ===== Saved secret =====
static bool load_secret(uint8_t *key)
{
    nvs_handle_t h;
    size_t len = SECRET_LEN;
    bool ok = false;

    if (nvs_open(TOTP_NS, NVS_READONLY, &h) == ESP_OK)
    {
        ok = (nvs_get_blob(h, "secret", key, &len) == ESP_OK) && (len == SECRET_LEN);
        nvs_close(h);
    }

    return ok;
}

bool totp_enabled(void)
{
    uint8_t key[SECRET_LEN];
    bool ok = load_secret(key);

    memset(key, 0, sizeof(key));
    return ok;
}

bool totp_check(const char *code)
{
    uint8_t key[SECRET_LEN];
    bool ok = load_secret(key) && code_matches(key, code);

    memset(key, 0, sizeof(key));
    return ok;
}

void totp_disable(void)
{
    nvs_handle_t h;

    if (nvs_open(TOTP_NS, NVS_READWRITE, &h) == ESP_OK)
    {
        nvs_erase_key(h, "secret");
        nvs_commit(h);
        nvs_close(h);
    }
}

// ===== Pairing a phone: new secret -> QR code -> confirm with a code =====
static void base32(const uint8_t *in, int len, char *out)
{
    const char *abc = "ABCDEFGHIJKLMNOPQRSTUVWXYZ234567";
    uint32_t buf = 0;
    int bits = 0;
    int n = 0;

    for (int i = 0; i < len; i++)
    {
        buf = (buf << 8) | in[i];
        bits += 8;

        while (bits >= 5)
        {
            out[n++] = abc[(buf >> (bits - 5)) & 31];
            bits -= 5;
        }
    }

    if (bits > 0)
    {
        out[n++] = abc[(buf << (5 - bits)) & 31];
    }

    out[n] = '\0';
}

void totp_new_pending(void)
{
    char b32[40];

    esp_fill_random(pending, SECRET_LEN);
    base32(pending, SECRET_LEN, b32);

    snprintf(pending_uri, sizeof(pending_uri),
             "otpauth://totp/Camaro:IROC-Z?secret=%s&issuer=Camaro", b32);

    memset(b32, 0, sizeof(b32));
}

const char *totp_pending_uri(void)
{
    return pending_uri;
}

// Only save the new secret once the phone proves it has it
bool totp_confirm_pending(const char *code)
{
    nvs_handle_t h;

    if (!code_matches(pending, code))
    {
        return false;
    }

    if (nvs_open(TOTP_NS, NVS_READWRITE, &h) == ESP_OK)
    {
        nvs_set_blob(h, "secret", pending, SECRET_LEN);
        nvs_commit(h);
        nvs_close(h);
    }

    memset(pending, 0, sizeof(pending));
    memset(pending_uri, 0, sizeof(pending_uri));
    return true;
}
