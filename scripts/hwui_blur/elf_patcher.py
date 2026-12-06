"""离线校验并修补 libhwui.so ELF 段头、钩子与 Cave 机器码。"""

import os
import struct

from .arm64_asm import compile_all_profiles, encode_b, find_ndk_bin
from .header_emitter import write_c_header


def patch_elf(src_path: str, dst_path: str, emit_c_header: str | None = None) -> None:
    ndk_bin = find_ndk_bin()
    built_profiles = compile_all_profiles(ndk_bin)

    with open(src_path, "rb") as f:
        buf = bytearray(f.read())

    if buf[:4] != b"\x7fELF":
        raise RuntimeError("输入文件不是有效 ELF")

    e_phoff = struct.unpack_from("<Q", buf, 0x20)[0]
    e_phentsize, e_phnum = struct.unpack_from("<HH", buf, 0x36)

    patched_phdr_off = None
    matched_item = None
    for i in range(e_phnum):
        ph_off = e_phoff + i * e_phentsize
        p_type, p_flags, p_offset, p_vaddr, p_paddr, p_filesz, p_memsz, p_align = struct.unpack_from(
            "<IIQQQQQQ", buf, ph_off
        )
        if p_type == 1 and p_vaddr == 0x400000 and p_offset == 0x400000:
            for item in built_profiles:
                if p_filesz == item["prof"]["orig_filesz"]:
                    matched_item = item
                    patched_phdr_off = ph_off
                    break
            if matched_item is None:
                raise RuntimeError(f"LOAD[0x400000] p_filesz 未匹配任何已知版本: 0x{p_filesz:x}")
            break

    if patched_phdr_off is None or matched_item is None:
        raise RuntimeError("未找到 vaddr=0x400000 的 PT_LOAD 段")

    prof = matched_item["prof"]
    cave_addr = prof["cave_addr"]
    cave_end = prof["cave_end"]
    cave_bytes = matched_item["cave_bytes"]
    syms = matched_item["syms"]
    print(
        f"[+] 命中配置 {prof['label']}: Cave {len(cave_bytes)} / {cave_end - cave_addr} bytes "
        f"(0x{cave_addr:x}..0x{cave_addr + len(cave_bytes):x})"
    )

    if any(b != 0 for b in buf[cave_addr:cave_end]):
        raise RuntimeError("目标 Cave 区间非全零，拒绝覆盖")

    struct.pack_into("<QQ", buf, patched_phdr_off + 0x20, prof["new_filesz"], prof["new_filesz"])

    for addr, expected_insn, sym_name in prof["hook_specs"]:
        actual_insn = struct.unpack_from("<I", buf, addr)[0]
        if actual_insn != expected_insn:
            raise RuntimeError(
                f"偏移 0x{addr:x} 指令校验失败: 实际 0x{actual_insn:08x}, 期望 0x{expected_insn:08x}"
            )
        target_addr = syms[sym_name]
        new_insn = encode_b(addr, target_addr)
        struct.pack_into("<I", buf, addr, new_insn)
        print(f"    hook 0x{addr:06x}: 0x{expected_insn:08x} -> 0x{new_insn:08x} (b {sym_name} @ 0x{target_addr:x})")

    for addr, expected_insn, new_insn in prof["inline_specs"]:
        actual_insn = struct.unpack_from("<I", buf, addr)[0]
        if actual_insn != expected_insn:
            raise RuntimeError(
                f"偏移 0x{addr:x} 指令校验失败: 实际 0x{actual_insn:08x}, 期望 0x{expected_insn:08x}"
            )
        struct.pack_into("<I", buf, addr, new_insn)
        print(f"    inline 0x{addr:06x}: 0x{expected_insn:08x} -> 0x{new_insn:08x}")

    buf[cave_addr : cave_addr + len(cave_bytes)] = cave_bytes

    os.makedirs(os.path.dirname(os.path.abspath(dst_path)), exist_ok=True)
    with open(dst_path, "wb") as f:
        f.write(buf)
    print(f"[+] 已写出修补后文件: {dst_path} ({len(buf)} bytes)")

    if emit_c_header:
        write_c_header(emit_c_header, built_profiles, patched_phdr_off + 0x20)

    if os.environ.get("DUMP_DISASM") == "1":
        print(matched_item["disasm"])
