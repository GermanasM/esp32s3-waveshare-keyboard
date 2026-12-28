/*
 * SPDX-FileCopyrightText: 2022 Espressif Systems
 *
 * SPDX-License-Identifier: CC0-1.0
 */

#include "waveshare_rgb_lcd_port.h"
#include "esp_lcd_panel_io_interface.h"
#include "lvgl_port.h"   // local LVGL port (main/lvgl_port.c)
#include "ch422g_driver.h"  // CH422G GPIO expander driver

#define WAVESHARE_USE_GT911 1

static const char *TAG = "WS_RGB";

// IDF 5.2's panel IO uses infinite waits. GT911 only needs 16-bit register
// reads and single-byte writes. This board has one permanent touch device.
static i2c_master_dev_handle_t touch_dev;
static i2c_master_bus_handle_t touch_bus;

static esp_err_t touch_result(esp_err_t err)
{
    static unsigned failures;
    if (err == ESP_OK) {
        failures = 0;
    } else if (++failures >= 3) {
        failures = 0;
        esp_err_t reset = i2c_master_bus_reset(touch_bus);
        ESP_LOGW(TAG, "GT911 transfer failed (%s), bus reset: %s",
                 esp_err_to_name(err), esp_err_to_name(reset));
    }
    return err;
}

static esp_err_t touch_read(esp_lcd_panel_io_t *io, int reg, void *data, size_t len)
{
    const uint8_t addr[] = {reg >> 8, reg & 0xff};
    return touch_result(i2c_master_transmit_receive(touch_dev, addr, sizeof(addr),
                                                    data, len, BOARD_I2C_TIMEOUT_MS));
}

static esp_err_t touch_write(esp_lcd_panel_io_t *io, int reg, const void *data, size_t len)
{
    if (!data || len != 1) return ESP_ERR_INVALID_ARG;
    const uint8_t bytes[] = {reg >> 8, reg & 0xff, *(const uint8_t *)data};
    return touch_result(i2c_master_transmit(touch_dev, bytes, sizeof(bytes), BOARD_I2C_TIMEOUT_MS));
}

static esp_lcd_panel_io_t touch_io = {
    .rx_param = touch_read,
    .tx_param = touch_write,
};

/*---------------------------------------------------------------
 * VSYNC callback → notify local LVGL port
 *-------------------------------------------------------------*/
IRAM_ATTR static bool rgb_lcd_on_vsync_event(
        esp_lcd_panel_handle_t panel,
        const esp_lcd_rgb_panel_event_data_t *edata,
        void *user_ctx)
{
    return lvgl_port_notify_rgb_vsync();
}

/*---------------------------------------------------------------
 * Backlight control
 *  - EXAMPLE_LCD_IO_RGB_DISP == -1 → no GPIO (Waveshare default)
 *-------------------------------------------------------------*/


esp_err_t waveshare_rgb_lcd_bl_on(void)
{
#if (EXAMPLE_LCD_IO_RGB_DISP < 0)
    return ESP_OK;   // no DISP pin on this board/config
#else
    const uint64_t mask = (1ULL << EXAMPLE_LCD_IO_RGB_DISP);

    gpio_config_t io_conf = {
        .intr_type = GPIO_INTR_DISABLE,
        .mode = GPIO_MODE_OUTPUT,
        .pin_bit_mask = mask,
        .pull_down_en = 0,
        .pull_up_en = 0,
    };
    ESP_ERROR_CHECK(gpio_config(&io_conf));
    gpio_set_level(EXAMPLE_LCD_IO_RGB_DISP, 1);
    return ESP_OK;
#endif
}

esp_err_t waveshare_rgb_lcd_bl_off(void)
{
#if (EXAMPLE_LCD_IO_RGB_DISP < 0)
    return ESP_OK;   // no DISP pin on this board/config
#else
    gpio_set_level(EXAMPLE_LCD_IO_RGB_DISP, 0);
    return ESP_OK;
#endif
}

#if WAVESHARE_USE_GT911
/* CH422G initialization now handled by ch422g_driver.c */
#endif /* WAVESHARE_USE_GT911 */

/*---------------------------------------------------------------
 * Main LCD + LVGL + Touch init
 *-------------------------------------------------------------*/
esp_err_t waveshare_esp32_s3_rgb_lcd_init(void)
{
    ESP_LOGI(TAG, "Install RGB LCD panel driver");

    esp_lcd_panel_handle_t panel_handle = NULL;
    esp_lcd_touch_handle_t tp_handle = NULL;

    esp_lcd_rgb_panel_config_t panel_config = {
        .clk_src = LCD_CLK_SRC_DEFAULT,
        .timings = {
            .pclk_hz = EXAMPLE_LCD_PIXEL_CLOCK_HZ,
            .h_res = EXAMPLE_LCD_H_RES,
            .v_res = EXAMPLE_LCD_V_RES,
#if ESP_PANEL_USE_1024_600_LCD
            .hsync_back_porch = 145,
            .hsync_front_porch = 170,
            .hsync_pulse_width = 30,
            .vsync_back_porch = 23,
            .vsync_front_porch = 12,
            .vsync_pulse_width = 2,
#else
            .hsync_pulse_width = 4,
            .hsync_back_porch = 8,
            .hsync_front_porch = 8,
            .vsync_pulse_width = 4,
            .vsync_back_porch = 8,
            .vsync_front_porch = 8,
#endif
            .flags = {
                .pclk_active_neg = 1,
            },
        },
        .data_width = EXAMPLE_RGB_DATA_WIDTH,
        .bits_per_pixel = EXAMPLE_RGB_BIT_PER_PIXEL,
        .num_fbs = LVGL_PORT_LCD_RGB_BUFFER_NUMS,
        .bounce_buffer_size_px = EXAMPLE_RGB_BOUNCE_BUFFER_SIZE,
        .sram_trans_align = 4,
        .psram_trans_align = 64,
        .hsync_gpio_num = EXAMPLE_LCD_IO_RGB_HSYNC,
        .vsync_gpio_num = EXAMPLE_LCD_IO_RGB_VSYNC,
        .de_gpio_num = EXAMPLE_LCD_IO_RGB_DE,
        .pclk_gpio_num = EXAMPLE_LCD_IO_RGB_PCLK,
        .disp_gpio_num = EXAMPLE_LCD_IO_RGB_DISP,
        .data_gpio_nums = {
            EXAMPLE_LCD_IO_RGB_DATA0,
            EXAMPLE_LCD_IO_RGB_DATA1,
            EXAMPLE_LCD_IO_RGB_DATA2,
            EXAMPLE_LCD_IO_RGB_DATA3,
            EXAMPLE_LCD_IO_RGB_DATA4,
            EXAMPLE_LCD_IO_RGB_DATA5,
            EXAMPLE_LCD_IO_RGB_DATA6,
            EXAMPLE_LCD_IO_RGB_DATA7,
            EXAMPLE_LCD_IO_RGB_DATA8,
            EXAMPLE_LCD_IO_RGB_DATA9,
            EXAMPLE_LCD_IO_RGB_DATA10,
            EXAMPLE_LCD_IO_RGB_DATA11,
            EXAMPLE_LCD_IO_RGB_DATA12,
            EXAMPLE_LCD_IO_RGB_DATA13,
            EXAMPLE_LCD_IO_RGB_DATA14,
            EXAMPLE_LCD_IO_RGB_DATA15,
        },
        .flags = {
            .fb_in_psram = 1,
        },
    };

    ESP_ERROR_CHECK(esp_lcd_new_rgb_panel(&panel_config, &panel_handle));
    ESP_ERROR_CHECK(esp_lcd_panel_init(panel_handle));

    ESP_ERROR_CHECK(waveshare_rgb_lcd_bl_on());

#if WAVESHARE_USE_GT911
    ESP_LOGI(TAG, "Init GT911 touch");

    /* Initialize CH422G for touch routing */
    ESP_ERROR_CHECK(ch422g_init_touch_routing(&touch_bus));
    const i2c_device_config_t dev = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = ESP_LCD_TOUCH_IO_I2C_GT911_ADDRESS,
        .scl_speed_hz = BOARD_I2C_HZ,
    };
    ESP_ERROR_CHECK(i2c_master_bus_add_device(touch_bus, &dev, &touch_dev));

    const esp_lcd_touch_config_t tp_cfg = {
        .x_max = EXAMPLE_LCD_H_RES,
        .y_max = EXAMPLE_LCD_V_RES,
        .rst_gpio_num = EXAMPLE_PIN_NUM_TOUCH_RST,
        .int_gpio_num = EXAMPLE_PIN_NUM_TOUCH_INT,
        .levels = {
            .reset = 0,
            .interrupt = 0,
        },
        .flags = {
            .swap_xy = 0,
            .mirror_x = 0,
            .mirror_y = 0,
        },
    };

    ESP_ERROR_CHECK(
        esp_lcd_touch_new_i2c_gt911(&touch_io, &tp_cfg, &tp_handle));
    ESP_LOGI(TAG, "GT911 ready on i2c_master, timeout %d ms", BOARD_I2C_TIMEOUT_MS);
#endif

    /* Local LVGL port init */
    ESP_ERROR_CHECK(lvgl_port_init(panel_handle, tp_handle));

    /* Register VSYNC callback */
    esp_lcd_rgb_panel_event_callbacks_t cbs = {
#if EXAMPLE_RGB_BOUNCE_BUFFER_SIZE > 0
        .on_bounce_frame_finish = rgb_lcd_on_vsync_event,
#else
        .on_vsync = rgb_lcd_on_vsync_event,
#endif
    };
    ESP_ERROR_CHECK(
        esp_lcd_rgb_panel_register_event_callbacks(panel_handle, &cbs, NULL));

    return ESP_OK;
}
