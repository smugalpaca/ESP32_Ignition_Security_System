// ===== pin_screen.c: PIN keypad, driven by the ANO wheel =====
#include <string.h>
#include "esp_lvgl_port.h"
#include "app.h"

// ===== Keypad map =====
static const char * const keymap[] = {
    "1", "2", "3", "\n",
    "4", "5", "6", "\n",
    "7", "8", "9", "\n",
    LV_SYMBOL_BACKSPACE, "0", LV_SYMBOL_OK, ""
};

static lv_obj_t *pin_ta;
static lv_obj_t *status_lbl;

// ===== Key press (runs inside LVGL, lock already held) =====
static void key_cb(lv_event_t *e)
{
    lv_obj_t *btnm = lv_event_get_target(e);
    uint32_t id = lv_buttonmatrix_get_selected_button(btnm);

    if (id == LV_BUTTONMATRIX_BUTTON_NONE)
    {
        return;
    }

    const char *txt = lv_buttonmatrix_get_button_text(btnm, id);

    if (strcmp(txt, LV_SYMBOL_BACKSPACE) == 0)
    {
        lv_textarea_delete_char(pin_ta);
    }
    else if (strcmp(txt, LV_SYMBOL_OK) == 0)
    {
        char pin[17];

        strlcpy(pin, lv_textarea_get_text(pin_ta), sizeof(pin));
        xQueueSend(pin_q, pin, 0);
        lv_textarea_set_text(pin_ta, "");
    }
    else
    {
        lv_textarea_add_text(pin_ta, txt);
    }
}

// ===== Build screen =====
void pin_screen_create(lv_group_t *grp)
{
    lvgl_port_lock(0);

    lv_obj_t *scr = lv_screen_active();

    status_lbl = lv_label_create(scr);
    lv_label_set_text(status_lbl, "Enter PIN");
    lv_obj_align(status_lbl, LV_ALIGN_TOP_MID, 0, 8);

    pin_ta = lv_textarea_create(scr);
    lv_textarea_set_password_mode(pin_ta, true);
    lv_textarea_set_one_line(pin_ta, true);
    lv_textarea_set_max_length(pin_ta, 16);
    lv_obj_set_width(pin_ta, 200);
    lv_obj_align(pin_ta, LV_ALIGN_TOP_MID, 0, 32);

    lv_obj_t *btnm = lv_buttonmatrix_create(scr);
    lv_buttonmatrix_set_map(btnm, keymap);
    lv_obj_set_size(btnm, 300, 220);
    lv_obj_align(btnm, LV_ALIGN_BOTTOM_MID, 0, -8);
    lv_obj_add_event_cb(btnm, key_cb, LV_EVENT_VALUE_CHANGED, NULL);

    // Wheel moves between keys right away, center press clicks
    lv_group_add_obj(grp, btnm);
    lv_group_set_editing(grp, true);

    lvgl_port_unlock();
}

// ===== Status line (safe to call from any task) =====
void pin_screen_status(const char *msg)
{
    lvgl_port_lock(0);
    lv_label_set_text(status_lbl, msg);
    lvgl_port_unlock();
}
