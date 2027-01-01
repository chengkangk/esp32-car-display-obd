#pragma once
#include "lvgl.h"
namespace app { struct WheelRotor; }
bool obd_draw_wheel(const app::WheelRotor &rotor, unsigned phase);
void obd_configure_rotated_flush(lv_display_t *display);
