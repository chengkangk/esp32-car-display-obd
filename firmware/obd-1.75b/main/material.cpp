#include "material.hpp"
#include "bsp/esp-bsp.h"
#include "esp_heap_caps.h"
#include "esp_jpeg_dec.h"
#include "esp_log.h"
#include "esp_rom_crc.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "miniz.h"
#include "src/misc/cache/instance/lv_image_cache.h"
#include <algorithm>
#include <cstdio>
#include <cstring>

#ifdef CONFIG_BSP_SD_FORMAT_ON_MOUNT_FAIL
#error "OBD must never format a card when mounting fails"
#endif

namespace app {
namespace {
constexpr char tag[] = "obd_sd";
constexpr unsigned none = UINT32_MAX;
struct Entry { uint32_t offset, size, crc; };
struct Header { char magic[8]; uint32_t kind, count, width, height, bytes, crc; };
static_assert(sizeof(Header) == 32 && sizeof(Entry) == 12);

struct Stream {
    const char *path;
    unsigned width, height, expected;
    FILE *file = nullptr;
    Entry *entries = nullptr;
    unsigned count = 0;
    lv_image_dsc_t frames[2] = {};
    uint8_t *pixels[2] = {};
    // The worker owns back until it marks it ready. The GUI returns the
    // previous front only after changing the source and dropping its cache.
    unsigned back = 0, requested = none, completed = none;
    bool ready = false, failed = false;
};
Stream streams[] = {
    {BSP_SD_MOUNT_POINT "/cars/frames.carpack", 360, 250, 0},
    {BSP_SD_MOUNT_POINT "/obd/wheel.bin", 320, 320, 360},
    {BSP_SD_MOUNT_POINT "/obd/gauge.bin", 466, 466, 49},
    {BSP_SD_MOUNT_POINT "/obd/perfect.bin", 466, 466, 33},
};
portMUX_TYPE guard = portMUX_INITIALIZER_UNLOCKED;
TaskHandle_t worker;
jpeg_dec_handle_t decoder;
uint8_t *input;
unsigned max_input;

uint8_t *allocate(size_t size) {
    return static_cast<uint8_t *>(heap_caps_aligned_alloc(16, size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
}
void close_stream(Stream &s) {
    if (s.file) fclose(s.file);
    heap_caps_free(s.entries);
    for (auto *p : s.pixels) heap_caps_free(p);
    s.file = nullptr;
    s.count = 0;
    s.entries = nullptr;
    s.pixels[0] = s.pixels[1] = nullptr;
}
bool open_stream(Stream &s, unsigned kind) {
    s.file = fopen(s.path, "rb");
    if (!s.file) return false;
    setvbuf(s.file, nullptr, _IONBF, 0);
    Header h;
    if (fread(&h, sizeof(h), 1, s.file) != 1 || memcmp(h.magic, "OBDSD001", 8) ||
        h.kind != kind || !h.count || h.count > 1440 || (s.expected && h.count != s.expected) ||
        h.width != s.width || h.height != s.height) return false;
    const size_t table = h.count * sizeof(Entry);
    s.entries = reinterpret_cast<Entry *>(allocate(table));
    if (!s.entries || fread(s.entries, table, 1, s.file) != 1 ||
        esp_rom_crc32_le(0, reinterpret_cast<uint8_t *>(s.entries), table) != h.crc ||
        fseek(s.file, 0, SEEK_END) || ftell(s.file) != static_cast<long>(h.bytes)) return false;
    unsigned end = sizeof(h) + table;
    for (unsigned i = 0; i < h.count; ++i) {
        const auto &e = s.entries[i];
        if (e.offset != end || !e.size || e.size > 524288) return false;
        max_input = std::max(max_input, unsigned(e.size));
        end += e.size;
    }
    if (end != h.bytes) return false;
    const bool alpha = kind >= 2;
    for (unsigned i = 0; i < 2; ++i) {
        auto &image = s.frames[i];
        image.header.magic = LV_IMAGE_HEADER_MAGIC;
        image.header.cf = alpha ? LV_COLOR_FORMAT_ARGB8888 : LV_COLOR_FORMAT_RGB565;
        image.header.w = s.width;
        image.header.h = s.height;
        image.header.stride = s.width * (alpha ? 4 : 2);
        image.data_size = image.header.stride * s.height;
        const unsigned padded = ((s.width + 15) & ~15u) * ((s.height + 15) & ~15u) * 2;
        s.pixels[i] = allocate(alpha ? image.data_size : padded);
        if (!s.pixels[i]) return false;
        image.data = s.pixels[i];
    }
    s.count = h.count;
    ESP_LOGI(tag, "%s: %u frames", s.path, s.count);
    return true;
}
bool decode(Stream &s, unsigned index, unsigned slot) {
    const Entry &e = s.entries[index];
    if (fseek(s.file, e.offset, SEEK_SET) || fread(input, 1, e.size, s.file) != e.size ||
        esp_rom_crc32_le(0, input, e.size) != e.crc) return false;
    auto &image = s.frames[slot];
    if (image.header.cf == LV_COLOR_FORMAT_ARGB8888)
        return tinfl_decompress_mem_to_mem(s.pixels[slot], image.data_size, input, e.size,
                                          TINFL_FLAG_PARSE_ZLIB_HEADER) == image.data_size;
    jpeg_dec_io_t io = {};
    io.inbuf = input;
    io.inbuf_len = e.size;
    io.outbuf = s.pixels[slot];
    jpeg_dec_header_info_t info = {};
    int bytes = 0;
    return jpeg_dec_parse_header(decoder, &io, &info) == JPEG_ERR_OK &&
           info.width == s.width && info.height == s.height &&
           jpeg_dec_get_outbuf_len(decoder, &bytes) == JPEG_ERR_OK && bytes > 0 &&
           unsigned(bytes) <= ((s.width + 15) & ~15u) * ((s.height + 15) & ~15u) * 2 &&
           jpeg_dec_process(decoder, &io) == JPEG_ERR_OK;
}
void decode_task(void *) {
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        for (auto &s : streams) {
            portENTER_CRITICAL(&guard);
            const unsigned index = s.requested, slot = s.back;
            const bool pending = !s.ready && index != s.completed;
            portEXIT_CRITICAL(&guard);
            if (!pending) continue;
            const bool ok = decode(s, index, slot);
            if (!ok) ESP_LOGE(tag, "Read/decode failed: %s frame %u", s.path, index);
            portENTER_CRITICAL(&guard);
            s.completed = index;
            s.ready = ok;
            s.failed = !ok;
            portEXIT_CRITICAL(&guard);
        }
    }
}
}

bool init_material() {
    if (bsp_sdcard_mount() != ESP_OK) {
        ESP_LOGE(tag, "SD mount failed");
        return false;
    }
    unsigned kind = 0;
    for (auto &s : streams) {
        if (!open_stream(s, kind++)) {
            ESP_LOGE(tag, "Unavailable or invalid pack: %s", s.path);
            close_stream(s);
        }
    }
    jpeg_dec_config_t config = DEFAULT_JPEG_DEC_CONFIG();
    config.output_type = JPEG_PIXEL_FORMAT_RGB565_LE;
    input = max_input ? allocate(max_input) : nullptr;
    if (!input || jpeg_dec_open(&config, &decoder) != JPEG_ERR_OK ||
        xTaskCreatePinnedToCore(decode_task, "obd_sd", 12288, nullptr, 3, &worker, 1) != pdPASS) {
        if (decoder) jpeg_dec_close(decoder);
        heap_caps_free(input);
        for (auto &s : streams) close_stream(s);
        ESP_LOGE(tag, "SD decoder unavailable");
        return false;
    }
    return true;
}
unsigned frame_count(Media media) { return streams[static_cast<unsigned>(media)].count; }

bool present_material(lv_obj_t *image, Media media, unsigned index) {
    auto &s = streams[static_cast<unsigned>(media)];
    if (!s.count) return false;
    index %= s.count;
    portENTER_CRITICAL(&guard);
    s.requested = index;
    const unsigned slot = s.back;
    const bool ready = s.ready, failed = s.failed;
    const bool pending = index != s.completed;
    portEXIT_CRITICAL(&guard);
    if (ready) {
        lv_image_set_src(image, &s.frames[slot]);
        lv_image_cache_drop(&s.frames[1-slot]);
        portENTER_CRITICAL(&guard);
        s.back = 1-slot;
        s.ready = false;
        portEXIT_CRITICAL(&guard);
    }
    if (pending) xTaskNotifyGive(worker);
    return !failed;
}
}
