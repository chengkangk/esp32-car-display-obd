#pragma once
#include <cstdint>
namespace app {
enum class WifiActivity { Idle, Scanning, Connecting, Switching };
struct WifiList {
    unsigned revision = 0, count = 0;
    char ssids[10][33] = {};
    bool secured[10] = {};
    int8_t rssi[10] = {};
    char connected_ssid[33] = {};
    bool enabled = true;
    WifiActivity activity = WifiActivity::Idle;
    char status[48] = {};
};
bool wifi_scan();
bool wifi_join(const char *ssid, const char *password);
bool wifi_set_enabled(bool enabled);
bool wifi_list(WifiList &out);
}
