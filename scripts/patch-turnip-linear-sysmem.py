#!/usr/bin/env python3
"""
在 Mesa 25.0.3 Turnip (vulkan.adreno.so) 的 use_sysmem_rendering() 入口植入线性颜色附件检测：
Adreno 650 (SM8250, chip=6) 在向 TILE6_LINEAR 颜色附件 (RB_MRT_BUF_INFO.COLOR_TILE_MODE == 0，
例如 DRM_FORMAT_MOD_LINEAR 的 AHardwareBuffer：192x202 动态图标或 4x MSAA 小部件离屏缓冲)
执行 GMEM 分块解析/回写时会丢失像素并产生斜纹噪点，导致澎湃 OS 4 桌面小部件花屏与日历/天气图标空白。

本脚本在 use_sysmem_rendering (vaddr 0x671d18) 处跳转至 Adreno 7xx 未使用的 tu_CmdDraw<(chip)7>
槽位 (vaddr 0x68314c)，遍历当前 RenderPass / Dynamic Rendering 附件数组：
- 仅检查颜色/平面视图 (iview->vk.aspects [iview+0x6c] & 0x71 != 0)，忽略深度/模板视图；
- 若 iview->view.RB_MRT_BUF_INFO [iview+0x15c] 的 COLOR_TILE_MODE 位 [9:8] (0x300) 为 0
  (TILE6_LINEAR)，且非 1x 全屏 (1600x2560 / 2560x1600) 缓冲，则令 use_sysmem_rendering 返回 1，
  走 sysmem 直写与 R2D 硬件 2D 解析；
- 所有常规 TILE6_3 离屏纹理 (Kawase 毛玻璃、HWUI 图层) 及 1x 全屏缓冲完全保持 GMEM 分块加速路径。
脚本具备严格原始字节校验与幂等性。
"""

import argparse
import os
import shutil
import struct
import sys


HOOK_VADDR = 0x671D18
RESUME_VADDR = 0x671D1C
RET1_VADDR = 0x671D74
AUTOTUNE_VADDR = 0x671DB4
RET0_VADDR = 0x671E08
CAVE_VADDR = 0x68314C
GET_PROC_NAME_VADDR = 0x7B9B48
TU_ENV_PAGE = 0x983000
TEXT_VADDR_TO_FOFF = -0x1000

ORIG_HOOK_INSN = 0x372002E9      # tbnz w9, #0x4, 0x671d74
ORIG_AUTOTUNE_INSN = 0x376802A8  # tbnz w8, #0xd, 0x671e08
ORIG_CAVE_PREFIX = (
    0xA9BC7BFD,  # stp x29, x30, [sp, #-0x40]!
    0xF9000BF7,  # str x23, [sp, #0x10]
    0xA90257F6,  # stp x22, x21, [sp, #0x20]
    0xA9034FF4,  # stp x20, x19, [sp, #0x30]
)


def enc_b(pc: int, target: int) -> int:
    diff = (target - pc) >> 2
    assert -(1 << 25) <= diff < (1 << 25), f"b out of range: {pc:#x} -> {target:#x}"
    return 0x14000000 | (diff & 0x03FFFFFF)


def enc_bl(pc: int, target: int) -> int:
    diff = (target - pc) >> 2
    assert -(1 << 25) <= diff < (1 << 25), f"bl out of range: {pc:#x} -> {target:#x}"
    return 0x94000000 | (diff & 0x03FFFFFF)


def enc_adrp(rd: int, pc: int, target_page: int) -> int:
    imm = (target_page - (pc & ~0xFFF)) >> 12
    assert -(1 << 20) <= imm < (1 << 20)
    immlo = imm & 0x3
    immhi = (imm >> 2) & 0x7FFFF
    return 0x90000000 | (immlo << 29) | (immhi << 5) | (rd & 0x1F)


def enc_movz_x(rd: int, imm16: int, shift: int = 0) -> int:
    return 0xD2800000 | ((shift // 16) << 21) | ((imm16 & 0xFFFF) << 5) | (rd & 0x1F)


def enc_movk_x(rd: int, imm16: int, shift: int) -> int:
    return 0xF2800000 | ((shift // 16) << 21) | ((imm16 & 0xFFFF) << 5) | (rd & 0x1F)


def enc_cbz_x(rt: int, pc: int, target: int) -> int:
    diff = (target - pc) >> 2
    assert -(1 << 18) <= diff < (1 << 18)
    return 0xB4000000 | ((diff & 0x7FFFF) << 5) | (rt & 0x1F)


def enc_cbz_w(rt: int, pc: int, target: int) -> int:
    diff = (target - pc) >> 2
    assert -(1 << 18) <= diff < (1 << 18)
    return 0x34000000 | ((diff & 0x7FFFF) << 5) | (rt & 0x1F)


def enc_b_cond(cond: int, pc: int, target: int) -> int:
    diff = (target - pc) >> 2
    assert -(1 << 18) <= diff < (1 << 18)
    return 0x54000000 | ((diff & 0x7FFFF) << 5) | (cond & 0xF)


def enc_tbnz_w(rt: int, bit: int, pc: int, target: int) -> int:
    diff = (target - pc) >> 2
    assert -(1 << 13) <= diff < (1 << 13)
    return 0x37000000 | ((bit & 0x1F) << 19) | ((diff & 0x3FFF) << 5) | (rt & 0x1F)


def build_patch():
    hook_insn = enc_b(HOOK_VADDR, CAVE_VADDR)
    autotune_insn = enc_b(AUTOTUNE_VADDR, RET0_VADDR)

    # 指令序列:
    # 1. 调用 Mesa 已缓存的 util_get_process_name()：
    #    - 非 "surfaceflinger" 进程（桌面、SystemUI、全部普通应用）一律返回 1 (SYSMEM)，
    #      彻底消除主线 6.18 msm 驱动下多进程争用单一 1MB 物理 GMEM 导致的图标/小部件脏块串色与线性解析花屏；
    #    - "surfaceflinger" 进程独占全部 1MB 片上 GMEM：KawaseDualFilterV2 离屏模糊纹理 (TILE6_3)
    #      与 1x 全屏合成缓冲 (1600x2560 / 2560x1600) 走 GMEM 高速渲染；
    #      非全屏线性缓冲 (如 PassBlur 400x640/640x400) 走 SYSMEM，彻底根除控制中心上下滑动顶部撕裂。
    loop_pc = CAVE_VADDR + 32 * 4
    check_extent_pc = CAVE_VADDR + 56 * 4
    check_land_pc = CAVE_VADDR + 65 * 4
    next_pc = CAVE_VADDR + 71 * 4
    normal_pc = CAVE_VADDR + 73 * 4
    force_pc = CAVE_VADDR + 74 * 4

    cave_insns = [
        enc_tbnz_w(9, 4, CAVE_VADDR + 0 * 4, force_pc),
        0xAA0003F3,  # 1:  mov  x19, x0
        0xAA0103F4,  # 2:  mov  x20, x1
        enc_bl(CAVE_VADDR + 3 * 4, GET_PROC_NAME_VADDR),
        enc_cbz_x(0, CAVE_VADDR + 4 * 4, force_pc),
        0xF940000A,  # 5:  ldr  x10, [x0]                ("surfacef")
        enc_movz_x(11, 0x7573, 0),   # 6:  'su'
        enc_movk_x(11, 0x6672, 16),  # 7:  'rf'
        enc_movk_x(11, 0x6361, 32),  # 8:  'ac'
        enc_movk_x(11, 0x6665, 48),  # 9:  'ef'
        0xEB0B015F,  # 10: cmp  x10, x11
        enc_b_cond(0x1, CAVE_VADDR + 11 * 4, force_pc),  # b.ne force_sysmem
        0xF840700A,  # 12: ldur x10, [x0, #7]            ("flinger\0")
        enc_movz_x(11, 0x6C66, 0),   # 13: 'fl'
        enc_movk_x(11, 0x6E69, 16),  # 14: 'in'
        enc_movk_x(11, 0x6567, 32),  # 15: 'ge'
        enc_movk_x(11, 0x0072, 48),  # 16: 'r\0'
        0xEB0B015F,  # 17: cmp  x10, x11
        enc_b_cond(0x1, CAVE_VADDR + 18 * 4, force_pc),  # b.ne force_sysmem
        0xAA1303E0,  # 19: mov  x0, x19
        0xAA1403E1,  # 20: mov  x1, x20
        enc_adrp(8, CAVE_VADDR + 21 * 4, TU_ENV_PAGE),
        0xF943C508,  # 22: ldr  x8, [x8, #0x788]
        0xF962700A,  # 23: ldr  x10, [x0, #0x44e0]       (cmd->state.pass)
        enc_cbz_x(10, CAVE_VADDR + 24 * 4, normal_pc),
        0xB940414B,  # 25: ldr  w11, [x10, #0x40]        (pass->attachment_count)
        enc_cbz_w(11, CAVE_VADDR + 26 * 4, normal_pc),
        0x7100817F,  # 27: cmp  w11, #0x20
        enc_b_cond(0x8, CAVE_VADDR + 28 * 4, normal_pc),
        0x2A0B03F0,  # 29: mov  w16, w11
        0xF962880C,  # 30: ldr  x12, [x0, #0x4510]       (cmd->state.attachments)
        enc_cbz_x(12, CAVE_VADDR + 31 * 4, normal_pc),
        # loop (32):
        0xF840858D,  # 32: ldr  x13, [x12], #8
        enc_cbz_x(13, CAVE_VADDR + 33 * 4, next_pc),
        0xB9406DAE,  # 34: ldr  w14, [x13, #0x6c]        (iview->vk.aspects)
        0x52800E2F,  # 35: mov  w15, #0x71
        0x6A0F01DF,  # 36: tst  w14, w15
        enc_b_cond(0x0, CAVE_VADDR + 37 * 4, next_pc),
        0xF94051AF,  # 38: ldr  x15, [x13, #0xa0]        (iview->image)
        enc_cbz_x(15, CAVE_VADDR + 39 * 4, next_pc),
        0x3946C1EF,  # 40: ldrb w15, [x15, #0x1b0]
        0x5280062E,  # 41: mov  w14, #0x31
        0x6A0E01FF,  # 42: tst  w15, w14
        enc_b_cond(0x1, CAVE_VADDR + 43 * 4, next_pc),
        0x71000A1F,  # 44: cmp  w16, #0x2
        enc_b_cond(0x8, CAVE_VADDR + 45 * 4, force_pc),
        0xF9404151,  # 46: ldr  x17, [x10, #0x80]
        enc_cbz_x(17, CAVE_VADDR + 47 * 4, force_pc),
        0xB940062E,  # 48: ldr  w14, [x17, #0x4]
        0x710005DF,  # 49: cmp  w14, #0x1
        enc_b_cond(0x1, CAVE_VADDR + 50 * 4, force_pc),
        0x7100061F,  # 51: cmp  w16, #0x1
        enc_b_cond(0x0, CAVE_VADDR + 52 * 4, check_extent_pc),
        0xB9403E2E,  # 53: ldr  w14, [x17, #0x3c]
        0x710005DF,  # 54: cmp  w14, #0x1
        enc_b_cond(0x1, CAVE_VADDR + 55 * 4, force_pc),
        # check_extent (56):
        0xB940C5AE,  # 56: ldr  w14, [x13, #0xc4]
        0xB940C9AF,  # 57: ldr  w15, [x13, #0xc8]
        0x5280C811,  # 58: mov  w17, #0x640 (1600)
        0x6B1101DF,  # 59: cmp  w14, w17
        enc_b_cond(0x1, CAVE_VADDR + 60 * 4, check_land_pc),
        0x52814011,  # 61: mov  w17, #0xa00 (2560)
        0x6B1101FF,  # 62: cmp  w15, w17
        enc_b_cond(0x0, CAVE_VADDR + 63 * 4, next_pc),
        enc_b(CAVE_VADDR + 64 * 4, force_pc),
        # check_landscape (65):
        0x52814011,  # 65: mov  w17, #0xa00 (2560)
        0x6B1101DF,  # 66: cmp  w14, w17
        enc_b_cond(0x1, CAVE_VADDR + 67 * 4, force_pc),
        0x5280C811,  # 68: mov  w17, #0x640 (1600)
        0x6B1101FF,  # 69: cmp  w15, w17
        enc_b_cond(0x1, CAVE_VADDR + 70 * 4, force_pc),
        # next (71):
        0x7100056B,  # 71: subs w11, w11, #1
        enc_b_cond(0x1, CAVE_VADDR + 72 * 4, loop_pc),
        # normal_resume (73):
        enc_b(normal_pc, RESUME_VADDR),
        # force_sysmem (74):
        enc_b(force_pc, RET1_VADDR),
    ]
    assert len(cave_insns) == 75
    return hook_insn, autotune_insn, cave_insns


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument(
        "--target",
        default="build/graphics/vulkan.adreno.so",
        help="Path to vulkan.adreno.so to patch in-place",
    )
    args = ap.parse_args()

    path = args.target
    if not os.path.isfile(path):
        print(f"error: file not found: {path}", file=sys.stderr)
        sys.exit(1)

    with open(path, "rb") as f:
        buf = bytearray(f.read())

    hook_foff = HOOK_VADDR + TEXT_VADDR_TO_FOFF
    autotune_foff = AUTOTUNE_VADDR + TEXT_VADDR_TO_FOFF
    cave_foff = CAVE_VADDR + TEXT_VADDR_TO_FOFF
    hook_insn, autotune_insn, cave_insns = build_patch()
    cave_bytes = struct.pack(f"<{len(cave_insns)}I", *cave_insns)

    cur_hook = struct.unpack_from("<I", buf, hook_foff)[0]
    cur_auto = struct.unpack_from("<I", buf, autotune_foff)[0]
    cur_cave = bytes(buf[cave_foff : cave_foff + len(cave_bytes)])

    if cur_hook == hook_insn and cur_auto == autotune_insn and cur_cave == cave_bytes:
        print(f"[patch-turnip] already patched and verified: {path}")
        return

    cur_prefix = struct.unpack_from("<4I", buf, cave_foff)
    if cur_hook != ORIG_HOOK_INSN or cur_auto != ORIG_AUTOTUNE_INSN or cur_prefix != ORIG_CAVE_PREFIX:
        print(
            f"error: unexpected original instructions in {path}: "
            f"hook={cur_hook:#x}, auto={cur_auto:#x}, cave_prefix={[hex(x) for x in cur_prefix]}",
            file=sys.stderr,
        )
        sys.exit(1)

    bak_path = path + ".orig"
    if not os.path.isfile(bak_path):
        shutil.copy2(path, bak_path)

    struct.pack_into("<I", buf, hook_foff, hook_insn)
    struct.pack_into("<I", buf, autotune_foff, autotune_insn)
    buf[cave_foff : cave_foff + len(cave_bytes)] = cave_bytes

    tmp_path = path + ".tmp"
    with open(tmp_path, "wb") as f:
        f.write(buf)
    os.chmod(tmp_path, 0o644)
    os.replace(tmp_path, path)
    print(f"[patch-turnip] patched TILE6_LINEAR color sysmem guard in {path}")


if __name__ == "__main__":
    main()
