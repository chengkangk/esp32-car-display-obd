#include "settings_services.hpp"
#include "runtime.hpp"
#include "material.hpp"
#include "wheel_rotor.hpp"
#include "TouchControl.hpp"
#include "lvgl.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdint>
#include <cstring>

namespace app {
namespace {
constexpr uint32_t background = 0x000000, muted = 0x9b4300, accent = 0xff7200;
constexpr int screen_size = 466, screen_radius = screen_size / 2;
constexpr int model_width = 368, model_height = 272;
constexpr int content_radius = screen_radius - 4;
constexpr int model_half_width = model_width / 2, model_half_height = model_height / 2;
static_assert(model_half_width * model_half_width + model_half_height * model_half_height <=
              content_radius * content_radius, "The full centered car frame must fit the round viewport");
enum class Page { Model, Settings, Dashboard, Editor, Network };
Page page = Page::Model;
Page settings_origin = Page::Model;
lv_obj_t *pages[5];
lv_obj_t *rpm_label, *speed_label, *temperature, *status;
lv_obj_t *digit_values[4], *editor_hint, *arrow_up, *arrow_down;
lv_obj_t *digital_group, *wheel_group, *wheel_rpm, *gauge, *effect, *model_error;
constexpr int digit_start = 149, digit_stride = 56;
bool wheel = false, wheel_available = true;
float wheel_phase = 0, wheel_speed = 0;
lv_obj_t *mode_buttons[3], *brightness_slider, *brightness_label;
lv_obj_t *wifi_status, *wifi_choices, *wifi_switch, *wifi_refresh, *wifi_spinner;
lv_obj_t *wifi_network_rows, *wifi_password_page, *wifi_password_title, *wifi_password;
WifiList wifi_networks;
bool wifi_scan_on_entry = false;
bool network_for_rpm = false, wifi_switch_pending = false;
char wifi_selected_ssid[33];
Page wifi_return_page = Page::Model;
lv_obj_t *model_image = nullptr, *dashboard_image = nullptr;
View view;
bool send(Action action, int value);
bool automatic = false, auto_running = false, rpm_mode = false, holding = false, moved = false, consumed = false;
int auto_direction = 1; // Right swipe, as in the base Car Display.
lv_point_t pressed;
int last_x = 0, drag_pixels = 0;
ObdTouchInertia inertia;
ObdAutoControl auto_control;
obd::Millis pressed_at = 0, frame_at = 0;
unsigned model_frame = 0;

lv_obj_t *label(lv_obj_t *parent, const char *text, int x, int y,
                const lv_font_t *font = &lv_font_montserrat_16, uint32_t color = 0xffffff) {
    auto *obj = lv_label_create(parent);
    lv_label_set_text(obj, text);
    lv_obj_set_style_text_font(obj, font, 0);
    lv_obj_set_style_text_color(obj, lv_color_hex(color), 0);
    lv_obj_align(obj, LV_ALIGN_TOP_MID, x, y);
    return obj;
}

enum class Icon { Engine, Rpm, Speed, Coolant, Up, Down };
extern const uint8_t engine_data[] asm("_binary_obd_engine_start");
extern const uint8_t rpm_data[] asm("_binary_obd_rpm_start");
extern const uint8_t speed_data[] asm("_binary_obd_speed_start");
extern const uint8_t coolant_data[] asm("_binary_obd_coolant_start");
extern const uint8_t up_data[] asm("_binary_obd_up_start");
extern const uint8_t down_data[] asm("_binary_obd_down_start");

lv_obj_t *picture(lv_obj_t *parent, int x, int y) {
    auto *obj = lv_image_create(parent);
    lv_obj_remove_flag(obj, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_align(obj, LV_ALIGN_CENTER, x, y);
    return obj;
}
lv_obj_t *icon(lv_obj_t *parent, Icon id, int x, int y, int width) {
    struct Asset { const uint8_t *data; unsigned w, h; };
    static const Asset assets[] = {{engine_data,83,62}, {rpm_data,98,47}, {speed_data,101,27},
                                   {coolant_data,76,73}, {up_data,32,24}, {down_data,32,24}};
    static lv_image_dsc_t images[6] = {};
    const unsigned i = static_cast<unsigned>(id);
    auto &img = images[i];
    const auto &src = assets[i];
    if (!img.data) {
        img.header.magic = LV_IMAGE_HEADER_MAGIC;
        img.header.cf = LV_COLOR_FORMAT_ARGB8888;
        img.header.w = src.w;
        img.header.h = src.h;
        img.header.stride = src.w * 4;
        img.data_size = src.w * src.h * 4;
        img.data = src.data;
    }
    auto *obj = picture(parent, x - screen_radius, y - screen_radius);
    lv_image_set_src(obj, &img);
    lv_image_set_scale(obj, width * 256 / src.w);
    return obj;
}
lv_obj_t *group(lv_obj_t *parent) {
    auto *obj = lv_obj_create(parent);
    lv_obj_remove_style_all(obj);
    lv_obj_set_size(obj, screen_size, screen_size);
    lv_obj_remove_flag(obj, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(obj, LV_OBJ_FLAG_SCROLLABLE);
    return obj;
}
lv_obj_t *large_text(lv_obj_t *parent, const char *text, int x, int y, int scale) {
    auto *obj = label(parent, text, 0, 0, &lv_font_montserrat_48);
    lv_obj_align(obj, LV_ALIGN_CENTER, x - screen_radius, y - screen_radius);
    lv_obj_set_style_transform_pivot_x(obj, lv_pct(50), 0);
    lv_obj_set_style_transform_pivot_y(obj, lv_pct(50), 0);
    lv_obj_set_style_transform_scale(obj, scale, 0);
    return obj;
}
void sync_wheel_refresh() {
    frame_at = 0;
    auto *timer = lv_display_get_refr_timer(lv_display_get_default());
    const bool active = wheel && page == Page::Dashboard;
    lv_timer_set_period(timer, active ? 16 : LV_DEF_REFR_PERIOD);
    if (active) lv_timer_resume(timer);
}

// Use direct strips only when no overlay needs compositing.
void refresh_wheel(lv_event_t *) {
    if (!wheel || page != Page::Dashboard) return;
    const auto time = now();
    const float dt = frame_at ? std::min(0.1f, float(time - frame_at) / 1000.f) : 0;
    frame_at = time;
    const float target = view.dashboard.wheel_turns_per_second;
    if (!target) wheel_speed = 0;
    else wheel_speed += (target - wheel_speed) * dt / (0.13f + dt);
    wheel_phase += wheel_speed * dt;
    wheel_phase -= std::floor(wheel_phase);
    const unsigned index = unsigned(wheel_phase * WheelRotor::turn);
    bool advanced = false;
    const bool clear = lv_obj_has_flag(effect, LV_OBJ_FLAG_HIDDEN) && !*lv_label_get_text(status);
    wheel_available = present_wheel(dashboard_image, index, clear, advanced);
    auto *timer = lv_display_get_refr_timer(lv_display_get_default());
    lv_timer_set_period(timer, !advanced && wheel_speed > 0 && wheel_available ? 3 : 16);
    lv_timer_resume(timer);
}
void set_wheel(bool enabled) {
    wheel = enabled;
    lv_obj_set_flag(digital_group, LV_OBJ_FLAG_HIDDEN, enabled);
    lv_obj_set_flag(wheel_group, LV_OBJ_FLAG_HIDDEN, !enabled);
    lv_obj_set_flag(dashboard_image, LV_OBJ_FLAG_HIDDEN, !enabled);
    sync_wheel_refresh();
}
void create_instruments(lv_obj_t *dashboard, lv_obj_t *editor) {
    // The opaque 320x320 JPEG corners intersect the ring. Paint the wheel
    // first so the original transparent gauge and its glow stay above it.
    dashboard_image = picture(dashboard, 0, 0);
    gauge = group(dashboard);
    lv_obj_remove_flag(gauge, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(gauge, draw_gauge, LV_EVENT_DRAW_MAIN, nullptr);
    digital_group = group(dashboard);
    rpm_label = large_text(digital_group, "--", 233, 142, 400);
    icon(digital_group, Icon::Engine, 191, 220, 60);
    icon(digital_group, Icon::Rpm, 276, 223, 78);
    speed_label = large_text(digital_group, "--", 167, 309, 198);
    temperature = large_text(digital_group, "--", 321, 309, 198);
    icon(digital_group, Icon::Speed, 167, 355, 88);
    icon(digital_group, Icon::Coolant, 320, 350, 40);

    wheel_group = group(dashboard);
    wheel_rpm = large_text(wheel_group, "--", 232, 419, 225);
    icon(wheel_group, Icon::Engine, 307, 419, 24);
    icon(wheel_group, Icon::Rpm, 340, 412, 40);
    set_wheel(false);
    status = label(dashboard, "", 0, 378, &lv_font_montserrat_16, accent);
    effect = picture(dashboard, 0, 0);
    lv_obj_add_flag(effect, LV_OBJ_FLAG_HIDDEN);

    for (int i = 0; i < 4; ++i)
        digit_values[i] = large_text(editor, "0", digit_start + i * digit_stride, 128, 400);
    arrow_up = icon(editor, Icon::Up, digit_start, 72, 32);
    arrow_down = icon(editor, Icon::Down, digit_start, 184, 32);
    icon(editor, Icon::Engine, 176, 251, 83);
    icon(editor, Icon::Rpm, 294, 254, 98);
    large_text(editor, "SET", 233, 354, 430);
    editor_hint = label(editor, "", 0, 404, &lv_font_montserrat_16, accent);
}

void close_wifi_password() {
    lv_textarea_set_text(wifi_password, "");
    lv_obj_add_flag(wifi_password_page, LV_OBJ_FLAG_HIDDEN);
    lv_obj_remove_flag(wifi_choices, LV_OBJ_FLAG_HIDDEN);
    lv_obj_remove_flag(wifi_status, LV_OBJ_FLAG_HIDDEN);
    lv_obj_remove_flag(wifi_refresh, LV_OBJ_FLAG_HIDDEN);
}
void show(Page next) {
    if (page == Page::Editor && view.editing && next != Page::Editor) return;
    const bool changed = page != next;
    if (changed && page == Page::Model) stop_car_prefetch();
    if (changed && page == Page::Network) {
        close_wifi_password();
        network_for_rpm = false;
        wifi_switch_pending = false;
    }
    page = next;
    if (changed) sync_wheel_refresh();
    if (changed && next == Page::Network) wifi_scan_on_entry = true;
    for (unsigned i = 0; i < 5; ++i) {
        if (i == static_cast<unsigned>(page)) lv_obj_remove_flag(pages[i], LV_OBJ_FLAG_HIDDEN);
        else lv_obj_add_flag(pages[i], LV_OBJ_FLAG_HIDDEN);
    }
    holding = false;
    if (next != Page::Model) inertia.cancel();
    auto_control.reset(lv_tick_get()); // A hidden page must not accumulate rotation time.
}
void step_model(int32_t frames) {
    if (!frames) return;
    const unsigned count = car_frame_count() ? car_frame_count() : 720;
    model_frame = touch_frame_step(model_frame, frames, count);
}
void update_mode_buttons() {
    for (int i = 0; i < 3; ++i) {
        const bool selected = i == (rpm_mode ? 2 : automatic ? 0 : 1);
        if (selected) lv_obj_add_state(mode_buttons[i], LV_STATE_CHECKED);
        else lv_obj_remove_state(mode_buttons[i], LV_STATE_CHECKED);
    }
}
void select_mode(lv_event_t *event) {
    const int choice = static_cast<int>(reinterpret_cast<intptr_t>(lv_event_get_user_data(event)));
    if (choice == 3) {
        wifi_return_page = settings_origin;
        network_for_rpm = false;
        wifi_switch_pending = false;
        show(Page::Network);
        return;
    }
    if (choice == 2) {
        if (!rpm_mode) set_wheel(false);
        rpm_mode = true;
        auto_running = false;
        WifiList latest;
        const bool connected = wifi_list(latest) && latest.enabled && latest.connected_ssid[0] &&
            std::strncmp(view.address, "http://", 7) == 0;
        network_for_rpm = !connected;
        show(connected ? Page::Dashboard : Page::Network);
        return;
    }
    rpm_mode = false;
    automatic = choice == 0;
    auto_running = automatic;
    inertia.cancel();
    show(Page::Model);
}
void set_brightness(lv_event_t *event) {
    const int value = lv_slider_get_value(brightness_slider);
    lv_label_set_text_fmt(brightness_label, "%d%%", value);
    if (lv_event_get_code(event) == LV_EVENT_RELEASED) send(Action::Brightness, value);
}
void navigate(lv_event_t *event) {
    const auto destination = static_cast<Page>(reinterpret_cast<uintptr_t>(lv_event_get_user_data(event)));
    show(destination);
}
lv_obj_t *button(lv_obj_t *parent, const char *text, int x, int y, int width, Page destination) {
    auto *obj = lv_button_create(parent);
    lv_obj_set_size(obj, width, 48);
    lv_obj_align(obj, LV_ALIGN_TOP_MID, x, y);
    lv_obj_set_style_bg_color(obj, lv_color_hex(0x202b36), 0);
    auto *caption = lv_label_create(obj);
    lv_label_set_text(caption, text); lv_obj_center(caption);
    lv_obj_add_event_cb(obj, navigate, LV_EVENT_CLICKED,
                       reinterpret_cast<void *>(static_cast<uintptr_t>(destination)));
    return obj;
}
bool send(Action action, int value = 0) {
    Command cmd; cmd.action = action; cmd.value = value;
    const bool queued = post(cmd);
    if (!queued && page == Page::Editor) lv_label_set_text(editor_hint, "Busy. Try again.");
    return queued;
}
void touch(lv_event_t *event) {
    auto *input = lv_indev_active();
    if (!input) return;
    lv_point_t point;
    lv_indev_get_point(input, &point);
    switch (lv_event_get_code(event)) {
    case LV_EVENT_PRESSED:
        pressed = point; pressed_at = now();
        holding = true; moved = consumed = false;
        if (page == Page::Model) {
            last_x = point.x;
            drag_pixels = 0;
            if (!automatic) inertia.press(lv_tick_get());
        }
        break;
    case LV_EVENT_PRESSING:
        if (std::abs(point.x - pressed.x) >= 8 || std::abs(point.y - pressed.y) >= 8) moved = true;
        if (page == Page::Model && automatic && holding && moved) {
            const int delta = point.x - last_x;
            if (std::abs(delta) >= 3) {
                const int direction = delta < 0 ? -1 : 1;
                if (direction != auto_direction || !auto_running) auto_control.reset(lv_tick_get());
                auto_direction = direction;
                auto_running = true;
                last_x = point.x;
            }
        }
        if (page == Page::Model && !automatic && holding && moved) {
            const int delta = point.x - last_x;
            inertia.sample(delta, lv_tick_get());
            drag_pixels += delta;
            last_x = point.x;
            const int frames = drag_pixels / 2;
            drag_pixels %= 2;
            step_model(frames);
        }
        break;
    case LV_EVENT_RELEASED: {
        const int dx = point.x - pressed.x, dy = point.y - pressed.y;
        if (std::abs(dx) >= 8 || std::abs(dy) >= 8) moved = true;
        if (holding && !consumed && page == Page::Dashboard &&
            std::abs(dx) >= 44 && std::abs(dx) > std::abs(dy)) {
            set_wheel(!wheel);
            consumed = true;
        }
        if (holding && !consumed && page == Page::Editor) {
            const int column = (pressed.x - digit_start + digit_stride / 2);
            if (!moved && column >= 0 && column < 4 * digit_stride &&
                pressed.y >= 64 && pressed.y <= 192)
                send(Action::SelectDigit, column / digit_stride);
            if (std::abs(dy) >= 24 && std::abs(dy) > std::abs(dx))
                send(Action::AdjustDigit, dy < 0 ? 1 : -1);
        }

        if (page == Page::Model && automatic && holding && !moved && !consumed) {
            auto_running = !auto_running;
            auto_control.reset(lv_tick_get());
        }
        if (page == Page::Model && !automatic) {
            if (holding && moved) inertia.release(lv_tick_get());
            else inertia.cancel();
        }
        if ((page == Page::Model || page == Page::Dashboard) && holding && !moved && !consumed) {
            settings_origin = page;
            lv_slider_set_value(brightness_slider, view.brightness, LV_ANIM_OFF);
            lv_label_set_text_fmt(brightness_label, "%d%%", view.brightness);
            show(Page::Settings);
            update_mode_buttons();
        }
        holding = false;
        break;
    }
    case LV_EVENT_PRESS_LOST: holding = false; inertia.cancel(); break;
    default: break;
    }
}
void create_settings(lv_obj_t *settings) {
    lv_obj_set_style_bg_color(settings, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(settings, LV_OPA_COVER, 0);
    lv_obj_set_style_text_color(settings, lv_color_white(), 0);
    lv_obj_set_style_radius(settings, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_border_color(settings, lv_color_hex(accent), 0);
    lv_obj_set_style_border_width(settings, 1, 0);
    auto *heading = label(settings, "SETTINGS", -95, 94, &lv_font_montserrat_28);
    lv_obj_set_style_text_color(heading, lv_color_white(), 0);
    auto *close = button(settings, LV_SYMBOL_CLOSE, 145, 92, 48, Page::Model);
    lv_obj_remove_event_cb(close, navigate);
    lv_obj_add_event_cb(close, [](lv_event_t *) {
        if (settings_origin == Page::Model) rpm_mode = false;
        show(settings_origin == Page::Dashboard && std::strncmp(view.address, "http://", 7) != 0 ?
             Page::Network : settings_origin);
    }, LV_EVENT_CLICKED, nullptr);
    lv_obj_set_style_radius(close, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(close, lv_color_hex(accent), 0);
    lv_obj_set_style_text_color(close, lv_color_black(), 0);

    auto *card = lv_obj_create(settings);
    lv_obj_set_pos(card, 60, 162);
    lv_obj_set_size(card, 346, 116);
    lv_obj_set_style_radius(card, 18, 0);
    lv_obj_set_style_bg_color(card, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(card, LV_OPA_COVER, 0);
    lv_obj_set_style_text_color(card, lv_color_white(), 0);
    lv_obj_set_style_border_color(card, lv_color_hex(accent), 0);
    lv_obj_set_style_border_width(card, 4, 0);
    lv_obj_remove_flag(card, LV_OBJ_FLAG_SCROLLABLE);
    auto *sun = lv_obj_create(card);
    lv_obj_remove_style_all(sun);
    lv_obj_set_pos(sun, 17, 24);
    lv_obj_set_size(sun, 16, 16);
    lv_obj_set_style_radius(sun, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(sun, lv_color_hex(accent), 0);
    lv_obj_set_style_bg_opa(sun, LV_OPA_COVER, 0);
    lv_obj_remove_flag(sun, LV_OBJ_FLAG_CLICKABLE);
    static const lv_point_precise_t rays[8][2] = {
        {{25, 13}, {25, 19}}, {{25, 45}, {25, 51}},
        {{4, 32}, {10, 32}}, {{40, 32}, {46, 32}},
        {{10, 17}, {15, 22}}, {{35, 42}, {40, 47}},
        {{10, 47}, {15, 42}}, {{35, 22}, {40, 17}},
    };
    for (const auto &points : rays) {
        auto *ray = lv_line_create(card);
        lv_line_set_points(ray, points, 2);
        lv_obj_set_style_line_width(ray, 2, 0);
        lv_obj_set_style_line_color(ray, lv_color_hex(accent), 0);
        lv_obj_remove_flag(ray, LV_OBJ_FLAG_CLICKABLE);
    }
    auto *title = lv_label_create(card);
    lv_label_set_text(title, "Brightness");
    lv_obj_set_pos(title, 53, 21);
    lv_obj_set_style_text_font(title, &lv_font_montserrat_20, 0);
    brightness_label = lv_label_create(card);
    lv_label_set_text_fmt(brightness_label, "%d%%", kDefaultBrightness);
    lv_obj_set_style_text_font(brightness_label, &lv_font_montserrat_20, 0);
    lv_obj_align(brightness_label, LV_ALIGN_TOP_RIGHT, -17, 21);
    brightness_slider = lv_slider_create(card);
    lv_obj_set_pos(brightness_slider, 55, 76);
    lv_obj_set_size(brightness_slider, 266, 6);
    lv_slider_set_range(brightness_slider, 10, 100);
    lv_slider_set_value(brightness_slider, view.brightness, LV_ANIM_OFF);
    lv_obj_set_style_bg_color(brightness_slider, lv_color_hex(muted), LV_PART_MAIN);
    lv_obj_set_style_bg_color(brightness_slider, lv_color_hex(accent), LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(brightness_slider, lv_color_white(), LV_PART_KNOB);
    lv_obj_set_style_pad_all(brightness_slider, 5, LV_PART_KNOB);
    lv_obj_add_event_cb(brightness_slider, set_brightness, LV_EVENT_VALUE_CHANGED, nullptr);
    lv_obj_add_event_cb(brightness_slider, set_brightness, LV_EVENT_RELEASED, nullptr);

    auto *choices = lv_obj_create(settings);
    lv_obj_remove_style_all(choices);
    lv_obj_set_pos(choices, 65, 310);
    lv_obj_set_size(choices, 336, 74);
    lv_obj_set_style_radius(choices, 16, 0);
    lv_obj_set_style_bg_color(choices, lv_color_hex(muted), 0);
    lv_obj_set_style_bg_opa(choices, LV_OPA_COVER, 0);
    lv_obj_remove_flag(choices, LV_OBJ_FLAG_SCROLLABLE);
    const char *names[] = {LV_SYMBOL_REFRESH " Auto", "Touch", "RPM", "Wi-Fi"};
    for (int i = 0; i < 4; ++i) {
        auto *choice = lv_button_create(choices);
        if (i < 3) mode_buttons[i] = choice;
        lv_obj_remove_style_all(choice);
        lv_obj_set_pos(choice, 3 + i * 83, 3);
        lv_obj_set_size(choice, 82, 68);
        lv_obj_set_style_radius(choice, 14, 0);
        lv_obj_set_style_bg_color(choice, lv_color_hex(muted), 0);
        lv_obj_set_style_bg_color(choice, lv_color_hex(accent), LV_STATE_CHECKED);
        lv_obj_set_style_bg_opa(choice, LV_OPA_COVER, 0);
        lv_obj_set_style_text_color(choice, lv_color_white(), 0);
        lv_obj_set_style_text_color(choice, lv_color_black(), LV_STATE_CHECKED);
        auto *caption = lv_label_create(choice);
        lv_label_set_text(caption, names[i]);
        lv_obj_center(caption);
        lv_obj_add_event_cb(choice, select_mode, LV_EVENT_CLICKED,
                            reinterpret_cast<void *>(static_cast<intptr_t>(i)));
    }
}
void submit_wifi(const char *password) {
    if (!wifi_join(wifi_selected_ssid, password)) {
        auto *message = lv_obj_has_flag(wifi_password_page, LV_OBJ_FLAG_HIDDEN) ?
            wifi_status : wifi_password_title;
        lv_label_set_text(message, "Wi-Fi busy. Try again.");
        return;
    }
    wifi_switch_pending = !network_for_rpm;
    close_wifi_password();
}

void choose_wifi(lv_event_t *event) {
    const auto index = static_cast<unsigned>(reinterpret_cast<uintptr_t>(lv_event_get_user_data(event)));
    if (wifi_networks.activity != WifiActivity::Idle || index >= wifi_networks.count) return;
    std::strcpy(wifi_selected_ssid, wifi_networks.ssids[index]);
    if (!wifi_networks.secured[index]) {
        submit_wifi("");
        return;
    }
    lv_label_set_text_fmt(wifi_password_title, "Connect to %s", wifi_selected_ssid);
    lv_obj_add_flag(wifi_choices, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(wifi_status, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(wifi_refresh, LV_OBJ_FLAG_HIDDEN);
    lv_obj_remove_flag(wifi_password_page, LV_OBJ_FLAG_HIDDEN);
}

constexpr uint32_t wlan_surface = 0x242426, wlan_pressed = 0x343438, wlan_border = 0x3a3a3c;
constexpr uint32_t wlan_secondary = 0xa7a7ad, wlan_accent = 0x00bfff;
constexpr int wlan_width = 326;

lv_obj_t *wifi_row(lv_obj_t *list, const char *text) {
    auto *row = lv_list_add_button(list, nullptr, text);
    lv_obj_set_size(row, lv_pct(100), 72);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_hor(row, 14, 0);
    lv_obj_set_style_pad_column(row, 8, 0);
    lv_obj_set_style_radius(row, 14, 0);
    lv_obj_set_style_border_width(row, 0, 0);
    lv_obj_set_style_shadow_width(row, 0, 0);
    lv_obj_set_style_bg_color(row, lv_color_hex(wlan_surface), 0);
    lv_obj_set_style_bg_color(row, lv_color_hex(wlan_pressed), LV_STATE_PRESSED);
    lv_obj_set_style_text_color(row, lv_color_white(), 0);
    lv_obj_set_style_text_font(row, &lv_font_montserrat_20, 0);
    lv_label_set_long_mode(lv_obj_get_child(row, 0), LV_LABEL_LONG_MODE_DOTS);
    return row;
}

void wifi_section(lv_obj_t *list, const char *text) {
    auto *section = lv_list_add_text(list, text);
    lv_obj_set_style_bg_opa(section, LV_OPA_TRANSP, 0);
    lv_obj_set_style_pad_left(section, 4, 0);
    lv_obj_set_style_pad_top(section, 8, 0);
    lv_obj_set_style_text_color(section, lv_color_hex(wlan_secondary), 0);
}

void wifi_row_icon(lv_obj_t *row, const char *symbol, lv_opa_t opacity = LV_OPA_COVER) {
    auto *icon = lv_label_create(row);
    lv_label_set_text(icon, symbol);
    lv_obj_set_style_text_opa(icon, opacity, 0);
}

void render_wifi_rows(const WifiList &latest) {
    lv_obj_clean(wifi_network_rows);
    if (!latest.enabled) return;
    if (latest.connected_ssid[0]) {
        wifi_section(wifi_network_rows, "Connected WLAN");
        auto *row = wifi_row(wifi_network_rows, latest.connected_ssid);
        lv_obj_remove_flag(row, LV_OBJ_FLAG_CLICKABLE);
        wifi_row_icon(row, LV_SYMBOL_OK);
    }
    wifi_section(wifi_network_rows, "Available WLAN");
    for (unsigned i = 0; i < latest.count; ++i) {
        if (std::strcmp(latest.ssids[i], latest.connected_ssid) == 0) continue;
        auto *row = wifi_row(wifi_network_rows, latest.ssids[i]);
        const int rssi = latest.rssi[i];
        wifi_row_icon(row, LV_SYMBOL_WIFI, rssi >= -50 ? LV_OPA_COVER :
                      rssi >= -65 ? LV_OPA_80 : rssi >= -75 ? LV_OPA_60 : LV_OPA_40);
        lv_obj_add_event_cb(row, choose_wifi, LV_EVENT_CLICKED,
                            reinterpret_cast<void *>(static_cast<uintptr_t>(i)));
    }
}

void update_wifi() {
    WifiList latest;
    if (!wifi_list(latest)) return;
    if (latest.revision != wifi_networks.revision) {
        const bool rows_changed = latest.count != wifi_networks.count ||
            latest.enabled != wifi_networks.enabled ||
            std::strcmp(latest.connected_ssid, wifi_networks.connected_ssid) != 0 ||
            std::memcmp(latest.ssids, wifi_networks.ssids, sizeof(latest.ssids)) != 0 ||
            std::memcmp(latest.secured, wifi_networks.secured, sizeof(latest.secured)) != 0 ||
            std::memcmp(latest.rssi, wifi_networks.rssi, sizeof(latest.rssi)) != 0;
        wifi_networks = latest;
        if (rows_changed) render_wifi_rows(latest);
        if (latest.enabled) lv_obj_add_state(wifi_switch, LV_STATE_CHECKED);
        else lv_obj_remove_state(wifi_switch, LV_STATE_CHECKED);
        const bool busy = latest.activity != WifiActivity::Idle;
        if (busy) {
            lv_obj_add_state(wifi_switch, LV_STATE_DISABLED);
            lv_obj_add_state(wifi_refresh, LV_STATE_DISABLED);
            lv_obj_add_flag(wifi_network_rows, LV_OBJ_FLAG_HIDDEN);
            lv_obj_remove_flag(wifi_spinner, LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_remove_state(wifi_switch, LV_STATE_DISABLED);
            if (latest.enabled) lv_obj_remove_state(wifi_refresh, LV_STATE_DISABLED);
            else lv_obj_add_state(wifi_refresh, LV_STATE_DISABLED);
            lv_obj_remove_flag(wifi_network_rows, LV_OBJ_FLAG_HIDDEN);
            lv_obj_add_flag(wifi_spinner, LV_OBJ_FLAG_HIDDEN);
        }
        lv_label_set_text(wifi_status, latest.status);
        lv_obj_align(wifi_status, LV_ALIGN_TOP_MID, 0, busy ? 302 : 393);
    }

    if (latest.activity != WifiActivity::Idle) return;
    if (wifi_switch_pending && std::strcmp(latest.connected_ssid, wifi_selected_ssid) == 0) {
        show(wifi_return_page);
    } else if (network_for_rpm && latest.enabled && latest.connected_ssid[0] &&
               std::strncmp(view.address, "http://", 7) == 0) {
        show(Page::Dashboard);
    } else if (wifi_scan_on_entry) {
        if (latest.enabled) wifi_scan_on_entry = !wifi_scan();
        else if (network_for_rpm) wifi_scan_on_entry = !wifi_set_enabled(true);
        else wifi_scan_on_entry = false;
    }
}

// WLAN layout adapted from Waveshare Brookesia Settings (Apache-2.0):
// https://github.com/waveshareteam/ESP32-S3-Touch-AMOLED-1.75/blob/e4344e70c2fa78a13e8a06566507f1ba8af6672a/firmware/brookesia/components/Settings/ui/WlanPage.cpp
void create_wifi(lv_obj_t *network) {
    lv_obj_set_style_bg_color(network, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(network, LV_OPA_COVER, 0);

    auto *header = lv_obj_create(network);
    lv_obj_remove_style_all(header);
    lv_obj_set_size(header, screen_size, 72);
    lv_obj_align(header, LV_ALIGN_TOP_MID, 0, 46);
    lv_obj_remove_flag(header, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_border_width(header, 1, 0);
    lv_obj_set_style_border_side(header, LV_BORDER_SIDE_BOTTOM, 0);
    lv_obj_set_style_border_color(header, lv_color_hex(wlan_border), 0);
    auto *heading = label(header, "WLAN", 0, 0, &lv_font_montserrat_28);
    lv_obj_align(heading, LV_ALIGN_LEFT_MID, 138, 0);

    auto header_button = [header](const char *icon, int x) {
        auto *control = lv_button_create(header);
        lv_obj_remove_style_all(control);
        lv_obj_set_size(control, 44, 44);
        lv_obj_align(control, LV_ALIGN_LEFT_MID, x, 0);
        lv_obj_set_style_radius(control, 8, 0);
        lv_obj_set_style_bg_color(control, lv_color_hex(wlan_pressed), LV_STATE_PRESSED);
        lv_obj_set_style_bg_opa(control, LV_OPA_COVER, LV_STATE_PRESSED);
        lv_obj_set_style_opa(control, LV_OPA_40, LV_STATE_DISABLED);
        lv_obj_center(label(control, icon, 0, 0, &lv_font_montserrat_20));
        return control;
    };
    auto *back = header_button(LV_SYMBOL_LEFT, 80);
    lv_obj_add_event_cb(back, [](lv_event_t *) {
        if (!lv_obj_has_flag(wifi_password_page, LV_OBJ_FLAG_HIDDEN)) close_wifi_password();
        else show(Page::Settings);
    }, LV_EVENT_CLICKED, nullptr);
    wifi_refresh = header_button(LV_SYMBOL_REFRESH, 342);
    lv_obj_add_event_cb(wifi_refresh, [](lv_event_t *) { wifi_scan(); }, LV_EVENT_CLICKED, nullptr);

    wifi_choices = lv_list_create(network);
    lv_obj_set_size(wifi_choices, wlan_width, 261);
    lv_obj_align(wifi_choices, LV_ALIGN_TOP_MID, 0, 130);
    lv_obj_set_scroll_dir(wifi_choices, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(wifi_choices, LV_SCROLLBAR_MODE_OFF);
    lv_obj_set_style_bg_opa(wifi_choices, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(wifi_choices, 0, 0);
    lv_obj_set_style_pad_all(wifi_choices, 0, 0);
    lv_obj_set_style_pad_row(wifi_choices, 6, 0);
    wifi_section(wifi_choices, "Network");
    auto *toggle = wifi_row(wifi_choices, "Wi-Fi");
    lv_obj_remove_flag(toggle, LV_OBJ_FLAG_CLICKABLE);
    wifi_switch = lv_switch_create(toggle);
    lv_obj_set_size(wifi_switch, 54, 30);
    lv_obj_set_style_bg_color(wifi_switch, lv_color_hex(wlan_accent),
                              static_cast<lv_style_selector_t>(LV_PART_INDICATOR) | LV_STATE_CHECKED);
    lv_obj_add_state(wifi_switch, LV_STATE_CHECKED);
    lv_obj_add_event_cb(wifi_switch, [](lv_event_t *) {
        const bool enabled = lv_obj_has_state(wifi_switch, LV_STATE_CHECKED);
        if (!wifi_set_enabled(enabled)) {
            if (wifi_networks.enabled) lv_obj_add_state(wifi_switch, LV_STATE_CHECKED);
            else lv_obj_remove_state(wifi_switch, LV_STATE_CHECKED);
        }
    }, LV_EVENT_VALUE_CHANGED, nullptr);

    wifi_network_rows = lv_obj_create(wifi_choices);
    lv_obj_remove_style_all(wifi_network_rows);
    lv_obj_set_size(wifi_network_rows, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_remove_flag(wifi_network_rows, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_flex_flow(wifi_network_rows, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(wifi_network_rows, 6, 0);
    render_wifi_rows(wifi_networks);

    wifi_status = label(network, "", 0, 393, &lv_font_montserrat_16, wlan_secondary);
    lv_obj_set_width(wifi_status, 270);
    lv_obj_set_style_text_align(wifi_status, LV_TEXT_ALIGN_CENTER, 0);
    wifi_spinner = lv_spinner_create(network);
    lv_spinner_set_anim_params(wifi_spinner, 1000, 60);
    lv_obj_set_size(wifi_spinner, 56, 56);
    lv_obj_align(wifi_spinner, LV_ALIGN_CENTER, 0, 26);
    lv_obj_set_style_arc_width(wifi_spinner, 4, LV_PART_MAIN);
    lv_obj_set_style_arc_width(wifi_spinner, 4, LV_PART_INDICATOR);
    lv_obj_set_style_arc_color(wifi_spinner, lv_color_hex(wlan_border), LV_PART_MAIN);
    lv_obj_set_style_arc_color(wifi_spinner, lv_color_hex(wlan_accent), LV_PART_INDICATOR);
    lv_obj_add_flag(wifi_spinner, LV_OBJ_FLAG_HIDDEN);

    wifi_password_page = lv_obj_create(network);
    lv_obj_remove_style_all(wifi_password_page);
    lv_obj_set_size(wifi_password_page, wlan_width, 268);
    lv_obj_align(wifi_password_page, LV_ALIGN_TOP_MID, 0, 130);
    lv_obj_remove_flag(wifi_password_page, LV_OBJ_FLAG_SCROLLABLE);
    wifi_password_title = label(wifi_password_page, "", 0, 0, &lv_font_montserrat_20);
    lv_obj_set_width(wifi_password_title, wlan_width);
    lv_label_set_long_mode(wifi_password_title, LV_LABEL_LONG_MODE_DOTS);

    wifi_password = lv_textarea_create(wifi_password_page);
    lv_obj_set_size(wifi_password, wlan_width, 52);
    lv_obj_align(wifi_password, LV_ALIGN_TOP_MID, 0, 38);
    lv_textarea_set_one_line(wifi_password, true);
    lv_textarea_set_password_mode(wifi_password, true);
    lv_textarea_set_max_length(wifi_password, 64);
    lv_textarea_set_placeholder_text(wifi_password, "Enter password...");
    lv_obj_set_style_bg_color(wifi_password, lv_color_hex(wlan_surface), 0);
    lv_obj_set_style_border_color(wifi_password, lv_color_hex(wlan_border), 0);
    lv_obj_set_style_radius(wifi_password, 6, 0);
    lv_obj_set_style_text_color(wifi_password, lv_color_white(), 0);
    lv_obj_set_style_text_color(wifi_password, lv_color_hex(wlan_secondary), LV_PART_TEXTAREA_PLACEHOLDER);

    auto *keyboard = lv_keyboard_create(wifi_password_page);
    lv_obj_set_size(keyboard, wlan_width, 154);
    lv_obj_align(keyboard, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_obj_set_style_bg_color(keyboard, lv_color_hex(0x181818), 0);
    lv_obj_set_style_border_color(keyboard, lv_color_hex(wlan_border), 0);
    lv_obj_set_style_bg_color(keyboard, lv_color_hex(0x333333), LV_PART_ITEMS);
    lv_obj_set_style_text_color(keyboard, lv_color_white(), LV_PART_ITEMS);
    lv_obj_set_style_text_font(keyboard, &lv_font_montserrat_16, LV_PART_ITEMS);
    lv_keyboard_set_textarea(keyboard, wifi_password);
    lv_obj_add_event_cb(keyboard, [](lv_event_t *) {
        const char *password = lv_textarea_get_text(wifi_password);
        if (password[0]) submit_wifi(password);
        else lv_label_set_text(wifi_password_title, "Enter the network password");
    }, LV_EVENT_READY, nullptr);
    lv_obj_add_event_cb(keyboard, [](lv_event_t *) { close_wifi_password(); }, LV_EVENT_CANCEL, nullptr);
    lv_obj_add_flag(wifi_password_page, LV_OBJ_FLAG_HIDDEN);
}

// Avoid invalidating scaled text layers on every animation tick.
void set_text(lv_obj_t *obj, const char *text) {
    if (std::strcmp(lv_label_get_text(obj), text)) lv_label_set_text(obj, text);
}
void set_readout(lv_obj_t *obj, const obd::Value &value, const char *suffix = "") {
    char text[16];
    if (value.valid) std::snprintf(text, sizeof(text), "%d%s", value.value, suffix);
    set_text(obj, value.valid ? text : "--");
}
void update(lv_timer_t *timer) {
    const auto time = now();
    if (!read_view(view)) return;
    if (view.editing && page != Page::Editor) show(Page::Editor);
    else if (!view.editing && page == Page::Editor) show(Page::Dashboard);
    // Poll completed Auto frames without imposing a 33ms wait on each JPEG.
    const bool playing_car = page == Page::Model && automatic && auto_running;
    lv_timer_set_period(timer, playing_car ? 1 : 33);
    if (holding && !moved && !consumed && time - pressed_at >= 1000 &&
        (page == Page::Dashboard || page == Page::Editor)) {
        consumed = true;
        send(page == Page::Dashboard ? Action::BeginEdit : Action::SaveTarget);
    }
    if (page == Page::Model) {
        const uint32_t tick = lv_tick_get();
        if (automatic && auto_running) {
            const unsigned count = car_frame_count() ? car_frame_count() : 720;
            step_model(auto_control.advance(tick, count, auto_direction));
        } else auto_control.reset(tick);
        if (!automatic && !holding) step_model(inertia.advance(tick));
        // The SD sequence runs opposite to the finger direction.
        const int step = playing_car && lv_obj_has_flag(model_error, LV_OBJ_FLAG_HIDDEN)
                             ? -auto_direction : 0;
        const bool ok = present_material(model_image, Media::Car, model_frame, step);
        lv_obj_set_flag(model_error, LV_OBJ_FLAG_HIDDEN, ok);
    }
    if (page == Page::Network) update_wifi();
    if (page == Page::Editor) {
        constexpr unsigned weights[] = {1000, 100, 10, 1};
        for (unsigned i = 0; i < 4; ++i) {
            const char digit[] = {char('0' + view.candidate / weights[i] % 10), 0};
            set_text(digit_values[i], digit);
        }
        const int dx = digit_start + int(view.selected) * digit_stride - screen_radius;
        lv_obj_set_x(arrow_up, dx);
        lv_obj_set_x(arrow_down, dx);
        const char *hint = "";
        if (!view.candidate || view.save == View::Save::Invalid) hint = "Valid range: 0001 - 9999";
        if (view.save == View::Save::Failed) hint = "Save failed. Hold to retry.";
        set_text(editor_hint, hint);
    }
    if (page != Page::Dashboard) return;
    const auto &s = view.dashboard;
    auto *readout = wheel ? wheel_rpm : rpm_label;
    set_readout(readout, s.data.rpm);
    const unsigned cell = static_cast<unsigned>(std::lround(s.gauge_position));
    bool available = present_material(gauge, Media::Gauge, cell);
    if (wheel) {
        available &= wheel_available;
    } else {
        set_readout(speed_label, s.data.speed);
        set_readout(temperature, s.data.coolant, "°");
    }
    const bool playing = s.effect == obd::EffectPhase::Playing;
    if (playing) available &= present_material(effect, Media::Perfect, s.effect_frame);
    lv_obj_set_flag(effect, LV_OBJ_FLAG_HIDDEN, !playing || !frame_count(Media::Perfect));
    set_text(status, !available ? "Check SD card" : !s.connected ? "OBD disconnected" :
                      (!s.data.rpm.valid ? "Waiting for data" : ""));
}
}
void create_ui() {
    auto *screen = lv_screen_active();
    lv_obj_set_style_bg_color(screen, lv_color_hex(background), 0);
    lv_obj_set_style_bg_opa(screen, LV_OPA_COVER, 0);
    lv_obj_set_style_text_font(screen, &lv_font_montserrat_16, 0);
    for (auto &container : pages) {
        container = lv_obj_create(screen);
        lv_obj_remove_style_all(container);
        lv_obj_set_size(container, screen_size, screen_size);
        lv_obj_remove_flag(container, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_add_event_cb(container, touch, LV_EVENT_ALL, nullptr);
    }
    auto *model = pages[0], *settings = pages[1], *dashboard = pages[2], *editor = pages[3], *network = pages[4];
    lv_obj_set_style_bg_color(model, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(model, LV_OPA_COVER, 0);
    // Both supported car packs are sized offline; keep playback at native scale.
    model_image = picture(model, 0, 0);
    model_error = label(model, "Check SD card: /cars/frames.carpack", 0, 220, &lv_font_montserrat_16, accent);
    lv_obj_set_flag(model_error, LV_OBJ_FLAG_HIDDEN, car_frame_count() > 0);
    create_settings(settings);
    create_instruments(dashboard, editor);
    create_wifi(network);
    show(Page::Model);
    lv_obj_invalidate(screen);
    lv_display_add_event_cb(lv_display_get_default(), refresh_wheel, LV_EVENT_REFR_START, nullptr);
    lv_timer_create(update, 33, nullptr);
}
} // namespace app
