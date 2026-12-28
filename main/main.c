/**
 * @file main.c
 * @brief Main application for ESP32-S3 BLE HID Keyboard with LVGL UI
 *
 * Paged 5x4 layout (20 macro buttons per page) occupying full 800x480 resolution.
 * Hardware: Waveshare ESP32-S3 with RGB LCD and GT911 touch
 */

#include <inttypes.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "esp_log.h"
#include "esp_system.h"
#include "esp_app_desc.h"
#include "nvs_flash.h"
#include "nvs.h"
#include "esp_attr.h"
#include "reset_diag.h"

#include "lvgl.h"
#include "lvgl_port.h"

#include "bt_hid_kbd.h"
#include "sd_config.h"
#include "ch422g_driver.h"
#include "waveshare_rgb_lcd_port.h"

static const char *TAG = "macro_deck";

// Only the LVGL task writes this marker after startup. No flash writes per frame.
static RTC_NOINIT_ATTR volatile uint32_t rtc_stage;
#define STAGE_SIGNATURE 0x4B420100U

void reset_diag_stage(diag_stage_t stage)
{
    rtc_stage = STAGE_SIGNATURE | (uint32_t)stage;
}

void reset_diag_init(void)
{
    const uint32_t previous = rtc_stage;
    reset_diag_stage(DIAG_STARTUP);
    const esp_reset_reason_t reason = esp_reset_reason();
    const char *fault = NULL;
    switch (reason) {
        case ESP_RST_INT_WDT: fault = "interrupt watchdog"; break;
        case ESP_RST_TASK_WDT: fault = "task watchdog"; break;
        case ESP_RST_WDT: fault = "other watchdog"; break;
        case ESP_RST_PANIC: fault = "panic"; break;
        case ESP_RST_BROWNOUT: fault = "brownout"; break;
        case ESP_RST_PWR_GLITCH: fault = "power glitch"; break;
        case ESP_RST_CPU_LOCKUP: fault = "CPU lockup"; break;
        default: break;
    }
    ESP_LOGI(TAG, "Current reset reason=%d (%s)", (int)reason, fault ? fault : "no classified fault");

    char record[96];
    if (fault) {
        const char *stage = "unknown";
        if (reason != ESP_RST_BROWNOUT && reason != ESP_RST_PWR_GLITCH) {
            switch (previous) {
                case STAGE_SIGNATURE | DIAG_STARTUP: stage = "startup"; break;
                case STAGE_SIGNATURE | DIAG_UI: stage = "UI loop"; break;
                case STAGE_SIGNATURE | DIAG_TOUCH: stage = "GT911 read"; break;
                case STAGE_SIGNATURE | DIAG_FRAME: stage = "RGB frame wait"; break;
            }
        }
        snprintf(record, sizeof(record), "%s, last LVGL stage=%s", fault, stage);
        ESP_LOGW(TAG, "Reset detected: %s", record);
    }

    nvs_handle_t handle;
    esp_err_t err = nvs_open("reset_diag", fault ? NVS_READWRITE : NVS_READONLY, &handle);
    if (err == ESP_ERR_NVS_NOT_FOUND && !fault) return;
    if (err == ESP_OK) {
        if (fault) {
            err = nvs_set_str(handle, "last_fault", record);
            if (err == ESP_OK) err = nvs_commit(handle);
        } else {
            size_t len = sizeof(record);
            err = nvs_get_str(handle, "last_fault", record, &len);
            if (err == ESP_OK) ESP_LOGW(TAG, "Historical fault: %s", record);
        }
        nvs_close(handle);
    }
    if (err != ESP_OK) ESP_LOGW(TAG, "Reset diagnostics unavailable: %s", esp_err_to_name(err));
}

/* External font declarations */
extern lv_font_t inter_20;  // Inter font with Lithuanian support


#define SD_MOSI_PIN 11
#define SD_MISO_PIN 13
#define SD_CLK_PIN  12
#define SD_CS_PIN   5
#define SD_MOUNT_POINT "/sdcard"

#define GRID_ROWS 5
#define GRID_COLS 4
#define BT_INDICATOR_SZ 16

static snippet_config_t snippet_config;
static lv_obj_t *main_container = NULL;
static lv_obj_t *button_grid[GRID_ROWS][GRID_COLS];
static lv_obj_t *bt_indicator = NULL;

sd_spi_config_t sd_config = {
    .mosi = SD_MOSI_PIN,
    .miso = SD_MISO_PIN,
    .clk = SD_CLK_PIN,
    .cs = SD_CS_PIN
};

/* Double-tap & Long-press detection */
static uint32_t last_tap_time[GRID_ROWS][GRID_COLS] = {0};
static lv_timer_t *pending_tap_timers[GRID_ROWS][GRID_COLS] = {NULL};
static uint32_t press_start_time[GRID_ROWS][GRID_COLS] = {0};
static bool is_long_press_triggered[GRID_ROWS][GRID_COLS] = {false};
#define DOUBLE_TAP_MS 400
#define GROUP_HOLD_MS 300
#define LONG_PRESS_MS 500

/* Screen sleep state */
static uint8_t page;
static bool screen_is_sleeping = false;

typedef struct {
    uint8_t row;
    uint8_t col;
} pending_tap_data_t;
static pending_tap_data_t tap_data[GRID_ROWS][GRID_COLS];

/**
 * @brief Timer callback for delayed single-tap
 */
static void single_tap_timer_cb(lv_timer_t *timer)
{
    pending_tap_data_t *data = (pending_tap_data_t *)timer->user_data;

    const ButtonConfig *btn_cfg = snippet_config_get_button(&snippet_config, page, data->row, data->col);
    if (btn_cfg && btn_cfg->snippet[0]) {
        bt_hid_kbd_type_text(btn_cfg->snippet);
    }

    pending_tap_timers[data->row][data->col] = NULL;
}

/**
 * @brief Update Bluetooth status indicator color
 */
static void bt_indicator_update_cb(lv_timer_t *timer)
{
    (void)timer;
    if (bt_indicator == NULL) return;

    bool connected = bt_hid_kbd_is_connected();
    if (connected) {
        lv_obj_set_style_bg_color(bt_indicator, lv_color_hex(0x00FF00), 0);  // Green
    } else {
        lv_obj_set_style_bg_color(bt_indicator, lv_color_hex(0xFF0000), 0);  // Red
    }
}

static void cancel_taps(void);
static const ButtonConfig *active_group;
static lv_obj_t *group_overlay, *group_card, *group_title, *choices[MAX_GROUP_ITEMS];

static void close_group(void)
{
    active_group = NULL;
    if (!group_overlay) return;
    lv_obj_clear_flag(group_overlay, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(group_card, LV_OBJ_FLAG_HIDDEN);
}

static void choose_group_item(lv_event_t *e)
{
    const ButtonConfig *parent = active_group;
    uintptr_t index = (uintptr_t)lv_event_get_user_data(e);
    lv_point_t point;
    lv_indev_get_point(lv_indev_get_act(), &point);
    bool inside = lv_obj_hit_test(lv_event_get_target(e), &point);
    close_group();
    if (inside && parent && index < parent->group_count && bt_hid_kbd_is_connected())
        bt_hid_kbd_type_text(parent->group[index].snippet);
}

// Only toggle the card's visibility. The transparent touch layer never needs a full redraw.
static void create_group_popup(void)
{
    group_overlay = lv_obj_create(main_container);
    lv_obj_remove_style_all(group_overlay);
    lv_obj_add_flag(group_overlay, LV_OBJ_FLAG_IGNORE_LAYOUT | LV_OBJ_FLAG_PRESS_LOCK);
    lv_obj_clear_flag(group_overlay, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_size(group_overlay, LV_PCT(100), LV_PCT(100));
    lv_obj_add_event_cb(group_overlay, choose_group_item, LV_EVENT_CLICKED, (void *)MAX_GROUP_ITEMS);
    group_card = lv_obj_create(group_overlay);
    lv_obj_clear_flag(group_card, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_pad_all(group_card, 12, 0);
    lv_obj_add_flag(group_card, LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_style_bg_color(group_card, lv_color_hex(0x19232F), 0);
    lv_obj_set_style_bg_opa(group_card, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(group_card, lv_color_hex(0xA6B8C9), 0);
    lv_obj_set_style_border_width(group_card, 2, 0);
    lv_obj_set_style_radius(group_card, 16, 0);
    lv_obj_center(group_card);
    group_title = lv_label_create(group_card);
    lv_obj_set_style_text_font(group_title, &inter_20, 0);
    lv_obj_set_style_text_color(group_title, lv_color_white(), 0);
    lv_obj_align(group_title, LV_ALIGN_TOP_MID, 0, 10);
    lv_obj_t *close = lv_btn_create(group_card);
    lv_obj_set_size(close, 56, 44);
    lv_obj_align(close, LV_ALIGN_TOP_RIGHT, 0, 0);
    lv_obj_t *x = lv_label_create(close);
    lv_label_set_text(x, LV_SYMBOL_CLOSE);
    lv_obj_center(x);
    lv_obj_add_event_cb(close, choose_group_item, LV_EVENT_CLICKED, (void *)MAX_GROUP_ITEMS);
    for (uintptr_t i = 0; i < MAX_GROUP_ITEMS; ++i) {
        choices[i] = lv_btn_create(group_card);
        lv_obj_add_flag(choices[i], LV_OBJ_FLAG_PRESS_LOCK);
        lv_obj_add_event_cb(choices[i], choose_group_item, LV_EVENT_CLICKED, (void *)i);
        lv_obj_t *label = lv_label_create(choices[i]);
        lv_obj_set_style_text_font(label, &inter_20, 0);
        lv_obj_center(label);
    }
}

static void open_group(const ButtonConfig *parent)
{
    cancel_taps();
    lv_indev_wait_release(lv_indev_get_act());
    active_group = parent;
    int count = parent->group_count;
    lv_obj_set_size(group_card, 524, count > 2 ? 270 : 178);
    lv_label_set_text_static(group_title, parent->label);
    for (int i = 0; i < MAX_GROUP_ITEMS; ++i) {
        if (i >= count) {
            lv_obj_add_flag(choices[i], LV_OBJ_FLAG_HIDDEN);
            continue;
        }
        bool single = i % 2 == 0 && i + 1 == count;
        lv_obj_clear_flag(choices[i], LV_OBJ_FLAG_HIDDEN);
        lv_obj_set_size(choices[i], single ? 492 : 240, 80);
        lv_obj_set_pos(choices[i], (i % 2) * 252, 58 + (i / 2) * 92);
        lv_label_set_text_static(lv_obj_get_child(choices[i], 0), parent->group[i].label);
    }
    lv_obj_add_flag(group_overlay, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_clear_flag(group_card, LV_OBJ_FLAG_HIDDEN);
}

/**
 * @brief Button snippet touch event handler
 */
static void btn_snippet_clicked(lv_event_t *e)
{
    lv_event_code_t code = lv_event_get_code(e);
    uint8_t row = (uint8_t)((uintptr_t)lv_event_get_user_data(e) >> 8);
    uint8_t col = (uint8_t)((uintptr_t)lv_event_get_user_data(e) & 0xFF);

    if (!bt_hid_kbd_is_connected()) {
        if (code == LV_EVENT_RELEASED) {
            ESP_LOGW(TAG, "Bluetooth not connected");
        }
        return;
    }

    const ButtonConfig *btn_cfg = snippet_config_get_button(&snippet_config, page, row, col);
    if (!btn_cfg || btn_cfg->label[0] == '\0') {
        return;
    }

    uint32_t now = xTaskGetTickCount() * portTICK_PERIOD_MS;

    if (btn_cfg->group_count) {
        if (code == LV_EVENT_PRESSED) {
            press_start_time[row][col] = now;
        } else if (now - press_start_time[row][col] >= GROUP_HOLD_MS) {
            open_group(btn_cfg);
            return;
        }
        if (code != LV_EVENT_RELEASED) return;
        // Keep existing double taps when a hold opens a group.
        if (snippet_config.secondary_action_mode == SECONDARY_ACTION_LONG_PRESS) {
            if (btn_cfg->snippet[0]) bt_hid_kbd_type_text(btn_cfg->snippet);
            return;
        }
    }

    if (!btn_cfg->double_tap_snippet[0] && !strncmp(btn_cfg->snippet, "{mac:", 5)) {
        if (code == LV_EVENT_RELEASED) bt_hid_kbd_type_text(btn_cfg->snippet);
        return;
    }

    if (snippet_config.secondary_action_mode == SECONDARY_ACTION_LONG_PRESS) {
        if (code == LV_EVENT_PRESSED) {
            press_start_time[row][col] = now;
            is_long_press_triggered[row][col] = false;
        }
        else if (code == LV_EVENT_PRESSING) {
            uint32_t press_duration = now - press_start_time[row][col];
            if (!is_long_press_triggered[row][col] && press_duration >= LONG_PRESS_MS) {
                is_long_press_triggered[row][col] = true;
            }
        }
        else if (code == LV_EVENT_RELEASED) {
            if (is_long_press_triggered[row][col]) {
                const char *snippet = btn_cfg->double_tap_snippet[0] ? btn_cfg->double_tap_snippet : btn_cfg->snippet;
                bt_hid_kbd_type_text(snippet);
            } else {
                bt_hid_kbd_type_text(btn_cfg->snippet);
            }
            press_start_time[row][col] = 0;
            is_long_press_triggered[row][col] = false;
        }
    }
    else {
        if (code != LV_EVENT_RELEASED) return;

        uint32_t time_since_last = now - last_tap_time[row][col];

        if (pending_tap_timers[row][col] != NULL && time_since_last < DOUBLE_TAP_MS) {
            lv_timer_del(pending_tap_timers[row][col]);
            pending_tap_timers[row][col] = NULL;
            last_tap_time[row][col] = 0;

            const char *snippet = btn_cfg->double_tap_snippet[0] ? btn_cfg->double_tap_snippet : btn_cfg->snippet;
            bt_hid_kbd_type_text(snippet);
        } else {
            last_tap_time[row][col] = now;

            if (pending_tap_timers[row][col] != NULL) {
                lv_timer_del(pending_tap_timers[row][col]);
            }

            pending_tap_data_t *data = &tap_data[row][col];
            data->row = row;
            data->col = col;

            pending_tap_timers[row][col] = lv_timer_create(single_tap_timer_cb, DOUBLE_TAP_MS, data);
            if (!pending_tap_timers[row][col]) return;
            lv_timer_set_repeat_count(pending_tap_timers[row][col], 1);
        }
    }
}

static lv_obj_t *badge, *toast, *selector;
static lv_timer_t *toast_timer;

static void cancel_taps(void)
{
    for (int r = 0; r < GRID_ROWS; ++r) {
        for (int c = 0; c < GRID_COLS; ++c) {
            if (pending_tap_timers[r][c]) {
                lv_timer_del(pending_tap_timers[r][c]);
                pending_tap_timers[r][c] = NULL;
            }
        }
    }
}

static void hide_toast(lv_timer_t *timer)
{
    lv_obj_add_flag(toast, LV_OBJ_FLAG_HIDDEN);
    lv_timer_pause(timer);
}

static void show_page(unsigned index)
{
    cancel_taps();
    page = index % snippet_config.page_count;
    lv_obj_add_flag(selector, LV_OBJ_FLAG_HIDDEN);
    bool empty = true;
    for (int r = 0; r < GRID_ROWS; ++r) {
        for (int c = 0; c < GRID_COLS; ++c) {
            const ButtonConfig *cfg = snippet_config_get_button(&snippet_config, page, r, c);
            lv_obj_t *btn = button_grid[r][c];
            lv_obj_t *label = lv_obj_get_child(btn, 0);
            uint32_t bg = cfg->bg_color ? cfg->bg_color : snippet_config_get_theme_color(&snippet_config, r);
            uint32_t fg = cfg->text_color ? cfg->text_color : snippet_config_get_auto_text_color(bg);
            lv_obj_set_style_bg_color(btn, lv_color_hex(bg), 0);
            lv_obj_set_style_bg_color(btn, lv_color_hex(bg), LV_STATE_PRESSED);
            lv_obj_set_style_text_color(label, lv_color_hex(fg), 0);
            lv_label_set_text_static(label, cfg->label);
            if (cfg->label[0]) empty = false;
        }
    }
    lv_label_set_text_fmt(badge, "%d", page + 1);
    lv_label_set_text_fmt(toast, "%d   %s%s", page + 1, snippet_config.page_names[page],
                          empty ? "   (empty)" : "");
    lv_obj_clear_flag(toast, LV_OBJ_FLAG_HIDDEN);
    lv_timer_reset(toast_timer);
    lv_timer_resume(toast_timer);
    ESP_LOGI("lv_port", "Page %d of %d, empty=%d", page + 1, snippet_config.page_count, empty);
}

static void select_page(lv_event_t *e)
{
    show_page((uintptr_t)lv_event_get_user_data(e));
}

static void badge_event(lv_event_t *e)
{
    if (lv_event_get_code(e) == LV_EVENT_SHORT_CLICKED) {
        show_page(page + 1);
    } else {
        cancel_taps();
        lv_obj_clear_flag(selector, LV_OBJ_FLAG_HIDDEN);
        lv_indev_wait_release(lv_indev_get_act());
    }
}

static void create_navigation(void)
{
    badge = lv_label_create(main_container);
    lv_obj_add_flag(badge, LV_OBJ_FLAG_IGNORE_LAYOUT | LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_PRESS_LOCK);
    lv_obj_set_size(badge, 32, 32);
    lv_obj_align(badge, LV_ALIGN_TOP_RIGHT, -2, 56);
    lv_obj_set_style_radius(badge, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(badge, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(badge, LV_OPA_60, 0);
    lv_obj_set_style_text_font(badge, &inter_20, 0);
    lv_obj_set_style_text_color(badge, lv_color_white(), 0);
    lv_obj_set_style_text_align(badge, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_pad_top(badge, (32 - inter_20.line_height) / 2, 0);
    lv_obj_add_event_cb(badge, badge_event, LV_EVENT_SHORT_CLICKED, NULL);
    lv_obj_add_event_cb(badge, badge_event, LV_EVENT_LONG_PRESSED, NULL);
    if (snippet_config.page_count == 1) lv_obj_add_flag(badge, LV_OBJ_FLAG_HIDDEN);

    toast = lv_label_create(main_container);
    lv_obj_add_flag(toast, LV_OBJ_FLAG_IGNORE_LAYOUT);
    lv_obj_clear_flag(toast, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_text_font(toast, &inter_20, 0);
    lv_obj_set_style_text_color(toast, lv_color_white(), 0);
    lv_obj_set_style_bg_color(toast, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(toast, LV_OPA_80, 0);
    lv_obj_set_style_radius(toast, 12, 0);
    lv_obj_set_style_pad_all(toast, 18, 0);
    lv_obj_center(toast);
    toast_timer = lv_timer_create(hide_toast, 700, NULL);

    selector = lv_obj_create(main_container);
    lv_obj_add_flag(selector, LV_OBJ_FLAG_IGNORE_LAYOUT | LV_OBJ_FLAG_HIDDEN | LV_OBJ_FLAG_PRESS_LOCK);
    lv_obj_clear_flag(selector, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(selector, LV_PCT(100), LV_PCT(100));
    lv_obj_set_style_bg_color(selector, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(selector, LV_OPA_80, 0);
    lv_obj_set_flex_flow(selector, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(selector, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    for (int i = 0; i < snippet_config.page_count; ++i) {
        lv_obj_t *btn = lv_btn_create(selector);
        lv_obj_set_size(btn, 420, 72);
        lv_obj_add_flag(btn, LV_OBJ_FLAG_PRESS_LOCK);
        lv_obj_t *label = lv_label_create(btn);
        lv_obj_set_style_text_font(label, &inter_20, 0);
        lv_label_set_text_fmt(label, "%d   %s", i + 1, snippet_config.page_names[i]);
        lv_obj_center(label);
        lv_obj_add_event_cb(btn, select_page, LV_EVENT_CLICKED, (void *)(uintptr_t)i);
    }
    show_page(0);
}

// Keep the original target through release. A drag can never become a tap
// on a different key, even if it is too short to change pages.
static void grid_touch(lv_event_t *e)
{
    if (active_group) return;
    static lv_point_t start;
    static bool dragged;
    lv_point_t pos;
    lv_indev_get_point(lv_indev_get_act(), &pos);
    lv_event_code_t code = lv_event_get_code(e);
    if (code == LV_EVENT_PRESSED) {
        start = pos;
        dragged = false;
    }
    int dx = pos.x - start.x, dy = pos.y - start.y;
    if (abs(dx) > 24 || abs(dy) > 24) dragged = true;
    if (dragged) {
        if (code == LV_EVENT_RELEASED && abs(dx) >= 70 && abs(dx) > 2 * abs(dy)
            && snippet_config.page_count > 1) {
            show_page(page + (dx < 0 ? 1 : snippet_config.page_count - 1));
        }
        return;
    }
    if (lv_event_get_target(e) != main_container) btn_snippet_clicked(e);
}


static bool wake_pending;

static void screen_wake(const char *reason)
{
    esp_err_t err = waveshare_rgb_lcd_bl_on();
    if (err != ESP_OK) {
        wake_pending = true;
        ESP_LOGE("WS_RGB", "Backlight restore failed: %s, retrying", esp_err_to_name(err));
        return;
    }
    lv_obj_clear_flag(main_container, LV_OBJ_FLAG_HIDDEN);
    screen_is_sleeping = false;
    wake_pending = false;
    lv_disp_trig_activity(NULL);
    ESP_LOGI("WS_RGB", "Backlight on (%s)", reason);
}

static void screen_sleep(void)
{
    close_group();
    if (screen_is_sleeping) return;
    cancel_taps();
    lv_obj_add_flag(main_container, LV_OBJ_FLAG_HIDDEN);
    screen_is_sleeping = true;
    esp_err_t err = waveshare_rgb_lcd_bl_off();
    if (err != ESP_OK) {
        ESP_LOGW("WS_RGB", "Backlight off failed: %s", esp_err_to_name(err));
        screen_wake("cancelled");
        return;
    }
    ESP_LOGI("WS_RGB", "Backlight off, waiting for touch");
}

static void screen_touch_event(lv_event_t *e)
{
    if (!screen_is_sleeping) return;
    lv_indev_wait_release(lv_indev_get_act());
    screen_wake("touch");
}

static void manual_sleep(lv_event_t *e)
{
    // The finger that turns the screen off must not wake it again.
    lv_indev_wait_release(lv_indev_get_act());
    screen_sleep();
}

// Only retry a failed wake request. A sleeping display stays off until touched.
static void sleep_check(lv_timer_t *timer)
{
    if (screen_is_sleeping) {
        if (wake_pending) screen_wake("retry");
        return;
    }
    uint32_t idle_ms = snippet_config.sleep_timeout * 60000U;
    if (idle_ms && lv_disp_get_inactive_time(NULL) >= idle_ms) screen_sleep();
}

/**
 * @brief Create paged 5x4 Grid UI
 */
static void ui_create_once_cb(lv_timer_t *t)
{
    (void)t;

    lv_obj_t *scr = lv_scr_act();
    uint32_t bg_color = snippet_config.bg_color ? snippet_config.bg_color : 0x1F232A;
    lv_obj_set_style_bg_color(scr, lv_color_black(), 0);

    /* Main Container spanning full 800x480 resolution */
    main_container = lv_obj_create(scr);
    lv_obj_set_size(main_container, LVGL_PORT_H_RES, LVGL_PORT_V_RES);
    lv_obj_set_pos(main_container, 0, 0);
    lv_obj_set_style_bg_color(main_container, lv_color_hex(bg_color), 0);
    lv_obj_set_style_border_width(main_container, 0, 0);
    lv_obj_set_style_pad_all(main_container, 6, 0);
    lv_obj_set_style_pad_row(main_container, 6, 0);
    lv_obj_set_style_pad_column(main_container, 6, 0);
    lv_obj_clear_flag(main_container, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_add_event_cb(scr, screen_touch_event, LV_EVENT_PRESSED, NULL);
    lv_disp_trig_activity(NULL);

    /* 5 Rows x 4 Columns Grid Template */
    lv_obj_set_layout(main_container, LV_LAYOUT_GRID);
    static lv_coord_t col_dsc[] = {LV_GRID_FR(1), LV_GRID_FR(1), LV_GRID_FR(1), LV_GRID_FR(1), LV_GRID_TEMPLATE_LAST};
    static lv_coord_t row_dsc[] = {LV_GRID_FR(1), LV_GRID_FR(1), LV_GRID_FR(1), LV_GRID_FR(1), LV_GRID_FR(1), LV_GRID_TEMPLATE_LAST};
    lv_obj_set_grid_dsc_array(main_container, col_dsc, row_dsc);

    lv_obj_add_flag(main_container, LV_OBJ_FLAG_PRESS_LOCK);
    lv_obj_add_event_cb(main_container, grid_touch, LV_EVENT_PRESSED, NULL);
    lv_obj_add_event_cb(main_container, grid_touch, LV_EVENT_PRESSING, NULL);
    lv_obj_add_event_cb(main_container, grid_touch, LV_EVENT_RELEASED, NULL);

    for (int row = 0; row < GRID_ROWS; row++) {
        for (int col = 0; col < GRID_COLS; col++) {
            lv_obj_t *btn = lv_btn_create(main_container);
            lv_obj_set_grid_cell(btn, LV_GRID_ALIGN_STRETCH, col, 1,
                                     LV_GRID_ALIGN_STRETCH, row, 1);

            lv_obj_set_style_shadow_width(btn, 0, 0);
            lv_obj_set_style_border_width(btn, 2, 0);
            lv_obj_set_style_border_color(btn, lv_color_hex(0x444444), 0);
            lv_obj_set_style_radius(btn, 8, 0);
            lv_obj_add_flag(btn, LV_OBJ_FLAG_PRESS_LOCK);
            lv_obj_clear_flag(btn, LV_OBJ_FLAG_SCROLLABLE);

            lv_obj_t *label = lv_label_create(btn);
            lv_obj_set_style_text_font(label, &inter_20, 0);
            lv_obj_center(label);

            button_grid[row][col] = btn;

            uint16_t user_data = (row << 8) | col;
            lv_obj_add_event_cb(btn, grid_touch, LV_EVENT_PRESSED, (void *)(uintptr_t)user_data);
            lv_obj_add_event_cb(btn, grid_touch, LV_EVENT_PRESSING, (void *)(uintptr_t)user_data);
            lv_obj_add_event_cb(btn, grid_touch, LV_EVENT_RELEASED, (void *)(uintptr_t)user_data);
        }
    }

    /* Floating Bluetooth Status Indicator (Top-Right Corner Overlay) */
    bt_indicator = lv_obj_create(main_container);
    lv_obj_set_size(bt_indicator, BT_INDICATOR_SZ, BT_INDICATOR_SZ);
    lv_obj_set_style_radius(bt_indicator, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_border_width(bt_indicator, 2, 0);
    lv_obj_set_style_border_color(bt_indicator, lv_color_white(), 0);
    lv_obj_add_flag(bt_indicator, LV_OBJ_FLAG_IGNORE_LAYOUT | LV_OBJ_FLAG_CLICKABLE);
    lv_obj_align(bt_indicator, LV_ALIGN_TOP_RIGHT, -10, 10);

    if (bt_hid_kbd_is_connected()) {
        lv_obj_set_style_bg_color(bt_indicator, lv_color_hex(0x00FF00), 0);
    } else {
        lv_obj_set_style_bg_color(bt_indicator, lv_color_hex(0xFF0000), 0);
    }

    if (lv_timer_create(sleep_check, 250, NULL)) {
        ESP_LOGI("WS_RGB", "Backlight idle timeout: %u min (0 = manual only)", (unsigned)snippet_config.sleep_timeout);
        lv_obj_add_event_cb(bt_indicator, manual_sleep, LV_EVENT_LONG_PRESSED, NULL);
    } else {
        ESP_LOGE("WS_RGB", "Sleep disabled: no timer");
    }
    create_navigation();
    create_group_popup();
    lv_timer_create(bt_indicator_update_cb, 1000, NULL);
    lv_timer_del(t);
}

void app_main(void)
{
    esp_log_level_set("boot", ESP_LOG_WARN);
    esp_log_level_set("i2c", ESP_LOG_ERROR);

    const esp_app_desc_t *app = esp_app_get_description();
    ESP_LOGI(TAG, "Macro Deck 5x4 | APP=%s IDF=%s", app->project_name, esp_get_idf_version());

    ESP_ERROR_CHECK(nvs_flash_init());
    reset_diag_init();
    ESP_ERROR_CHECK(ch422g_init_sd_routing());

    if (snippet_config_init(&snippet_config, &sd_config, SD_MOUNT_POINT)) {
        ESP_LOGI(TAG, "SD card loaded successfully");
    } else {
        ESP_LOGW(TAG, "SD card missing or invalid, using fallback snippets");
    }


    ESP_ERROR_CHECK(bt_hid_kbd_init());
    ESP_ERROR_CHECK(waveshare_esp32_s3_rgb_lcd_init());
    vTaskDelay(pdMS_TO_TICKS(800));

    while (!lvgl_port_lock(0)) vTaskDelay(pdMS_TO_TICKS(50));
    lv_timer_create(ui_create_once_cb, 200, NULL);
    lvgl_port_unlock();

    while (1) vTaskDelay(pdMS_TO_TICKS(1000));
}
