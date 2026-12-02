#!/usr/bin/env python3
"""构建适配小米平板 5 Pro (elish, board-id <0x2f 0x0>) V816 ABL 的最小合法 DTBO 镜像。"""

import argparse
import os
import struct
import subprocess

OVERLAY_DTS = """/dts-v1/;

/ {
\tqcom,board-id = <0x2f 0x00>;

\tfragment@0 {
\t\ttarget = <0xffffffff>;

\t\t__overlay__ {
\t\t\telish-linux-618 = <0x01>;
\t\t};
\t};

\t__fixups__ {
\t\tchosen = "/fragment@0:target:0";
\t};
};
"""

DT_TABLE_MAGIC = 0xD7B7AB1E


def build_dtbo(out_path: str) -> None:
    dtbo_blob = subprocess.check_output(
        ["dtc", "-I", "dts", "-O", "dtb"],
        input=OVERLAY_DTS.encode("utf-8"),
        stderr=subprocess.DEVNULL,
    )
    hdr_size = 32
    entry_size = 32
    entry_count = 1
    entries_offset = hdr_size
    dt_offset = hdr_size + entry_size
    total_size = dt_offset + len(dtbo_blob)
    page_size = 4096

    hdr = struct.pack(
        ">8I",
        DT_TABLE_MAGIC,
        total_size,
        hdr_size,
        entry_size,
        entry_count,
        entries_offset,
        page_size,
        0,
    )
    entry = struct.pack(">8I", len(dtbo_blob), dt_offset, 0, 0, 0, 0, 0, 0)
    raw = hdr + entry + dtbo_blob
    padded = raw + b"\x00" * (((len(raw) + page_size - 1) // page_size) * page_size - len(raw))

    os.makedirs(os.path.dirname(os.path.abspath(out_path)), exist_ok=True)
    with open(out_path, "wb") as f:
        f.write(padded)
    print(f"[build-dtbo] 已生成 {out_path} ({len(padded)} B, dtbo={len(dtbo_blob)} B)")


def main() -> int:
    p = argparse.ArgumentParser(description="生成 elish V816 ABL 兼容的 dtbo.img")
    p.add_argument("--out", default="dist/dtbo-6.18.32-elish-v3.img")
    args = p.parse_args()
    build_dtbo(args.out)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
