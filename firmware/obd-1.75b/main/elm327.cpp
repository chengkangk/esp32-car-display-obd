#include "elm327.hpp"
#include "runtime.hpp"
#include "Elm327Protocol.hpp"
#include "esp_check.h"
#include "esp_log.h"
#include "freertos/event_groups.h"
#include "lwip/inet.h"
#include "lwip/sockets.h"
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <initializer_list>
#include <sys/time.h>
#include <unistd.h>
#include "sdkconfig.h"

namespace app {
namespace {
constexpr EventBits_t wifi_ready = BIT0;
constexpr const char *tag = "obd_elm327";
EventGroupHandle_t wifi_events;

bool online() { return (xEventGroupGetBits(wifi_events) & wifi_ready) != 0; }

int connect_adapter() {
    sockaddr_in address = {};
    address.sin_family = AF_INET;
    address.sin_port = htons(CONFIG_OBD_ELM_PORT);
    if (inet_pton(AF_INET, CONFIG_OBD_ELM_HOST, &address.sin_addr) != 1) return -1;
    const int fd = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (fd < 0) return -1;
    const int flags = fcntl(fd, F_GETFL, 0);
    if (flags < 0 || fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0) { close(fd); return -1; }
    if (connect(fd, reinterpret_cast<const sockaddr *>(&address), sizeof(address)) < 0 && errno != EINPROGRESS) {
        close(fd); return -1;
    }
    fd_set writable;
    FD_ZERO(&writable); FD_SET(fd, &writable);
    timeval deadline = {3, 0};
    int error = 0;
    socklen_t length = sizeof(error);
    if (select(fd + 1, nullptr, &writable, nullptr, &deadline) != 1 ||
        getsockopt(fd, SOL_SOCKET, SO_ERROR, &error, &length) < 0 || error ||
        fcntl(fd, F_SETFL, flags) < 0) {
        close(fd); return -1;
    }
    timeval timeout = {0, 250000};
    if (setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout)) < 0 ||
        setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout)) < 0) {
        close(fd); return -1;
    }
    return fd;
}

// Commands are serialized on this task. Never send the next request until the
// adapter's '>' prompt arrives; ELM327 explicitly reports STOPPED otherwise.
bool exchange(int fd, const char *command, char *reply, size_t capacity, obd::Millis timeout_ms) {
    char request[12];
    const int size = std::snprintf(request, sizeof(request), "%s\r", command);
    if (size <= 0 || size >= sizeof(request)) return false;
    for (int sent = 0; sent < size;) {
        const int count = send(fd, request + sent, size - sent, 0);
        if (count <= 0) return false;
        sent += count;
    }
    size_t used = 0;
    const obd::Millis until = now() + timeout_ms;
    while (online() && now() < until && used + 1 < capacity) {
        const int count = recv(fd, reply + used, capacity - used - 1, 0);
        if (count > 0) {
            used += count;
            reply[used] = 0;
            if (std::memchr(reply, '>', used)) return true;
        } else if (count == 0 || (errno != EAGAIN && errno != EWOULDBLOCK)) return false;
    }
    return false;
}

bool initialize(int fd, char *reply, size_t capacity) {
    for (const char *command : {"ATE0", "ATL0", "ATH0", "ATSP0"}) {
        if (!exchange(fd, command, reply, capacity, 1500) || !std::strstr(reply, "OK")) return false;
    }
    return true;
}

void connection(bool connected) {
    Command cmd;
    cmd.action = Action::RealConnection;
    cmd.value = connected ? 1 : 0;
    post(cmd);
}

void run(void *) {
    char reply[256] = {};
    static constexpr struct { uint8_t pid; obd::Field field; } requests[] = {
        {0x0C, obd::Field::Rpm}, {0x0D, obd::Field::Speed},
        {0x05, obd::Field::Coolant}, {0x04, obd::Field::Load},
    };
    while (true) {
        xEventGroupWaitBits(wifi_events, wifi_ready, pdFALSE, pdTRUE, portMAX_DELAY);
        const int fd = connect_adapter();
        if (fd < 0) {
            ESP_LOGW(tag, "Adapter TCP connection failed");
            vTaskDelay(pdMS_TO_TICKS(1500));
            continue;
        }
        bool reported = false;
        char discarded[64];
        for (int i = 0; i < 3 && recv(fd, discarded, sizeof(discarded), 0) > 0; ++i) {}
        if (initialize(fd, reply, sizeof(reply))) {
            ESP_LOGI(tag, "ELM327 command channel ready");
            uint32_t supported = 0;
            const bool known = exchange(fd, "0100", reply, sizeof(reply), 12000) &&
                               obd::elm_supported_pids(reply, supported);
            obd::Millis last_valid = now();
            bool transport_ok = true;
            while (online() && transport_ok) {
                for (const auto &request : requests) {
                    if (!online()) break;
                    if (known && !obd::elm_pid_supported(supported, request.pid)) continue;
                    char command[5];
                    std::snprintf(command, sizeof(command), "01%02X", request.pid);
                    transport_ok = exchange(fd, command, reply, sizeof(reply), 1500);
                    if (!transport_ok) break;
                    int value = 0;
                    if (obd::elm_pid_value(request.pid, reply, value)) {
                        if (!reported) {
                            Command state; state.action = Action::RealConnection; state.value = 1;
                            reported = post(state);
                        }
                        if (reported) {
                            Command sample; sample.action = Action::RealValue;
                            sample.field = request.field; sample.value = value;
                            post(sample);
                        }
                        last_valid = now();
                    }
                    if (reported && now() - last_valid >= obd::kDataTimeout) {
                        connection(false);
                        reported = false;
                    }
                }
                vTaskDelay(pdMS_TO_TICKS(80));
            }
        }
        if (reported) connection(false);
        close(fd);
        if (online()) vTaskDelay(pdMS_TO_TICKS(1000));
    }
}
} // namespace

void start_elm327() {
    if (!CONFIG_OBD_ELM_HOST[0] || !CONFIG_OBD_ELM_PORT) {
        ESP_LOGI(tag, "Real OBD disabled until adapter IPv4 and TCP port are configured");
        return;
    }
    in_addr address;
    if (inet_pton(AF_INET, CONFIG_OBD_ELM_HOST, &address) != 1) {
        ESP_LOGE(tag, "Invalid adapter IPv4 address");
        return;
    }
    wifi_events = xEventGroupCreate();
    configASSERT(wifi_events);
    const BaseType_t started = xTaskCreate(run, "obd_elm327", 6144, nullptr, 4, nullptr);
    ESP_ERROR_CHECK(started == pdPASS ? ESP_OK : ESP_ERR_NO_MEM);
}

void elm327_wifi_changed(bool connected) {
    if (!wifi_events) return;
    if (connected) xEventGroupSetBits(wifi_events, wifi_ready);
    else xEventGroupClearBits(wifi_events, wifi_ready);
}
} // namespace app
