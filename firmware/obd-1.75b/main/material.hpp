#pragma once
#include "lvgl.h"

namespace app {
enum class Media : unsigned { Car, Wheel, Gauge, Perfect };
bool init_material(); // Startup only, before constructing the GUI.
unsigned frame_count(Media media);
inline unsigned car_frame_count() { return frame_count(Media::Car); }
// GUI only. Wheel takes clockwise phase in 1/65536 turns, other streams take frame indices.
bool present_material(lv_obj_t *image, Media media, unsigned index, int auto_step = 0);
void stop_car_prefetch();
// Gauge uses a plain LVGL object so the transparent center can be skipped.
void draw_gauge(lv_event_t *event);
void sync_wheel_rows(lv_event_t *event);
bool present_wheel(lv_obj_t *image, unsigned phase, bool unobstructed, bool &advanced);
}
