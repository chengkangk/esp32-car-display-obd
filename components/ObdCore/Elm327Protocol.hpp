#pragma once
#include <cstddef>
#include <cstdint>
#include <string_view>

namespace obd {

// Parse one prompt-delimited ELM327 reply. ATE0/ATH0/ATS1 are requested by
// the transport, but accepting echo, compact hex and an optional CAN header
// makes the parser tolerant of adapters that ignore one of those settings.
inline bool elm_payload(uint8_t pid, std::string_view reply, uint8_t *data, size_t count) {
    for (size_t line_start = 0; line_start < reply.size();) {
        size_t line_end = reply.find_first_of("\r\n>", line_start);
        if (line_end == std::string_view::npos) line_end = reply.size();
        const auto line = reply.substr(line_start, line_end - line_start);
        uint8_t bytes[40] = {};
        size_t used = 0;
        for (size_t pos = 0; pos < line.size();) {
            while (pos < line.size() && (line[pos] == ' ' || line[pos] == '\t')) ++pos;
            const size_t begin = pos;
            while (pos < line.size() && line[pos] != ' ' && line[pos] != '\t') ++pos;
            const auto token = line.substr(begin, pos - begin);
            if (token.empty() || token.back() == ':' || token.size() % 2 || token.size() > 2 * sizeof(bytes)) continue;
            bool hex = true;
            auto nibble = [](char c) -> int {
                if (c >= '0' && c <= '9') return c - '0';
                if (c >= 'A' && c <= 'F') return c - 'A' + 10;
                if (c >= 'a' && c <= 'f') return c - 'a' + 10;
                return -1;
            };
            for (size_t i = 0; i < token.size(); i += 2) {
                const int high = nibble(token[i]), low = nibble(token[i + 1]);
                if (high < 0 || low < 0) { hex = false; break; }
            }
            if (!hex || used + token.size() / 2 > sizeof(bytes)) { used = 0; break; }
            for (size_t i = 0; i < token.size(); i += 2)
                bytes[used++] = static_cast<uint8_t>((nibble(token[i]) << 4) | nibble(token[i + 1]));
        }
        for (size_t i = 0; i + 2 + count <= used; ++i) {
            if (bytes[i] != 0x41 || bytes[i + 1] != pid) continue;
            for (size_t j = 0; j < count; ++j) data[j] = bytes[i + 2 + j];
            return true;
        }
        line_start = line_end + 1;
    }
    return false;
}

inline bool elm_pid_value(uint8_t pid, std::string_view reply, int &value) {
    uint8_t data[2] = {};
    const size_t bytes = pid == 0x0C ? 2 : 1;
    if (pid != 0x04 && pid != 0x05 && pid != 0x0C && pid != 0x0D) return false;
    if (!elm_payload(pid, reply, data, bytes)) return false;
    switch (pid) {
    case 0x04: value = (data[0] * 100 + 127) / 255; break;
    case 0x05: value = int(data[0]) - 40; break;
    case 0x0C: value = (int(data[0]) * 256 + data[1]) / 4; break;
    case 0x0D: value = data[0]; break;
    }
    return true;
}

inline bool elm_supported_pids(std::string_view reply, uint32_t &mask) {
    uint8_t data[4] = {};
    if (!elm_payload(0x00, reply, data, 4)) return false;
    mask = (uint32_t(data[0]) << 24) | (uint32_t(data[1]) << 16) |
           (uint32_t(data[2]) << 8) | data[3];
    return true;
}

inline bool elm_pid_supported(uint32_t mask, uint8_t pid) {
    return pid >= 1 && pid <= 32 && (mask & (uint32_t(1) << (32 - pid)));
}

} // namespace obd
