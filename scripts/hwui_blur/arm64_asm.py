"""ARM64 Cave 跳板汇编、分支指令编码与 NDK 工具链编译逻辑。"""

import os
import subprocess
import tempfile
from typing import Any

from .cave_fallback_c import CAVE_C
from .spec_os40042 import SPEC_OS40042
from .spec_os4060 import SPEC_OS4060

# 先按 PT_LOAD[0x400000] 的原始 p_filesz 匹配版本，再校验该版本补丁表中的原始字。
HWUI_PROFILES: list[dict[str, Any]] = [SPEC_OS40042, SPEC_OS4060]

CAVE_ASM = r"""
    .text
    .arch armv8.2-a
    .global cave_hook_1
    .global cave_hook_2
    .global cave_hook_3
    .global cave_gate_449
    .global cave_gate_44c
    .global cave_gate_5ff
    .global cave_gate_735
    .global cave_gate_7c9
    .global cave_gate_9b6

cave_hook_1:
    ldr     x8, [x23, #0xb0]
    cbz     x8, 1f
    ldr     x16, [x8, #0x8]
    cmn     x16, #1
    b.eq    1f
    ldrb    w16, [x23]
    tbz     w16, #0, 1f
    ldr     x16, [x23, #0xb8]
    cbz     x16, 1f
    ldrb    w17, [x16, #0x15f]
    cbnz    w17, 2f
    ldr     x17, [x16, #0x568]
    cbz     x17, 1f
    b       ext_451704
2:
    ldr     w17, [x16, #0x16c]
    cmp     w17, #1
    b.lt    1f
    ldr     x17, [x16, #0x220]
    ldr     x16, [x16, #0x228]
    cmp     x17, x16
    b.eq    1f
    b       ext_451704
1:
    mov     x0, x23
    mov     x1, x20
    fmov    s0, s8
    bl      mi_blur_fallback
    b       ext_4517ac

cave_hook_2:
    ldr     x8, [x0, #0xb0]
    cbz     x8, 1f
    ldr     x16, [x8, #0x8]
    cmn     x16, #1
    b.eq    1f
    ldrb    w16, [x0]
    tbz     w16, #0, 1f
    ldr     x16, [x0, #0xb8]
    cbz     x16, 1f
    ldrb    w17, [x16, #0x15f]
    cbnz    w17, 2f
    ldr     x17, [x16, #0x568]
    cbz     x17, 1f
    b       ext_452c08
2:
    ldr     w17, [x16, #0x16c]
    cmp     w17, #1
    b.lt    1f
    ldr     x17, [x16, #0x220]
    ldr     x16, [x16, #0x228]
    cmp     x17, x16
    b.eq    1f
    b       ext_452c08
1:
    mov     x1, x20
    fmov    s0, s8
    bl      mi_blur_fallback
    b       ext_452ab4

cave_hook_3:
    ldr     x8, [x0, #0xb0]
    cbz     x8, 1f
    ldr     x16, [x8, #0x8]
    cmn     x16, #1
    b.eq    1f
    ldrb    w16, [x0]
    tbz     w16, #0, 1f
    ldr     x16, [x0, #0xb8]
    cbz     x16, 1f
    ldrb    w17, [x16, #0x15f]
    cbnz    w17, 2f
    ldr     x17, [x16, #0x568]
    cbz     x17, 1f
    b       ext_45849c
2:
    ldr     w17, [x16, #0x16c]
    cmp     w17, #1
    b.lt    1f
    ldr     x17, [x16, #0x220]
    ldr     x16, [x16, #0x228]
    cmp     x17, x16
    b.eq    1f
    b       ext_45849c
1:
    paciasp
    stp     x29, x30, [sp, #-16]!
    mov     x29, sp
    mov     x1, x2
    fmov    s0, #1.0
    bl      mi_blur_fallback
    ldp     x29, x30, [sp], #16
    autiasp
    ret

cave_gate_449:
    ldr     x16, [x19, #0x168]
    cbz     x16, 1f
    ldr     w17, [x16, #0x58]
    cmp     w17, #1
    b.ne    1f
    b       ext_449990
1:
    ldr     x8, [x8, #0xb8]
    b       ext_44996c

cave_gate_44c:
    ldr     x16, [x8, #0x168]
    cbz     x16, 1f
    ldr     w17, [x16, #0x58]
    cmp     w17, #1
    b.ne    1f
    b       ext_44c808
1:
    ldr     x9, [x9, #0xb8]
    b       ext_44c7d8

cave_gate_5ff:
    ldr     x16, [x20, #0x168]
    cbz     x16, 1f
    ldr     w17, [x16, #0x58]
    cmp     w17, #1
    b.ne    1f
    b       ext_5ffb50
1:
    ldr     x8, [x8, #0xb8]
    b       ext_5ffb20

cave_gate_735:
    ldr     x16, [x23, #0x168]
    cbz     x16, 1f
    ldr     w17, [x16, #0x58]
    cmp     w17, #1
    b.ne    1f
    b       ext_735010
1:
    ldr     x8, [x8, #0xb8]
    b       ext_7353c8

cave_gate_7c9:
    ldr     x16, [x19, #0x168]
    cbz     x16, 1f
    ldr     w17, [x16, #0x58]
    cmp     w17, #1
    b.ne    1f
    b       ext_7c9988
1:
    ldr     x8, [x8, #0xb8]
    b       ext_7c9964

cave_gate_9b6:
    ldr     x16, [x22, #0x168]
    cbz     x16, 1f
    ldr     w17, [x16, #0x58]
    cmp     w17, #1
    b.ne    1f
    b       ext_9b3cf0
1:
    ldr     x8, [x8, #0xb8]
    b       ext_9b5cb0

    .global cave_skip_grad_blur
cave_skip_grad_blur:
    // 顶部 MiGradientBlur（类型 2）沿用原生关闭路径，将背景与 View 模糊模式都置零。
    ldr     w9, [x19, #0x14]
    cmp     w9, #2
    b.ne    1f
    str     wzr, [x19, #0x20]
    str     wzr, [x19, #0x58]
1:
    // 重放被覆盖的加载，返回后的 cmp 会重写 NZCV。
    ldr     w9, [x19, #0x20]
    b       ext_sync_blur_ret
"""


def render_linker_script(prof: dict[str, Any]) -> str:
    cave_addr = prof["cave_addr"]
    sym_lines = "\n".join(f"{name:25s} = 0x{addr:x};" for name, addr in prof["linker_syms"].items())
    return f"""
SECTIONS {{
    . = 0x{cave_addr:x};
    .text : {{
        *(.text.trampolines)
        *(.text*)
        *(.rodata*)
    }}
    /DISCARD/ : {{
        *(.eh_frame*)
        *(.comment*)
        *(.note*)
    }}
}}

{sym_lines}
"""


def find_ndk_bin() -> str:
    candidates = []
    if os.environ.get("ANDROID_NDK_HOME"):
        candidates.append(os.environ["ANDROID_NDK_HOME"])
    home = os.path.expanduser("~")
    for sdk_root in (
        os.environ.get("ANDROID_HOME", ""),
        os.environ.get("ANDROID_SDK_ROOT", ""),
        os.path.join(home, "Library", "Android", "sdk"),
        os.path.join(home, "Android", "Sdk"),
    ):
        ndk_parent = os.path.join(sdk_root, "ndk") if sdk_root else ""
        if ndk_parent and os.path.isdir(ndk_parent):
            for ver in sorted(os.listdir(ndk_parent), reverse=True):
                candidates.append(os.path.join(ndk_parent, ver))

    for ndk in candidates:
        prebuilt_root = os.path.join(ndk, "toolchains", "llvm", "prebuilt")
        if not os.path.isdir(prebuilt_root):
            continue
        for entry in sorted(os.listdir(prebuilt_root)):
            cand = os.path.join(prebuilt_root, entry, "bin")
            if os.path.isfile(os.path.join(cand, "aarch64-linux-android35-clang")):
                return cand
    raise RuntimeError("未找到包含 API 35 Clang 的 Android NDK，请设置 ANDROID_NDK_HOME")


def encode_b(src: int, dst: int) -> int:
    diff = dst - src
    if diff % 4 != 0:
        raise ValueError(f"分支地址未按 4 字节对齐: {hex(src)} -> {hex(dst)}")
    imm26 = diff >> 2
    if not (-(1 << 25) <= imm26 < (1 << 25)):
        raise ValueError(f"分支超出 ±128MB 范围: {hex(src)} -> {hex(dst)}")
    return 0x14000000 | (imm26 & 0x03FFFFFF)


def build_cave(ndk_bin: str, prof: dict[str, Any]) -> tuple[bytes, dict[str, int], str]:
    clang = os.path.join(ndk_bin, "aarch64-linux-android35-clang")
    lld = os.path.join(ndk_bin, "ld.lld")
    objcopy = os.path.join(ndk_bin, "llvm-objcopy")
    nm = os.path.join(ndk_bin, "llvm-nm")
    objdump = os.path.join(ndk_bin, "llvm-objdump")
    cave_addr = prof["cave_addr"]
    cave_max_size = prof["cave_end"] - cave_addr

    with tempfile.TemporaryDirectory() as td:
        asm_path = os.path.join(td, "trampolines.S")
        c_path = os.path.join(td, "fallback.c")
        ld_path = os.path.join(td, "cave.ld")
        asm_o = os.path.join(td, "trampolines.o")
        c_o = os.path.join(td, "fallback.o")
        elf_out = os.path.join(td, "cave.elf")
        bin_out = os.path.join(td, "cave.bin")

        with open(asm_path, "w", encoding="utf-8") as f:
            f.write('.section .text.trampolines,"ax",@progbits\n' + CAVE_ASM)
        with open(c_path, "w", encoding="utf-8") as f:
            f.write(CAVE_C)
        with open(ld_path, "w", encoding="utf-8") as f:
            f.write(render_linker_script(prof))

        subprocess.run([clang, "-c", asm_path, "-o", asm_o], check=True)
        subprocess.run(
            [
                clang,
                "-Oz",
                "-fno-PIC",
                "-fno-stack-protector",
                "-fno-unwind-tables",
                "-fno-asynchronous-unwind-tables",
                "-mbranch-protection=pac-ret",
                "-c",
                c_path,
                "-o",
                c_o,
            ],
            check=True,
        )
        subprocess.run([lld, "-e", "cave_hook_1", "-T", ld_path, asm_o, c_o, "-o", elf_out], check=True)
        subprocess.run([objcopy, "-O", "binary", elf_out, bin_out], check=True)

        nm_out = subprocess.check_output([nm, "-n", elf_out], text=True)
        syms: dict[str, int] = {}
        for line in nm_out.splitlines():
            parts = line.split()
            if len(parts) >= 3:
                syms[parts[2]] = int(parts[0], 16)

        disasm = subprocess.check_output([objdump, "-d", elf_out], text=True)
        with open(bin_out, "rb") as f:
            cave_bytes = f.read()

    if syms.get("cave_hook_1") != cave_addr:
        raise RuntimeError(
            f"[{prof['id']}] Cave 首符号对齐偏移不一致: cave_hook_1=0x{syms.get('cave_hook_1', 0):x} != 0x{cave_addr:x}"
        )
    if len(cave_bytes) > cave_max_size:
        raise RuntimeError(f"[{prof['id']}] Cave 超出容量: {len(cave_bytes)} > {cave_max_size} bytes")
    return cave_bytes, syms, disasm


def compile_all_profiles(ndk_bin: str) -> list[dict[str, Any]]:
    built = []
    for prof in HWUI_PROFILES:
        cave_bytes, syms, disasm = build_cave(ndk_bin, prof)
        hook_patches = [(addr, orig, encode_b(addr, syms[sym])) for addr, orig, sym in prof["hook_specs"]]
        hook_patches.extend(prof["inline_specs"])
        built.append(
            {
                "prof": prof,
                "cave_bytes": cave_bytes,
                "syms": syms,
                "disasm": disasm,
                "hook_patches": hook_patches,
            }
        )
    return built
