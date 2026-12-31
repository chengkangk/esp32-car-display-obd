#include "settings_services.hpp"
#include "runtime.hpp"
#include "material.hpp"
#include "TouchControl.hpp"
#include "lvgl.h"
#include <cmath>
#include <cstdio>
#include <cstdint>
#include <cstring>

namespace app {
namespace {
constexpr uint32_t background = 0x000000, muted = 0x9b4300, accent = 0xff7200;
constexpr int screen_size = 466, screen_radius = screen_size / 2;
constexpr int model_width = 360, model_height = 250;
constexpr int content_radius = screen_radius - 12;
constexpr int model_half_width = model_width / 2, model_half_height = model_height / 2;
static_assert(model_half_width * model_half_width + model_half_height * model_half_height <=
              content_radius * content_radius, "The full centered car frame must fit the round viewport");
enum class Page { Model, Settings, Dashboard, Editor, Network };
Page page = Page::Model;
Page settings_origin = Page::Model;
lv_obj_t *pages[5];
lv_obj_t *rpm_label, *speed_label, *temperature, *status;
lv_obj_t *digits[4], *digit_values[4], *editor_current, *editor_hint, *editor_roller;
constexpr int digit_left = 73, digit_stride = 80, digit_width = 76, digit_height = 88;
constexpr int digit_center_y = 236;
const lv_font_t *const digit_font = &lv_font_montserrat_28;
unsigned roller_column = 4, roller_value = 0;
lv_obj_t *rpm_marker, *effect;
lv_obj_t *model_lines[12], *dash_lines[12];
lv_obj_t *mode_buttons[3], *brightness_slider, *brightness_label;
lv_obj_t *wifi_status, *wifi_choices, *wifi_switch, *wifi_refresh, *wifi_spinner;
lv_obj_t *wifi_network_rows, *wifi_password_page, *wifi_password_title, *wifi_password;
WifiList wifi_networks;
bool wifi_scan_on_entry = false;
bool network_for_rpm = false, wifi_switch_pending = false;
char wifi_selected_ssid[33];
Page wifi_return_page = Page::Model;
lv_obj_t *model_image = nullptr, *dashboard_image = nullptr;
lv_point_precise_t model_points[12][2], dash_points[12][2];
View view;
bool send(Action action, int value);
bool automatic = false, auto_running = false, rpm_mode = false, holding = false, moved = false, consumed = false;
int auto_direction = 1; // Right swipe, as in the base Car Display.
lv_point_t pressed;
int last_x = 0, drag_pixels = 0;
ObdTouchInertia inertia;
ObdAutoControl auto_control;
obd::Millis pressed_at = 0, frame_at = 0;
unsigned frame = 0;
unsigned model_frame = 0;
float model_angle = 0;

lv_obj_t *label(lv_obj_t *parent, const char *text, int x, int y,
                const lv_font_t *font = &lv_font_montserrat_16, uint32_t color = 0xffffff) {
    auto *obj = lv_label_create(parent);
    lv_label_set_text(obj, text);
    lv_obj_set_style_text_font(obj, font, 0);
    lv_obj_set_style_text_color(obj, lv_color_hex(color), 0);
    lv_obj_align(obj, LV_ALIGN_TOP_MID, x, y);
    return obj;
}

constexpr uint32_t gauge_orange = 0xff6700, gauge_amber = 0xffaf00, gauge_white = 0xffffff;
constexpr uint32_t gauge_brown = 0x9d4000, gauge_red = 0xff0000;
constexpr uint32_t gauge_pink = 0xff9191, gauge_dark_red = 0x830000;
constexpr uint32_t gauge_palette[] = {
    gauge_orange, gauge_orange, gauge_orange, gauge_orange, gauge_orange,
    gauge_orange, gauge_orange, gauge_orange, gauge_orange, gauge_orange,
    gauge_orange, gauge_orange, gauge_orange, gauge_orange, gauge_orange,
    gauge_orange, gauge_orange, gauge_orange, gauge_orange, gauge_orange,
    gauge_orange, gauge_orange, gauge_amber, gauge_amber, gauge_white, gauge_white,
    gauge_amber, gauge_amber, gauge_amber, gauge_brown, gauge_brown, gauge_brown, gauge_brown,
    gauge_orange, gauge_orange, gauge_red, gauge_red, gauge_red, gauge_red, gauge_red, gauge_red, gauge_red,
    gauge_pink, gauge_white, gauge_white, gauge_pink,
    gauge_dark_red, gauge_dark_red, gauge_dark_red, gauge_dark_red, gauge_dark_red,
};
static_assert(sizeof(gauge_palette) / sizeof(gauge_palette[0]) == obd::kGaugeCells);
constexpr int gauge_last_cell = obd::kGaugeCells - 1;
constexpr int gauge_ticks[] = {5, 10, 15, 20, 25, 30, 35, 40, 45};
constexpr int perfect_display_cell = gauge_ticks[5];
constexpr int gauge_radius = 211, cell_size = 18;
constexpr float radians_per_degree = 0.017453293f;

float gauge_angle(int cell) {
    return 132.0f + cell * (276.0f / gauge_last_cell);
}

template <size_t N>
lv_obj_t *stroke(lv_obj_t *parent, const lv_point_precise_t (&points)[N], int width,
                 uint32_t color, bool rounded = true) {
    auto *line = lv_line_create(parent);
    lv_obj_remove_style_all(line);
    lv_obj_set_style_line_width(line, width, 0);
    lv_obj_set_style_line_color(line, lv_color_hex(color), 0);
    lv_obj_set_style_line_rounded(line, rounded, 0);
    lv_line_set_points(line, points, N);
    return line;
}

void gauge_stroke(lv_obj_t *parent, lv_point_precise_t (&points)[2], int cell,
                  int inner, int outer, int width, uint32_t color, bool rounded) {
    const float angle = gauge_angle(cell) * radians_per_degree;
    const float x = std::cos(angle), y = std::sin(angle);
    const int x1 = std::lround(inner * x), x2 = std::lround(outer * x);
    const int y1 = std::lround(inner * y), y2 = std::lround(outer * y);
    const int left = x1 < x2 ? x1 : x2, top = y1 < y2 ? y1 : y2;
    points[0] = {static_cast<lv_value_precise_t>(x1 - left), static_cast<lv_value_precise_t>(y1 - top)};
    points[1] = {static_cast<lv_value_precise_t>(x2 - left), static_cast<lv_value_precise_t>(y2 - top)};
    auto *line = stroke(parent, points, width, color, rounded);
    lv_obj_set_size(line, std::abs(x2 - x1) + 1, std::abs(y2 - y1) + 1);
    lv_obj_set_pos(line, screen_radius + left, screen_radius + top);
}

void position_marker(lv_obj_t *marker, int cell, uint32_t glow) {
    const float degrees = gauge_angle(cell);
    const float angle = degrees * radians_per_degree;
    lv_obj_set_pos(marker, screen_radius + std::lround(gauge_radius * std::cos(angle)) - cell_size / 2,
                   screen_radius + std::lround(gauge_radius * std::sin(angle)) - cell_size / 2);
    lv_obj_set_style_transform_rotation(marker, std::lround((degrees - 270.0f) * 10), 0);
    lv_obj_set_style_shadow_color(marker, lv_color_hex(glow), 0);
}

lv_obj_t *gauge_marker(lv_obj_t *parent) {
    auto *marker = lv_obj_create(parent);
    lv_obj_remove_style_all(marker);
    lv_obj_remove_flag(marker, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(marker, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(marker, cell_size, cell_size);
    lv_obj_set_style_bg_color(marker, lv_color_white(), 0);
    lv_obj_set_style_bg_opa(marker, LV_OPA_COVER, 0);
    lv_obj_set_style_shadow_width(marker, 12, 0);
    lv_obj_set_style_shadow_spread(marker, 2, 0);
    lv_obj_set_style_shadow_opa(marker, LV_OPA_COVER, 0);
    lv_obj_set_style_transform_pivot_x(marker, cell_size / 2, 0);
    lv_obj_set_style_transform_pivot_y(marker, cell_size / 2, 0);
    return marker;
}

void create_gauge(lv_obj_t *dashboard) {
    static lv_point_precise_t segments[obd::kGaugeCells][2];
    static lv_point_precise_t ticks[sizeof(gauge_ticks) / sizeof(gauge_ticks[0])][2];
    for (unsigned i = 0; i < obd::kGaugeCells; ++i) {
        gauge_stroke(dashboard, segments[i], i, gauge_radius - cell_size / 2,
                     gauge_radius + cell_size / 2, cell_size, gauge_palette[i], false);
    }
    for (unsigned i = 0; i < sizeof(gauge_ticks) / sizeof(gauge_ticks[0]); ++i)
        gauge_stroke(dashboard, ticks[i], gauge_ticks[i], 186, 197, 3, gauge_white, true);

    position_marker(gauge_marker(dashboard), perfect_display_cell, gauge_orange);
    rpm_marker = gauge_marker(dashboard);
    lv_obj_add_flag(rpm_marker, LV_OBJ_FLAG_HIDDEN);
}

void update_gauge(const obd::Snapshot &snapshot) {
    static int last_cell = -1;
    int cell = -1;
    if (snapshot.data.rpm.valid) {
        // Keep the existing zero, Perfect and full-scale RPM values while aligning
        // the visual target to the sixth tick in the reference layout.
        const float position = snapshot.gauge_position;
        constexpr int perfect = obd::kPerfectCell;
        cell = position <= perfect
            ? std::lround(position * perfect_display_cell / perfect)
            : perfect_display_cell + std::lround((position - perfect) *
                  (gauge_last_cell - perfect_display_cell) / (gauge_last_cell - perfect));
    }
    if (cell == last_cell) return;
    last_cell = cell;
    if (cell < 0 || cell == perfect_display_cell) {
        lv_obj_add_flag(rpm_marker, LV_OBJ_FLAG_HIDDEN);
        return;
    }
    position_marker(rpm_marker, cell, cell > perfect_display_cell ? gauge_red : gauge_orange);
    lv_obj_remove_flag(rpm_marker, LV_OBJ_FLAG_HIDDEN);
}

lv_obj_t *dashboard_icon(lv_obj_t *parent, int x, int y, int width, int height) {
    auto *icon = lv_obj_create(parent);
    lv_obj_remove_style_all(icon);
    lv_obj_remove_flag(icon, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(icon, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(icon, width, height);
    lv_obj_set_pos(icon, x, y);
    return icon;
}

void create_dashboard_readouts(lv_obj_t *dashboard) {
    constexpr uint32_t coolant_blue = 0x00bcff;
    rpm_label = label(dashboard, "--", 0, 85, &lv_font_montserrat_48);
    label(dashboard, "RPM", 9, 142, &lv_font_montserrat_20);
    auto *engine = dashboard_icon(dashboard, 191, 143, 27, 20);
    static constexpr lv_point_precise_t engine_body[] = {{8, 10}, {18, 10}};
    static constexpr lv_point_precise_t engine_sump[] = {{11, 14}, {20, 14}};
    static constexpr lv_point_precise_t engine_top[] = {{9, 2}, {16, 2}, {13, 2}, {13, 6}};
    static constexpr lv_point_precise_t engine_left[] = {{2, 7}, {2, 13}, {2, 10}, {7, 10}};
    static constexpr lv_point_precise_t engine_right[] = {{18, 11}, {24, 11}, {24, 7}, {24, 15}};
    stroke(engine, engine_body, 10, gauge_orange, false);
    stroke(engine, engine_sump, 5, gauge_orange, false);
    stroke(engine, engine_top, 2, gauge_orange);
    stroke(engine, engine_left, 2, gauge_orange);
    stroke(engine, engine_right, 3, gauge_orange);

    speed_label = label(dashboard, "--", -73, 311, &lv_font_montserrat_28);
    label(dashboard, "km/h", -54, 354, &lv_font_montserrat_16);
    auto *speedometer = dashboard_icon(dashboard, 115, 352, 36, 24);
    static constexpr lv_point_precise_t speed_dial[] = {
        {3, 18}, {4, 13}, {6, 9}, {10, 5}, {14, 3}, {18, 3}, {22, 3},
        {26, 5}, {30, 9}, {32, 13}, {33, 18},
    };
    static constexpr lv_point_precise_t speed_needle[] = {{18, 18}, {28, 5}};
    stroke(speedometer, speed_dial, 4, gauge_orange);
    stroke(speedometer, speed_needle, 3, gauge_orange);

    temperature = label(dashboard, "--", 73, 311, &lv_font_montserrat_28);
    auto *coolant = dashboard_icon(dashboard, 291, 351, 30, 32);
    static constexpr lv_point_precise_t thermometer[] = {
        {12, 18}, {12, 4}, {13, 2}, {15, 2}, {16, 4}, {16, 18},
        {19, 20}, {19, 23}, {17, 25}, {14, 26}, {11, 25}, {9, 23}, {9, 20}, {12, 18},
    };
    static constexpr lv_point_precise_t mercury[] = {{14, 7}, {14, 22}};
    static constexpr lv_point_precise_t waves[] = {
        {2, 28}, {5, 30}, {8, 28}, {11, 30}, {14, 28},
        {17, 30}, {20, 28}, {23, 30}, {26, 28}, {28, 29},
    };
    static constexpr lv_point_precise_t temperature_ticks[][2] = {
        {{18, 6}, {21, 6}}, {{18, 10}, {21, 10}}, {{18, 14}, {21, 14}},
    };
    stroke(coolant, thermometer, 2, coolant_blue);
    stroke(coolant, mercury, 2, coolant_blue);
    stroke(coolant, waves, 2, coolant_blue);
    for (const auto &tick : temperature_ticks) stroke(coolant, tick, 1, coolant_blue);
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
    if (changed && page == Page::Network) {
        close_wifi_password();
        network_for_rpm = false;
        wifi_switch_pending = false;
    }
    page = next;
    if (changed && next == Page::Editor) roller_column = 4;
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
    constexpr float turn = 6.2831853f;
    model_frame = touch_frame_step(model_frame, frames, count);
    model_angle = static_cast<float>(model_frame) * turn / count;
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
    case LV_EVENT_RELEASED:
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
    case LV_EVENT_PRESS_LOST: holding = false; inertia.cancel(); break;
    default: break;
    }
}
void make_car(lv_obj_t *parent, lv_obj_t **lines, bool dashboard) {
    for (unsigned i = 0; i < 12; ++i) {
        lines[i] = lv_line_create(parent);
        lv_obj_set_pos(lines[i], 0, 0);
        lv_obj_set_style_line_color(lines[i], lv_color_hex(dashboard ? accent : 0xc1d7e9), 0);
        lv_obj_set_style_line_width(lines[i], 2, 0);
    }
}
void draw_car(lv_obj_t **lines, lv_point_precise_t points[][2], float angle, bool dashboard) {
    // Procedural geometry is a replaceable asset placeholder, not the final car.
    static constexpr float vertices[8][3] = {
        {-70,-25,-35},{70,-25,-35},{70,-25,35},{-70,-25,35},
        {-40,20,-28},{35,20,-28},{35,20,28},{-40,20,28}
    };
    static constexpr unsigned edges[12][2] = {
        {0,1},{1,2},{2,3},{3,0},{4,5},{5,6},{6,7},{7,4},{0,4},{1,5},{2,6},{3,7}
    };
    const float c = std::cos(angle), s = std::sin(angle), scale = dashboard ? .85f : 1.7f;
    for (unsigned i = 0; i < 12; ++i) {
        for (unsigned j = 0; j < 2; ++j) {
            const auto &v = vertices[edges[i][j]];
            const float x = v[0] * c - v[2] * s, z = v[0] * s + v[2] * c;
            points[i][j] = {
                static_cast<lv_value_precise_t>(233 + scale * x),
                static_cast<lv_value_precise_t>((dashboard ? 239.0f : screen_radius) - scale * (v[1] + z * .35f))
            };
        }
        lv_line_set_points(lines[i], points[i], 2);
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

void update(lv_timer_t *) {
    const auto time = now();
    if (!read_view(view)) return;
    if (view.editing && page != Page::Editor) show(Page::Editor);
    else if (!view.editing && page == Page::Editor) show(Page::Dashboard);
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
        if (model_image) {
            present_material(model_image, false, model_frame);
        } else draw_car(model_lines, model_points, model_angle, false);
    }
    if (page == Page::Network) update_wifi();
    if (page == Page::Editor) {
        lv_label_set_text_fmt(editor_current, "Saved: %04u RPM", view.dashboard.target);
        constexpr unsigned weights[] = {1000, 100, 10, 1};
        for (unsigned i = 0; i < 4; ++i) {
            lv_label_set_text_fmt(digit_values[i], "%u", view.candidate / weights[i] % 10);
        }
        if (roller_column != view.selected) {
            roller_column = view.selected;
            roller_value = view.candidate / weights[roller_column] % 10;
            for (unsigned i = 0; i < 4; ++i) {
                if (i == roller_column) lv_obj_add_flag(digits[i], LV_OBJ_FLAG_HIDDEN);
                else lv_obj_remove_flag(digits[i], LV_OBJ_FLAG_HIDDEN);
            }
            lv_obj_align(editor_roller, LV_ALIGN_CENTER,
                         digit_left + digit_stride * static_cast<int>(roller_column) +
                             digit_width / 2 - screen_radius,
                         digit_center_y - screen_radius);
            lv_roller_set_selected(editor_roller, roller_value, LV_ANIM_OFF);
        }
        const char *hint = "Swipe up/down. Hold 1s to save.";
        if (!view.candidate || view.save == View::Save::Invalid) hint = "Valid range: 0001 - 9999";
        if (view.save == View::Save::Failed) hint = "Save failed. Hold 1s to retry.";
        lv_label_set_text(editor_hint, hint);
    }
    if (page != Page::Dashboard) return;
    const auto &s = view.dashboard;
    if (s.data.rpm.valid) lv_label_set_text_fmt(rpm_label, "%d", s.data.rpm.value);
    else lv_label_set_text(rpm_label, "--");
    if (s.data.speed.valid) lv_label_set_text_fmt(speed_label, "%d", s.data.speed.value);
    else lv_label_set_text(speed_label, "--");
    if (s.data.coolant.valid) lv_label_set_text_fmt(temperature, "%d\xC2\xB0" "C", s.data.coolant.value);
    else lv_label_set_text(temperature, "--");
    lv_label_set_text(status, !s.connected ? "OBD disconnected" :
                      (!s.data.rpm.valid ? "Waiting for data" : ""));
    update_gauge(s);
    if (s.animation_period_ms && time - frame_at >= s.animation_period_ms) {
        frame = (frame + 1) % 8; frame_at = time;
    }
    if (!s.animation_period_ms) frame_at = time;
    if (dashboard_image) present_material(dashboard_image, true, frame);
    else draw_car(dash_lines, dash_points, frame * (6.2831853f / 8), true);
    if (s.effect == obd::EffectPhase::Playing) {
        lv_obj_remove_flag(effect, LV_OBJ_FLAG_HIDDEN);
        lv_obj_set_style_bg_opa(effect, time / 180 % 2 ? LV_OPA_90 : LV_OPA_50, 0);
    } else lv_obj_add_flag(effect, LV_OBJ_FLAG_HIDDEN);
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
    if (car_frame_count()) {
        model_image = lv_image_create(model);
        lv_obj_set_size(model_image, model_width, model_height);
        lv_obj_add_flag(model_image, LV_OBJ_FLAG_HIDDEN);
        lv_obj_center(model_image);
        lv_obj_remove_flag(model_image, LV_OBJ_FLAG_CLICKABLE);
    } else make_car(model, model_lines, false);
    create_settings(settings);
    create_gauge(dashboard);
    create_dashboard_readouts(dashboard);
    if (dashboard_frame_count()) {
        dashboard_image = lv_image_create(dashboard);
        lv_obj_set_size(dashboard_image, 248, 112);
        lv_obj_add_flag(dashboard_image, LV_OBJ_FLAG_HIDDEN);
        lv_obj_align(dashboard_image, LV_ALIGN_TOP_MID, 0, 180);
        lv_obj_remove_flag(dashboard_image, LV_OBJ_FLAG_CLICKABLE);
    } else make_car(dashboard, dash_lines, true);
    status = label(dashboard, "OBD disconnected", 0, 399, &lv_font_montserrat_16, muted);
    label(editor, "Perfect target", 0, 67, &lv_font_montserrat_28);
    editor_current = label(editor, "Saved: 4000 RPM", 0, 113, &lv_font_montserrat_20, muted);
    for (unsigned i = 0; i < 4; ++i) {
        digits[i] = lv_obj_create(editor);
        lv_obj_remove_style_all(digits[i]);
        lv_obj_set_pos(digits[i], digit_left + digit_stride * i, digit_center_y - digit_height / 2);
        lv_obj_set_size(digits[i], digit_width, digit_height);
        lv_obj_set_style_bg_color(digits[i], lv_color_hex(0x211d1b), 0);
        lv_obj_set_style_bg_opa(digits[i], LV_OPA_COVER, 0);
        lv_obj_set_style_radius(digits[i], 12, 0);
        lv_obj_add_flag(digits[i], LV_OBJ_FLAG_EVENT_BUBBLE);
        lv_obj_add_flag(digits[i], LV_OBJ_FLAG_CLICKABLE);
        lv_obj_remove_flag(digits[i], LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_add_event_cb(digits[i], [](lv_event_t *event) {
            if (!consumed) send(Action::SelectDigit,
                                reinterpret_cast<uintptr_t>(lv_event_get_user_data(event)));
        }, LV_EVENT_CLICKED, reinterpret_cast<void *>(static_cast<uintptr_t>(i)));
        digit_values[i] = lv_label_create(digits[i]);
        lv_obj_set_style_text_font(digit_values[i], digit_font, 0);
        lv_obj_set_style_text_color(digit_values[i], lv_color_hex(0xffffff), 0);
        lv_label_set_text(digit_values[i], "0"); lv_obj_center(digit_values[i]);
    }
    editor_roller = lv_roller_create(editor);
    lv_obj_remove_style_all(editor_roller);
    lv_obj_set_style_bg_color(editor_roller, lv_color_hex(0x29160c), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(editor_roller, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_radius(editor_roller, 12, LV_PART_MAIN);
    lv_obj_set_style_clip_corner(editor_roller, true, LV_PART_MAIN);
    lv_obj_set_style_text_font(editor_roller, &lv_font_montserrat_20, LV_PART_MAIN);
    lv_obj_set_style_text_color(editor_roller, lv_color_hex(0xd9a17e), LV_PART_MAIN);
    // LVGL sizes the highlight from both font heights and the main line spacing.
    constexpr int roller_line_space = 26;
    lv_obj_set_style_text_line_space(editor_roller, roller_line_space, LV_PART_MAIN);
    lv_obj_set_style_text_align(editor_roller, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
    lv_obj_set_style_bg_color(editor_roller, lv_color_hex(0xa74300), LV_PART_SELECTED);
    lv_obj_set_style_bg_opa(editor_roller, LV_OPA_COVER, LV_PART_SELECTED);
    lv_obj_set_style_text_font(editor_roller, digit_font, LV_PART_SELECTED);
    lv_obj_set_style_text_line_space(editor_roller, roller_line_space, LV_PART_SELECTED);
    lv_obj_set_style_text_color(editor_roller, lv_color_white(), LV_PART_SELECTED);
    lv_obj_set_style_text_align(editor_roller, LV_TEXT_ALIGN_CENTER, LV_PART_SELECTED);
    lv_obj_set_style_anim_duration(editor_roller, 150, LV_PART_MAIN);
    lv_roller_set_options(editor_roller, "0\n1\n2\n3\n4\n5\n6\n7\n8\n9", LV_ROLLER_MODE_INFINITE);
    lv_roller_set_visible_row_count(editor_roller, 3);
    lv_obj_set_width(editor_roller, digit_width);
    lv_obj_add_flag(editor_roller, LV_OBJ_FLAG_EVENT_BUBBLE);
    lv_obj_add_event_cb(editor_roller, [](lv_event_t *) {
        const unsigned value = lv_roller_get_selected(editor_roller);
        if (value == roller_value) return;
        if (!consumed && send(Action::SetDigit, value)) roller_value = value;
        else lv_roller_set_selected(editor_roller, roller_value, LV_ANIM_OFF);
    }, LV_EVENT_VALUE_CHANGED, nullptr);
    editor_hint = label(editor, "Swipe up/down. Hold 1s to save.", 0, 336);
    create_wifi(network);
    effect = lv_obj_create(dashboard);
    lv_obj_remove_style_all(effect);
    lv_obj_set_size(effect, screen_size, screen_size);
    lv_obj_set_style_radius(effect, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(effect, lv_color_hex(muted), 0);
    lv_obj_remove_flag(effect, LV_OBJ_FLAG_CLICKABLE);
    auto *perfect = label(effect, "PERFECT", 0, 0, &lv_font_montserrat_48);
    lv_obj_center(perfect);
    lv_obj_remove_flag(perfect, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(effect, LV_OBJ_FLAG_HIDDEN);
    show(Page::Model);
    lv_obj_invalidate(screen);
    lv_timer_create(update, 33, nullptr);
}
} // namespace app
