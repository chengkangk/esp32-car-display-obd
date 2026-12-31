#pragma once
#include "ObdCore.hpp"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"

namespace app {
enum class Action { Session, Control, BeginEdit, SelectDigit, AdjustDigit, SaveTarget, Brightness,
                    Network, RealConnection, RealValue };
struct Command {
    Action action = Action::Control;
    uint32_t token = 0, sequence = 0;
    int value = 0;
    bool restore = false;
    obd::Field field = obd::Field::Rpm;
    char address[64] = {};
    TaskHandle_t reply = nullptr;
    uint32_t request_id = 0;
    obd::Millis deadline = 0;
};
inline constexpr int kDefaultBrightness = 70;
struct View {
    obd::Snapshot dashboard;
    bool editing = false;
    uint16_t candidate = obd::kDefaultTarget;
    unsigned selected = 0;
    enum class Save { None, Invalid, Failed, Success } save = Save::None;
    char address[64] = "Wi-Fi not configured";
    int brightness = kDefaultBrightness;
};
void start_runtime();
bool post(Command command); // Nonblocking; appropriate for GUI callbacks.
bool request(Command command); // HTTP task only; bounded reply wait.
bool read_view(View &view); // Never waits for the owner task or storage.
obd::Millis now();
void start_network();
void create_ui(); // Caller holds the BSP/LVGL lock.
} // namespace app
