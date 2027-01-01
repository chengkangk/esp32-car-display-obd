#include "runtime.hpp"
#include "material.hpp"
#include "display_port.hpp"
#include "bsp/esp-bsp.h"
#include "bsp/display.h"
#include "esp_check.h"
#include "nvs_flash.h"
#include "esp_log.h"

extern "C" void app_main() {
    // Do not erase NVS on initialization failure: preserve existing settings.
    ESP_ERROR_CHECK(nvs_flash_init());
    app::start_runtime();
    app::start_network();
    bsp_display_cfg_t display = {};
    display.lv_adapter_cfg = ESP_LV_ADAPTER_DEFAULT_CONFIG();
    // RPM redraws use nested LVGL layers for scaled labels and alpha images.
    display.lv_adapter_cfg.task_stack_size = 16 * 1024;
    // Decode on core 1 while core 0 renders the preceding frame.
    display.lv_adapter_cfg.task_core_id = 0;
    // Keep the CO5300 in its native address window. The flush callback rotates
    // the pixels and draw rectangle together before each transfer.
    display.rotation = ESP_LV_ADAPTER_ROTATE_0;
    display.tear_avoid_mode = ESP_LV_ADAPTER_TEAR_AVOID_MODE_NONE;
    // Original raw touch -> upright was (466-x,466-y). Inverse mapping for
    // clockwise panel rotation is now (466-y,x). The touch library mirrors
    // before swapping axes; CST9217 has no hardware mirror callbacks.
    display.touch_flags.swap_xy = 1;
    display.touch_flags.mirror_x = 0;
    display.touch_flags.mirror_y = 1;
    auto *screen = bsp_display_start_with_config(&display);
    ESP_ERROR_CHECK(screen ? ESP_OK : ESP_FAIL);
    ESP_ERROR_CHECK(bsp_display_brightness_set(app::kDefaultBrightness));
    app::init_material();
    // BSP 3.x returns esp_err_t (ESP_OK on success), not a boolean.
    ESP_ERROR_CHECK(bsp_display_lock(UINT32_MAX));
    obd_configure_rotated_flush(screen);
    ESP_LOGI("obd_boot", "Rotated viewport: 466x466, native CO5300 gap=(6,0), clockwise pixel rotation");
    ESP_LOGI("obd_boot", "Orientation: USB bottom, touch swap=1 mirror_x=0 mirror_y=1");
    app::create_ui();
    bsp_display_unlock();
    ESP_LOGI("obd_boot", "UI ready: Car Display; Auto/Touch, RPM, Perfect settings, Wi-Fi address");
}
