#!/usr/bin/env python3
"""Converts the simulator's BMP screenshots to PNG (standard library only).

  bmp2png.py IN.bmp [OUT.png]   (default: IN with .png)
"""
import struct
import sys
import zlib


def read_bmp(path):
    with open(path, "rb") as f:
        data = f.read()
    if data[:2] != b"BM":
        raise ValueError("not a BMP: %s" % path)
    offset = struct.unpack_from("<I", data, 10)[0]
    width, height = struct.unpack_from("<ii", data, 18)
    bpp = struct.unpack_from("<H", data, 28)[0]
    if bpp not in (24, 32):
        raise ValueError("unsupported BMP depth %d" % bpp)
    top_down = height < 0
    height = abs(height)
    stride = ((width * bpp + 31) // 32) * 4
    step = bpp // 8
    rows = []
    for y in range(height):
        src_y = y if top_down else height - 1 - y
        row = data[offset + src_y * stride: offset + src_y * stride + width * step]
        out = bytearray(width * 3)
        out[0::3] = row[2::step]
        out[1::3] = row[1::step]
        out[2::3] = row[0::step]
        rows.append(bytes(out))
    return width, height, rows


def write_png(path, width, height, rows):
    def chunk(kind, payload):
        return struct.pack(">I", len(payload)) + kind + payload + struct.pack(">I", zlib.crc32(kind + payload))

    raw = b"".join(b"\x00" + r for r in rows)
    png = b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0))
    png += chunk(b"IDAT", zlib.compress(raw, 6)) + chunk(b"IEND", b"")
    with open(path, "wb") as f:
        f.write(png)


def convert(src, dst=None):
    dst = dst or (src[:-4] if src.lower().endswith(".bmp") else src) + ".png"
    write_png(dst, *read_bmp(src))
    return dst


if __name__ == "__main__":
    print(convert(sys.argv[1], sys.argv[2] if len(sys.argv) > 2 else None))
