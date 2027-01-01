#pragma once
#include "lvgl.h"
namespace app { struct WheelRotor; }
bool obd_draw_wheel(const app::WheelRotor &rotor, unsigned phase);
bool obd_draw_car(const lv_image_dsc_t &frame);
void obd_configure_rotated_flush(lv_display_t *display);
