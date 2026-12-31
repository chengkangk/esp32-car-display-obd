#pragma once

namespace app {
// Boot only, between BSP mount and opening any playback streams.
void sd_install_window();
const char *pack_path(unsigned kind);
bool inspect_pack(const char *path, unsigned kind);
}
