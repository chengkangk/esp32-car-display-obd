#include "runtime.hpp"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/semphr.h"
#include "nvs.h"
#include "bsp/display.h"
#include <cstring>

namespace app {
namespace {
QueueHandle_t commands;
SemaphoreHandle_t view_lock;
View latest;
constexpr const char *tag = "obd_runtime";

void run(void *) {
    nvs_handle_t storage = 0;
    const esp_err_t opened = nvs_open("obd", NVS_READWRITE, &storage);
    uint16_t stored = obd::kDefaultTarget;
    if (opened == ESP_OK) nvs_get_u16(storage, "perfect", &stored);
    else ESP_LOGE(tag, "Settings unavailable: %s", esp_err_to_name(opened));
    obd::TargetEditor editor(stored);
    obd::Engine engine;
    obd::Controller controller;
    engine.set_target(editor.current());
    View view;
    while (true) {
        Command cmd;
        if (xQueueReceive(commands, &cmd, pdMS_TO_TICKS(10)) == pdTRUE) {
            const auto time = now();
            bool accepted = true;
            if (cmd.reply && time >= cmd.deadline) accepted = false;
            else switch (cmd.action) {
            case Action::Session: accepted = controller.open(cmd.token, time, engine); break;
            case Action::Control:
                accepted = controller.command(cmd.token, cmd.sequence, cmd.value,
                                              cmd.restore, time, engine); break;
            case Action::BeginEdit: editor.begin(); view.save = View::Save::None; break;
            case Action::SelectDigit: editor.select(cmd.value); break;
            case Action::SetDigit: editor.set_digit(cmd.value); view.save = View::Save::None; break;
            case Action::SaveTarget:
                if (!editor.editing()) break;
                if (!editor.can_save()) { view.save = View::Save::Invalid; break; }
                if (opened != ESP_OK || nvs_set_u16(storage, "perfect", editor.candidate()) != ESP_OK ||
                    nvs_commit(storage) != ESP_OK) {
                    view.save = View::Save::Failed;
                    break;
                }
                editor.saved();
                engine.set_target(editor.current());
                view.save = View::Save::Success;
                break;
            case Action::Brightness:
                if (cmd.value >= 10 && cmd.value <= 100 &&
                    bsp_display_brightness_set(cmd.value) == ESP_OK) view.brightness = cmd.value;
                break;
            case Action::Network: std::memcpy(view.address, cmd.address, sizeof(view.address)); break;
            case Action::RealConnection: engine.real_connected(cmd.value != 0); break;
            case Action::RealValue: accepted = engine.publish(cmd.field, cmd.value, time); break;
            }
            if (cmd.reply) xTaskNotify(cmd.reply, (cmd.request_id << 1) | (accepted ? 1 : 0), eSetValueWithOverwrite);
        }
        engine.tick(now());
        view.dashboard = engine.snapshot(now());
        view.editing = editor.editing();
        view.candidate = editor.candidate();
        view.selected = editor.selected();
        xSemaphoreTake(view_lock, portMAX_DELAY);
        latest = view;
        xSemaphoreGive(view_lock);
    }
}
}
obd::Millis now() { return static_cast<obd::Millis>(esp_timer_get_time() / 1000); }
void start_runtime() {
    commands = xQueueCreate(16, sizeof(Command));
    view_lock = xSemaphoreCreateMutex();
    configASSERT(commands && view_lock);
    const BaseType_t started = xTaskCreate(run, "obd_owner", 6144, nullptr, 5, nullptr);
    ESP_ERROR_CHECK(started == pdPASS ? ESP_OK : ESP_ERR_NO_MEM);
}
bool post(Command command) { return xQueueSend(commands, &command, 0) == pdTRUE; }
bool request(Command command) {
    static uint32_t request_id = 0;
    uint32_t result = 0;
    // HTTP server dispatches handlers serially on its own task.
    xTaskNotifyWait(0, UINT32_MAX, &result, 0);
    command.reply = xTaskGetCurrentTaskHandle();
    request_id = request_id >= 0x7fffffff ? 1 : request_id + 1;
    command.request_id = request_id;
    command.deadline = now() + 500;
    if (!post(command)) return false;
    while (true) {
        const auto time = now();
        if (time >= command.deadline) return false;
        const auto remaining = command.deadline - time;
        if (xTaskNotifyWait(0, UINT32_MAX, &result, pdMS_TO_TICKS(remaining)) != pdTRUE) return false;
        if ((result >> 1) == request_id) return (result & 1) != 0;
    }
}
bool read_view(View &view) {
    if (xSemaphoreTake(view_lock, 0) != pdTRUE) return false;
    view = latest;
    xSemaphoreGive(view_lock);
    return true;
}
} // namespace app
