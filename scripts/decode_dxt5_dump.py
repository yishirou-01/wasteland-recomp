#!/usr/bin/env python3
"""Decode a raw Xenos DXT5 texture dumped by THAW_DUMP_3D_TEXTURES."""
import argparse
import struct
from PIL import Image


def rgb565(c):
    return (((c >> 11) & 31) * 255 // 31,
            ((c >> 5) & 63) * 255 // 63,
            (c & 31) * 255 // 31)


def decode_dxt5(raw, width, height):
    bw, bh = (width + 3) // 4, (height + 3) // 4
    out = Image.new("RGBA", (width, height), (0, 0, 0, 0))
    for by in range(bh):
        for bx in range(bw):
            off = (by * bw + bx) * 16
            if off + 16 > len(raw):
                continue
            b = raw[off:off + 16]
            a0, a1 = b[0], b[1]
            abits = int.from_bytes(b[2:8], "little")
            c0, c1 = struct.unpack_from("<HH", b, 8)
            cbits = struct.unpack_from("<I", b, 12)[0]
            alphas = [a0, a1, 0, 0, 0, 0, 0, 0]
            if a0 > a1:
                alphas[2] = (6 * a0 + a1) // 7
                alphas[3] = (5 * a0 + 2 * a1) // 7
                alphas[4] = (4 * a0 + 3 * a1) // 7
                alphas[5] = (3 * a0 + 4 * a1) // 7
                alphas[6] = (2 * a0 + 5 * a1) // 7
                alphas[7] = (a0 + 6 * a1) // 7
            else:
                alphas[2] = (4 * a0 + a1) // 5
                alphas[3] = (3 * a0 + 2 * a1) // 5
                alphas[4] = (2 * a0 + 3 * a1) // 5
                alphas[5] = (a0 + 4 * a1) // 5
                alphas[6] = 0
                alphas[7] = 255
            r0, g0, b0 = rgb565(c0)
            r1, g1, b1 = rgb565(c1)
            if c0 > c1:
                colors = [(r0, g0, b0), (r1, g1, b1),
                          ((2 * r0 + r1) // 3, (2 * g0 + g1) // 3, (2 * b0 + b1) // 3),
                          ((r0 + 2 * r1) // 3, (g0 + 2 * g1) // 3, (b0 + 2 * b1) // 3)]
            else:
                colors = [(r0, g0, b0), (r1, g1, b1),
                          ((r0 + r1) // 2, (g0 + g1) // 2, (b0 + b1) // 2), (0, 0, 0)]
            for py in range(4):
                for px in range(4):
                    ai = (abits >> (3 * (py * 4 + px))) & 7
                    ci = (cbits >> (2 * (py * 4 + px))) & 3
                    out.putpixel((bx * 4 + px, by * 4 + py), (*colors[ci], alphas[ai]))
    return out


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("input")
    parser.add_argument("output")
    parser.add_argument("--width", type=int, required=True)
    parser.add_argument("--height", type=int, required=True)
    args = parser.parse_args()
    raw = open(args.input, "rb").read()
    decode_dxt5(raw, args.width, args.height).save(args.output)


if __name__ == "__main__":
    main()
