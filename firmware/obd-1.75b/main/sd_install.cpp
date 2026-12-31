// Local USB-Serial/JTAG installer. Only the four compiled-in paths are writable.
#include "sd_install.hpp"
#include "bsp/esp-bsp.h"
#include "driver/usb_serial_jtag.h"
#include "driver/usb_serial_jtag_vfs.h"
#include "esp_heap_caps.h"
#include "esp_mac.h"
#include "esp_rom_crc.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "mbedtls/base64.h"
#include "psa/crypto.h"
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <sys/stat.h>
#include <unistd.h>

namespace app {
namespace {
constexpr unsigned chunk = 8192, line_size = 11200;
constexpr int64_t idle_us = 45000000;
void reply(const char *op, unsigned value = 0, const char *detail = "") {
    char msg[144];
    int n = snprintf(msg, sizeof(msg), "\nOBDUSB %s %u %s\n", op, value, detail);
    usb_serial_jtag_write_bytes(msg, n, pdMS_TO_TICKS(500));
}
bool exists(const char *path) {
    struct stat st;
    return stat(path, &st) == 0;
}
void paths(unsigned kind, char *part, char *old) {
    snprintf(part, 80, "%s.obdpart", pack_path(kind));
    snprintf(old, 80, "%s.obdprev", pack_path(kind));
}

struct Transfer {
    FILE *file = nullptr;
    unsigned kind = 0, total = 0, received = 0, last = UINT32_MAX, last_crc = 0;
    char expected[65] = {}, part[80] = {}, old[80] = {};
    void cancel() {
        if (file) fclose(file);
        file = nullptr;
        if (*part) remove(part);
        *part = 0;
    }
    void error(const char *reason) {
        cancel();
        reply("ERROR", received, reason);
    }
    void begin(char *args) {
        cancel();
        received = 0;
        last = UINT32_MAX;
        if (sscanf(args, "%u %u %64[0-9a-f]", &kind, &total, expected) != 3 ||
            !pack_path(kind) || total < 44 || total > 64*1024*1024 || strlen(expected) != 64)
            return error("BEGIN");
        const char *dir = kind ? BSP_SD_MOUNT_POINT "/obd" : BSP_SD_MOUNT_POINT "/cars";
        if (mkdir(dir, 0775) && errno != EEXIST) return error("DIR");
        paths(kind, part, old);
        if (!exists(pack_path(kind)) && exists(old)) return error("RECOVERY");
        file = fopen(part, "wb");
        if (!file) return error("OPEN");
        reply("BEGIN", kind);
    }
    void data(char *args, uint8_t *buf) {
        unsigned offset, crc;
        int pos = 0;
        size_t size = 0;
        if (sscanf(args, "%u %x %n", &offset, &crc, &pos) != 2 || !pos ||
            mbedtls_base64_decode(buf, chunk, &size, reinterpret_cast<uint8_t *>(args + pos),
                                  strlen(args + pos)) || !size || esp_rom_crc32_le(0, buf, size) != crc)
            return reply("RETRY", received);
        if (offset == last && crc == last_crc && received - offset == size)
            return reply("DATA", received);
        if (offset != received || size > total - received) return error("OFFSET");
        if (fwrite(buf, 1, size, file) != size) return error("WRITE");
        last = offset;
        last_crc = crc;
        received += size;
        reply("DATA", received);
    }
    bool readback(uint8_t *buf, char *hex) {
        if (!inspect_pack(part, kind)) return false;
        FILE *in = fopen(part, "rb");
        if (!in) return false;
        psa_hash_operation_t hash = PSA_HASH_OPERATION_INIT;
        bool ok = psa_hash_setup(&hash, PSA_ALG_SHA_256) == PSA_SUCCESS;
        unsigned bytes = 0;
        while (ok) {
            const size_t n = fread(buf, 1, chunk, in);
            if (!n) break;
            ok = psa_hash_update(&hash, buf, n) == PSA_SUCCESS;
            bytes += n;
            if ((bytes % (chunk * 16)) == 0) vTaskDelay(1);
        }
        ok = ok && !ferror(in) && bytes == total;
        fclose(in);
        uint8_t digest[32];
        size_t length = 0;
        ok = ok && psa_hash_finish(&hash, digest, sizeof(digest), &length) == PSA_SUCCESS && length == 32;
        psa_hash_abort(&hash);
        if (!ok) return false;
        for (unsigned i = 0; i < 32; ++i) snprintf(hex + 2*i, 3, "%02x", digest[i]);
        return !strcmp(hex, expected);
    }
    void finish(uint8_t *buf) {
        bool ok = received == total && !fflush(file) && !fsync(fileno(file));
        if (fclose(file)) ok = false;
        file = nullptr;
        if (!ok) return error("SYNC");
        char hex[65];
        if (!readback(buf, hex)) return error("READBACK");
        const char *final = pack_path(kind);
        const bool replace = exists(final);
        if (replace && exists(old) && remove(old)) return error("PREVIOUS");
        if (replace && rename(final, old)) return error("BACKUP");
        if (rename(part, final)) {
            if (replace) rename(old, final);
            return error("RENAME");
        }
        *part = 0;
        reply("END", received, hex);
    }
};

void session(char *line, uint8_t *buf, const char *mac) {
    Transfer t;
    bool active = false;
    int64_t deadline = esp_timer_get_time() + 1000000;
    unsigned length = 0;
    bool overflow = false;
    reply("WINDOW", 1, mac);
    while (esp_timer_get_time() < deadline) {
        char packet[256];
        const int n = usb_serial_jtag_read_bytes(packet, sizeof(packet), pdMS_TO_TICKS(50));
        for (int i = 0; i < n; ++i) {
            if (packet[i] == '\r') continue;
            if (packet[i] != '\n') {
                if (length < line_size-1) line[length++] = packet[i];
                else overflow = true;
                continue;
            }
            line[length] = 0;
            length = 0;
            if (overflow) {
                overflow = false;
                if (active) reply("RETRY", t.received);
                continue;
            }
            if (strncmp(line, "OBDUSB ", 7)) continue;
            const auto cmd = line + 7;
            if (!strncmp(cmd, "HELLO ", 6) && !strcmp(cmd+6, mac)) {
                if (psa_crypto_init() != PSA_SUCCESS) return t.error("HASH_INIT");
                active = true;
                reply("HELLO", 1, mac);
            } else if (!active) continue;
            else if (!strcmp(cmd, "DONE") || !strcmp(cmd, "ABORT")) {
                t.cancel();
                return reply(cmd);
            } else if (!strncmp(cmd, "BEGIN ", 6)) t.begin(cmd+6);
            else if (!t.file) t.error("NO_FILE");
            else if (!strncmp(cmd, "DATA ", 5)) t.data(cmd+5, buf);
            else if (!strcmp(cmd, "END")) t.finish(buf);
            else t.error("COMMAND");
            deadline = esp_timer_get_time() + idle_us;
        }
    }
    t.cancel();
}
}

void sd_install_window() {
    // Restore the previous complete file after power loss between FAT renames.
    for (unsigned k = 0; k < 4; ++k) {
        char part[80], old[80];
        paths(k, part, old);
        if (!exists(pack_path(k)) && exists(old)) rename(old, pack_path(k));
    }
    uint8_t address[6];
    if (!usb_serial_jtag_is_connected() || esp_efuse_mac_get_default(address) != ESP_OK) return;
    char mac[18];
    snprintf(mac, sizeof(mac), MACSTR, MAC2STR(address));
    usb_serial_jtag_driver_config_t config = {2048, 16384};
    if (usb_serial_jtag_driver_install(&config) != ESP_OK) return;
    usb_serial_jtag_vfs_use_driver();
    auto *mem = static_cast<uint8_t *>(heap_caps_malloc(chunk + line_size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (mem) session(reinterpret_cast<char *>(mem + chunk), mem, mac);
    heap_caps_free(mem);
    usb_serial_jtag_wait_tx_done(pdMS_TO_TICKS(250));
    usb_serial_jtag_vfs_use_nonblocking();
    usb_serial_jtag_driver_uninstall();
}
}
