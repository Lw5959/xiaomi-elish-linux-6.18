"""HyperOS OS4.0.0.42 libhwui.so 偏移、钩子与符号参数表。"""

from typing import Any

from .policy_specs import make_inline_specs

SPEC_OS40042: dict[str, Any] = {
    "id": "os4_0_0_42",
    "label": "OS4.0.0.42 (BuildID 621bd2fdbfcbcf57d48e6b61f71e7f2b)",
    "orig_filesz": 0x91BBA8,
    "new_filesz": 0x91D000,
    "cave_addr": 0xD1BBC0,
    "cave_end": 0xD1D000,
    "hook_specs": [],
    "inline_specs": make_inline_specs(
        [
            (0xA4FB1C, 0x391DD128, 0x391DD13F),  # strb w8, [x9, #0x774]  -> strb wzr, [x9, #0x774]
            (0xA52004, 0x39148128, 0x3914813F),  # strb w8, [x9, #0x520]  -> strb wzr, [x9, #0x520]
            (0xA52008, 0x391DD148, 0x391DD15F),  # strb w8, [x10, #0x774] -> strb wzr, [x10, #0x774]
        ],
        policy_base=0x111368,
    ),
    "linker_syms": {
        "sk_paint_init": 0xD13E50,
        "sk_paint_destroy": 0xD13EB0,
        "sk_paint_set_blend_mode": 0xD12C50,
        "sk_paint_set_color": 0xD12C80,
        "sk_canvas_draw_round_rect": 0xD15200,
        "sk_canvas_draw_drrect": 0xD15218,
        "sk_canvas_draw_path": 0xD15290,
        "sk_rrect_set_rect_xy": 0xD12D58,
        "ext_451704": 0x451704,
        "ext_4517ac": 0x4517AC,
        "ext_452c08": 0x452C08,
        "ext_452ab4": 0x452AB4,
        "ext_45849c": 0x45849C,
        "ext_44996c": 0x44996C,
        "ext_449990": 0x449990,
        "ext_44c7d8": 0x44C7D8,
        "ext_44c808": 0x44C808,
        "ext_5ffb20": 0x5FFB20,
        "ext_5ffb50": 0x5FFB50,
        "ext_7353c8": 0x7353C8,
        "ext_735010": 0x735010,
        "ext_7c9964": 0x7C9964,
        "ext_7c9988": 0x7C9988,
        "ext_9b5cb0": 0x9B5CB0,
        "ext_9b3cf0": 0x9B3CF0,
        # 原始同步入口的 cmp 地址，仅供此版本链接共享跳板。
        "ext_sync_blur_ret": 0xA310E0,
    },
}
