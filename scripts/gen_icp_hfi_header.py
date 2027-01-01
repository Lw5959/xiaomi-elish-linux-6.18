#!/usr/bin/env python3
"""从 CAMERA_ICP.elf 的 DWARF 还原 HFI 协议头文件 (C)。

输入: reversed/sm8250-elish/analysis/icp_structs.json + icp_enums.tsv
输出: reversed/sm8250-elish/extracted/icp_hfi.h
"""
import json
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
AN = ROOT / "reversed/sm8250-elish/analysis"
OUT = ROOT / "reversed/sm8250-elish/extracted/icp_hfi.h"

PRIM = {"uint32_t", "uint64_t", "uint8_t", "uint16_t", "int32_t", "int16_t", "int8_t", "char"}
ALIAS = {  # 无结构体定义的基础 typedef（从 DWARF typedef 行确认）
    "SMMU_ADDR": "uint32_t",
    "FrameBufferPtr": "uint32_t",
    "FWUSERARG": "uint64_t",
    "FWSTATUS": "uint32_t",
    "PerfCountResult": "uint32_t",
    "ImageFormat": "uint32_t",
    "BayerPixelOrder": "uint32_t",
    "PixelPackingAlignment": "uint32_t",
    "UbwcFetchModeCfg": "uint32_t",
    "UbwcWriteModeCfg": "uint32_t",
    "Yuv422PixelOrder": "uint32_t",
}
BPS_HANDLE = "struct elish_bps_handle { uint32_t tagHandle; }"

ROOTS = [
    "HFI_CMD_IPEBPS_CREATE_HANDLE_TYPE", "HFI_CMD_IPEBPS_ASYNC_COMMAND_TYPE",
    "HFI_MSG_IPEBPS_ASYNC_COMMAND_ACK_TYPE", "HFI_MSG_EVENT_NOTIFY_PACKET_TYPE",
    "HFI_QUEUE_HEADER_TYPE", "HFI_QUEUE_TABLE_HEADER_TYPE", "HFI_CMD_SYS_INIT_PACKET_TYPE",
    "HFI_MSG_SYS_INIT_DONE_PACKET_TYPE", "HFI_UBWC_CONFIG_TYPE", "HFI_SFR_STRUCT_TYPE",
    "_IpeBpsMemMap", "_IpeConfigIo", "_IpeFrameProcess", "_BpsConfigIo", "_BpsFrameProcess",
    "_IpeBpsPerfCountDone", "_IpeAbort", "_IpeDestroy", "_IpeWaitForBps", "_BpsWaitForBps",
    "_IpeConfigIoData", "_IpeFrameProcessData", "_BpsConfigIoData", "_BpsFrameProcessData",
]


def ctype(t: str):
    ptr = "*" in t
    t = t.replace("const ", "").strip()
    arr = None
    m = re.match(r"(.+)\[(\d+)\]$", t)
    if m:
        t, arr = m.group(1), int(m.group(2))
    if ptr:
        return "void *", None
    if t in PRIM:
        return t, arr
    if t == "BpsHandle":
        return "BpsHandle", None
    if t in ALIAS:
        return ALIAS[t], arr
    # 结构体：_X 有 typedef 别名 X 时用别名
    if t in S:
        if t.startswith("_") and t[1:] not in S:
            return t[1:], arr
        return "struct " + t, arr
    if ("_" + t) in S:
        return t, arr
    return "uint32_t", arr


def main():
    global S
    S = json.loads((AN / "icp_structs.json").read_text())
    enums = {}
    for line in (AN / "icp_enums.tsv").read_text().splitlines()[1:]:
        e, n, v = line.split("\t")
        enums.setdefault(e, []).append((n, int(v)))

    # 递归收集可达结构（后序：依赖先输出）
    seen, order = set(), []

    def visit(k):
        if k in seen or k not in S:
            return
        seen.add(k)
        for m in S[k]["members"]:
            t = m["type"].replace("const ", "").split("[")[0].replace("*", "").strip()
            if t in S:
                visit(t)
            elif ("_" + t) in S:
                visit("_" + t)
            elif t == "BpsHandle":
                pass
        order.append(k)

    for r in ROOTS:
        visit(r)
    # 别名基础类型
    order_typedefs = list(ALIAS.items())

    out = []
    w = out.append
    w("/* SPDX-License-Identifier: GPL-2.0-only */")
    w("/*")
    w(" * Auto-generated from CAMERA_ICP.elf DWARF (CICP.FW.1.0-00082-TITAN_FW-2_engg)")
    w(" * HFI packet definitions for SM8250 ICP (IPE/BPS). Offset/size verified against DWARF.")
    w(" */")
    w("#ifndef ELISH_CAMERA_ICP_HFI_H")
    w("#define ELISH_CAMERA_ICP_HFI_H")
    w("#include <stdint.h>")
    w("")
    w("typedef struct elish_bps_handle { uint32_t tagHandle; } BpsHandle;")
    for n, base in order_typedefs:
        w(f"typedef {base} {n};")
    w("typedef enum {")
    for n, v in enums.get("_IpeOperationMode", []):
        w(f"\t{n} = {v},")
    w("} IpeOperationMode;")
    w("typedef enum {")
    for n, v in enums.get("TopologyType", []):
        w(f"\t{n} = {v},")
    w("} IpeTopologyType;")
    w("typedef enum {")
    for n, v in enums.get("_UbwcVersion", []):
        w(f"\t{n} = {v},")
    w("} UbwcVersion;")
    w("typedef enum {")
    for n, v in enums.get("_UbwcLossyMode", []):
        w(f"\t{n} = {v},")
    w("} UbwcLossyMode;")
    w("")
    w("/* HFI command opcodes (basemodule.h) */")
    w("enum icp_cmd_opcode {")
    for n, v in enums.get("<unnamed@0x0004a0f7 ", []):
        w(f"\t{n} = {v},")
    w("};")
    w("")

    for name in order:
        st = S[name]
        alias = name[1:] if name.startswith("_") and name[1:] not in S else None
        tag = name
        w(f"/* DW_AT_byte_size = 0x{int(st['size'], 16) if isinstance(st['size'], str) else st['size']:x} */")
        w(f"struct {tag} {{")
        members = st["members"]
        i = 0
        if name == "HFI_CMD_IPEBPS_ASYNC_COMMAND_TYPE":
            for m in members[:7]:
                t, arr = ctype(m["type"])
                if t == "void *":
                    w(f"\tvoid *{m['name']};")
                elif arr:
                    w(f"\t{t} {m['name']}[{arr}];")
                else:
                    w(f"\t{t} {m['name']};")
            w("\tunion {")
            w("\t\tuint32_t direct[1];")
            w("\t\tSMMU_ADDR indirectAddr;")
            w("\t} payload;")
            w("};")
        else:
            for m in members:
                t, arr = ctype(m["type"])
                if m["name"] == "payload" and m["type"].endswith("::union"):
                    continue
                if t == "void *":
                    w(f"\tvoid *{m['name']};")
                elif arr:
                    w(f"\t{t} {m['name']}[{arr}];")
                else:
                    w(f"\t{t} {m['name']};")
            w("};")
        if alias:
            w(f"typedef struct {tag} {alias};")
        w("")

    w("#endif /* ELISH_CAMERA_ICP_HFI_H */")
    OUT.write_text("\n".join(out) + "\n")
    print(f"wrote {OUT} ({len(order)} structs)")


if __name__ == "__main__":
    main()
