#pragma once

#include "driver/i2c_master.h"

#define BOARD_I2C_HZ 400000
#define BOARD_I2C_TIMEOUT_MS 50

// Call before mounting the SPI card on cold boot.
esp_err_t ch422g_init_sd_routing(void);

// Reset GT911 and return the shared, board-owned I2C bus.
esp_err_t ch422g_init_touch_routing(i2c_master_bus_handle_t *shared_bus);

// Available once GT911 reset has been released.
esp_err_t ch422g_backlight(bool enabled);
