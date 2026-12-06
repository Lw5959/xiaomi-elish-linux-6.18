"""纹理资源缓存策略表偏移与内联指令规格构造工具。"""

# sIsSystemOrPersistent 分支下的纹理资源缓存策略表相对基址 (base: 0x111368 @ OS4.0.0.42, 0x112EC8 @ OS4.0.6.0) 的偏移与常量替换：
# 将 SystemUI、桌面常驻进程及小米专属策略的纹理资源上限恢复为 1.0f、后台纹理保留率设为 100% (1.0f)，
# 并将空闲纹理驱逐超时从 10s 延至 100000s，根除收起控制中心 10 秒后图标纹理被 performDeferredCleanup 回收引发的二次下拉掉帧。
POLICY_REL_SPECS: list[tuple[int, int, int]] = [
    (0x008, 0x3ECCCCCD, 0x3F800000),  # SystemUI fgMultiplier: 0.4f -> 1.0f
    (0x00C, 0x3F000000, 0x3F800000),  # SystemUI bgRetention: 0.5f -> 1.0f (100%)
    (0x010, 0x540BE400, 0x107A4000),  # SystemUI minRelease lo: 10s -> 100000s
    (0x014, 0x00000002, 0x00005AF3),  # SystemUI minRelease hi
    (0x018, 0x3B9ACA00, 0x107A4000),  # SystemUI stepTimeout lo: 1s -> 100000s
    (0x01C, 0x00000000, 0x00005AF3),  # SystemUI stepTimeout hi
    (0x020, 0x540BE400, 0x107A4000),  # SystemUI contextTimeout lo: 10s -> 100000s
    (0x024, 0x00000002, 0x00005AF3),  # SystemUI contextTimeout hi
    (0x03C, 0x3F000000, 0x3F800000),  # Persistent(Launcher) bgRetention: 0.5f -> 1.0f (100%)
    (0x040, 0x540BE400, 0x107A4000),  # Persistent minRelease lo: 10s -> 100000s
    (0x044, 0x00000002, 0x00005AF3),  # Persistent minRelease hi
    (0x048, 0x3B9ACA00, 0x107A4000),  # Persistent stepTimeout lo: 1s -> 100000s
    (0x04C, 0x00000000, 0x00005AF3),  # Persistent stepTimeout hi
    (0x050, 0x540BE400, 0x107A4000),  # Persistent contextTimeout lo: 10s -> 100000s
    (0x054, 0x00000002, 0x00005AF3),  # Persistent contextTimeout hi
    (0x09C, 0x3F000000, 0x3F800000),  # system policy (+0x90) bgRetention: 0.5f -> 1.0f
    (0x0A0, 0x540BE400, 0x107A4000),
    (0x0A4, 0x00000002, 0x00005AF3),
    (0x0A8, 0x540BE400, 0x107A4000),
    (0x0AC, 0x00000002, 0x00005AF3),
    (0x128, 0x3ECCCCCD, 0x3F800000),  # Xiaomi SystemUI/PersonalAssistant (+0x120)
    (0x12C, 0x3F000000, 0x3F800000),
    (0x130, 0x540BE400, 0x107A4000),
    (0x134, 0x00000002, 0x00005AF3),
    (0x138, 0x540BE400, 0x107A4000),
    (0x13C, 0x00000002, 0x00005AF3),
]


def make_inline_specs(blur_log_specs: list[tuple[int, int, int]], policy_base: int) -> list[tuple[int, int, int]]:
    specs = list(blur_log_specs)
    for rel_off, orig_val, repl_val in POLICY_REL_SPECS:
        specs.append((policy_base + rel_off, orig_val, repl_val))
    return specs
