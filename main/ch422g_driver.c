#include "ch422g_driver.h"
#include "driver/gpio.h"
#include "esp_check.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "CH422G";
static i2c_master_bus_handle_t bus;
static i2c_master_dev_handle_t control;
static i2c_master_dev_handle_t outputs;
#define TOUCH_READY_OUTPUTS 0x2E

// The CH422G uses separate 7-bit addresses for its register groups.
static esp_err_t init_bus(void)
{
    if (bus) return ESP_OK;
    const i2c_master_bus_config_t config = {
        .i2c_port = I2C_NUM_0,
        .sda_io_num = GPIO_NUM_8,
        .scl_io_num = GPIO_NUM_9,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };
    ESP_RETURN_ON_ERROR(i2c_new_master_bus(&config, &bus), TAG, "Create bus");
    i2c_device_config_t dev = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = 0x24,
        .scl_speed_hz = BOARD_I2C_HZ,
    };
    ESP_RETURN_ON_ERROR(i2c_master_bus_add_device(bus, &dev, &control), TAG, "Add control");
    dev.device_address = 0x38;
    return i2c_master_bus_add_device(bus, &dev, &outputs);
}

static esp_err_t write_group(i2c_master_dev_handle_t dev, uint8_t value)
{
    return i2c_master_transmit(dev, &value, 1, BOARD_I2C_TIMEOUT_MS);
}

esp_err_t ch422g_init_sd_routing(void)
{
    if (esp_reset_reason() != ESP_RST_POWERON) return ESP_OK;

    ESP_RETURN_ON_ERROR(init_bus(), TAG, "SD bus init");
    vTaskDelay(pdMS_TO_TICKS(150));
    ESP_RETURN_ON_ERROR(write_group(control, 0), TAG, "Clear control");
    ESP_RETURN_ON_ERROR(write_group(outputs, 0), TAG, "Clear outputs");
    vTaskDelay(pdMS_TO_TICKS(50));
    ESP_RETURN_ON_ERROR(write_group(control, 0x01), TAG, "Enable outputs");
    ESP_RETURN_ON_ERROR(write_group(outputs, 0x0A), TAG, "SD routing");
    vTaskDelay(pdMS_TO_TICKS(10));
    return ESP_OK;
}

esp_err_t ch422g_init_touch_routing(i2c_master_bus_handle_t *shared_bus)
{
    ESP_RETURN_ON_ERROR(init_bus(), TAG, "Touch bus init");
    const gpio_config_t pin = {
        .mode = GPIO_MODE_OUTPUT,
        .pin_bit_mask = 1ULL << GPIO_NUM_4,
    };
    ESP_RETURN_ON_ERROR(gpio_config(&pin), TAG, "Configure GT911 INT");
    ESP_RETURN_ON_ERROR(write_group(control, 0x01), TAG, "Enable outputs");
    ESP_RETURN_ON_ERROR(write_group(outputs, 0x2C), TAG, "Assert touch reset");
    vTaskDelay(pdMS_TO_TICKS(100));
    // Hold INT low at reset release to select GT911 address 0x5D.
    ESP_RETURN_ON_ERROR(gpio_set_level(GPIO_NUM_4, 0), TAG, "Select touch address");
    vTaskDelay(pdMS_TO_TICKS(100));
    ESP_RETURN_ON_ERROR(write_group(outputs, TOUCH_READY_OUTPUTS), TAG, "Release touch reset");
    vTaskDelay(pdMS_TO_TICKS(200));
    *shared_bus = bus;
    return ESP_OK;
}

esp_err_t ch422g_backlight(bool enabled)
{
    if (!outputs) return ESP_ERR_INVALID_STATE;
    // Preserve touch reset, SD chip select and USB routing while switching EXIO2.
    uint8_t value = enabled ? TOUCH_READY_OUTPUTS : (TOUCH_READY_OUTPUTS & ~BIT(2));
    return write_group(outputs, value);
}
