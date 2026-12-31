"""Read-only candidate inventory. Run from the OBD repository root."""
import argparse
import json
import os
from pathlib import Path
import re
import struct

from PIL import Image

sources = {}


def summarize(folder, names):
    groups = {}
    for name in names:
        if Path(name).suffix.lower() not in {".jpg", ".jpeg"}:
            continue
        key = re.sub(r"\d+(?=\.[^.]+$)", "#", name)
        groups.setdefault(key, []).append(name)
    for pattern, files in sorted(groups.items()):
        numbers = sorted(int(re.search(r"(\d+)\.[^.]+$", n)[1]) for n in files
                         if re.search(r"(\d+)\.[^.]+$", n))
        flags = []
        if len(groups) > 1:
            flags.append("多组，先分离")
        if any(n.lower().endswith(".jpeg") for n in files):
            flags.append("在暂存目录统一为 .jpg")
        if len(numbers) != len(files) or len(files) < 2:
            flags.append("检查帧序")
        elif numbers != list(range(numbers[0], numbers[0] + len(files))):
            flags.append("缺号或重号")
        if len(files) > 1440:
            flags.append("超出上限")
        ordered = sorted(files, key=lambda f: [int(s) if s.isdigit() else s.lower()
                                               for s in re.split(r"(\d+)", f)])
        sources.setdefault(tuple(ordered[:1] + ordered[:0:-1]), []).append(folder)
        try:
            with Image.open(folder / ordered[0]) as image:
                dimensions = f"首帧 {image.width}×{image.height}"
        except OSError:
            dimensions = "首帧无法读取"
        print(f"源图 | {folder} | {pattern} | {len(files)} 帧 | {dimensions} | {'，'.join(flags)}")


def pack_info(path):
    root = path.parent.parent
    manifest = root.with_suffix(".json")
    try:
        with path.open("rb") as f:
            magic, kind, count, w, h, size, _ = struct.unpack("<8s6I", f.read(32))
        if magic != b"OBDSD001" or kind != 0:
            return
        if size != path.stat().st_size or not manifest.is_file():
            print(f"包不完整 | {root}")
            return
        meta = json.loads(manifest.read_text(encoding="utf-8"))["cars/frames.carpack"]
        matches = sources.get(tuple(meta["sources"]), [])
        hint = "帧名匹配 " + str(matches[0]) if len(matches) == 1 else "来源待核对"
        print(f"车辆包 | {root} | {count} 帧 | {w}×{h} | {size} 字节 | {hint}")
    except (OSError, struct.error, ValueError, KeyError, TypeError) as error:
        print(f"无法读取 | {path} | {error}")


def scan(root, packs_only=False):
    if root.is_file():
        if root.name == "frames.carpack":
            pack_info(root)
        else:
            print(f"指定文件 | {root}")
        return
    if not root.is_dir():
        raise FileNotFoundError(root)
    for current, dirs, names in os.walk(root):
        folder = Path(current)
        dirs[:] = sorted(n for n in dirs if not n.startswith(".") and
                         n.lower() not in {"clock", "wheel", "轮毂", "刻度", "图标", "p的特效"}
                         and not (folder / n).is_symlink()
                         and not getattr(folder / n, "is_junction", lambda: False)())
        if folder.name == "cars" and "frames.carpack" in names:
            pack_info(folder / "frames.carpack")
        if not packs_only:
            summarize(folder, names)
            for name in sorted(names):
                if Path(name).suffix.lower() in {".zip", ".rar", ".7z"}:
                    print(f"压缩包，内容待辨认 | {folder / name}")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("paths", type=Path, nargs="*")
    args = parser.parse_args()
    if args.paths:
        for path in args.paths:
            scan(path)
    else:
        if json.loads(Path("product.json").read_text(encoding="utf-8"))["product_id"] != "car-display-obd":
            raise SystemExit("请从 OBD 仓库根目录运行")
        for path in (Path("assets/source"), Path("car-material"), Path("artifacts")):
            if path.is_dir():
                scan(path, packs_only=path.name == "artifacts")
        for path in sorted(Path("assets").iterdir()):
            if path.suffix.lower() in {".zip", ".rar", ".7z"}:
                print(f"压缩包，内容待辨认 | {path}")
