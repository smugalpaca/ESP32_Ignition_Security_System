// ===== display.c: ST7796S over SPI + LVGL, XPT2046 touch =====
#include "driver/spi_master.h"
#include "driver/gpio.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_st7796.h"
#include "esp_lvgl_port.h"
#include "esp_log.h"
#include "app.h"

#define LCD_HOST        SPI3_HOST             // VSPI
#define LCD_W           480
#define LCD_H           320
#define LCD_PCLK_HZ     (20 * 1000 * 1000)
#define BUF_LINES       40

// ===== Touch calibration (from your raw readings) =====
#define TOUCH_Z_MIN       80      // pressure to count as a touch (idle reads 0-6)
#define TOUCH_RAW_X_MIN   450     // raw x range seen across the panel
#define TOUCH_RAW_X_MAX   3830
#define TOUCH_RAW_Y_MIN   300     // raw y range seen across the panel
#define TOUCH_RAW_Y_MAX   3760
#define TOUCH_SWAP_XY     1       // dragging left/right moves the wrong axis? toggle
#define TOUCH_INVERT_X    1       // left/right reversed? toggle
#define TOUCH_INVERT_Y    1       // up/down reversed? toggle
#define TOUCH_LOG         (!IN_CAR)   // print every touch on the bench only
#define TOUCH_OFFSET_Y    -8


static spi_device_handle_t tp_spi;

// ===== XPT2046: one 12-bit reading =====
static uint16_t xpt_read(uint8_t cmd)
{
    uint8_t tx[3] = { cmd, 0, 0 };
    uint8_t rx[3] = { 0 };

    spi_transaction_t t = {
        .length = 24,
        .tx_buffer = tx,
        .rx_buffer = rx,
    };
    spi_device_transmit(tp_spi, &t);

    // 12-bit result sits in bits 14..3 of the last two bytes
    return (uint16_t)(((rx[1] << 8) | rx[2]) >> 3);
}

// ===== Scale a raw reading to 0..out_max, clamped =====
static int32_t map_range(int32_t v, int32_t in_min, int32_t in_max, int32_t out_max)
{
    int32_t r = (v - in_min) * out_max / (in_max - in_min);

    if (r < 0)
    {
        r = 0;
    }

    if (r > out_max)
    {
        r = out_max;
    }

    return r;
}

// ===== LVGL touch read (LVGL polls this every ~30 ms) =====
static void touch_read_cb(lv_indev_t *indev, lv_indev_data_t *data)
{
    static lv_point_t last;

    uint16_t z1 = xpt_read(0xB0);

    // Not pressed (or screen asleep): report release at the last point
    if (z1 < TOUCH_Z_MIN || ui_asleep())
    {
        data->state = LV_INDEV_STATE_RELEASED;
        data->point = last;
        return;
    }

    int32_t rx = xpt_read(0xD0);
    int32_t ry = xpt_read(0x90);

    // Raw axes -> screen axes
#if TOUCH_SWAP_XY
    int32_t sx = map_range(ry, TOUCH_RAW_Y_MIN, TOUCH_RAW_Y_MAX, LCD_W - 1);
    int32_t sy = map_range(rx, TOUCH_RAW_X_MIN, TOUCH_RAW_X_MAX, LCD_H - 1);
#else
    int32_t sx = map_range(rx, TOUCH_RAW_X_MIN, TOUCH_RAW_X_MAX, LCD_W - 1);
    int32_t sy = map_range(ry, TOUCH_RAW_Y_MIN, TOUCH_RAW_Y_MAX, LCD_H - 1);
#endif

#if TOUCH_INVERT_X
    sx = (LCD_W - 1) - sx;
#endif

#if TOUCH_INVERT_Y
    sy = (LCD_H - 1) - sy;
#endif

    // Nudge to line up with your finger
    sy += TOUCH_OFFSET_Y;

    if (sy < 0)
    {
        sy = 0;
    }
    else if (sy > LCD_H - 1)
    {
        sy = LCD_H - 1;
    }

#if TOUCH_LOG
    ESP_LOGI("touch", "raw x=%d y=%d -> screen x=%d y=%d", (int)rx, (int)ry, (int)sx, (int)sy);
#endif

    last.x = sx;
    last.y = sy;
    data->point = last;
    data->state = LV_INDEV_STATE_PRESSED;
}

void display_init(void)
{
    // ===== SPI bus (screen + touch) =====
    spi_bus_config_t bus = {
        .sclk_io_num = LCD_SCK,
        .mosi_io_num = LCD_MOSI,
        .miso_io_num = TOUCH_MISO,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .max_transfer_sz = LCD_W * BUF_LINES * 2,
    };
    ESP_ERROR_CHECK(spi_bus_initialize(LCD_HOST, &bus, SPI_DMA_CH_AUTO));

    // ===== Panel IO =====
    esp_lcd_panel_io_handle_t io;
    esp_lcd_panel_io_spi_config_t io_cfg = {
        .dc_gpio_num = LCD_DC,
        .cs_gpio_num = LCD_CS,
        .pclk_hz = LCD_PCLK_HZ,
        .lcd_cmd_bits = 8,
        .lcd_param_bits = 8,
        .spi_mode = 0,
        .trans_queue_depth = 10,
    };
    ESP_ERROR_CHECK(esp_lcd_new_panel_io_spi((esp_lcd_spi_bus_handle_t)LCD_HOST, &io_cfg, &io));

    // Softer edges on the screen lines: less ringing on jumper wires
    gpio_set_drive_capability(LCD_SCK, GPIO_DRIVE_CAP_0);
    gpio_set_drive_capability(LCD_MOSI, GPIO_DRIVE_CAP_0);
    gpio_set_drive_capability(LCD_DC, GPIO_DRIVE_CAP_0);

    // ===== Panel =====
    esp_lcd_panel_handle_t panel;
    esp_lcd_panel_dev_config_t panel_cfg = {
        .reset_gpio_num = LCD_RST,
        .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_BGR,   // red/blue swapped? use _RGB
        .bits_per_pixel = 16,
    };
    ESP_ERROR_CHECK(esp_lcd_new_panel_st7796(io, &panel_cfg, &panel));

    esp_lcd_panel_reset(panel);
    esp_lcd_panel_init(panel);
    esp_lcd_panel_invert_color(panel, false);    // looks like a photo negative? set false
    esp_lcd_panel_swap_xy(panel, true);         // landscape
    esp_lcd_panel_mirror(panel, false, false);  // upside down? set both true
    esp_lcd_panel_disp_on_off(panel, true);

    // ===== LVGL =====
    const lvgl_port_cfg_t lvgl_cfg = ESP_LVGL_PORT_INIT_CONFIG();
    ESP_ERROR_CHECK(lvgl_port_init(&lvgl_cfg));

    const lvgl_port_display_cfg_t disp_cfg = {
        .io_handle = io,
        .panel_handle = panel,
        .buffer_size = LCD_W * BUF_LINES,
        .double_buffer = true,
        .hres = LCD_W,
        .vres = LCD_H,
        .monochrome = false,
        .color_format = LV_COLOR_FORMAT_RGB565,
        .rotation = {
            .swap_xy = true,      // keep these matching the panel calls above
            .mirror_x = false,
            .mirror_y = false,
        },
        .flags = {
            .buff_dma = true,
            .swap_bytes = true,   // SPI panels want big-endian RGB565
        },
    };
    lvgl_port_add_disp(&disp_cfg);

    // ===== Touch: XPT2046 as its own device on the same bus =====
    spi_device_interface_config_t tp_dev = {
        .clock_speed_hz = 1000000,   // XPT2046 is slow, 1 MHz
        .mode = 0,
        .spics_io_num = TOUCH_CS,
        .queue_size = 1,
    };
    ESP_ERROR_CHECK(spi_bus_add_device(LCD_HOST, &tp_dev, &tp_spi));

    lvgl_port_lock(0);

    lv_indev_t *touch = lv_indev_create();
    lv_indev_set_type(touch, LV_INDEV_TYPE_POINTER);
    lv_indev_set_read_cb(touch, touch_read_cb);

    lvgl_port_unlock();
}
