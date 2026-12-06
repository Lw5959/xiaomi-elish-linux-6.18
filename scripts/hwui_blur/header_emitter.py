"""生成供 early-init C 补丁器嵌入的 hwui_blur_patch.inc 头文件。"""

import os
from typing import Any

from .arm64_asm import compile_all_profiles, find_ndk_bin


def write_c_header(emit_c_header: str, built_profiles: list[dict[str, Any]], phdr_filesz_off: int = 0xD0) -> None:
    os.makedirs(os.path.dirname(os.path.abspath(emit_c_header)), exist_ok=True)
    with open(emit_c_header, "w", encoding="utf-8") as hf:
        hf.write("/* 由 scripts/patch-libhwui-blur.py 自动生成，请勿手工编辑 */\n")
        hf.write("#pragma once\n#include <stddef.h>\n#include <stdint.h>\n\n")
        hf.write(f"#define HWUI_PHDR_FILESZ_OFF 0x{phdr_filesz_off:x}UL\n\n")
        hf.write("typedef struct { uint32_t off; uint32_t orig; uint32_t repl; } HwuiHookPatch;\n\n")
        hf.write("typedef struct {\n")
        hf.write("    const char *name;\n")
        hf.write("    uint64_t orig_filesz;\n")
        hf.write("    uint64_t new_filesz;\n")
        hf.write("    size_t cave_off;\n")
        hf.write("    size_t cave_end;\n")
        hf.write("    const HwuiHookPatch *hooks;\n")
        hf.write("    size_t nhooks;\n")
        hf.write("    const uint8_t *cave_bytes;\n")
        hf.write("    size_t cave_len;\n")
        hf.write("} HwuiPatchProfile;\n\n")

        for item in built_profiles:
            prof = item["prof"]
            pid = prof["id"]
            hooks = item["hook_patches"]
            cbytes = item["cave_bytes"]
            hf.write(f"/* {prof['label']} */\n")
            hf.write(f"static const HwuiHookPatch kHwuiHooks_{pid}[{len(hooks)}] = {{\n")
            for addr, orig, repl in hooks:
                hf.write(f"    {{ 0x{addr:06x}U, 0x{orig:08x}U, 0x{repl:08x}U }},\n")
            hf.write("};\n\n")
            hf.write(f"static const uint8_t kHwuiCave_{pid}[{len(cbytes)}] = {{\n    ")
            for idx, b in enumerate(cbytes):
                hf.write(f"0x{b:02x}, ")
                if (idx + 1) % 12 == 0 and idx + 1 < len(cbytes):
                    hf.write("\n    ")
            hf.write("\n};\n\n")

        hf.write(f"static const HwuiPatchProfile kHwuiProfiles[{len(built_profiles)}] = {{\n")
        for item in built_profiles:
            prof = item["prof"]
            pid = prof["id"]
            hf.write("    {\n")
            hf.write(f'        "{pid}",\n')
            hf.write(f"        0x{prof['orig_filesz']:x}ULL,\n")
            hf.write(f"        0x{prof['new_filesz']:x}ULL,\n")
            hf.write(f"        0x{prof['cave_addr']:x}UL,\n")
            hf.write(f"        0x{prof['cave_end']:x}UL,\n")
            hf.write(f"        kHwuiHooks_{pid},\n")
            hf.write(f"        sizeof(kHwuiHooks_{pid}) / sizeof(kHwuiHooks_{pid}[0]),\n")
            hf.write(f"        kHwuiCave_{pid},\n")
            hf.write(f"        sizeof(kHwuiCave_{pid}),\n")
            hf.write("    },\n")
        hf.write("};\n")

    summary = ", ".join(f"{it['prof']['id']}={len(it['cave_bytes'])}B" for it in built_profiles)
    print(f"[+] 已生成多版本启动期二进制补丁头文件: {emit_c_header} ({summary})")


def emit_header_only(emit_c_header: str) -> None:
    ndk_bin = find_ndk_bin()
    built_profiles = compile_all_profiles(ndk_bin)
    write_c_header(emit_c_header, built_profiles)
    if os.environ.get("DUMP_DISASM") == "1":
        for item in built_profiles:
            print(f"=== {item['prof']['label']} ===")
            print(item["disasm"])
