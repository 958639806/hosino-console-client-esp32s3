# SPDX-License-Identifier: Apache-2.0
"""Decode one bounded album picture from stdin into 128 by 128 RGB565LE."""
import io
from pathlib import Path
import struct
import sys

# The service can use a private Pillow installation or the system package.
sys.path.insert(0, str(Path(__file__).resolve().parent / "pillow"))
from PIL import Image

Image.MAX_IMAGE_PIXELS = 4_194_304
with Image.open(io.BytesIO(sys.stdin.buffer.read(512 * 1024 + 1)),
                formats=("JPEG", "PNG", "WEBP")) as image:
    if image.width * image.height > Image.MAX_IMAGE_PIXELS:
        raise ValueError("Oversized album cover")
    rgb = image.convert("RGB").resize((128, 128), Image.Resampling.LANCZOS)
    pixels = bytearray(128 * 128 * 2)
    for i, (r, g, b) in enumerate(struct.iter_unpack("BBB", rgb.tobytes())):
        struct.pack_into("<H", pixels, i * 2, ((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3))
    sys.stdout.buffer.write(pixels)
