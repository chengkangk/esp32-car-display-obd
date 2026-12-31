"""Check a generated OBD SD tree without opening hardware."""
import hashlib
import io
import json
import os
from pathlib import Path
import struct
import unittest
import zlib

from PIL import Image


class MaterialPackTest(unittest.TestCase):
    def test_every_frame_and_manifest(self):
        root = Path(os.environ["OBD_SD_ROOT"])
        manifest = json.loads(root.with_suffix(".json").read_text(encoding="utf-8"))
        for kind, (name, count, w, h) in enumerate([
            ("cars/frames.carpack", 720, 360, 250), ("obd/wheel.bin", 360, 320, 320),
            ("obd/gauge.bin", 49, 466, 466), ("obd/perfect.bin", 33, 466, 466)
        ]):
            if kind and set(manifest) == {"cars/frames.carpack"}:
                continue
            if not kind and os.environ.get("OBD_MR2_MEDIUM") == "1":
                w, h = 368, 272
            data = (root / name).read_bytes()
            self.assertEqual(hashlib.sha256(data).hexdigest(), manifest[name]["sha256"])
            if kind == 0:
                self.assertEqual([Path(x).stem.split(".")[-1] for x in manifest[name]["sources"][:3]],
                                 ["1", "720", "719"])
            end = 32 + 12 * count
            self.assertEqual(struct.unpack_from("<8s6I", data),
                             (b"OBDSD001", kind, count, w, h, len(data), zlib.crc32(data[32:end])))
            for index in range(count):
                offset, size, crc = struct.unpack_from("<III", data, 32 + index * 12)
                self.assertEqual(offset, end)
                payload = data[offset:offset+size]
                self.assertEqual(zlib.crc32(payload), crc)
                if kind < 2:
                    with Image.open(io.BytesIO(payload)) as image:
                        image.load()
                        self.assertEqual(image.size, (w, h))
                        self.assertEqual(image.format, "JPEG")
                        self.assertFalse(image.info.get("progressive", False))
                else:
                    self.assertEqual(len(zlib.decompress(payload)), w*h*4)
                end += size
            self.assertEqual(end, len(data))


if __name__ == "__main__":
    unittest.main()
