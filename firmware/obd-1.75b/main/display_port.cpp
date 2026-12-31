#include "display_port.hpp"
#include "bsp/display.h"
#include "esp_heap_caps.h"
#include "esp_lv_adapter.h"
#include "esp_lcd_panel_ops.h"
#include "esp_check.h"
#include "src/draw/sw/lv_draw_sw_utils.h"

namespace {
// LVGL waits for the previous transfer before the adapter calls draw again.
void *rotated_pixels;
uint32_t rotated_capacity;

esp_err_t draw(lv_display_t *, esp_lcd_panel_handle_t panel, int x1, int y1,
               int x2, int y2, const void *pixels, void *) {
    const int width = x2 - x1;
    const int height = y2 - y1;
    if (width <= 0 || height <= 0 || x1 < 0 || y1 < 0 || x2 > BSP_LCD_V_RES || y2 > BSP_LCD_H_RES ||
        uint32_t(width * height * sizeof(uint16_t)) > rotated_capacity) return ESP_ERR_INVALID_SIZE;

    // The adapter supplies packed RGB565 with the panel's byte order already applied.
    // LVGL's ROTATION_270 helper turns the tile clockwise into native panel coordinates.
    lv_draw_sw_rotate(pixels, rotated_pixels, width, height, width * sizeof(uint16_t),
                      height * sizeof(uint16_t), LV_DISPLAY_ROTATION_270, LV_COLOR_FORMAT_RGB565);
    return esp_lcd_panel_draw_bitmap(panel, BSP_LCD_H_RES - y2, x1,
                                     BSP_LCD_H_RES - y1, x2, rotated_pixels);
}
}
void obd_configure_rotated_flush(lv_display_t *display) {
    ESP_ERROR_CHECK(lv_display_get_color_format(display) == LV_COLOR_FORMAT_RGB565 ? ESP_OK : ESP_ERR_NOT_SUPPORTED);
    rotated_capacity = lv_display_get_draw_buf_size(display);
    ESP_ERROR_CHECK(rotated_capacity ? ESP_OK : ESP_ERR_INVALID_SIZE);
    rotated_pixels = heap_caps_aligned_alloc(64, rotated_capacity, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    ESP_ERROR_CHECK(rotated_pixels ? ESP_OK : ESP_ERR_NO_MEM);
    esp_lv_adapter_draw_bitmap_callbacks_t callbacks = {};
    callbacks.custom_draw_bitmap = draw;
    ESP_ERROR_CHECK(esp_lv_adapter_set_draw_bitmap_callbacks(display, &callbacks, nullptr));
}
