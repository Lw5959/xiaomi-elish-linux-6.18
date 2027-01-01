#!/usr/bin/env python3
"""Android sparse image (0xED26FF3A) -> raw 转换，simg2img 的 Python 等价。
用法: python3 android_sparse_convert.py <sparse.img> <raw.img>
"""
import struct
import sys

SPARSE_MAGIC = 0xED26FF3A
CHUNK_RAW = 0xCAC1
CHUNK_FILL = 0xCAC2
CHUNK_DONT_CARE = 0xCAC3
CHUNK_CRC32 = 0xCAC4


def convert(src, dst):
    with open(src, "rb") as f, open(dst, "wb") as o:
        hdr = f.read(28)
        magic, major, minor, file_hdr, chunk_hdr, blk, total_blks, total_chunks, csum = struct.unpack("<IHHHHIIII", hdr)
        if magic != SPARSE_MAGIC:
            raise SystemExit("not sparse")
        f.seek(file_hdr)
        zero = b"\0" * 1024 * 1024
        written = 0
        for i in range(total_chunks):
            ch = f.read(12)
            if len(ch) < 12:
                break
            ctype, _res, csz, tsz = struct.unpack("<HHII", ch)
            data_sz = tsz - chunk_hdr
            if ctype == CHUNK_RAW:
                remaining = data_sz
                while remaining > 0:
                    b = f.read(min(remaining, 16 * 1024 * 1024))
                    if not b:
                        break
                    o.write(b)
                    remaining -= len(b)
                    written += len(b)
            elif ctype == CHUNK_FILL:
                fill = f.read(4)
                n = csz * blk
                while n > 0:
                    k = min(n, len(zero))
                    o.write(fill[:1] * k if fill else b"\0" * k)
                    n -= k
                    written += k
            elif ctype == CHUNK_DONT_CARE:
                n = csz * blk
                while n > 0:
                    k = min(n, len(zero))
                    o.write(zero[:k])
                    n -= k
                    written += k
            elif ctype == CHUNK_CRC32:
                f.read(4)
            else:
                raise SystemExit(f"unknown chunk type {ctype:#x} at chunk {i}")
            if i % 50 == 0:
                print(f"\rchunk {i}/{total_chunks} written {written/1048576:.0f} MiB", end="", flush=True)
        print()
    print("done", dst, written)


if __name__ == "__main__":
    convert(sys.argv[1], sys.argv[2])
