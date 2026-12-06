#!/usr/bin/env python3
"""对 OS4.0.0.42 和 OS4.0.6.0.XPYCNXM 的 libhwui.so 应用纹理缓存与日志补丁。
OS4.0.6.0 另在属性同步时关闭顶部 MiGradientBlur，保留卡片渐隐。
"""

import argparse

from hwui_blur.elf_patcher import patch_elf
from hwui_blur.header_emitter import emit_header_only


def main() -> None:
    parser = argparse.ArgumentParser(description="校验并修补 HyperOS 4 libhwui.so")
    parser.add_argument("input_so", nargs="?", help="原始 libhwui.so 路径")
    parser.add_argument("output_so", nargs="?", help="输出修补后 libhwui.so 路径")
    parser.add_argument("--emit-header", help="可选输出供早启 C 补丁器使用的头文件")
    parser.add_argument("--emit-header-only", help="仅编译 Cave 并生成供 C 补丁器使用的头文件（无需原始 libhwui.so）")
    args = parser.parse_args()
    if args.emit_header_only:
        emit_header_only(args.emit_header_only)
        return
    if not args.input_so or not args.output_so:
        parser.error("需要同时指定 input_so 与 output_so，或使用 --emit-header-only")
    patch_elf(args.input_so, args.output_so, args.emit_header)


if __name__ == "__main__":
    main()
