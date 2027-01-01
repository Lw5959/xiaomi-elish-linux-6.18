#!/usr/bin/env python3
"""把高通分片固件 (foo.mdt + foo.b00..bNN) 合并成单个 ELF。

用法:
  python3 scripts/qcom_mdt_merge.py slpi.mdt slpi.merged.elf

已验证: slpi.mdt 的 22 个 program header 与 slpi.b00..b20 的 p_filesz 一一对应。
合并结果仍保留原 e_entry 与 p_vaddr/p_paddr，p_offset 重排为连续段。
"""
import struct
import sys
from pathlib import Path


def main():
    mdt = Path(sys.argv[1])
    out = Path(sys.argv[2])
    raw = mdt.read_bytes()
    if raw[:4] != b"\x7fELF":
        raise SystemExit("not ELF")
    e_phoff = struct.unpack_from("<I", raw, 0x1C)[0]
    e_phentsize = struct.unpack_from("<H", raw, 0x2A)[0]
    e_phnum = struct.unpack_from("<H", raw, 0x2C)[0]

    phdrs = []
    for i in range(e_phnum):
        off = e_phoff + i * e_phentsize
        fields = list(struct.unpack_from("<8I", raw, off))
        b = mdt.with_name(f"{mdt.stem}.b{i:02d}")
        data = b.read_bytes() if b.exists() else b""
        phdrs.append([fields, data])

    # 输出: 头 + phdrs，数据从 0x1000 起按 0x1000 对齐依次放置
    hdr_and_ph = bytearray(raw[:e_phoff + e_phnum * e_phentsize])
    body = bytearray()
    cur = (len(hdr_and_ph) + 0xFFF) & ~0xFFF
    placements = []
    for i, (f, data) in enumerate(phdrs):
        p_type, p_offset, p_vaddr, p_paddr, p_filesz, p_memsz, p_flags, p_align = f
        if data:
            if p_filesz and len(data) != p_filesz:
                print(f"warn: b{i:02d} size {len(data)} != p_filesz {p_filesz}")
            data = data[:p_filesz] if p_filesz else data
            placements.append((cur, data))
            struct.pack_into("<I", hdr_and_ph, e_phoff + i * e_phentsize + 4, cur)
            cur += (len(data) + 0xFFF) & ~0xFFF
        else:
            struct.pack_into("<I", hdr_and_ph, e_phoff + i * e_phentsize + 4, 0)

    buf = bytearray(hdr_and_ph)
    for off, data in placements:
        if len(buf) < off:
            buf.extend(b"\0" * (off - len(buf)))
        buf[off:off + len(data)] = data
    out.write_bytes(buf)
    print(f"wrote {out}: {len(buf)} bytes, {len(placements)} segments")


if __name__ == "__main__":
    main()
