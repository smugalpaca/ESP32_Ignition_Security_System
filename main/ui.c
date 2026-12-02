// ===== ui.c: PIN screen, menu, change PIN, appearance, diagnostics =====
#include <string.h>
#include "nvs.h"
#include "esp_lvgl_port.h"
#include "app.h"

typedef enum
{
    SCR_PIN,
    SCR_MENU,
    SCR_NEW_PIN,
    SCR_CONFIRM_PIN,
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

static const char * const pin_cancel_map[] = {
    "1", "2", "3", "\n",
    "4", "5", "6", "\n",
    "7", "8", "9", "\n",
    LV_SYMBOL_BACKSPACE, "0", LV_SYMBOL_OK, "\n",
    "Cancel", ""
};

static const char * const menu_map[] = {
    "Arm starter", "\n",
    "Change PIN", "\n",
    "Appearance", "\n",
    "Diagnostics", "\n",
    "Lock", ""
};

static const char * const look_map[] = {
    "Dark", "Light", "\n",
    "Back", ""
};

static const char * const back_map[] = {
    "Back", ""
};

// ===== State =====
static lv_group_t *grp;
static lv_obj_t *status_lbl;
static lv_obj_t *pin_ta;
static lv_obj_t *diag_lbl;
static lv_timer_t *diag_timer;
static scr_t cur_scr;
static uint32_t last_pressed = LV_BUTTONMATRIX_BUTTON_NONE;
static const char *pending_msg;
static char new_pin[17];
static bool dark_mode = true;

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

// ===== Theme =====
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

static void save_theme(void)
{
    nvs_handle_t h;

    if (nvs_open("ui", NVS_READWRITE, &h) == ESP_OK)
    {
        nvs_set_u8(h, "dark", dark_mode ? 1 : 0);
        nvs_commit(h);
        nvs_close(h);
    }
}

static void load_theme(void)
{
    nvs_handle_t h;
    uint8_t v = 1;

    if (nvs_open("ui", NVS_READONLY, &h) == ESP_OK)
    {
        nvs_get_u8(h, "dark", &v);
        nvs_close(h);
    }

    dark_mode = (v != 0);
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

// ===== Keypad (PIN entry, new PIN, confirm PIN) =====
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
        ui_goto(SCR_MENU);
        return;
    }

    if (strcmp(txt, LV_SYMBOL_OK) != 0)
    {
        lv_textarea_add_text(pin_ta, txt);
        return;
    }

    // OK pressed
    char entry[17];

    strlcpy(entry, lv_textarea_get_text(pin_ta), sizeof(entry));
    lv_textarea_set_text(pin_ta, "");

    if (cur_scr == SCR_PIN)
    {
        if (entry[0] != '\0')
        {
            lv_label_set_text(status_lbl, "Checking...");
            send_req(REQ_CHECK_PIN, entry);
        }
    }
    else if (cur_scr == SCR_NEW_PIN)
    {
        if (strlen(entry) < 4)
        {
            lv_label_set_text(status_lbl, "Use at least 4 digits");
        }
        else
        {
            strlcpy(new_pin, entry, sizeof(new_pin));
            ui_goto(SCR_CONFIRM_PIN);
        }
    }
    else if (cur_scr == SCR_CONFIRM_PIN)
    {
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
    }

    memset(entry, 0, sizeof(entry));
}

static void build_keypad(const char *title, bool can_cancel)
{
    lv_obj_t *scr = new_screen(title);

    pin_ta = lv_textarea_create(scr);
    lv_textarea_set_password_mode(pin_ta, true);
    lv_textarea_set_one_line(pin_ta, true);
    lv_textarea_set_max_length(pin_ta, 16);
    lv_obj_set_width(pin_ta, 200);
    lv_obj_align(pin_ta, LV_ALIGN_TOP_MID, 0, 30);

    if (can_cancel)
    {
        add_buttons(scr, pin_cancel_map, keypad_cb, 300, 232);
    }
    else
    {
        add_buttons(scr, pin_map, keypad_cb, 300, 220);
    }

    show(scr);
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

    add_buttons(scr, menu_map, menu_cb, 400, 270);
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

    dark_mode = (strcmp(txt, "Dark") == 0);
    apply_theme();
    save_theme();

    // Rebuild so the new theme shows right away
    ui_goto(SCR_LOOK);
}

static void build_look(void)
{
    lv_obj_t *scr = new_screen(dark_mode ? "Appearance: Dark" : "Appearance: Light");

    add_buttons(scr, look_map, look_cb, 300, 160);
    show(scr);
}

// ===== Diagnostics =====
static void diag_update_cb(lv_timer_t *t)
{
    lv_label_set_text_fmt(diag_lbl,
                          "Engine: %d rpm\nStarter: %s",
                          engine_rpm(),
                          start_is_armed() ? "ARMED" : "not armed");
}

static void back_cb(lv_event_t *e)
{
    ui_goto(SCR_MENU);
}

static void build_diag(void)
{
    lv_obj_t *scr = new_screen("Diagnostics");

    diag_lbl = lv_label_create(scr);
    lv_obj_align(diag_lbl, LV_ALIGN_CENTER, 0, -30);

    add_buttons(scr, back_map, back_cb, 200, 60);
    show(scr);

    diag_timer = lv_timer_create(diag_update_cb, 250, NULL);
    diag_update_cb(diag_timer);
}

// ===== Navigation (runs after the current event finishes) =====
static void goto_cb(void *arg)
{
    scr_t s = (scr_t)(uintptr_t)arg;

    // Clean up anything tied to the old screen
    if (diag_timer != NULL)
    {
        lv_timer_delete(diag_timer);
        diag_timer = NULL;
    }

    pin_ta = NULL;
    diag_lbl = NULL;
    cur_scr = s;

    switch (s)
    {
        case SCR_PIN:
            build_keypad("Enter PIN", false);
            break;

        case SCR_MENU:
            build_menu();
            break;

        case SCR_NEW_PIN:
            build_keypad("Enter new PIN", true);
            break;

        case SCR_CONFIRM_PIN:
            build_keypad("Enter new PIN again", true);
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
    load_theme();

    lvgl_port_lock(0);
    apply_theme();
    goto_cb((void *)(uintptr_t)SCR_PIN);
    lvgl_port_unlock();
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

    if (ok)
    {
        ui_goto(SCR_MENU);
    }
    else
    {
        lv_label_set_text(status_lbl, "Wrong PIN");
    }

    lvgl_port_unlock();
}
