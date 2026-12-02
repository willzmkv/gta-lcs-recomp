"""Compares two sets of benchmark captures, to check a renderer change: lcs.exe with LCS_BENCHMARK=1 and
LCS_BENCH_SHOTS=<dir>/A (then <dir>/B after the change) writes one capture per tour spot, A_0.bmp ... A_5.bmp.

    python tools/bench_shot_compare.py <dir> [spots=6]

Prints the mean absolute difference and the share of pixels that differ a lot per spot (peds, cars and clouds
move between runs: a few percent is normal), and writes <dir>/cmp_N.png (A left, B right, half size).
Standard library only."""
import struct
import sys
import zlib


def read_bmp(path):
    b = open(path, 'rb').read()
    off = struct.unpack_from('<I', b, 10)[0]
    w, h = struct.unpack_from('<ii', b, 18)
    bpp = struct.unpack_from('<H', b, 28)[0]
    bypp = bpp // 8
    stride = (w * bypp + 3) & ~3
    top_down = h < 0
    h = abs(h)
    rows = []
    for y in range(h):
        sy = y if top_down else h - 1 - y
        r = b[off + sy * stride: off + sy * stride + w * bypp]
        rows.append(r)
    return w, h, bypp, rows


def px(row, x, bypp):
    i = x * bypp
    return row[i + 2], row[i + 1], row[i]  # BGR(A) -> RGB


def write_png(path, w, h, rgb_rows):
    raw = b''.join(b'\x00' + r for r in rgb_rows)
    def chunk(t, d):
        c = struct.pack('>I', len(d)) + t + d
        return c + struct.pack('>I', zlib.crc32(t + d) & 0xFFFFFFFF)
    png = b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', w, h, 8, 2, 0, 0, 0))
    png += chunk(b'IDAT', zlib.compress(raw, 6)) + chunk(b'IEND', b'')
    open(path, 'wb').write(png)


def main(dir_, n):
    for i in range(n):
        wa, ha, ba, ra = read_bmp(f'{dir_}/A_{i}.bmp')
        wb, hb, bb, rb = read_bmp(f'{dir_}/B_{i}.bmp')
        assert (wa, ha) == (wb, hb)
        tot = 0
        big = 0
        cnt = 0
        for y in range(0, ha, 2):
            for x in range(0, wa, 2):
                a = px(ra[y], x, ba)
                b = px(rb[y], x, bb)
                d = abs(a[0] - b[0]) + abs(a[1] - b[1]) + abs(a[2] - b[2])
                tot += d
                big += d > 60
                cnt += 1
        print(f'spot {i}: mean abs diff {tot / cnt / 3:.2f} per channel, {100.0 * big / cnt:.1f}% pixels differ > 60')
        out_rows = []
        for y in range(0, ha, 2):
            row = bytearray()
            for rows, bypp, w in ((ra, ba, wa), (rb, bb, wb)):
                for x in range(0, w, 2):
                    row += bytes(px(rows[y], x, bypp))
            out_rows.append(bytes(row))
        write_png(f'{dir_}/cmp_{i}.png', wa, len(out_rows), out_rows)


if __name__ == '__main__':
    if len(sys.argv) < 2:
        print(__doc__)
        sys.exit(1)
    main(sys.argv[1], int(sys.argv[2]) if len(sys.argv) > 2 else 6)
