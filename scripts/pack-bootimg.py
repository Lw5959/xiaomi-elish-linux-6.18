#!/usr/bin/env python3
"""
Android Boot Image v3 与 Vendor Boot Image v3 解包与重打包工具。

设计原因：
- 小米平板 5 Pro (elish) 当前刷入的 HyperOS 4 (boot_a / vendor_boot_a) 使用 Boot Header v3：
  * boot.img v3: 固定 4096 页对齐，包含 header (1580B) + kernel + generic ramdisk；
  * vendor_boot.img v3: 包含 VNDRBOOT header (2112B) + vendor_ramdisk + dtb。
- 使用无第三方依赖的纯 Python 实现，可精确保留原机 boot_a 的 ramdisk/os_version/cmdline
  与 vendor_boot_a 的地址参数，仅替换内核镜像与设备树。
"""

import argparse
import os
import struct
import sys

BOOT_MAGIC = b"ANDROID!"
VNDR_MAGIC = b"VNDRBOOT"
BOOT_V3_PAGE_SIZE = 4096
BOOT_V3_HEADER_SIZE = 1580


def align_up(value: int, page_size: int) -> int:
    return ((value + page_size - 1) // page_size) * page_size


def read_boot_v3(path: str) -> dict:
    with open(path, "rb") as f:
        data = f.read()

    if data[:8] != BOOT_MAGIC:
        raise ValueError(f"{path} 不是有效的 Android boot.img（magic={data[:8]!r}）")

    kernel_size, ramdisk_size, os_version, header_size = struct.unpack_from("<4I", data, 8)
    reserved = data[24:40]
    header_version = struct.unpack_from("<I", data, 40)[0]
    if header_version != 3:
        raise ValueError(f"当前脚本仅支持 Boot Image v3，检测到 header_version={header_version}")

    cmdline = data[44:1580]

    kernel_off = BOOT_V3_PAGE_SIZE
    kernel = data[kernel_off : kernel_off + kernel_size]
    ramdisk_off = kernel_off + align_up(kernel_size, BOOT_V3_PAGE_SIZE)
    ramdisk = data[ramdisk_off : ramdisk_off + ramdisk_size]

    return {
        "total_size": len(data),
        "kernel_size": kernel_size,
        "ramdisk_size": ramdisk_size,
        "os_version": os_version,
        "header_size": header_size,
        "reserved": reserved,
        "header_version": header_version,
        "cmdline": cmdline,
        "kernel": kernel,
        "ramdisk": ramdisk,
    }


def repack_boot_v3(
    base_boot: str,
    new_kernel_path: str,
    out_path: str,
    pad_to_orig: bool = False,
    cmdline: str | None = None,
) -> None:
    info = read_boot_v3(base_boot)
    with open(new_kernel_path, "rb") as f:
        new_kernel = f.read()

    ramdisk = info["ramdisk"]

    cmdline_bytes = info["cmdline"]
    if cmdline is not None:
        encoded = cmdline.encode("utf-8")
        if len(encoded) >= 1536:
            raise ValueError("boot v3 cmdline 超过 1536 字节上限")
        cmdline_bytes = encoded + b"\x00" * (1536 - len(encoded))

    header = bytearray(BOOT_V3_PAGE_SIZE)
    header[0:8] = BOOT_MAGIC
    struct.pack_into(
        "<4I",
        header,
        8,
        len(new_kernel),
        len(ramdisk),
        info["os_version"],
        BOOT_V3_HEADER_SIZE,
    )
    header[24:40] = info["reserved"]
    struct.pack_into("<I", header, 40, 3)
    header[44:1580] = cmdline_bytes

    kernel_pad = b"\x00" * (align_up(len(new_kernel), BOOT_V3_PAGE_SIZE) - len(new_kernel))
    ramdisk_pad = b"\x00" * (align_up(len(ramdisk), BOOT_V3_PAGE_SIZE) - len(ramdisk))

    out_bytes = bytes(header) + new_kernel + kernel_pad + ramdisk + ramdisk_pad
    if pad_to_orig:
        if len(out_bytes) > info["total_size"]:
            raise ValueError(
                f"重打包镜像 ({len(out_bytes)} B) 超过原分区大小 ({info['total_size']} B)"
            )
        out_bytes += b"\x00" * (info["total_size"] - len(out_bytes))

    os.makedirs(os.path.dirname(os.path.abspath(out_path)), exist_ok=True)
    with open(out_path, "wb") as f:
        f.write(out_bytes)

    print(
        f"[boot v3] 输出: {out_path} ({len(out_bytes)} B) | "
        f"kernel={len(new_kernel)} B, ramdisk={len(ramdisk)} B"
    )


def read_vendor_boot_v3(path: str) -> dict:
    with open(path, "rb") as f:
        data = f.read()

    if data[:8] != VNDR_MAGIC:
        raise ValueError(f"{path} 不是有效的 vendor_boot.img（magic={data[:8]!r}）")

    header_version, page_size, kernel_addr, ramdisk_addr, vendor_ramdisk_size = struct.unpack_from(
        "<5I", data, 8
    )
    if header_version != 3:
        raise ValueError(f"当前脚本仅支持 Vendor Boot v3，检测到 header_version={header_version}")

    cmdline = data[28:2076]
    tags_addr = struct.unpack_from("<I", data, 2076)[0]
    name = data[2080:2096]
    header_size, dtb_size, dtb_addr = struct.unpack_from("<IIQ", data, 2096)

    vram_off = align_up(header_size, page_size)
    vram = data[vram_off : vram_off + vendor_ramdisk_size]
    dtb_off = vram_off + align_up(vendor_ramdisk_size, page_size)
    dtb = data[dtb_off : dtb_off + dtb_size]

    return {
        "total_size": len(data),
        "header_version": header_version,
        "page_size": page_size,
        "kernel_addr": kernel_addr,
        "ramdisk_addr": ramdisk_addr,
        "vendor_ramdisk_size": vendor_ramdisk_size,
        "cmdline": cmdline,
        "tags_addr": tags_addr,
        "name": name,
        "header_size": header_size,
        "dtb_size": dtb_size,
        "dtb_addr": dtb_addr,
        "vendor_ramdisk": vram,
        "dtb": dtb,
    }


def repack_vendor_boot_v3(
    base_vboot: str,
    new_dtb_path: str,
    out_path: str,
    extra_cmdline: str | None = None,
    pad_to_orig: bool = False,
) -> None:
    info = read_vendor_boot_v3(base_vboot)
    with open(new_dtb_path, "rb") as f:
        new_dtb = f.read()

    page_size = info["page_size"]
    vram = info["vendor_ramdisk"]

    cmdline_bytes = info["cmdline"]
    if extra_cmdline is not None:
        base_str = cmdline_bytes.split(b"\x00", 1)[0].decode("utf-8", "replace").strip()
        merged = f"{base_str} {extra_cmdline}".strip().encode("utf-8")
        if len(merged) >= 2048:
            raise ValueError("合并后的 vendor_boot cmdline 超过 2048 字节上限")
        cmdline_bytes = merged + b"\x00" * (2048 - len(merged))

    header_pad_size = align_up(info["header_size"], page_size)
    header = bytearray(header_pad_size)
    header[0:8] = VNDR_MAGIC
    struct.pack_into(
        "<5I",
        header,
        8,
        3,
        page_size,
        info["kernel_addr"],
        info["ramdisk_addr"],
        len(vram),
    )
    header[28:2076] = cmdline_bytes
    struct.pack_into("<I", header, 2076, info["tags_addr"])
    header[2080:2096] = info["name"]
    struct.pack_into("<IIQ", header, 2096, info["header_size"], len(new_dtb), info["dtb_addr"])

    vram_pad = b"\x00" * (align_up(len(vram), page_size) - len(vram))
    dtb_pad = b"\x00" * (align_up(len(new_dtb), page_size) - len(new_dtb))

    out_bytes = bytes(header) + vram + vram_pad + new_dtb + dtb_pad
    if pad_to_orig:
        if len(out_bytes) > info["total_size"]:
            raise ValueError(
                f"重打包 vendor_boot ({len(out_bytes)} B) 超过原分区大小 ({info['total_size']} B)"
            )
        out_bytes += b"\x00" * (info["total_size"] - len(out_bytes))

    os.makedirs(os.path.dirname(os.path.abspath(out_path)), exist_ok=True)
    with open(out_path, "wb") as f:
        f.write(out_bytes)

    print(
        f"[vendor_boot v3] 输出: {out_path} ({len(out_bytes)} B) | "
        f"vendor_ramdisk={len(vram)} B, dtb={len(new_dtb)} B"
    )


def pack_boot_v2(
    base_boot_v3: str,
    base_vboot_v3: str,
    kernel_path: str,
    dtb_path: str,
    out_path: str,
    extra_cmdline: str = "",
) -> None:
    """
    基于原机 boot_a (v3) 的 ramdisk 与 vendor_boot_a (v3) 的内存地址/cmdline，
    打包单文件 Boot Header v2 镜像，便于通过 fastboot boot 在内存中无损测试内核与自定义 DTB。
    """
    binfo = read_boot_v3(base_boot_v3)
    vinfo = read_vendor_boot_v3(base_vboot_v3)
    with open(kernel_path, "rb") as f:
        kernel = f.read()
    with open(dtb_path, "rb") as f:
        dtb = f.read()

    ramdisk = binfo["ramdisk"]
    page_size = 4096
    header_size = 1660

    base_cmd = vinfo["cmdline"].split(b"\x00", 1)[0].decode("utf-8", "replace").strip()
    full_cmd = f"{base_cmd} {extra_cmdline}".strip().encode("utf-8")
    cmdline_part1 = full_cmd[:512]
    cmdline_part2 = full_cmd[512:1536]

    header = bytearray(page_size)
    header[0:8] = BOOT_MAGIC
    struct.pack_into(
        "<10I",
        header,
        8,
        len(kernel),
        vinfo["kernel_addr"],
        len(ramdisk),
        vinfo["ramdisk_addr"],
        0,  # second_size
        0,  # second_addr
        vinfo["tags_addr"],
        page_size,
        2,  # header_version = 2
        binfo["os_version"],
    )
    header[64 : 64 + len(cmdline_part1)] = cmdline_part1
    header[608 : 608 + len(cmdline_part2)] = cmdline_part2
    struct.pack_into("<IQIIQ", header, 1632, 0, 0, header_size, len(dtb), vinfo["dtb_addr"])

    k_pad = b"\x00" * (align_up(len(kernel), page_size) - len(kernel))
    r_pad = b"\x00" * (align_up(len(ramdisk), page_size) - len(ramdisk))
    d_pad = b"\x00" * (align_up(len(dtb), page_size) - len(dtb))

    out_bytes = bytes(header) + kernel + k_pad + ramdisk + r_pad + dtb + d_pad
    os.makedirs(os.path.dirname(os.path.abspath(out_path)), exist_ok=True)
    with open(out_path, "wb") as f:
        f.write(out_bytes)
    print(
        f"[boot v2] 输出: {out_path} ({len(out_bytes)} B) | "
        f"kernel={len(kernel)} B, ramdisk={len(ramdisk)} B, dtb={len(dtb)} B"
    )


def pack_boot_v0(
    base_boot_v3: str,
    base_vboot_v3: str,
    kernel_dtb_path: str,
    out_path: str,
    extra_cmdline: str = "",
) -> None:
    """
    按照 xiaomi-elish 真机验证的 Boot Header v0 + appended DTB (Image.gz-dtb) 格式打包，
    避免高通 ABL 尝试去匹配 vendor_boot_a 与 4.19 dtbo_a。
    """
    binfo = read_boot_v3(base_boot_v3)
    vinfo = read_vendor_boot_v3(base_vboot_v3)
    with open(kernel_dtb_path, "rb") as f:
        kernel = f.read()

    ramdisk = binfo["ramdisk"]
    page_size = 4096

    base_cmd = vinfo["cmdline"].split(b"\x00", 1)[0].decode("utf-8", "replace").strip()
    full_cmd = f"{base_cmd} {extra_cmdline}".strip().encode("utf-8")
    cmdline_part1 = full_cmd[:512]
    cmdline_part2 = full_cmd[512:1536]

    header = bytearray(page_size)
    header[0:8] = BOOT_MAGIC
    struct.pack_into(
        "<10I",
        header,
        8,
        len(kernel),
        0x00008000,  # kernel_addr
        len(ramdisk),
        0x01000000,  # ramdisk_addr
        0,           # second_size
        0x00F00000,  # second_addr
        0x00000100,  # tags_addr
        page_size,
        0,           # header_version = 0 (legacy appended-DTB)
        binfo["os_version"],
    )
    header[64 : 64 + len(cmdline_part1)] = cmdline_part1
    header[608 : 608 + len(cmdline_part2)] = cmdline_part2

    k_pad = b"\x00" * (align_up(len(kernel), page_size) - len(kernel))
    r_pad = b"\x00" * (align_up(len(ramdisk), page_size) - len(ramdisk))

    out_bytes = bytes(header) + kernel + k_pad + ramdisk + r_pad
    os.makedirs(os.path.dirname(os.path.abspath(out_path)), exist_ok=True)
    with open(out_path, "wb") as f:
        f.write(out_bytes)
    print(
        f"[boot v0] 输出: {out_path} ({len(out_bytes)} B) | "
        f"kernel+dtb={len(kernel)} B, ramdisk={len(ramdisk)} B"
    )


def main() -> int:
    parser = argparse.ArgumentParser(description="Android Boot v3 / Vendor Boot v3 重打包工具")
    sub = parser.add_subparsers(dest="cmd", required=True)

    p_boot = sub.add_parser("repack-boot", help="基于原机 boot_a.img 替换内核生成 boot v3 镜像")
    p_boot.add_argument("--base", required=True, help="原机 boot_a.img 路径")
    p_boot.add_argument("--kernel", required=True, help="新编译的 ARM64 Image 路径")
    p_boot.add_argument("--out", required=True, help="输出 boot.img 路径")
    p_boot.add_argument("--cmdline", default=None, help="写入 boot v3 头部 cmdline 字段的参数")
    p_boot.add_argument("--pad", action="store_true", help="填充至原分区大小")

    p_vboot = sub.add_parser(
        "repack-vendor-boot", help="基于原机 vendor_boot_a.img 替换 DTB 生成 vendor_boot v3 镜像"
    )
    p_vboot.add_argument("--base", required=True, help="原机 vendor_boot_a.img 路径")
    p_vboot.add_argument("--dtb", required=True, help="新编译的 DTB 文件路径")
    p_vboot.add_argument("--out", required=True, help="输出 vendor_boot.img 路径")
    p_vboot.add_argument("--extra-cmdline", default=None, help="追加到 vendor_boot cmdline 的参数")
    p_vboot.add_argument("--pad", action="store_true", help="填充至原分区大小")

    p_verify = sub.add_parser("verify", help="验证 boot v3 与 vendor_boot v3 镜像头部完整性")
    p_verify.add_argument("--boot", required=True)
    p_verify.add_argument("--vendor-boot", required=True)

    p_v2 = sub.add_parser("pack-boot-v2", help="打包单文件 Boot Header v2 镜像（含内核+ramdisk+DTB）")
    p_v2.add_argument("--base-boot", required=True)
    p_v2.add_argument("--base-vendor-boot", required=True)
    p_v2.add_argument("--kernel", required=True)
    p_v2.add_argument("--dtb", required=True)
    p_v2.add_argument("--out", required=True)
    p_v2.add_argument("--extra-cmdline", default="")

    p_v0 = sub.add_parser("pack-boot-v0", help="打包 xiaomi-elish 专用的 Boot Header v0 + appended DTB 镜像")
    p_v0.add_argument("--base-boot", required=True)
    p_v0.add_argument("--base-vendor-boot", required=True)
    p_v0.add_argument("--kernel-dtb", required=True)
    p_v0.add_argument("--out", required=True)
    p_v0.add_argument("--extra-cmdline", default="")

    args = parser.parse_args()
    if args.cmd == "repack-boot":
        repack_boot_v3(args.base, args.kernel, args.out, pad_to_orig=args.pad, cmdline=args.cmdline)
    elif args.cmd == "repack-vendor-boot":
        repack_vendor_boot_v3(
            args.base, args.dtb, args.out, extra_cmdline=args.extra_cmdline, pad_to_orig=args.pad
        )
    elif args.cmd == "pack-boot-v2":
        pack_boot_v2(
            args.base_boot,
            args.base_vendor_boot,
            args.kernel,
            args.dtb,
            args.out,
            extra_cmdline=args.extra_cmdline,
        )
    elif args.cmd == "pack-boot-v0":
        pack_boot_v0(
            args.base_boot,
            args.base_vendor_boot,
            args.kernel_dtb,
            args.out,
            extra_cmdline=args.extra_cmdline,
        )
    elif args.cmd == "verify":
        b = read_boot_v3(args.boot)
        v = read_vendor_boot_v3(args.vendor_boot)
        arm64_magic = b["kernel"][56:60]
        dtb_magic = v["dtb"][:4]
        print(
            f"boot OK: v{b['header_version']}, kernel={b['kernel_size']} B (magic={arm64_magic!r}), "
            f"ramdisk={b['ramdisk_size']} B"
        )
        print(
            f"vendor_boot OK: v{v['header_version']}, page={v['page_size']}, "
            f"vram={v['vendor_ramdisk_size']} B, dtb={v['dtb_size']} B (magic={dtb_magic.hex()})"
        )
        if arm64_magic != b"ARMd":
            print("警告: boot kernel 不是未压缩 ARM64 Image（或已压缩）", file=sys.stderr)
        if dtb_magic != b"\xd0\x0d\xfe\xed":
            raise ValueError(f"vendor_boot DTB magic 异常: {dtb_magic.hex()}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
