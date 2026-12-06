"""HyperOS 4 libhwui.so 无容器毛玻璃与纹理缓存策略修补模块。"""

from .arm64_asm import HWUI_PROFILES, compile_all_profiles, encode_b, find_ndk_bin
from .elf_patcher import patch_elf
from .header_emitter import emit_header_only, write_c_header

__all__ = [
    "HWUI_PROFILES",
    "compile_all_profiles",
    "emit_header_only",
    "encode_b",
    "find_ndk_bin",
    "patch_elf",
    "write_c_header",
]
