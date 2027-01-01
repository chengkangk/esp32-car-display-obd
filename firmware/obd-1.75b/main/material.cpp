#include "sd_install.hpp"
#include "material.hpp"
#include "wheel_rotor.hpp"
#include "display_port.hpp"
#include "bsp/esp-bsp.h"
#include "esp_heap_caps.h"
#include "esp_jpeg_dec.h"
#include "esp_log.h"
#include "esp_rom_crc.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "miniz.h"
#include "src/misc/cache/instance/lv_image_cache.h"
#include "src/misc/lv_area_private.h"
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
// Only decode_task touches this workspace. The ROM convenience wrapper would
// put the ~11 KiB inflater on a task stack shared with SD and decoder calls.
tinfl_decompressor *inflater;
uint8_t *input;
unsigned max_input;
unsigned publications[2];
unsigned car_direct, car_send_us;
// One owner for the car file. Four predicted JPEGs plus the current
// request and a slot pinned by the decoder. Never cache unverified bytes.
struct CarPage {
    uint8_t *data = nullptr;
    unsigned index = none;
    bool valid = false;
};
CarPage pages[6];
CarPage *pinned;
TaskHandle_t reader;
SemaphoreHandle_t arrived;
unsigned demand = none;
int car_step;
unsigned cache_hits;
WheelRotor rotor;
bool wheel_fallback = false;
struct WheelReport { unsigned frames, ms, direct, max_gap; };
WheelReport report{};
bool can_blit = false;
unsigned direct_phase = none;
// The decoder owns the back slot until the GUI consumes it. Compare against
// the displayed frame here, keeping the PSRAM scan off the UI thread.
struct GaugeDamage {
    lv_area_t areas[20];
    unsigned count = 0;
    bool full = true;

    void compare(const uint8_t *front, const uint8_t *back) {
        count = 0;
        full = true;
        constexpr int step = 16, size = 466;
        for (int y = 0; y < size; y += step) {
            const int bottom = std::min(y + step, size);
            int left = -1;
            for (int x = 0; x < size; x += step) {
                const int bytes = std::min(step, size - x) * 4;
                bool changed = false;
                for (int row = y; row < bottom; ++row) {
                    const int offset = (row * size + x) * 4;
                    if (std::memcmp(front + offset, back + offset, bytes)) {
                        changed = true;
                        break;
                    }
                }
                if (changed && left < 0) left = x;
                if (left < 0 || (changed && x + step < size)) continue;
                if (count == sizeof(areas) / sizeof(areas[0])) return;
                areas[count++] = {left, y, changed ? size-1 : x-1, bottom-1};
                left = -1;
            }
        }
        full = false;
    }
} gauge_damage;
constexpr int gauge_border = 101; // 466 minus the transparent 264px center
bool gauge_hole[2];
// Only the decoder accesses this cache. Replacement packs may have a
// different design, so inspect the actual alpha channel once per frame.
int8_t gauge_layout[49] = {};
bool clear_center(const uint8_t *pixels) {
    for (int y = gauge_border; y < 466 - gauge_border; ++y)
        for (int x = gauge_border; x < 466 - gauge_border; ++x)
            if (pixels[(y * 466 + x) * 4 + 3]) return false;
    return true;
}
bool clear_disc(const uint8_t *pixels) {
    for (int y = 72; y < 394; ++y)
        for (int x = 72; x < 394; ++x) {
            const int dx = 2*x-465, dy = 2*y-465;
            if (dx*dx + dy*dy <= 332*332 && pixels[(y*466+x)*4+3]) return false;
        }
    return true;
}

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
bool read_index(Stream &s, unsigned kind, unsigned &capacity) {
    s.file = fopen(s.path, "rb");
    if (!s.file) return false;
    setvbuf(s.file, nullptr, _IONBF, 0);
    Header h;
    if (fread(&h, sizeof(h), 1, s.file) != 1 || memcmp(h.magic, "OBDSD001", 8) ||
        h.kind != kind || !h.count || h.count > 1440 || (s.expected && h.count != s.expected) ||
        ((h.width != s.width || h.height != s.height) &&
         !(kind == 0 && h.width == 368 && h.height == 272))) return false;
    const size_t table = h.count * sizeof(Entry);
    s.entries = reinterpret_cast<Entry *>(allocate(table));
    if (!s.entries || fread(s.entries, table, 1, s.file) != 1 ||
        esp_rom_crc32_le(0, reinterpret_cast<uint8_t *>(s.entries), table) != h.crc ||
        fseek(s.file, 0, SEEK_END) || ftell(s.file) != static_cast<long>(h.bytes)) return false;
    unsigned end = sizeof(h) + table;
    for (unsigned i = 0; i < h.count; ++i) {
        const auto &e = s.entries[i];
        if (e.offset != end || !e.size || e.size > 524288) return false;
        capacity = std::max(capacity, unsigned(e.size));
        end += e.size;
    }
    if (end != h.bytes) return false;
    s.count = h.count;
    s.width = h.width;
    s.height = h.height;
    return true;
}
bool open_stream(Stream &s, unsigned kind) {
    if (!read_index(s, kind, max_input)) return false;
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
    ESP_LOGI(tag, "%s: %u frames", s.path, s.count);
    return true;
}
bool read_frame(Stream &s, unsigned index, uint8_t *dest) {
    const Entry &e = s.entries[index];
    return !fseek(s.file, e.offset, SEEK_SET) && fread(dest, 1, e.size, s.file) == e.size &&
           esp_rom_crc32_le(0, dest, e.size) == e.crc;
}

// Cache metadata is protected by guard; all file I/O is outside it.
CarPage *find_page(unsigned index) {
    for (auto &p : pages) if (p.index == index) return &p;
    return nullptr;
}
unsigned distance_from(unsigned base, unsigned index, int step, unsigned count) {
    const unsigned delta = step < 0 ? base + count - index : index + count - base;
    return delta >= count ? delta - count : delta;
}
void read_car_task(void *) {
    auto &s = streams[0];
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        for (;;) {
            portENTER_CRITICAL(&guard);
            const unsigned base = s.requested;
            unsigned index = demand;
            if (index == none && car_step && base != none) {
                unsigned look = base;
                for (unsigned i = 0; i < std::min(5u, s.count); ++i) {
                    if (!find_page(look)) { index = look; break; }
                    look = car_step < 0 ? (look ? look-1 : s.count-1) :
                                          (look+1 == s.count ? 0 : look+1);
                }
            }
            CarPage *victim = nullptr;
            if (index != none) {
                for (auto &p : pages) {
                    if (&p == pinned) continue;
                    if (p.index == none || !car_step ||
                        distance_from(base, p.index, car_step, s.count) >= 5) {
                        victim = &p;
                        break;
                    }
                }
                // A direction change can put an outstanding demand outside
                // the new window. Demand always wins over speculation.
                if (!victim && demand != none) victim = pinned == pages ? &pages[1] : pages;
            }
            if (victim) victim->index = none;
            portEXIT_CRITICAL(&guard);
            if (!victim) break;
            const bool ok = read_frame(s, index, victim->data);
            portENTER_CRITICAL(&guard);
            victim->valid = ok;
            victim->index = index;
            const bool needed = demand == index;
            if (needed) {
                pinned = victim;
                demand = none;
            }
            portEXIT_CRITICAL(&guard);
            if (needed) xSemaphoreGive(arrived);
        }
    }
}
void start_reader() {
    auto &s = streams[0];
    if (!s.count) return;
    unsigned stride = 0;
    for (unsigned i = 0; i < s.count; ++i) stride = std::max(stride, unsigned(s.entries[i].size));
    stride = (stride + 15u) & ~15u;
    auto *pool = stride <= 65536 ? allocate(6*stride) : nullptr;
    if (pool) {
        for (unsigned i = 0; i < 6; ++i) pages[i].data = pool + i*stride;
        arrived = xSemaphoreCreateBinary();
        if (arrived && xTaskCreatePinnedToCore(read_car_task, "car_read", 6144, nullptr,
                                               7, &reader, 0) == pdPASS) {
            ESP_LOGI(tag, "Car read-ahead: 6 x %u bytes", stride);
            return;
        }
        if (arrived) vSemaphoreDelete(arrived);
        heap_caps_free(pool);
        reader = nullptr;
    }
    ESP_LOGW(tag, "Car read-ahead unavailable; using synchronous reads");
}

bool decode_payload(Stream &s, unsigned index, unsigned slot, uint8_t *input, int64_t &read_done) {
    const Entry &e = s.entries[index];
    read_done = esp_timer_get_time();
    auto &image = s.frames[slot];
    if (image.header.cf == LV_COLOR_FORMAT_ARGB8888) {
        tinfl_init(inflater);
        size_t in_size = e.size, out_size = image.data_size;
        const auto status = tinfl_decompress(inflater, input, &in_size, s.pixels[slot],
            s.pixels[slot], &out_size,
            TINFL_FLAG_PARSE_ZLIB_HEADER | TINFL_FLAG_USING_NON_WRAPPING_OUTPUT_BUF);
        if (status != TINFL_STATUS_DONE || in_size != e.size || out_size != image.data_size)
            return false;
        if (&s == &streams[static_cast<unsigned>(Media::Gauge)]) {
            if (!gauge_layout[index])
                gauge_layout[index] = !clear_center(s.pixels[slot]) ? -1 :
                                      clear_disc(s.pixels[slot]) ? 2 : 1;
            gauge_hole[slot] = gauge_layout[index] > 0;
            gauge_damage.full = true;
            if (can_blit && gauge_layout[index] == 2)
                gauge_damage.compare(s.pixels[1-slot], s.pixels[slot]);
        }
        return true;
    }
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
bool decode(Stream &s, unsigned index, unsigned slot, int64_t &read_done) {
    if (&s != streams || !reader)
        return read_frame(s, index, input) && decode_payload(s, index, slot, input, read_done);
    portENTER_CRITICAL(&guard);
    auto *page = find_page(index);
    if (page) {
        pinned = page;
        ++cache_hits;
    } else demand = index;
    portEXIT_CRITICAL(&guard);
    if (!page) {
        xTaskNotifyGive(reader);
        xSemaphoreTake(arrived, portMAX_DELAY);
        page = pinned;
    }
    const bool ok = page->valid && decode_payload(s, index, slot, page->data, read_done);
    portENTER_CRITICAL(&guard);
    if (!ok) page->index = none;
    pinned = nullptr;
    portEXIT_CRITICAL(&guard);
    return ok;
}
// Worker only. The very first request owns both untouched output slots.
bool render_wheel(Stream &s, unsigned phase, unsigned slot, int64_t &started) {
    if (!rotor.texture && !wheel_fallback) {
        auto *storage = reinterpret_cast<uint16_t *>(
            allocate(WheelRotor::pitch * WheelRotor::pitch * sizeof(uint16_t)));
        if (storage && decode(s, 0, slot, started)) {
            rotor.prepare(reinterpret_cast<const uint16_t *>(s.pixels[slot]), storage);
            // Pixels outside the fixed circular footprint stay black forever.
            for (auto *p : s.pixels) memset(p, 0, s.frames[0].data_size);
            ESP_LOGI(tag, "Wheel RAM rotation ready: native RGB565");
        } else {
            heap_caps_free(storage);
            wheel_fallback = true;
            ESP_LOGW(tag, "Wheel texture unavailable, using SD sequence");
        }
    }
    if (wheel_fallback) {
        const unsigned step = phase * s.count / WheelRotor::turn;
        return decode(s, step ? s.count - step : 0, slot, started);
    }
    started = esp_timer_get_time();
    rotor.render(reinterpret_cast<uint16_t *>(s.pixels[slot]), phase);
    return true;
}

void decode_task(void *) {
    bool gauge_reported = false;
    struct Stats {
        int64_t window, last, read_us, jpeg_us;
        unsigned samples, baseline;
    } stats[2] = {};
    unsigned direct_base = 0, send_base = 0, hit_base = 0;
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        portENTER_CRITICAL(&guard);
        const auto sample = report;
        report = {};
        portEXIT_CRITICAL(&guard);
        if (sample.ms)
            ESP_LOGI(tag, "wheel UI frames=%u interval_ms=%u direct=%u max_gap_ms=%u",
                     sample.frames, sample.ms, sample.direct, sample.max_gap);
        for (auto &s : streams) {
            portENTER_CRITICAL(&guard);
            const unsigned index = s.requested, slot = s.back;
            const bool pending = !s.ready && index != s.completed;
            portEXIT_CRITICAL(&guard);
            if (!pending) continue;
            const auto start = esp_timer_get_time();
            int64_t read_done = 0;
            const bool is_wheel = &s == &streams[static_cast<unsigned>(Media::Wheel)];
            const bool ok = is_wheel ? render_wheel(s, index, slot, read_done)
                                     : decode(s, index, slot, read_done);
            if (!ok) ESP_LOGE(tag, "Read/decode failed: %s frame %u", s.path, index);
            if (ok && !gauge_reported && &s == &streams[static_cast<unsigned>(Media::Gauge)]) {
                gauge_reported = true;
                ESP_LOGI(tag, "First RPM gauge decoded: frame=%u, decoder stack minimum free=%u",
                         index, unsigned(uxTaskGetStackHighWaterMark(nullptr)));
            }
            portENTER_CRITICAL(&guard);
            s.completed = index;
            s.ready = ok;
            s.failed = !ok;
            const auto kind = &s - streams;
            const unsigned shown = kind < 2 ? publications[kind] : 0;
            const unsigned direct = car_direct, send_us = car_send_us;
            portEXIT_CRITICAL(&guard);
            if (ok && kind < 2) {
                auto &[window, last, read_us, jpeg_us, samples, baseline] = stats[kind];
                const auto end = esp_timer_get_time();
                if (!window || start - last > 500000) {
                    if (!is_wheel) {
                        direct_base = direct;
                        send_base = send_us;
                        hit_base = cache_hits;
                    }
                    window = end;
                    baseline = shown;
                    samples = 0;
                    read_us = jpeg_us = 0;
                }
                if (kind == 0 && !samples && end == window) {
                    last = end;
                    continue; // The baseline decode precedes the measured interval.
                }
                last = end;
                read_us += read_done - start;
                jpeg_us += end - read_done;
                ++samples;
                if (end - window >= 3000000) {
                    if (!is_wheel) {
                        const unsigned sent = direct - direct_base;
                        ESP_LOGI(tag, "car UI frames=%u interval_ms=%u mean_wait_us=%u mean_jpeg_us=%u direct=%u mean_submit_us=%u hits=%u/%u",
                                 shown - baseline, unsigned((end-window)/1000),
                                 unsigned(read_us/samples), unsigned(jpeg_us/samples), sent,
                                 sent ? (send_us-send_base)/sent : 0, cache_hits-hit_base, samples);
                        hit_base = cache_hits;
                        direct_base = direct;
                        send_base = send_us;
                    } else if (rotor.texture) {
                        ESP_LOGI(tag, "wheel UI frames=%u interval_ms=%u mean_rotate_us=%u",
                                 shown - baseline, unsigned((end-window)/1000), unsigned(jpeg_us/samples));
                    } else {
                        ESP_LOGI(tag, "%s UI frames=%u interval_ms=%u mean_sd_crc_us=%u mean_jpeg_us=%u",
                                 kind ? "wheel" : "car", shown - baseline, unsigned((end-window)/1000),
                                 unsigned(read_us/samples), unsigned(jpeg_us/samples));
                    }
                    window = end;
                    baseline = shown;
                    samples = 0;
                    read_us = jpeg_us = 0;
                }
            }
        }
    }
}
}

const char *pack_path(unsigned kind) {
    return kind < 4 ? streams[kind].path : nullptr;
}
bool inspect_pack(const char *path, unsigned kind) {
    if (!pack_path(kind)) return false;
    const auto &spec = streams[kind];
    Stream staged{path, spec.width, spec.height, spec.expected};
    unsigned capacity = 0;
    const bool valid = read_index(staged, kind, capacity);
    close_stream(staged);
    return valid;
}

bool init_material() {
    if (bsp_sdcard_mount() != ESP_OK) {
        ESP_LOGE(tag, "SD mount failed");
        return false;
    }
    sd_install_window();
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
    const bool needs_inflater = frame_count(Media::Gauge) || frame_count(Media::Perfect);
    if (needs_inflater)
        inflater = reinterpret_cast<tinfl_decompressor *>(allocate(sizeof(tinfl_decompressor)));
    // Warm the initial gauge in the existing back buffer before the first RPM tap.
    if (frame_count(Media::Gauge)) streams[static_cast<unsigned>(Media::Gauge)].requested = 0;
    if (!input || (needs_inflater && !inflater) || jpeg_dec_open(&config, &decoder) != JPEG_ERR_OK ||
        xTaskCreatePinnedToCore(decode_task, "obd_sd", 12288, nullptr, 3, &worker, 1) != pdPASS) {
        if (decoder) jpeg_dec_close(decoder);
        heap_caps_free(input);
        heap_caps_free(inflater);
        for (auto &s : streams) close_stream(s);
        ESP_LOGE(tag, "SD decoder unavailable");
        return false;
    }
    start_reader();
    if (frame_count(Media::Gauge)) xTaskNotifyGive(worker);
    return true;
}
unsigned frame_count(Media media) { return streams[static_cast<unsigned>(media)].count; }

void draw_gauge(lv_event_t *event) {
    auto *obj = lv_event_get_target_obj(event);
    auto *src = static_cast<const lv_image_dsc_t *>(lv_obj_get_user_data(obj));
    if (!src) return;
    auto *layer = lv_event_get_layer(event);
    lv_area_t bounds;
    lv_obj_get_coords(obj, &bounds);
    lv_draw_image_dsc_t dsc;
    lv_draw_image_dsc_init(&dsc);
    dsc.base.obj = obj;
    dsc.src = src;
    const auto &s = streams[static_cast<unsigned>(Media::Gauge)];
    if (!gauge_hole[src == &s.frames[1]]) {
        lv_draw_image(layer, &dsc, &bounds);
        return;
    }
    const auto saved = layer->_clip_area;
    const auto [l, t, r, b] = bounds;
    constexpr int n = gauge_border;
    const lv_area_t bands[] = {
        {l, t, r, t+n-1}, {l, b-n+1, r, b},
        {l, t+n, l+n-1, b-n}, {r-n+1, t+n, r, b-n},
    };
    for (const auto &band : bands) {
        if (lv_area_intersect(&layer->_clip_area, &saved, &band))
            lv_draw_image(layer, &dsc, &bounds);
    }
    layer->_clip_area = saved;
}

void stop_car_prefetch() {
    portENTER_CRITICAL(&guard);
    car_step = 0;
    portEXIT_CRITICAL(&guard);
}
bool present_material(lv_obj_t *image, Media media, unsigned index, int auto_step) {
    auto &s = streams[static_cast<unsigned>(media)];
    if (!s.count) return false;
    index %= media == Media::Wheel ? WheelRotor::turn : s.count;
    portENTER_CRITICAL(&guard);
    const bool auto_play = media == Media::Car && auto_step != 0;
    const unsigned next = auto_step < 0 ? (index ? index-1 : s.count-1) :
                                         (index+1 == s.count ? 0 : index+1);
    if (media == Media::Car) car_step = auto_step;
    // A completed look-ahead frame stays queued until its 13.5s timeline
    // reaches it. If decoding fell behind, jump to the current target.
    const bool early = auto_play && s.ready && s.count > 2 && s.completed == next;
    const unsigned previous = s.requested;
    s.requested = auto_play && (early || index == s.completed) ? next : index;
    const unsigned slot = s.back;
    const bool ready = s.ready && !early, failed = s.failed;
    const bool pending = s.requested != s.completed;
    portEXIT_CRITICAL(&guard);
    if (reader && auto_play && previous != s.requested) xTaskNotifyGive(reader);
    if (ready) {
        const bool fast = auto_play && media == Media::Car && lv_image_get_src(image) &&
                          lv_display_is_invalidation_enabled(lv_display_get_default());
        if (media == Media::Gauge) {
            can_blit = gauge_layout[s.completed] == 2;
            lv_obj_set_user_data(image, &s.frames[slot]);
            if (gauge_damage.full) lv_obj_invalidate(image);
            else for (unsigned i = 0; i < gauge_damage.count; ++i)
                lv_obj_invalidate_area(image, &gauge_damage.areas[i]);
        } else {
            // Keep LVGL's front image current for pause, page changes and
            // redraws, without scheduling a second draw of the same frame.
            if (fast) lv_display_enable_invalidation(lv_display_get_default(), false);
            lv_image_set_src(image, &s.frames[slot]);
            if (fast) lv_display_enable_invalidation(lv_display_get_default(), true);
        }
        lv_image_cache_drop(&s.frames[1-slot]);
        portENTER_CRITICAL(&guard);
        s.back = 1-slot;
        s.ready = false;
        portEXIT_CRITICAL(&guard);
        // Decode into the released slot while DMA reads the new front.
        if (pending) xTaskNotifyGive(worker);
        const auto start = fast ? esp_timer_get_time() : 0;
        const bool sent = fast && obd_draw_car(s.frames[slot]);
        if (fast && !sent) lv_obj_invalidate(image);
        const unsigned elapsed = sent ? unsigned(esp_timer_get_time()-start) : 0;
        if (media == Media::Car || media == Media::Wheel) {
            portENTER_CRITICAL(&guard);
            ++publications[static_cast<unsigned>(media)];
            if (sent) {
                ++car_direct;
                car_send_us += elapsed;
            }
            portEXIT_CRITICAL(&guard);
        }
    } else if (pending) {
        xTaskNotifyGive(worker);
    }
    return !failed;
}

// A partial LVGL redraw (e.g. the edge of a digit or gauge tile) may
// overlap the direct strips. Supply just those rows at the same phase.
void sync_wheel_rows(lv_event_t *event) {
    if (direct_phase == none) return;
    auto *image = lv_event_get_target_obj(event);
    const auto *src = static_cast<const lv_image_dsc_t *>(lv_image_get_src(image));
    if (!src) return;
    lv_area_t bounds, clip;
    lv_obj_get_coords(image, &bounds);
    if (!lv_area_intersect(&clip, &bounds, &lv_event_get_layer(event)->_clip_area)) return;
    const int top = clip.y1 - bounds.y1;
    auto &s = streams[static_cast<unsigned>(Media::Wheel)];
    auto *pixels = reinterpret_cast<uint16_t *>(s.pixels[src == &s.frames[1]]);
    rotor.strip<false>(pixels + top * WheelRotor::side, WheelRotor::Rotation(direct_phase),
                       top, clip.y2 - bounds.y1 + 1, 0);
}

bool present_wheel(lv_obj_t *image, unsigned phase, bool unobstructed, bool &advanced) {
    static unsigned last_phase = none;
    static uint32_t start = 0, last = 0;
    static WheelReport window{};
    advanced = false;
    auto *src = static_cast<const lv_image_dsc_t *>(lv_image_get_src(image));
    if (!src) return present_material(image, Media::Wheel, 0);
    if (wheel_fallback) {
        const bool ok = present_material(image, Media::Wheel, phase);
        advanced = src != lv_image_get_src(image);
        return ok;
    }
    // The worker handed over the first frame and will never receive another
    // wheel request. Keep a valid LVGL image for full redraws and overlays.
    const bool changed = last_phase != phase;
    const bool direct = changed && unobstructed && can_blit && obd_draw_wheel(rotor, phase);
    if (!direct && (changed || direct_phase != none)) {
        auto &s = streams[static_cast<unsigned>(Media::Wheel)];
        lv_image_cache_drop(src);
        rotor.render(reinterpret_cast<uint16_t *>(s.pixels[src == &s.frames[1]]), phase);
        lv_obj_invalidate(image);
    }
    direct_phase = direct ? phase : none;
    if (!changed) return true;
    advanced = true;
    last_phase = phase;
    const uint32_t now = lv_tick_get();
    if (!start || now-last > 500) {
        start = now;
        window = {};
    } else {
        ++window.frames;
        window.direct += direct;
        window.max_gap = std::max(window.max_gap, unsigned(now-last));
        if (now-start >= 3000) {
            window.ms = now-start;
            portENTER_CRITICAL(&guard);
            report = window;
            portEXIT_CRITICAL(&guard);
            xTaskNotifyGive(worker);
            start = now;
            window = {};
        }
    }
    last = now;
    return true;
}
}
