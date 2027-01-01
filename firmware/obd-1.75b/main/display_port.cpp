#include "display_port.hpp"
#include "wheel_rotor.hpp"
#include "src/display/lv_display_private.h"
#include "bsp/display.h"
#include "esp_attr.h"
#include "esp_lv_adapter.h"
#include "esp_lcd_panel_ops.h"
#include "esp_check.h"

namespace {
// LVGL waits for the previous transfer before the adapter calls draw again.
// Keep the SPI source in internal DMA memory. A PSRAM source made the
// driver allocate a temporary TX buffer on every tile, dropping tiles on OOM.
constexpr unsigned tile_rows = 16;
DMA_ATTR uint16_t rotated_pixels[BSP_LCD_H_RES * tile_rows];
constexpr uint32_t rotated_capacity = sizeof(rotated_pixels);
esp_lcd_panel_handle_t active_panel;

esp_err_t draw(lv_display_t *, esp_lcd_panel_handle_t panel, int x1, int y1,
               int x2, int y2, const void *pixels, void *) {
    const int width = x2 - x1;
    const int height = y2 - y1;
    active_panel = panel;
    if (width <= 0 || height <= 0 || x1 < 0 || y1 < 0 || x2 > BSP_LCD_V_RES || y2 > BSP_LCD_H_RES ||
        uint32_t(width * height * sizeof(uint16_t)) > rotated_capacity) return ESP_ERR_INVALID_SIZE;

    // The adapter supplies packed RGB565 with the panel's byte order already applied.
    // Read PSRAM sequentially. Keep the strided side of the clockwise
    // transpose in internal RAM, especially for 320px-wide wheel tiles.
    const auto *src = static_cast<const uint16_t *>(pixels);
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x)
            rotated_pixels[x * height + height - 1 - y] = *src++;
    }
    return esp_lcd_panel_draw_bitmap(panel, BSP_LCD_H_RES - y2, x1,
                                     BSP_LCD_H_RES - y1, x2, rotated_pixels);
}
}

namespace {
constexpr int half = rotated_capacity / 4;
// Both direct paths run on the LVGL thread. The panel's completion ISR
// releases the shared staging memory via LVGL's flushing flag.
bool wait_dma(lv_display_t *disp) {
    const auto start = lv_tick_get();
    while (disp->flushing) {
        if (lv_tick_elaps(start) > 20) return false;
    }
    return true;
}
bool begin_direct(lv_display_t *disp, unsigned damage_budget = 0) {
    if (!active_panel || disp->flush_wait_cb) return false;
    for (unsigned i = 0; i < disp->inv_p; ++i) {
        const auto &area = disp->inv_areas[i];
        const unsigned pixels = lv_area_get_size(&area);
        if (pixels > damage_budget) return false;
        damage_budget -= pixels;
    }
    return wait_dma(disp);
}
bool send_strip(lv_display_t *disp, int x, int y, int right, int bottom, uint16_t *buf) {
    if (!wait_dma(disp)) return false;
    disp->flushing = 1;
    if (esp_lcd_panel_draw_bitmap(active_panel, x, y, right, bottom, buf) != ESP_OK) {
        lv_display_flush_ready(disp);
        return false;
    }
    return true;
}
}

// Transpose clockwise and swap RGB565 bytes while reading contiguous
// source rows. The black border aligns both ends to the CO5300 pixel pairs.
__attribute__((optimize("O3")))
bool obd_draw_car(const lv_image_dsc_t &frame) {
    auto *disp = lv_display_get_default();
    const int w = frame.header.w, h = frame.header.h;
    if (frame.header.cf != LV_COLOR_FORMAT_RGB565 || frame.header.stride != 2*w ||
        !((w == 368 && h == 272) || (w == 360 && h == 250)) || !begin_direct(disp))
        return false;
    const int left = (BSP_LCD_H_RES - h) / 2;
    const int top = (BSP_LCD_V_RES - w) / 2;
    const int pad = left & 1, edge = top & 1;
    const int rows = w + 2*edge;
    const int cols = h + 2*pad;
    const int tile = (half / rows) & ~1;
    int slot = 0;
    for (int col = 0; col < cols; col += tile) {
        const int n = std::min(tile, cols-col);
        auto *buf = rotated_pixels + slot*half;
        if (edge) {
            std::fill_n(buf, n, 0);
            std::fill_n(buf+(rows-1)*n, n, 0);
        }
        for (int j = 0; j < n; ++j) {
            const int y = h-1+pad-col-j;
            auto *out = buf + edge*n + j;
            if (y < 0 || y >= h) {
                for (int x = 0; x < w; ++x) out[x*n] = 0;
            } else {
                const auto *src = reinterpret_cast<const uint16_t *>(frame.data) + y*w;
                for (int x = 0; x < w; ++x) out[x*n] = __builtin_bswap16(src[x]);
            }
        }
        const int x0 = left-pad+col;
        if (!send_strip(disp, x0, top-edge, x0+n, top-edge+rows, buf)) return false;
        slot ^= 1;
    }
    return true;
}

bool obd_draw_wheel(const app::WheelRotor &rotor, unsigned phase) {
    auto *disp = lv_display_get_default();
    // Let LVGL composite small gauge and RPM updates after the wheel.
    // Full page transitions still go through the normal display pipeline.
    if (!begin_direct(disp, 466 * 96)) return false;
    constexpr int offset = (BSP_LCD_H_RES - 320) / 2;
    const app::WheelRotor::Rotation rotation(phase + app::WheelRotor::turn / 4);
    int slot = 0;
    // The CO5300 needs even origins and extents. Offset is 73, so start
    // at odd local coordinates; the two outermost rows are black padding.
    for (int y = 1; y < 319;) {
        // Bound each rectangle by the verified transparent gauge radius.
        int end = y;
        int margin = 159;
        while (end < 319) {
            int m = std::min({margin, int(rotor.inset[end]), int(rotor.inset[end+1])});
            if (!(m & 1)) --m; // -1 adds one black pixel at each edge.
            const int dx = 319 - 2*m;
            const int dy = std::max(319 - 2*y, 2*(end+1) - 319);
            if (dx*dx + dy*dy > 332*332 || (end-y+2)*(320-2*m) > half) break;
            margin = m;
            end += 2;
        }
        if (end == y) return false;
        auto *buf = rotated_pixels + slot*half;
        rotor.strip<true>(buf, rotation, y, end, margin);
        if (!send_strip(disp, offset+margin, offset+y, offset+320-margin, offset+end, buf))
            return false;
        slot ^= 1;
        y = end;
    }
    return true;
}
void obd_configure_rotated_flush(lv_display_t *display) {
    ESP_ERROR_CHECK(lv_display_get_color_format(display) == LV_COLOR_FORMAT_RGB565 ? ESP_OK : ESP_ERR_NOT_SUPPORTED);
    // The BSP owns 50-row PSRAM buffers. Split one into two smaller draw
    // buffers so even narrow dirty rectangles fit the single DMA staging area.
    auto *buf = lv_display_get_buf_active(display);
    ESP_ERROR_CHECK(buf && buf->data && buf->data_size >= 2 * rotated_capacity
                        ? ESP_OK : ESP_ERR_INVALID_SIZE);
    auto *pixels = buf->data;
    lv_display_set_buffers(display, pixels, pixels + rotated_capacity,
                           rotated_capacity, LV_DISPLAY_RENDER_MODE_PARTIAL);
    esp_lv_adapter_draw_bitmap_callbacks_t callbacks = {};
    callbacks.custom_draw_bitmap = draw;
    ESP_ERROR_CHECK(esp_lv_adapter_set_draw_bitmap_callbacks(display, &callbacks, nullptr));
}
