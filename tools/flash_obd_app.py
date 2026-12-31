"""Flash only this board's measured factory app partition after verified backup.

No addresses are inherited from the base product. This deliberately has no
erase-all, partition-table, bootloader, eFuse or SD write path.
"""
import argparse
import hashlib
import json
import math
from pathlib import Path
from time import perf_counter

import esptool
from esptool.cmds import detect_flash_size
from esptool.loader import StubFlasher

from backup_obd_device import inspect_partitions


def digest(data):
    return hashlib.md5(data).hexdigest()


def record_time(timings, phase, started):
    now = perf_counter()
    timings[phase] = round(now - started, 2)
    print(f"{phase}: {timings[phase]:.2f}s", flush=True)
    return now


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--port", required=True)
    p.add_argument("--expected-mac", required=True)
    p.add_argument("--backup", type=Path, required=True, help="Verified backup manifest")
    p.add_argument("--app", type=Path, required=True)
    p.add_argument("--output", type=Path, required=True)
    p.add_argument("--idf-path", type=Path, default=Path("E:/esp/v6.0.2/esp-idf"))
    a = p.parse_args()
    timings = {}
    started = perf_counter()
    if a.output.exists():
        raise FileExistsError(a.output)
    manifest = json.loads(a.backup.read_text(encoding="utf-8"))
    if (manifest.get("board") != "ESP32-S3-Touch-AMOLED-1.75-B" or
            not manifest.get("whole_flash_verified") or manifest.get("mac") != a.expected_mac.lower()):
        raise RuntimeError("Backup identity or verification gate failed")
    backup = (a.backup.parent / manifest["backup"]).read_bytes()
    if (len(backup) != manifest["flash_size"] or hashlib.sha256(backup).hexdigest() != manifest["sha256"] or
            digest(backup) != manifest["device_md5"]):
        raise RuntimeError("Backup file differs from its verified manifest")
    table_offset, entries, _ = inspect_partitions(backup, a.idf_path)
    if entries != manifest["partitions"] or table_offset != manifest["partition_table_offset"]:
        raise RuntimeError("Backup layout differs from manifest")
    apps = [entry for entry in entries if entry["type"] == 0]
    if len(apps) != 1 or apps[0]["name"] != "factory" or apps[0]["subtype"] != 0:
        raise RuntimeError("This reviewed workflow requires one factory app, no OTA app selection")
    partition = apps[0]
    image = a.app.read_bytes()
    erase_bytes = math.ceil(len(image) / 4096) * 4096
    if not image or image[0] != 0xE9 or erase_bytes > partition["size"] or partition["encrypted"]:
        raise RuntimeError("Invalid image or image does not fit the unencrypted app partition")
    # All bytes outside the sector-rounded app write range are protected,
    # including the unused tail of the existing factory app partition.
    start, end = partition["offset"], partition["offset"] + erase_bytes
    protected = [(0, start), (end, len(backup) - end)]
    phase = record_time(timings, "backup_and_image_checks", started)
    esp = None
    StubFlasher.set_stub_subdir("1")
    try:
        esp = esptool.detect_chip(port=a.port, baud=921600)
        mac = ":".join(f"{byte:02x}" for byte in esp.read_mac())
        if esp.CHIP_NAME != "ESP32-S3" or mac != manifest["mac"]:
            raise RuntimeError("Live device does not match the backup")
        security = esp.get_security_info()
        if security["parsed_flags"]["SECURE_BOOT_EN"] or security["flash_crypt_cnt"].bit_count() % 2:
            raise RuntimeError("Device security state changed")
        esp = esp.run_stub()
        if not esp.IS_STUB or esp.secure_download_mode:
            raise RuntimeError("App verification requires the stub in normal download mode")
        esp.change_baud(921600)
        esptool.attach_flash(esp)
        if detect_flash_size(esp) != f"{len(backup) // (1024 * 1024)}MB":
            raise RuntimeError("Live flash capacity changed")
        # Compare the live partition table with the checksum-validated backup table.
        table_size = 0xC00
        live_table = esptool.read_flash(esp, table_offset, table_size, no_progress=True)
        if live_table != backup[table_offset:table_offset + table_size]:
            raise RuntimeError("Live partition table differs from verified backup")
        phase = record_time(timings, "device_and_partition_checks", phase)
        # Snapshot the actual protected bytes, including legitimate persisted
        # NVS settings, and require exactly the same digests after this write.
        before = {(offset, size): esp.flash_md5sum(offset, size).lower()
                  for offset, size in protected if size}
        phase = record_time(timings, "protected_regions_before", phase)
        print(f"APP_ONLY_WRITE offset={start:#x} bytes={len(image)} erase_bytes={erase_bytes}", flush=True)
        # The stub-backed unencrypted write verifies the application MD5 in esptool.
        esptool.write_flash(esp, [(start, image)], compress=True, flash_size="keep", flash_mode="keep", flash_freq="keep")
        phase = record_time(timings, "app_write_and_verify", phase)
        verified = []
        for offset, size in protected:
            if not size:
                continue
            md5 = before[(offset, size)]
            if esp.flash_md5sum(offset, size).lower() != md5:
                raise RuntimeError(f"Protected region changed at {offset:#x}")
            verified.append({"offset": offset, "size": size, "md5": md5})
        record_time(timings, "protected_regions_after", phase)
        record_time(timings, "total", started)
        result = {"board": manifest["board"], "port": a.port, "mac": mac,
                  "backup": str(a.backup.resolve()), "backup_sha256": manifest["sha256"],
                  "app": str(a.app.resolve()), "app_sha256": hashlib.sha256(image).hexdigest(),
                  "offset": start, "app_bytes": len(image), "erase_bytes": erase_bytes,
                  "app_md5_verified": True, "app_verifier": "esptool.write_flash",
                  "live_partition_table_verified": True, "protected_regions_verified": verified,
                  "partition_table_written": False, "bootloader_written": False,
                  "whole_flash_erased": False, "stub_version": "1", "timings_seconds": timings}
        a.output.parent.mkdir(parents=True, exist_ok=True)
        a.output.write_text(json.dumps(result, indent=2) + "\n", encoding="utf-8")
        print(json.dumps(result, indent=2), flush=True)
        # Remain in download mode so startup capture owns the next reset.
    finally:
        if esp is not None:
            esp._port.close()


if __name__ == "__main__":
    main()
