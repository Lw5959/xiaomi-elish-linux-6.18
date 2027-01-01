#!/usr/bin/env python3
"""从 src/graphics/gles2_exports.txt 生成 AArch64 GLESv2/v3 转发跳板与符号表。"""

import pathlib
import sys


def main() -> int:
    if len(sys.argv) != 4:
        print(f"Usage: {sys.argv[0]} <exports.txt> <out.S> <out.inc>", file=sys.stderr)
        return 1

    exports_path = pathlib.Path(sys.argv[1])
    asm_path = pathlib.Path(sys.argv[2])
    inc_path = pathlib.Path(sys.argv[3])

    symbols = [
        line.strip()
        for line in exports_path.read_text(encoding="utf-8").splitlines()
        if line.strip()
    ]

    # glLinkProgram 与 glShaderSource 由 C 层直接实现（分别修正顶点属性绑定与兼容剥离非 YUV 着色器的冗余扩展声明），其余符号生成汇编尾跳板
    intercepted = {"glLinkProgram", "glShaderSource"}
    forwarded = [sym for sym in symbols if sym not in intercepted]

    asm_lines = [
        "// 自动生成的 AArch64 GLES 转发跳板，请勿手工编辑",
        "    .text",
        "    .balign 16",
        "",
    ]
    inc_lines = [
        "/* 自动生成的 GLES 转发符号表，请勿手工编辑 */",
        f"#define GLES_FORWARD_COUNT {len(forwarded)}",
        "static const char *const g_gles_forward_names[GLES_FORWARD_COUNT] = {",
    ]

    for idx, sym in enumerate(forwarded):
        off = idx * 8
        asm_lines.extend(
            [
                f"    .globl {sym}",
                f"    .type {sym}, %function",
                f"{sym}:",
                "    bti c",
                f"    adrp x16, g_gles_slots + {off}",
                f"    ldr  x16, [x16, :lo12:(g_gles_slots + {off})]",
                "    br   x16",
                f"    .size {sym}, . - {sym}",
                "",
            ]
        )
        inc_lines.append(f'    "{sym}",')

    inc_lines.append("};")
    inc_lines.append("")

    asm_path.write_text("\n".join(asm_lines), encoding="utf-8")
    inc_path.write_text("\n".join(inc_lines), encoding="utf-8")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
