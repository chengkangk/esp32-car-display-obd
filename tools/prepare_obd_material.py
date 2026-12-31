"""Prepare local OBD SD files. The output directory represents the card root."""
import argparse
import hashlib
import io
import json
import re
import struct
import zlib
from pathlib import Path

from PIL import Image, ImageOps

HEADER = struct.Struct("<8s6I")
ENTRY = struct.Struct("<III")


def natural(path):
    return [int(s) if s.isdigit() else s.lower() for s in re.split(r"(\d+)", path.name)]


def encode(source, size, kind):
    with Image.open(source) as image:
        rgba = ImageOps.exif_transpose(image).convert("RGBA")
    if kind != 0 and rgba.size != size:
        raise ValueError(f"Unexpected dimensions: {source}")
    if kind >= 2:
        return zlib.compress(rgba.tobytes("raw", "BGRA"), 6)
    if kind == 0 and size == (368, 272):
        # MR2: 368 / 304 = 1.211. Keep the reflection, trim only empty sky.
        if rgba.size != (448, 368):
            raise ValueError(f"Expected 448x368 MR2 source: {source}")
        if any(max(channel.getextrema()) > 8 for channel in rgba.crop((0, 0, 448, 37)).split()[:3]):
            raise ValueError(f"Top crop would lose visible content: {source}")
        rgba = rgba.resize((368, 302), Image.Resampling.LANCZOS).crop((0, 30, 368, 302))
    elif kind == 0:
        rgba = ImageOps.contain(rgba, size, Image.Resampling.LANCZOS)
    canvas = Image.new("RGB", size, "black")
    canvas.paste(rgba, ((size[0]-rgba.width)//2, (size[1]-rgba.height)//2), rgba)
    out = io.BytesIO()
    quality = 88 if kind == 0 and size == (368, 272) else 92
    canvas.save(out, "JPEG", quality=quality, subsampling=2, optimize=True, progressive=False)
    return out.getvalue()


def pack(path, files, size, kind):
    path.parent.mkdir(parents=True, exist_ok=True)
    offset = HEADER.size + len(files) * ENTRY.size
    entries = []
    with path.open("xb") as out:
        out.seek(offset)
        for source in files:
            data = encode(source, size, kind)
            if not 0 < len(data) <= 524288:
                raise ValueError(source)
            entries.append(ENTRY.pack(offset, len(data), zlib.crc32(data)))
            out.write(data)
            offset += len(data)
        table = b"".join(entries)
        out.seek(0)
        out.write(HEADER.pack(b"OBDSD001", kind, len(files), *size, offset, zlib.crc32(table)))
        out.write(table)
    return dict(count=len(files), bytes=offset, sha256=hashlib.sha256(path.read_bytes()).hexdigest(),
                sources=[f.name for f in files])


def prepare(car_dir, design, root, mr2_medium=False):
    car = sorted(car_dir.rglob("*.jpg"), key=natural)
    if not 1 <= len(car) <= 1440:
        raise ValueError("Expected 1..1440 car frames")
    groups = [("cars/frames.carpack", car[:1]+car[:0:-1], (368, 272) if mr2_medium else (360, 250))]
    if design:
        obd = design / "obd"
        wheel = [obd / "轮毂/x" / f"1.120.{n}.png" for n in range(1, 361)]
        gauge = [design / "刻度/刻度" / f"{n}-02.png" for n in range(1, 50)]
        effect = [obd / "p的特效" / ("12月30日 (1)" + (f"({n})" if n else "") + ".png")
                  for n in range(33)]
        groups.extend([("obd/wheel.bin", wheel, (320, 320)), ("obd/gauge.bin", gauge, (466, 466)),
                       ("obd/perfect.bin", effect, (466, 466))])
    for name, files, _ in groups:
        if (root / name).exists():
            raise FileExistsError(root / name)
        for source in files:
            if not source.is_file():
                raise FileNotFoundError(source)
    manifest = {name: pack(root / name, files, size, kind)
                for kind, (name, files, size) in enumerate(groups)}
    root.with_suffix(".json").write_text(json.dumps(manifest, indent=2, ensure_ascii=False), encoding="utf-8")


if __name__ == "__main__":
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--car", type=Path, required=True)
    p.add_argument("--design", type=Path, help="Extracted design root. Omit for a car-only replacement.")
    p.add_argument("--output", type=Path, required=True)
    p.add_argument("--mr2-medium", action="store_true", help="Pre-size the 448x368 MR2 sequence to 121%%")
    args = p.parse_args()
    prepare(args.car, args.design, args.output, args.mr2_medium)
