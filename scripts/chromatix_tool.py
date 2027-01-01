#!/usr/bin/env python3
"""QTI Chromatix "Parameter Parser V2.0.0" 容器解析工具（通用）。

适用于 elish 真机上的:
  - com.qti.sensormodule.*.bin（sensor 驱动数据: 寄存器表、分辨率、MIPI 参数）
  - com.qti.tuned.*.bin        （ISP 调校数据: mod_hdr30 / mod_lsc34 / ... 数组）

用法:
  python3 scripts/chromatix_tool.py list  <bin>
  python3 scripts/chromatix_tool.py json  <bin> <out.json>
  python3 scripts/chromatix_tool.py cat   <bin> <symbol-name> [out.bin]

容器格式（从真机文件与 DWARF/公开解析实现确认）:
  0x00  magic "QTI Chromatix Header"
  0x1C  u32 整个文件大小
  0x28  "Parameter Parser V2.0.0 (timestamp)"
  0x98  u32 节表偏移, 0x9C u32 节数
  节表: (u64 id, u64 offset, u64 size) * nsec
    id 0 = 符号表: 每条 72 字节 = u64 id, char name[32], u64 f1, u64 f2, u64 data_off, u64 data_size
    id 1 = 数据区; data_off 相对这个区
    id 2 = 校验/尾块
"""
import json
import struct
import sys
from pathlib import Path


def parse_container(raw: bytes):
    if raw[:20] != b"QTI Chromatix Header":
        raise ValueError("bad magic")
    file_size = struct.unpack_from("<I", raw, 0x1C)[0]
    parser = raw[0x28:0x68].split(b"\0", 1)[0].decode("ascii", "replace")
    sec_off = struct.unpack_from("<I", raw, 0x98)[0]
    nsec = struct.unpack_from("<I", raw, 0x9C)[0]
    secs = {}
    order = []
    for i in range(nsec):
        sid, off, sz = struct.unpack_from("<QQQ", raw, sec_off + i * 24)
        secs[sid] = (off, sz)
        order.append(sid)
    syms = []
    if 0 in secs and 1 in secs:
        s0o, s0s = secs[0]
        for i in range(s0s // 72):
            b = s0o + i * 72
            sid = struct.unpack_from("<Q", raw, b)[0]
            name = raw[b + 8:b + 40].split(b"\0", 1)[0].decode("ascii", "replace")
            f1, f2, doff, dsz = struct.unpack_from("<QQQQ", raw, b + 40)
            syms.append({"id": sid, "name": name, "f1": f1, "f2": f2,
                         "offset": doff, "size": dsz})
    return {"file_size": file_size, "parser": parser, "sections": secs,
            "order": order, "symbols": syms}


def sym_data(raw, cont, sym):
    off, _ = cont["sections"][1]
    return raw[off + sym["offset"]: off + sym["offset"] + sym["size"]]


def main():
    if len(sys.argv) < 3:
        print(__doc__)
        return 1
    cmd, fn = sys.argv[1], sys.argv[2]
    raw = Path(fn).read_bytes()
    cont = parse_container(raw)
    if cmd == "list":
        print(f"{fn}: {len(raw)} bytes, parser={cont['parser']}")
        for sid in cont["order"]:
            o, s = cont["sections"][sid]
            print(f"  section {sid}: off=0x{o:x} size=0x{s:x}")
        print(f"  symbols: {len(cont['symbols'])}")
        seen = set()
        for s in cont["symbols"]:
            core = s["name"].split("_data")[0]
            if s["name"] in ("revision", "revision "):
                continue
            if s["name"] not in seen:
                seen.add(s["name"])
                print(f"    id={s['id']:<6} off=0x{s['offset']:<8x} size=0x{s['size']:<6x} {s['name']}")
        print(f"  unique names: {len(seen)}")
    elif cmd == "json":
        out = sys.argv[3]
        Path(out).write_text(json.dumps(cont, indent=1))
        print("wrote", out, len(cont["symbols"]), "symbols")
    elif cmd == "cat":
        name = sys.argv[3]
        out = sys.argv[4] if len(sys.argv) > 4 else None
        for s in cont["symbols"]:
            if s["name"] == name:
                data = sym_data(raw, cont, s)
                if out:
                    Path(out).write_bytes(data)
                    print(f"wrote {out} ({len(data)} bytes) from id={s['id']}")
                else:
                    sys.stdout.buffer.write(data)
                return 0
        print("symbol not found:", name)
        return 2
    return 0


if __name__ == "__main__":
    sys.exit(main() or 0)
