#include "Elm327Protocol.hpp"
#include <cstdlib>
#include <iostream>

#define CHECK(expression) do { if (!(expression)) { std::cerr << __LINE__ << ": " #expression "\n"; std::exit(1); } } while (false)

int main() {
    int value = -1;
    CHECK(obd::elm_pid_value(0x0C, "010C\rSEARCHING...\r41 0C 1A F8\r>", value) && value == 1726);
    CHECK(obd::elm_pid_value(0x0C, "7E8 04 410C1AF8\r>", value) && value == 1726);
    CHECK(obd::elm_pid_value(0x0D, "41 0D 32\r>", value) && value == 50);
    CHECK(obd::elm_pid_value(0x05, "41057B\r>", value) && value == 83);
    CHECK(obd::elm_pid_value(0x04, "41 04 FF\r>", value) && value == 100);
    CHECK(!obd::elm_pid_value(0x0C, "NO DATA\r>", value));
    CHECK(!obd::elm_pid_value(0x0C, "41 0D 1A F8\r>", value));
    CHECK(!obd::elm_pid_value(0x0C, "41 0C 1A\r>", value));
    CHECK(!obd::elm_pid_value(0x0C, "41 0C ZZ F8\r>", value));
    uint32_t supported = 0;
    CHECK(obd::elm_supported_pids("41 00 18 18 00 00\r>", supported));
    CHECK(obd::elm_pid_supported(supported, 0x04));
    CHECK(obd::elm_pid_supported(supported, 0x05));
    CHECK(obd::elm_pid_supported(supported, 0x0C));
    CHECK(obd::elm_pid_supported(supported, 0x0D));
    CHECK(!obd::elm_pid_supported(supported, 0x01));
    std::cout << "ELM327 PID parsing: passed\n";
}
