// ===== ui.c: PIN + 2FA login, menu, change PIN, clock, 2FA setup, appearance, diagnostics =====
#include <string.h>
#include "nvs.h"
#include "esp_lvgl_port.h"
#include "app.h"

#define SLEEP_IDLE_MS   60000   // logged out + no input this long = back to the black PIN screen

typedef enum
{
    SCR_PIN,
    SCR_CODE,          // 2FA code after the PIN
    SCR_MENU,
    SCR_NEW_PIN,
    SCR_CONFIRM_PIN,
    SCR_CLOCK,
    SCR_2FA,
    SCR_2FA_QR,
    SCR_2FA_VERIFY,
    SCR_LOOK,
    SCR_DIAG,
} scr_t;

// ===== Button maps =====
static const char * const pin_map[] = {
    "1", "2", "3", "\n",
    "4", "5", "6", "\n",
    "7", "8", "9", "\n",
    LV_SYMBOL_BACKSPACE, "0", LV_SYMBOL_OK, ""
};

// Same keypad without the OK key (PIN submits by itself)
static const char * const pin_nook_map[] = {
    "1", "2", "3", "\n",
    "4", "5", "6", "\n",
    "7", "8", "9", "\n",
    LV_SYMBOL_BACKSPACE, "0", ""
};

static const char * const pin_cancel_map[] = {
    "1", "2", "3", "\n",
    "4", "5", "6", "\n",
    "7", "8", "9", "\n",
    LV_SYMBOL_BACKSPACE, "0", LV_SYMBOL_OK, "\n",
    "Cancel", ""
};

static const char * const menu_map[] = {
    "Arm starter", "\n",
    "Change PIN", "Two-factor", "\n",
    "Set clock", "Appearance", "\n",
    "Diagnostics", "Lock", ""
};

static const char * const tfa_on_map[] = {
    "Re-pair phone", "Turn off", "\n",
    "Back", ""
};

static const char * const tfa_off_map[] = {
    "Set up", "\n",
    "Back", ""
};

static const char * const qr_map[] = {
    "Next", "Cancel", ""
};

static const char * const look_map[] = {
    "Dark", "Light", "\n",
    "Show OK key", "Hide OK key", "\n",
    "Back", ""
};

static const char * const back_map[] = {
    "Back", ""
};

// ===== State =====
static lv_group_t *grp;
static lv_obj_t *status_lbl;
static lv_obj_t *pin_ta;
static lv_obj_t *info_lbl;        // live text on the clock and diagnostics screens
static lv_timer_t *info_timer;
static scr_t cur_scr;
static uint32_t last_pressed = LV_BUTTONMATRIX_BUTTON_NONE;
static const char *pending_msg;
static char new_pin[17];
static bool dark_mode = true;
static bool hide_ok;
static int submit_len;            // keypad submits by itself at this many digits (0 = OK key only)
static bool logged_in;
static lv_obj_t *sleep_cover;
static bool asleep;

static void ui_goto(scr_t s);

// ===== Send a request to the start-control task =====
static void send_req(req_type_t type, const char *pin)
{
    ui_req_t r = {
        .type = type,
    };

    if (pin != NULL)
    {
        strlcpy(r.pin, pin, sizeof(r.pin));
    }

    xQueueSend(req_q, &r, 0);
    memset(&r, 0, sizeof(r));
}

// ===== Clock text in local time =====
static void clock_text(char *buf, size_t len, const char *fmt)
{
    time_t now = time(NULL);
    struct tm t;

    if (!clock_valid())
    {
        strlcpy(buf, "not set", len);
        return;
    }

    localtime_r(&now, &t);
    strftime(buf, len, fmt, &t);
}

// "YYMMDDhhmmss" in local time -> UTC seconds
static bool parse_clock(const char *s, time_t *out)
{
    int v[6];

    if (strlen(s) != 12)
    {
        return false;
    }

    for (int i = 0; i < 6; i++)
    {
        v[i] = (s[i * 2] - '0') * 10 + (s[i * 2 + 1] - '0');
    }

    if (v[1] < 1 || v[1] > 12 || v[2] < 1 || v[2] > 31 || v[3] > 23 || v[4] > 59 || v[5] > 59)
    {
        return false;
    }

    struct tm t = {
        .tm_year = v[0] + 100,
        .tm_mon = v[1] - 1,
        .tm_mday = v[2],
        .tm_hour = v[3],
        .tm_min = v[4],
        .tm_sec = v[5],
        .tm_isdst = -1,   // let the time zone rules decide DST
    };

    *out = mktime(&t);
    return true;
}

// ===== Theme + saved settings =====
static void apply_theme(void)
{
    lv_display_t *disp = lv_display_get_default();
    lv_theme_t *th = lv_theme_default_init(disp,
                                           lv_palette_main(LV_PALETTE_BLUE),
                                           lv_palette_main(LV_PALETTE_RED),
                                           dark_mode,
                                           LV_FONT_DEFAULT);
    lv_display_set_theme(disp, th);
}

static void save_settings(void)
{
    nvs_handle_t h;

    if (nvs_open("ui", NVS_READWRITE, &h) == ESP_OK)
    {
        nvs_set_u8(h, "dark", dark_mode ? 1 : 0);
        nvs_set_u8(h, "hide_ok", hide_ok ? 1 : 0);
        nvs_commit(h);
        nvs_close(h);
    }
}

static void load_settings(void)
{
    nvs_handle_t h;
    uint8_t dark = 1;   // defaults if nothing is saved yet
    uint8_t hide = 0;

    if (nvs_open("ui", NVS_READONLY, &h) == ESP_OK)
    {
        nvs_get_u8(h, "dark", &dark);
        nvs_get_u8(h, "hide_ok", &hide);
        nvs_close(h);
    }

    dark_mode = (dark != 0);
    hide_ok = (hide != 0);
}

// ===== Sleep: black cover over everything =====
static void sleep_set(bool on)
{
    asleep = on;

    if (on)
    {
        lv_obj_remove_flag(sleep_cover, LV_OBJ_FLAG_HIDDEN);
    }
    else
    {
        lv_obj_add_flag(sleep_cover, LV_OBJ_FLAG_HIDDEN);
        lv_display_trigger_activity(NULL);   // restart the idle count
    }
}

// Logged out and idle: clear everything and go back to sleep
static void idle_cb(lv_timer_t *t)
{
    if (!logged_in && !asleep && lv_display_get_inactive_time(NULL) > SLEEP_IDLE_MS)
    {
        ui_goto(SCR_PIN);
    }
}

// ===== Touch + encoder share one selection =====
// Remember the key a touch pressed, and keep it selected after release,
// so the wheel carries on from the last key you touched
static void pressed_cb(lv_event_t *e)
{
    lv_obj_t *btnm = lv_event_get_target(e);

    last_pressed = lv_buttonmatrix_get_selected_button(btnm);
}

static void released_cb(lv_event_t *e)
{
    lv_obj_t *btnm = lv_event_get_target(e);

    if (last_pressed != LV_BUTTONMATRIX_BUTTON_NONE)
    {
        lv_buttonmatrix_set_selected_button(btnm, last_pressed);
    }

    lv_group_set_editing(grp, true);
}

static const char *clicked_text(lv_event_t *e)
{
    lv_obj_t *btnm = lv_event_get_target(e);
    uint32_t id = lv_buttonmatrix_get_selected_button(btnm);

    if (id == LV_BUTTONMATRIX_BUTTON_NONE)
    {
        return NULL;
    }

    return lv_buttonmatrix_get_button_text(btnm, id);
}

// ===== Screen helpers =====
static lv_obj_t *new_screen(const char *title)
{
    lv_obj_t *scr = lv_obj_create(NULL);

    status_lbl = lv_label_create(scr);

    if (pending_msg != NULL)
    {
        lv_label_set_text(status_lbl, pending_msg);
        pending_msg = NULL;
    }
    else
    {
        lv_label_set_text(status_lbl, title);
    }

    lv_obj_align(status_lbl, LV_ALIGN_TOP_MID, 0, 8);

    return scr;
}

static lv_obj_t *add_buttons(lv_obj_t *scr, const char * const *map, lv_event_cb_t cb, int32_t w, int32_t h)
{
    lv_obj_t *btnm = lv_buttonmatrix_create(scr);

    lv_buttonmatrix_set_map(btnm, map);
    lv_obj_set_size(btnm, w, h);
    lv_obj_align(btnm, LV_ALIGN_BOTTOM_MID, 0, -6);

    lv_obj_add_event_cb(btnm, cb, LV_EVENT_VALUE_CHANGED, NULL);
    lv_obj_add_event_cb(btnm, pressed_cb, LV_EVENT_PRESSED, NULL);
    lv_obj_add_event_cb(btnm, released_cb, LV_EVENT_RELEASED, NULL);

    // Start the wheel on the first key
    lv_buttonmatrix_set_selected_button(btnm, 0);

    // This screen's keys are the only thing the wheel and arrows control
    last_pressed = LV_BUTTONMATRIX_BUTTON_NONE;
    lv_group_remove_all_objs(grp);
    lv_group_add_obj(grp, btnm);
    lv_group_set_editing(grp, true);

    return btnm;
}

static void show(lv_obj_t *scr)
{
    lv_obj_t *old = lv_screen_active();

    lv_screen_load(scr);
    lv_obj_delete(old);
}

// ===== Keypad screens: PIN, 2FA code, new PIN, clock =====
static void keypad_submit(const char *entry)
{
    switch (cur_scr)
    {
        case SCR_PIN:
            if (entry[0] != '\0')
            {
                lv_label_set_text(status_lbl, "Checking...");
                send_req(REQ_CHECK_PIN, entry);
            }
            break;

        case SCR_CODE:
            lv_label_set_text(status_lbl, "Checking...");
            send_req(REQ_CHECK_CODE, entry);
            break;

        case SCR_NEW_PIN:
            if (strlen(entry) < 4)
            {
                lv_label_set_text(status_lbl, "Use at least 4 digits");
            }
            else
            {
                strlcpy(new_pin, entry, sizeof(new_pin));
                ui_goto(SCR_CONFIRM_PIN);
            }
            break;

        case SCR_CONFIRM_PIN:
            if (strcmp(entry, new_pin) == 0)
            {
                send_req(REQ_SET_PIN, new_pin);
                pending_msg = "PIN changed";
                ui_goto(SCR_MENU);
            }
            else
            {
                pending_msg = "PINs didn't match - enter new PIN";
                ui_goto(SCR_NEW_PIN);
            }

            memset(new_pin, 0, sizeof(new_pin));
            break;

        case SCR_CLOCK:
        {
            time_t t;

            if (!parse_clock(entry, &t))
            {
                lv_label_set_text(status_lbl, "Type YYMMDDhhmmss");
                break;
            }

            clock_set(t);
            pending_msg = "Clock set";

            // Mid-login (clock wasn't set yet): carry on to the code
            ui_goto(logged_in ? SCR_MENU : SCR_CODE);
            break;
        }

        case SCR_2FA_VERIFY:
            if (totp_confirm_pending(entry))
            {
                pending_msg = "Two-factor is on";
                ui_goto(SCR_MENU);
            }
            else
            {
                lv_label_set_text(status_lbl, "Wrong code - try the next one");
            }
            break;

        default:
            break;
    }
}

static void keypad_cb(lv_event_t *e)
{
    const char *txt = clicked_text(e);

    if (txt == NULL)
    {
        return;
    }

    if (strcmp(txt, LV_SYMBOL_BACKSPACE) == 0)
    {
        lv_textarea_delete_char(pin_ta);
        return;
    }

    if (strcmp(txt, "Cancel") == 0)
    {
        memset(new_pin, 0, sizeof(new_pin));

        if (!logged_in)
        {
            ui_goto(SCR_PIN);
        }
        else if (cur_scr == SCR_2FA_VERIFY)
        {
            ui_goto(SCR_2FA);
        }
        else
        {
            ui_goto(SCR_MENU);
        }
        return;
    }

    if (strcmp(txt, LV_SYMBOL_OK) != 0)
    {
        lv_textarea_add_text(pin_ta, txt);

        // Not long enough to submit by itself yet
        if (submit_len == 0 || (int)strlen(lv_textarea_get_text(pin_ta)) < submit_len)
        {
            return;
        }
    }

    // OK pressed (or enough digits typed)
    char entry[17];

    strlcpy(entry, lv_textarea_get_text(pin_ta), sizeof(entry));
    lv_textarea_set_text(pin_ta, "");
    keypad_submit(entry);
    memset(entry, 0, sizeof(entry));
}

static void build_keypad(const char *title, const char * const *map, int32_t h, bool hidden)
{
    lv_obj_t *scr = new_screen(title);

    pin_ta = lv_textarea_create(scr);
    lv_textarea_set_password_mode(pin_ta, hidden);
    lv_textarea_set_one_line(pin_ta, true);
    lv_textarea_set_max_length(pin_ta, submit_len > 0 ? submit_len : 16);
    lv_obj_set_width(pin_ta, 200);
    lv_obj_align(pin_ta, LV_ALIGN_TOP_MID, 0, 30);

    add_buttons(scr, map, keypad_cb, 300, h);
    show(scr);
}

// ===== Clock screen: keypad + the current time on the left =====
static void clock_update_cb(lv_timer_t *t)
{
    char buf[24];

    clock_text(buf, sizeof(buf), "%Y-%m-%d\n%H:%M:%S");
    lv_label_set_text_fmt(info_lbl, "Now:\n%s", buf);
}

static void build_clock(void)
{
    build_keypad("Local time: YYMMDDhhmmss", pin_map, 232, false);

    lv_textarea_set_max_length(pin_ta, 12);
    lv_textarea_set_placeholder_text(pin_ta, "YYMMDDhhmmss");

    info_lbl = lv_label_create(lv_screen_active());
    lv_obj_align(info_lbl, LV_ALIGN_LEFT_MID, 8, 20);

    info_timer = lv_timer_create(clock_update_cb, 500, NULL);
    clock_update_cb(info_timer);
}

// ===== Menu =====
static void menu_cb(lv_event_t *e)
{
    const char *txt = clicked_text(e);

    if (txt == NULL)
    {
        return;
    }

    if (strcmp(txt, "Arm starter") == 0)
    {
        send_req(REQ_ARM, NULL);
        lv_label_set_text(status_lbl, "Armed - hold START (60 s)");
    }
    else if (strcmp(txt, "Change PIN") == 0)
    {
        ui_goto(SCR_NEW_PIN);
    }
    else if (strcmp(txt, "Two-factor") == 0)
    {
        ui_goto(SCR_2FA);
    }
    else if (strcmp(txt, "Set clock") == 0)
    {
        ui_goto(SCR_CLOCK);
    }
    else if (strcmp(txt, "Appearance") == 0)
    {
        ui_goto(SCR_LOOK);
    }
    else if (strcmp(txt, "Diagnostics") == 0)
    {
        ui_goto(SCR_DIAG);
    }
    else if (strcmp(txt, "Lock") == 0)
    {
        send_req(REQ_DISARM, NULL);
        ui_goto(SCR_PIN);
    }
}

static void build_menu(void)
{
    lv_obj_t *scr = new_screen(start_is_armed() ? "Armed - hold START" : "Menu");

    add_buttons(scr, menu_map, menu_cb, 440, 270);
    show(scr);
}

// ===== Two-factor: on/off, pair a phone =====
static void tfa_cb(lv_event_t *e)
{
    const char *txt = clicked_text(e);

    if (txt == NULL)
    {
        return;
    }

    if (strcmp(txt, "Back") == 0)
    {
        ui_goto(SCR_MENU);
    }
    else if (strcmp(txt, "Turn off") == 0)
    {
        totp_disable();
        pending_msg = "Two-factor is off";
        ui_goto(SCR_2FA);
    }
    else if (!clock_valid())
    {
        // Codes depend on the time, so the clock comes first
        pending_msg = "Set the clock first";
        ui_goto(SCR_CLOCK);
    }
    else
    {
        totp_new_pending();
        ui_goto(SCR_2FA_QR);
    }
}

static void build_2fa(void)
{
    bool on = totp_enabled();
    lv_obj_t *scr = new_screen(on ? "Two-factor is on" : "Two-factor is off");

    add_buttons(scr, on ? tfa_on_map : tfa_off_map, tfa_cb, 300, 140);
    show(scr);
}

static void qr_cb(lv_event_t *e)
{
    const char *txt = clicked_text(e);

    if (txt == NULL)
    {
        return;
    }

    if (strcmp(txt, "Next") == 0)
    {
        ui_goto(SCR_2FA_VERIFY);
    }
    else
    {
        ui_goto(SCR_2FA);
    }
}

static void build_2fa_qr(void)
{
    const char *uri = totp_pending_uri();
    lv_obj_t *scr = new_screen("Scan with your authenticator app");
    lv_obj_t *qr = lv_qrcode_create(scr);

    lv_qrcode_set_size(qr, 200);
    lv_qrcode_set_dark_color(qr, lv_color_black());
    lv_qrcode_set_light_color(qr, lv_color_white());
    lv_qrcode_update(qr, uri, strlen(uri));

    // White border = the quiet zone scanners need (matters in dark mode)
    lv_obj_set_style_border_color(qr, lv_color_white(), 0);
    lv_obj_set_style_border_width(qr, 8, 0);
    lv_obj_align(qr, LV_ALIGN_TOP_MID, 0, 30);

    add_buttons(scr, qr_map, qr_cb, 300, 50);
    show(scr);
}

// ===== Appearance =====
static void look_cb(lv_event_t *e)
{
    const char *txt = clicked_text(e);

    if (txt == NULL)
    {
        return;
    }

    if (strcmp(txt, "Back") == 0)
    {
        ui_goto(SCR_MENU);
        return;
    }

    if (strcmp(txt, "Dark") == 0)
    {
        dark_mode = true;
        apply_theme();
    }
    else if (strcmp(txt, "Light") == 0)
    {
        dark_mode = false;
        apply_theme();
    }
    else if (strcmp(txt, "Show OK key") == 0)
    {
        hide_ok = false;
    }
    else if (strcmp(txt, "Hide OK key") == 0)
    {
        hide_ok = true;
    }

    save_settings();

    // Rebuild so the change shows right away
    ui_goto(SCR_LOOK);
}

static void build_look(void)
{
    lv_obj_t *scr = new_screen("");

    lv_label_set_text_fmt(status_lbl, "%s mode, OK key %s",
                          dark_mode ? "Dark" : "Light",
                          hide_ok ? "hidden" : "shown");

    add_buttons(scr, look_map, look_cb, 300, 220);
    show(scr);
}

// ===== Diagnostics =====
static void diag_update_cb(lv_timer_t *t)
{
    char clk[24];

    clock_text(clk, sizeof(clk), "%Y-%m-%d %H:%M:%S");
    lv_label_set_text_fmt(info_lbl,
                          "Engine: %d rpm\nStarter: %s\nClock: %s\nTwo-factor: %s\nMode: %s",
                          engine_rpm(),
                          start_is_armed() ? "ARMED" : "not armed",
                          clk,
                          totp_enabled() ? "on" : "off",
                          IN_CAR ? "car" : "bench");
}

static void back_cb(lv_event_t *e)
{
    ui_goto(SCR_MENU);
}

static void build_diag(void)
{
    lv_obj_t *scr = new_screen("Diagnostics");

    info_lbl = lv_label_create(scr);
    lv_obj_align(info_lbl, LV_ALIGN_CENTER, 0, -30);

    add_buttons(scr, back_map, back_cb, 200, 60);
    show(scr);

    info_timer = lv_timer_create(diag_update_cb, 250, NULL);
    diag_update_cb(info_timer);
}

// ===== Navigation (runs after the current event finishes) =====
static void goto_cb(void *arg)
{
    scr_t s = (scr_t)(uintptr_t)arg;

    // Clean up anything tied to the old screen
    if (info_timer != NULL)
    {
        lv_timer_delete(info_timer);
        info_timer = NULL;
    }

    pin_ta = NULL;
    info_lbl = NULL;
    submit_len = 0;
    cur_scr = s;

    if (s == SCR_PIN)
    {
        logged_in = false;
    }

    // PIN screen always starts asleep (black); every other screen is awake
    sleep_set(s == SCR_PIN);

    switch (s)
    {
        case SCR_PIN:
        {
            // OK key only hides if the PIN length is known (PIN set by this firmware)
            int len = pin_length();
            bool auto_submit = hide_ok && len > 0;

            submit_len = auto_submit ? len : 0;
            build_keypad("Enter PIN", auto_submit ? pin_nook_map : pin_map, 220, true);
            break;
        }

        case SCR_CODE:
            submit_len = 6;
            build_keypad("Enter the code from your phone", pin_cancel_map, 232, false);
            break;

        case SCR_MENU:
            build_menu();
            break;

        case SCR_NEW_PIN:
            build_keypad("Enter new PIN", pin_cancel_map, 232, true);
            break;

        case SCR_CONFIRM_PIN:
            build_keypad("Enter new PIN again", pin_cancel_map, 232, true);
            break;

        case SCR_CLOCK:
            build_clock();
            break;

        case SCR_2FA:
            build_2fa();
            break;

        case SCR_2FA_QR:
            build_2fa_qr();
            break;

        case SCR_2FA_VERIFY:
            submit_len = 6;
            build_keypad("Enter the code your phone shows", pin_cancel_map, 232, false);
            break;

        case SCR_LOOK:
            build_look();
            break;

        case SCR_DIAG:
            build_diag();
            break;
    }
}

static void ui_goto(scr_t s)
{
    lv_async_call(goto_cb, (void *)(uintptr_t)s);
}

// ===== Public =====
void ui_init(lv_group_t *g)
{
    grp = g;
    load_settings();

    lvgl_port_lock(0);
    apply_theme();

    // Black cover on the top layer, above every screen
    sleep_cover = lv_obj_create(lv_layer_top());
    lv_obj_remove_style_all(sleep_cover);
    lv_obj_set_size(sleep_cover, LV_PCT(100), LV_PCT(100));
    lv_obj_set_style_bg_color(sleep_cover, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(sleep_cover, LV_OPA_COVER, 0);

    lv_timer_create(idle_cb, 500, NULL);
    goto_cb((void *)(uintptr_t)SCR_PIN);
    lvgl_port_unlock();
}

// Both run in the LVGL task (input read callbacks), so no lock needed
bool ui_asleep(void)
{
    return asleep;
}

void ui_wake(void)
{
    sleep_set(false);
}

void ui_status(const char *msg)
{
    lvgl_port_lock(0);
    lv_label_set_text(status_lbl, msg);
    lvgl_port_unlock();
}

void ui_pin_result(bool ok)
{
    lvgl_port_lock(0);

    if (!ok)
    {
        lv_label_set_text(status_lbl, "Wrong PIN");
    }
    else if (!totp_enabled())
    {
        logged_in = true;
        ui_goto(SCR_MENU);
    }
    else if (!clock_valid())
    {
        // Only allowed before the code when the clock has never been set
        pending_msg = "Clock not set - type local time";
        ui_goto(SCR_CLOCK);
    }
    else
    {
        ui_goto(SCR_CODE);
    }

    lvgl_port_unlock();
}

void ui_code_result(bool ok)
{
    lvgl_port_lock(0);

    if (ok)
    {
        logged_in = true;
        ui_goto(SCR_MENU);
    }
    else
    {
        lv_label_set_text(status_lbl, "Wrong code");
    }

    lvgl_port_unlock();
}
