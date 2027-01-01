#!/usr/bin/env python3
"""极简 Android LP (super) 分区提取器：python3 lpunpack.py super.raw outdir part1 part2...
几何/元数据 magics: 0x616c4467 / 0x414c5030。仅覆盖 10.x 元数据（不处理压缩/校验）。
"""
import mmap
import struct
import sys
from pathlib import Path


def main():
    raw, outdir = sys.argv[1], Path(sys.argv[2])
    want = set(sys.argv[3:])
    outdir.mkdir(parents=True, exist_ok=True)
    f = open(raw, "rb")
    m = mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_READ)
    g = m.find(b"gDla")  # LpMetadataGeometry
    h = m.find(b"0PLA", g)  # LpMetadataHeader
    hdr_size = struct.unpack_from("<I", m, h + 8)[0]
    p_off, p_num, p_sz = struct.unpack_from("<III", m, h + 80)
    e_off, e_num, e_sz = struct.unpack_from("<III", m, h + 92)
    tables = h + hdr_size

    def extent(i):
        b = tables + e_off + i * e_sz
        ns, tt, td, ts = struct.unpack_from("<QIQI", m, b)
        return ns, tt, td

    for i in range(p_num):
        b = tables + p_off + i * p_sz
        name = m[b:b + 36].split(b"\0", 1)[0].decode()
        if want and name not in want:
            continue
        attr, fe, ne, gi = struct.unpack_from("<IIII", m, b + 36)
        if not ne:
            print(f"skip {name}: no extents")
            continue
        total = 0
        with open(outdir / f"{name}.img", "wb") as o:
            for k in range(fe, fe + ne):
                ns, tt, td = extent(k)
                total += ns * 512
                if tt == 0:
                    o.write(m[td * 512:td * 512 + ns * 512])
                else:
                    o.write(b"\0" * (ns * 512))
        print(f"{name}: {total} bytes")


if __name__ == "__main__":
    main()
