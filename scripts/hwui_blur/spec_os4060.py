"""HyperOS OS4.0.6.0.XPYCNXM libhwui.so 偏移、钩子与符号参数表。"""

from typing import Any

from .policy_specs import make_inline_specs

SPEC_OS4060: dict[str, Any] = {
    "id": "os4_0_6_0",
    "label": "OS4.0.6.0.XPYCNXM (BuildID 4affe2a6b72e5768c11a2b9481f18d4a)",
    "orig_filesz": 0x920B08,
    "new_filesz": 0x922000,
    "cave_addr": 0xD20BC0,
    "cave_end": 0xD22000,
    # 同步模糊属性时关闭顶部 MiGradientBlur，保留原生容器模糊与卡片渐隐。
    "hook_specs": [(0xA31E00, 0xB9402269, "cave_skip_grad_blur")],
    "inline_specs": make_inline_specs(
        [
            (0xA51E60, 0x39213128, 0x3921313F),  # strb w8, [x9, #0x84c]  -> strb wzr, [x9, #0x84c]
            (0xA54550, 0x3917C128, 0x3917C13F),  # strb w8, [x9, #0x5f0]  -> strb wzr, [x9, #0x5f0]
            (0xA54554, 0x39213148, 0x3921315F),  # strb w8, [x10, #0x84c] -> strb wzr, [x10, #0x84c]
        ],
        policy_base=0x112EC8,
    ),
    "linker_syms": {
        "sk_paint_init": 0xD188D0,
        "sk_paint_destroy": 0xD18930,
        "sk_paint_set_blend_mode": 0xD176D0,
        "sk_paint_set_color": 0xD17700,
        "sk_canvas_draw_round_rect": 0xD19C80,
        "sk_canvas_draw_drrect": 0xD19C98,
        "sk_canvas_draw_path": 0xD19D10,
        "sk_rrect_set_rect_xy": 0xD177D8,
        "ext_451704": 0x451704,
        "ext_4517ac": 0x4517AC,
        "ext_452c08": 0x452C08,
        "ext_452ab4": 0x452AB4,
        "ext_45849c": 0x45849C,
        "ext_44996c": 0x44996C,
        "ext_449990": 0x449990,
        "ext_44c7d8": 0x44C7D8,
        "ext_44c808": 0x44C808,
        "ext_5ffb20": 0x5FFC44,
        "ext_5ffb50": 0x5FFC74,
        "ext_7353c8": 0x735708,
        "ext_735010": 0x735350,
        "ext_7c9964": 0x7C9CA4,
        "ext_7c9988": 0x7C9CC8,
        "ext_9b5cb0": 0x9B61FC,
        "ext_9b3cf0": 0x9B423C,
        "ext_sync_blur_ret": 0xA31E04,
    },
}
