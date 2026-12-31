#include "settings_services.hpp"
#include "runtime.hpp"
#include "freertos/semphr.h"
#include <atomic>
#include "elm327.hpp"
#include "esp_event.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_random.h"
#include "esp_wifi.h"
#include "lwip/ip4_addr.h"
#include "nvs.h"
#include <cstdio>
#include <cstring>

extern const char index_start[] asm("_binary_index_html_start");
extern const char index_end[] asm("_binary_index_html_end");
extern const char app_start[] asm("_binary_app_mjs_start");
extern const char app_end[] asm("_binary_app_mjs_end");
extern const char input_start[] asm("_binary_input_mjs_start");
extern const char input_end[] asm("_binary_input_mjs_end");

namespace app {
namespace {
httpd_handle_t server;
constexpr const char *tag = "obd_network";
esp_err_t respond(httpd_req_t *req, const char *type, const char *body, size_t length) {
    httpd_resp_set_type(req, type);
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    httpd_resp_set_hdr(req, "X-Content-Type-Options", "nosniff");
    return httpd_resp_send(req, body, length);
}
esp_err_t unavailable(httpd_req_t *req, bool conflict, const char *message) {
    httpd_resp_set_status(req, conflict ? "409 Conflict" : "503 Service Unavailable");
    return respond(req, "text/plain", message, std::strlen(message));
}
esp_err_t page(httpd_req_t *req) {
    if (std::strcmp(req->uri, "/app.mjs") == 0)
        return respond(req, "text/javascript", app_start, app_end - app_start - 1);
    if (std::strcmp(req->uri, "/input.mjs") == 0)
        return respond(req, "text/javascript", input_start, input_end - input_start - 1);
    return respond(req, "text/html; charset=utf-8", index_start, index_end - index_start - 1);
}
void number(char *out, size_t size, const obd::Value &v) {
    if (v.valid) std::snprintf(out, size, "%d", v.value);
    else std::snprintf(out, size, "null");
}
esp_err_t send_state(httpd_req_t *req, const View &view) {
    char rpm[16], speed[16], coolant[16], load[16], json[320];
    number(rpm, sizeof(rpm), view.dashboard.data.rpm);
    number(speed, sizeof(speed), view.dashboard.data.speed);
    number(coolant, sizeof(coolant), view.dashboard.data.coolant);
    number(load, sizeof(load), view.dashboard.data.load);
    std::snprintf(json, sizeof(json),
        "{\"rpm\":%s,\"speed\":%s,\"coolant\":%s,\"load\":%s,\"target\":%u,\"effect\":%s}",
        rpm, speed, coolant, load, view.dashboard.target,
        view.dashboard.effect == obd::EffectPhase::Playing ? "true" : "false");
    return respond(req, "application/json", json, std::strlen(json));
}
esp_err_t state(httpd_req_t *req) {
    View view;
    if (!read_view(view)) return unavailable(req, false, "Busy");
    return send_state(req, view);
}
bool same_origin(httpd_req_t *req) {
    // Browser controls are same-origin, text/plain. Refuse cross-site POSTs.
    char origin[128], host[96], expected[128], fetch_site[24];
    if (httpd_req_get_hdr_value_str(req, "Sec-Fetch-Site", fetch_site, sizeof(fetch_site)) == ESP_OK &&
        std::strcmp(fetch_site, "cross-site") == 0) return false;
    if (httpd_req_get_hdr_value_len(req, "Origin")) {
        if (httpd_req_get_hdr_value_str(req, "Origin", origin, sizeof(origin)) != ESP_OK ||
            httpd_req_get_hdr_value_str(req, "Host", host, sizeof(host)) != ESP_OK) return false;
        std::snprintf(expected, sizeof(expected), "http://%s", host);
        return std::strcmp(origin, expected) == 0;
    }
    return true;
}
esp_err_t session(httpd_req_t *req) {
    if (!same_origin(req) || req->content_len != 0)
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid session request");
    Command cmd;
    cmd.action = Action::Session;
    do { cmd.token = esp_random(); } while (!cmd.token);
    if (!request(cmd)) return unavailable(req, true, "Controller busy");
    char json[48];
    std::snprintf(json, sizeof(json), "{\"session\":%lu}", static_cast<unsigned long>(cmd.token));
    return respond(req, "application/json", json, std::strlen(json));
}
esp_err_t control(httpd_req_t *req) {
    if (!same_origin(req) || req->content_len <= 0 || req->content_len >= 80)
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid control request");
    char body[80] = {};
    int offset = 0;
    while (offset < req->content_len) {
        const int count = httpd_req_recv(req, body + offset, req->content_len - offset);
        if (count <= 0) return ESP_FAIL;
        offset += count;
    }
    if (std::strlen(body) != static_cast<size_t>(req->content_len))
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Embedded null");
    // Decimal unsigned values only; reject overflow, signs, suffixes and extras.
    uint32_t values[4] = {};
    const char *cursor = body;
    for (unsigned i = 0; i < 4; ++i) {
        if (*cursor < '0' || *cursor > '9')
            return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid control body");
        uint64_t value = 0;
        while (*cursor >= '0' && *cursor <= '9') {
            value = value * 10 + (*cursor++ - '0');
            if (value > UINT32_MAX) return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Overflow");
        }
        values[i] = value;
        if (i < 3 && *cursor++ != ' ')
            return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid separator");
    }
    if (*cursor || values[2] > 3 || values[3] > 1)
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid control values");
    Command cmd;
    cmd.action = Action::Control;
    cmd.token = values[0]; cmd.sequence = values[1];
    cmd.value = values[2]; cmd.restore = values[3] != 0;
    if (!request(cmd)) {
        ESP_LOGW(tag, "Simulator control rejected: buttons=%u", static_cast<unsigned>(values[2]));
        return unavailable(req, true, "Expired session");
    }
    View view;
    if (read_view(view)) return send_state(req, view);
    // The command was accepted even if the dashboard snapshot is busy.
    return respond(req, "application/json", "{}", 2);
}
void serve() {
    if (server) return;
    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.stack_size = 6144;
    cfg.lru_purge_enable = true;
    cfg.recv_wait_timeout = 2;
    cfg.send_wait_timeout = 2;
    ESP_ERROR_CHECK(httpd_start(&server, &cfg));
    const httpd_uri_t routes[] = {
        {"/", HTTP_GET, page, nullptr},
        {"/app.mjs", HTTP_GET, page, nullptr},
        {"/input.mjs", HTTP_GET, page, nullptr},
        {"/api/state", HTTP_GET, state, nullptr},
        {"/api/session", HTTP_POST, session, nullptr},
        {"/api/control", HTTP_POST, control, nullptr},
    };
    for (const auto &route : routes) ESP_ERROR_CHECK(httpd_register_uri_handler(server, &route));
}
struct WifiRequest {
    enum class Action { Scan, Join, SetEnabled } action;
    bool enabled;
    bool restore;
    char ssid[33];
    char password[65];
};
QueueHandle_t wifi_requests;
SemaphoreHandle_t wifi_mutex;
WifiList networks;
std::atomic<bool> retry_saved{false};
std::atomic<bool> reconnect_requested{false};
std::atomic<bool> radio_enabled{true};
std::atomic<bool> joining{false};
std::atomic<bool> save_on_connect{false};

esp_err_t stored_wifi(WifiRequest &request, bool write) {
    nvs_handle_t handle;
    auto result = nvs_open("obd", write ? NVS_READWRITE : NVS_READONLY, &handle);
    if (result != ESP_OK) return result;
    // Store the credentials together so a restart cannot mix two networks.
    struct Credentials {
        char ssid[33];
        char password[65];
    } credentials = {};
    if (write) {
        std::memcpy(credentials.ssid, request.ssid, sizeof(credentials.ssid));
        std::memcpy(credentials.password, request.password, sizeof(credentials.password));
        result = nvs_set_blob(handle, "wifi", &credentials, sizeof(credentials));
        if (result == ESP_OK) result = nvs_commit(handle);
    } else {
        size_t size = sizeof(credentials);
        result = nvs_get_blob(handle, "wifi", &credentials, &size);
        if (result == ESP_OK) {
            if (size != sizeof(credentials) || !credentials.ssid[0] ||
                credentials.ssid[32] || credentials.password[64]) {
                result = ESP_ERR_INVALID_SIZE;
            } else {
                std::memcpy(request.ssid, credentials.ssid, sizeof(request.ssid));
                std::memcpy(request.password, credentials.password, sizeof(request.password));
            }
        }
    }
    nvs_close(handle);
    return result;
}

bool load_wifi_enabled() {
    uint8_t enabled = 1;
    nvs_handle_t handle;
    if (nvs_open("obd", NVS_READONLY, &handle) == ESP_OK) {
        nvs_get_u8(handle, "wifi_enabled", &enabled);
        nvs_close(handle);
    }
    return enabled != 0;
}

esp_err_t save_wifi_enabled(bool enabled) {
    nvs_handle_t handle;
    auto result = nvs_open("obd", NVS_READWRITE, &handle);
    if (result != ESP_OK) return result;
    result = nvs_set_u8(handle, "wifi_enabled", enabled);
    if (result == ESP_OK) result = nvs_commit(handle);
    nvs_close(handle);
    return result;
}

WifiRequest saved_wifi() {
    WifiRequest request = {};
    request.action = WifiRequest::Action::Join;
    request.restore = true;
    if (stored_wifi(request, false) != ESP_OK) {
        std::snprintf(request.ssid, sizeof(request.ssid), "%s", CONFIG_OBD_WIFI_SSID);
        std::snprintf(request.password, sizeof(request.password), "%s", CONFIG_OBD_WIFI_PASSWORD);
    }
    return request;
}

void wifi_status(const char *status, WifiActivity activity = WifiActivity::Idle) {
    xSemaphoreTake(wifi_mutex, portMAX_DELAY);
    networks.activity = activity;
    std::snprintf(networks.status, sizeof(networks.status), "%s", status);
    ++networks.revision;
    xSemaphoreGive(wifi_mutex);
}

void scan_networks(bool connect_after_scan = false) {
    wifi_status("Scanning...", WifiActivity::Scanning);
    wifi_ap_record_t records[10] = {};
    uint16_t count = 10;
    auto result = esp_wifi_scan_start(nullptr, true);
    if (result == ESP_OK) {
        result = esp_wifi_scan_get_ap_records(&count, records);
        if (result != ESP_OK) esp_wifi_clear_ap_list();
    }
    xSemaphoreTake(wifi_mutex, portMAX_DELAY);
    networks.count = 0;
    if (result == ESP_OK) {
        for (unsigned i = 0; i < count; ++i) {
            if (!records[i].ssid[0]) continue;
            const unsigned index = networks.count++;
            std::memcpy(networks.ssids[index], records[i].ssid, 32);
            networks.ssids[index][32] = 0;
            networks.secured[index] = records[i].authmode != WIFI_AUTH_OPEN;
            networks.rssi[index] = records[i].rssi;
        }
    }
    networks.activity = connect_after_scan ? WifiActivity::Connecting : WifiActivity::Idle;
    std::snprintf(networks.status, sizeof(networks.status), "%s",
                  connect_after_scan ? "Connecting..." : result != ESP_OK ? "Scan failed. Tap refresh to retry." :
                  networks.count ? "" : "No networks found");
    ++networks.revision;
    xSemaphoreGive(wifi_mutex);
}

void report_wifi_down() {
    elm327_wifi_changed(false);
    Command cmd; cmd.action = Action::Network;
    std::snprintf(cmd.address, sizeof(cmd.address), "Wi-Fi disconnected"); post(cmd);
    cmd.action = Action::RealConnection; cmd.value = 0; post(cmd);
}

bool switch_wifi(bool enabled) {
    wifi_status(enabled ? "Turning Wi-Fi on..." : "Turning Wi-Fi off...", WifiActivity::Switching);
    const bool previous = radio_enabled.exchange(enabled);
    const auto result = enabled ? esp_wifi_start() : esp_wifi_stop();
    if (result != ESP_OK) {
        radio_enabled.store(previous);
        wifi_status("Could not change Wi-Fi state.");
        return false;
    }
    const bool saved = save_wifi_enabled(enabled) == ESP_OK;
    xSemaphoreTake(wifi_mutex, portMAX_DELAY);
    networks.enabled = enabled;
    networks.count = 0;
    networks.connected_ssid[0] = '\0';
    ++networks.revision;
    xSemaphoreGive(wifi_mutex);
    if (!enabled) {
        joining.store(false);
        retry_saved.store(false);
        reconnect_requested.store(false);
        report_wifi_down();
    }
    if (!saved) ESP_LOGW(tag, "Could not save Wi-Fi switch state");
    if (!enabled) wifi_status(saved ? "" : "Could not save Wi-Fi switch state.");
    return true;
}

void wifi_worker(void *) {
    WifiRequest request;
    obd::Millis deadline = 0;
    for (;;) {
        if (xQueueReceive(wifi_requests, &request, pdMS_TO_TICKS(500)) != pdTRUE) {
            if (joining.load() && now() >= deadline && joining.exchange(false)) {
                esp_wifi_disconnect();
                wifi_status("Connection timed out. Try again.");
            }
            if (reconnect_requested.exchange(false) && radio_enabled.load() && retry_saved.load())
                esp_wifi_connect();
            continue;
        }
        if (request.action == WifiRequest::Action::SetEnabled) {
            if (!switch_wifi(request.enabled) || !request.enabled) continue;
            request = saved_wifi();
            scan_networks(request.ssid[0] != '\0');
            if (!request.ssid[0]) continue;
        }
        if (!radio_enabled.load()) continue;
        if (request.action == WifiRequest::Action::Scan) {
            if (!joining.load()) scan_networks();
        } else {
            retry_saved.store(false);
            reconnect_requested.store(false);
            esp_wifi_disconnect();
            wifi_config_t config = {};
            std::memcpy(config.sta.ssid, request.ssid, std::strlen(request.ssid));
            std::memcpy(config.sta.password, request.password, std::strlen(request.password));
            wifi_status("Connecting...", WifiActivity::Connecting);
            deadline = now() + 20000;
            save_on_connect.store(!request.restore);
            joining.store(true);
            if (esp_wifi_set_config(WIFI_IF_STA, &config) != ESP_OK ||
                esp_wifi_connect() != ESP_OK) {
                joining.store(false);
                wifi_status("Could not connect. Try again.");
            }
        }
    }
}

void event(void *, esp_event_base_t base, int32_t id, void *data) {
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        if (!radio_enabled.load()) return;
        report_wifi_down();
        const auto *disconnect = static_cast<wifi_event_sta_disconnected_t *>(data);
        ESP_LOGW(tag, "Wi-Fi disconnected: reason=%u", static_cast<unsigned>(disconnect->reason));
        xSemaphoreTake(wifi_mutex, portMAX_DELAY);
        networks.connected_ssid[0] = '\0';
        ++networks.revision;
        xSemaphoreGive(wifi_mutex);
        if (retry_saved.load()) reconnect_requested.store(true);
        else if (disconnect->reason != WIFI_REASON_ASSOC_LEAVE && joining.exchange(false))
            wifi_status("Disconnected. Check password or scan.");
    }
    if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        if (!radio_enabled.load()) return;
        const bool joined = joining.exchange(false);
        if (!joined && !retry_saved.load()) return;
        retry_saved.store(true);
        bool saved = true;
        wifi_config_t config = {};
        auto result = esp_wifi_get_config(WIFI_IF_STA, &config);
        if (joined && save_on_connect.load()) {
            if (result == ESP_OK) {
                WifiRequest request = {};
                std::memcpy(request.ssid, config.sta.ssid, sizeof(config.sta.ssid));
                std::memcpy(request.password, config.sta.password, sizeof(config.sta.password));
                result = stored_wifi(request, true);
            }
            saved = result == ESP_OK;
            if (!saved) ESP_LOGW(tag, "Could not save Wi-Fi settings: %s", esp_err_to_name(result));
        }
        xSemaphoreTake(wifi_mutex, portMAX_DELAY);
        if (!radio_enabled.load()) {
            xSemaphoreGive(wifi_mutex);
            return;
        }
        std::memcpy(networks.connected_ssid, config.sta.ssid, 32);
        networks.connected_ssid[32] = '\0';
        if (networks.activity != WifiActivity::Scanning && networks.activity != WifiActivity::Switching) {
            networks.activity = WifiActivity::Idle;
            std::snprintf(networks.status, sizeof(networks.status), "%s",
                          saved ? "" : "Connected. Could not save Wi-Fi.");
        }
        ++networks.revision;
        elm327_wifi_changed(true);
        const auto *ip = static_cast<ip_event_got_ip_t *>(data);
        Command cmd; cmd.action = Action::Network;
        std::snprintf(cmd.address, sizeof(cmd.address), "http://" IPSTR, IP2STR(&ip->ip_info.ip));
        post(cmd);
        xSemaphoreGive(wifi_mutex);
        ESP_LOGI(tag, "Controller: %s", cmd.address);
        serve();
    }
}
}
void start_network() {
    wifi_mutex = xSemaphoreCreateMutex();
    wifi_requests = xQueueCreate(1, sizeof(WifiRequest));
    ESP_ERROR_CHECK(wifi_mutex && wifi_requests ? ESP_OK : ESP_ERR_NO_MEM);
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_netif_create_default_wifi_sta();
    wifi_init_config_t init = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&init));
    ESP_ERROR_CHECK(esp_wifi_set_ps(WIFI_PS_NONE));
    ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, event, nullptr));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, event, nullptr));
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    start_elm327();
    networks.enabled = load_wifi_enabled();
    radio_enabled.store(networks.enabled);
    if (networks.enabled) {
        ESP_ERROR_CHECK(esp_wifi_start());
        const WifiRequest saved = saved_wifi();
        if (saved.ssid[0]) {
            wifi_status("Connecting...", WifiActivity::Connecting);
            xQueueSend(wifi_requests, &saved, 0);
        }
    }
    ESP_ERROR_CHECK(xTaskCreate(wifi_worker, "wifi_setup", 4096, nullptr, 4, nullptr)
                    == pdPASS ? ESP_OK : ESP_ERR_NO_MEM);
}
static bool queue_wifi(const WifiRequest &request, WifiActivity activity, const char *status) {
    if (xSemaphoreTake(wifi_mutex, 0) != pdTRUE) return false;
    const bool allowed = request.action == WifiRequest::Action::SetEnabled
        ? networks.enabled != request.enabled : networks.enabled;
    const bool queued = allowed && networks.activity == WifiActivity::Idle &&
        xQueueSend(wifi_requests, &request, 0) == pdTRUE;
    if (queued) {
        networks.activity = activity;
        std::snprintf(networks.status, sizeof(networks.status), "%s", status);
        ++networks.revision;
    }
    xSemaphoreGive(wifi_mutex);
    return queued;
}

bool wifi_scan() {
    WifiRequest request = {};
    request.action = WifiRequest::Action::Scan;
    return queue_wifi(request, WifiActivity::Scanning, "Scanning...");
}

bool wifi_join(const char *ssid, const char *password) {
    WifiRequest request = {};
    request.action = WifiRequest::Action::Join;
    if (!ssid[0] || std::strlen(ssid) >= sizeof(request.ssid) ||
        std::strlen(password) >= sizeof(request.password)) return false;
    std::strcpy(request.ssid, ssid);
    std::strcpy(request.password, password);
    return queue_wifi(request, WifiActivity::Connecting, "Connecting...");
}

bool wifi_set_enabled(bool enabled) {
    WifiRequest request = {};
    request.action = WifiRequest::Action::SetEnabled;
    request.enabled = enabled;
    return queue_wifi(request, WifiActivity::Switching,
                      enabled ? "Turning Wi-Fi on..." : "Turning Wi-Fi off...");
}

bool wifi_list(WifiList &out) {
    if (xSemaphoreTake(wifi_mutex, 0) != pdTRUE) return false;
    out = networks;
    xSemaphoreGive(wifi_mutex);
    return true;
}
} // namespace app
