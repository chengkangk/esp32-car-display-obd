#pragma once
#include "lvgl.h"

namespace app {
enum class Media : unsigned { Car, Wheel, Gauge, Perfect };
bool init_material(); // Startup only, before constructing the GUI.
unsigned frame_count(Media media);
inline unsigned car_frame_count() { return frame_count(Media::Car); }
// GUI only. Queue latest index and publish completed buffers without waiting for SD.
bool present_material(lv_obj_t *image, Media media, unsigned index);
}
