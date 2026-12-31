"""Install OBD SD packs during the USB boot window. Requires pyserial and esptool."""
import argparse
import base64
import hashlib
import json
from pathlib import Path
import re
import struct
import time
import zlib

import serial
from esptool.reset import HardReset

PACKS = {
    "car": ("cars/frames.carpack", 360, 250, None),
    "wheel": ("obd/wheel.bin", 320, 320, 360),
    "gauge": ("obd/gauge.bin", 466, 466, 49),
    "perfect": ("obd/perfect.bin", 466, 466, 33),
}
CHUNK = 8192


def load(root, manifest, name):
    path, width, height, frames = PACKS[name]
    kind = list(PACKS).index(name)
    data = (root / path).read_bytes()
    digest = hashlib.sha256(data).hexdigest()
    meta = manifest[path]
    if digest != meta["sha256"] or len(data) != meta["bytes"] or len(data) > 64*1024*1024:
        raise ValueError(f"Manifest mismatch: {path}")
    count = meta["count"]
    if not 1 <= count <= 1440 or (frames and count != frames):
        raise ValueError(f"Invalid frame count: {path}")
    end = 32 + count*12
    if kind == 0 and struct.unpack_from("<II", data, 16) == (368, 272):
        width, height = 368, 272
    if struct.unpack_from("<8s6I", data) != (b"OBDSD001", kind, count, width, height,
                                              len(data), zlib.crc32(data[32:end])):
        raise ValueError(f"Invalid pack header: {path}")
    for i in range(count):
        offset, size, crc = struct.unpack_from("<3I", data, 32 + i*12)
        if (offset != end or not 0 < size <= 524288 or
                zlib.crc32(data[offset:offset+size]) != crc):
            raise ValueError(f"Invalid frame: {path} #{i}")
        end += size
    if end != len(data):
        raise ValueError(f"Invalid length: {path}")
    return kind, path, data, digest


def response(port, op, value=None, timeout=10):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        line = port.readline()
        match = re.search(rb"OBDUSB ([A-Z]+) (\d+) *([A-Za-z0-9_:]*)", line)
        if not match:
            continue
        status, number, detail = match.groups()
        number = int(number)
        if status == b"ERROR":
            raise RuntimeError(f"{op} failed at {number}: {detail.decode()}")
        if status == b"RETRY" and op == "DATA":
            return None
        if status.decode() == op and (value is None or value == number):
            return number, detail.decode()
    raise TimeoutError(f"No {op} {value} acknowledgement")


def send(port, command):
    line = b"OBDUSB " + command + b"\n"
    if port.write(line) != len(line):
        raise IOError("Incomplete USB write")


def install(port, kind, path, data, digest):
    start = time.monotonic()
    send(port, f"BEGIN {kind} {len(data)} {digest}".encode())
    response(port, "BEGIN", kind)
    print(f"Installing {path} ({len(data)} bytes)", flush=True)
    for offset in range(0, len(data), CHUNK):
        block = data[offset:offset+CHUNK]
        cmd = f"DATA {offset} {zlib.crc32(block):08x} ".encode() + base64.b64encode(block)
        for attempt in range(3):
            if attempt:
                port.write(b"\n")
            send(port, cmd)
            try:
                if response(port, "DATA", offset + len(block)):
                    break
            except TimeoutError:
                if attempt == 2:
                    raise
        else:
            raise RuntimeError(f"Chunk rejected: {path} at {offset}")
        if offset % (1024*1024) == 0:
            print(f"{path}: {offset+len(block)}/{len(data)}", flush=True)
    send(port, b"END")
    size, actual = response(port, "END", len(data), timeout=180)
    if actual != digest:
        raise ValueError(f"SD readback mismatch: {path}")
    result = dict(path=path, bytes=size, sha256=digest, sd_readback_sha256=actual,
                  verified=True, seconds=round(time.monotonic()-start, 2))
    print(json.dumps(result), flush=True)
    return result


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--port", required=True)
    p.add_argument("--expected-mac", required=True, type=str.lower)
    p.add_argument("--root", type=Path, required=True, help="Output of prepare_obd_material.py")
    p.add_argument("--only", choices=PACKS, nargs="+", help="Default: all four packs")
    p.add_argument("--output", type=Path, required=True, help="New JSON evidence file")
    args = p.parse_args()
    if not re.fullmatch(r"(?:[0-9a-f]{2}:){5}[0-9a-f]{2}", args.expected_mac):
        p.error("Invalid MAC address")
    manifest = json.loads(args.root.with_suffix(".json").read_text(encoding="utf-8"))
    files = [load(args.root, manifest, name) for name in dict.fromkeys(args.only or PACKS)]
    args.output.parent.mkdir(parents=True, exist_ok=True)
    record = dict(port=args.port, mac=args.expected_mac, complete=False, packs=[])
    with args.output.open("x", encoding="utf-8") as report:
        def save():
            report.seek(0)
            json.dump(record, report, indent=2)
            report.truncate()
            report.flush()

        save()
        port = serial.Serial(baudrate=115200, timeout=.2, write_timeout=10)
        port.port = args.port
        port.dtr = port.rts = False
        with port:
            port.reset_input_buffer()
            HardReset(port, uses_usb=True)()
            _, mac = response(port, "WINDOW", 1, timeout=15)
            if mac.lower() != args.expected_mac:
                raise RuntimeError(f"Unexpected device: {mac}")
            send(port, b"HELLO " + mac.encode())
            if response(port, "HELLO", 1)[1] != mac:
                raise RuntimeError("Board handshake failed")
            try:
                for item in files:
                    record["packs"].append(install(port, *item))
                    save()
                send(port, b"DONE")
                response(port, "DONE", 0)
                record["complete"] = True
                save()
            except Exception:
                try:
                    send(port, b"ABORT")
                except serial.SerialException:
                    pass
                raise


if __name__ == "__main__":
    main()
