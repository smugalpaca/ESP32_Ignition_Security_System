#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs_flash.h"
#include "app.h"

void app_main(void)
{
    // ===== NVS (holds the PIN) =====
    esp_err_t err = nvs_flash_init();

    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND)
    {
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(err);

    // ===== Hardware =====
    clock_init();                   // time zone + DS3231 (car only)
    start_ctrl_init();              // crank output driven low first
    display_init();
    lv_group_t *grp = ano_init();

    // ===== UI + control task =====
    ui_init(grp);
    xTaskCreate(start_ctrl_task, "start_ctrl", 4096, NULL, 5, NULL);
}
