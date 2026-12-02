#!/usr/bin/env python3
"""修补 HyperOS 4 libhwui.so：当容器模糊关闭 (mContainer == nullptr) 时，
为 viewMode == 1 的控制中心卡片、磁贴、亮度/音量滑轨及通知栏卡片合成 CIE-LAB 毛玻璃半透明背景。

仅在 mContainer == nullptr 且 mViewBlurMode == 1 时生效：
- 桌面 Dock 与桌面文件夹使用真实容器模糊 / SelfBlur，完全不受影响；
- 控制中心太阳/音量/媒体按钮图标为 mViewBlurMode == 3，完全不受影响。
"""

import argparse
import os
import shutil
import struct
import subprocess
import sys
import tempfile

CAVE_ADDR = 0xD1BBC0
CAVE_END = 0xD1D000
CAVE_MAX_SIZE = CAVE_END - CAVE_ADDR  # 5184 bytes (64 字节对齐，处于 LOAD[2]..LOAD[3] 全零对齐区)

LOAD2_NEW_FILESZ = 0x91D000
LOAD2_NEW_MEMSZ = 0x91D000

# 全部 9 处单指令钩子及原始机器码校验（确保仅在匹配的 HyperOS 4 libhwui.so 上打补丁）
HOOK_SPECS = [
    # RenderNodeDrawable::drawContent / drawBackBlur 绘制入口
    (0x4516FC, 0xF9405AE8, "cave_hook_1"),
    (0x452C00, 0xF9405808, "cave_hook_2"),
    (0x458494, 0xF9405808, "cave_hook_3"),
    # 空 DisplayList (如控制中心亮度/音量部分填充条) 在 mElementMode==1 且 mContainer==nullptr 时的可见性与脏区门控
    (0x449968, 0xF9405D08, "cave_gate_449"),
    (0x44C7D4, 0xF9405D29, "cave_gate_44c"),
    (0x5FFB1C, 0xF9405D08, "cave_gate_5ff"),
    (0x7353C4, 0xF9405D08, "cave_gate_735"),
    (0x7C9960, 0xF9405D08, "cave_gate_7c9"),
    (0x9B5CAC, 0xF9405D08, "cave_gate_9b6"),
]

# 直接替换 32 位机器码或只读策略常量（不跳转 Cave）：
# 1) 屏蔽 blurUtils 在首帧与 setDebugLog 开启的每帧数千条 backgroundBlur 同步日志刷写 (0xA4FB1C, 0xA52004, 0xA52008)；
# 2) 将 sSystemOrPersistentMemoryPolicy (0x1113F8, 覆盖 SystemUI 与桌面等常驻进程) 与小米专属策略 (0x111488)
#    的纹理资源上限恢复为 1.0f、后台纹理保留率设为 100% (1.0f)，并将空闲纹理驱逐超时从 10s 延至 100000s，
#    根除收起控制中心 10 秒后图标纹理被 performDeferredCleanup 回收引发的二次下拉重载掉帧（普通应用 0x1113C8 保持不变）。
INLINE_PATCH_SPECS = [
    (0xA4FB1C, 0x391DD128, 0x391DD13F),  # strb w8, [x9, #0x774]  -> strb wzr, [x9, #0x774]
    (0xA52004, 0x39148128, 0x3914813F),  # strb w8, [x9, #0x520]  -> strb wzr, [x9, #0x520]
    (0xA52008, 0x391DD148, 0x391DD15F),  # strb w8, [x10, #0x774] -> strb wzr, [x10, #0x774]
    # sIsSystemOrPersistent == 1 分支下的 SystemUI 策略 (0x111368) 与桌面常驻策略 (0x111398)
    (0x111370, 0x3ECCCCCD, 0x3F800000),  # SystemUI fgMultiplier: 0.4f -> 1.0f
    (0x111374, 0x3F000000, 0x3F800000),  # SystemUI bgRetention: 0.5f -> 1.0f (100%)
    (0x111378, 0x540BE400, 0x107A4000),  # SystemUI minRelease lo: 10s -> 100000s
    (0x11137C, 0x00000002, 0x00005AF3),  # SystemUI minRelease hi
    (0x111380, 0x3B9ACA00, 0x107A4000),  # SystemUI stepTimeout lo: 1s -> 100000s
    (0x111384, 0x00000000, 0x00005AF3),  # SystemUI stepTimeout hi
    (0x111388, 0x540BE400, 0x107A4000),  # SystemUI contextTimeout lo: 10s -> 100000s
    (0x11138C, 0x00000002, 0x00005AF3),  # SystemUI contextTimeout hi
    (0x1113A4, 0x3F000000, 0x3F800000),  # Persistent(Launcher) bgRetention: 0.5f -> 1.0f (100%)
    (0x1113A8, 0x540BE400, 0x107A4000),  # Persistent minRelease lo: 10s -> 100000s
    (0x1113AC, 0x00000002, 0x00005AF3),  # Persistent minRelease hi
    (0x1113B0, 0x3B9ACA00, 0x107A4000),  # Persistent stepTimeout lo: 1s -> 100000s
    (0x1113B4, 0x00000000, 0x00005AF3),  # Persistent stepTimeout hi
    (0x1113B8, 0x540BE400, 0x107A4000),  # Persistent contextTimeout lo: 10s -> 100000s
    (0x1113BC, 0x00000002, 0x00005AF3),  # Persistent contextTimeout hi
    (0x111404, 0x3F000000, 0x3F800000),  # system policy (0x1113F8) bgRetention: 0.5f -> 1.0f
    (0x111408, 0x540BE400, 0x107A4000),
    (0x11140C, 0x00000002, 0x00005AF3),
    (0x111410, 0x540BE400, 0x107A4000),
    (0x111414, 0x00000002, 0x00005AF3),
    (0x111490, 0x3ECCCCCD, 0x3F800000),  # Xiaomi SystemUI/PersonalAssistant (0x111488)
    (0x111494, 0x3F000000, 0x3F800000),
    (0x111498, 0x540BE400, 0x107A4000),
    (0x11149C, 0x00000002, 0x00005AF3),
    (0x1114A0, 0x540BE400, 0x107A4000),
    (0x1114A4, 0x00000002, 0x00005AF3),
]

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
"""

CAVE_C = r"""
#include <stdint.h>
#include <stddef.h>

extern void sk_paint_init(void* paint);
extern void sk_paint_destroy(void* paint);
extern void sk_paint_set_blend_mode(void* paint, int mode);
extern void sk_paint_set_color(void* paint, const float rgba[4], void* cs);
extern void sk_canvas_draw_round_rect(void* canvas, const float rect[4], float rx, float ry, const void* paint);
extern void sk_canvas_draw_drrect(void* canvas, const void* outer, const void* inner, const void* paint);
extern void sk_canvas_draw_path(void* canvas, const void* path, const void* paint);
extern void sk_rrect_set_rect_xy(void* rrect, const float rect[4], float rx, float ry);

typedef struct {
    uint32_t argb;
    int32_t mode;
} BlendEntry;

static inline float hw_sqrtf(float v) {
    float out;
    __asm__("fsqrt %s0, %s1" : "=w"(out) : "w"(v));
    return out;
}

static inline float clamp01(float v) {
    if (v < 0.0f) return 0.0f;
    if (v > 1.0f) return 1.0f;
    return v;
}

static inline float absf_inline(float v) {
    return (v < 0.0f) ? -v : v;
}

/* 将小米 M106 着色器中的归一化 CIE-LAB L* (0..1) 转换为 sRGB 亮度 */
static float lab_l_to_srgb(float x) {
    float t = 0.862069f * x + 0.137931f;
    float y = (t > 0.206896f) ? (t * t * t) : ((t - 0.137931f) * 0.128419f);
    if (y <= 0.0031308f) {
        return clamp01(12.92f * y);
    }
    float q1 = hw_sqrtf(y);
    float q2 = hw_sqrtf(q1);
    float q3 = hw_sqrtf(q2);
    float q4 = hw_sqrtf(q3);
    float p = q2 * q3 * (0.666667f * q4 + 0.333333f);
    return clamp01(1.055f * p - 0.055f);
}

static void fill_shape(void* canvas, const void* path_ptr, const float rect[4], float rad,
                       void* paint, const float rgba[4], int blend_mode) {
    if (rgba[3] <= 0.002f) return;
    sk_paint_set_color(paint, rgba, NULL);
    sk_paint_set_blend_mode(paint, blend_mode);
    if (path_ptr) {
        sk_canvas_draw_path(canvas, path_ptr, paint);
    } else {
        sk_canvas_draw_round_rect(canvas, rect, rad, rad, paint);
    }
}

/*
 * 使用 SkCanvas::drawDRRect 单次解析式几何调用绘制左上亮、右下柔光收敛的立体玻璃高光边：
 * 彻底消除原先 clipRRect(kDifference) 离屏裁剪蒙版与 kScreen 帧缓冲读回屏障，全部卡片合批进同一 Vulkan RenderPass。
 */
static void draw_glass_rim_fast(void* canvas, const float rect[4], float rad, void* paint,
                                float r_col, float g_col, float b_col, float rim_alpha) {
    if (rim_alpha <= 0.004f) return;
    float w = rect[2] - rect[0];
    float h = rect[3] - rect[1];
    if (w < 16.0f || h < 16.0f) return;

    uint64_t outer_rr[8];
    uint64_t inner_rr[8];
    for (int i = 0; i < 8; ++i) {
        outer_rr[i] = 0;
        inner_rr[i] = 0;
    }
    float in_rect[4] = {
        rect[0] + 1.85f,
        rect[1] + 1.95f,
        rect[2] - 0.65f,
        rect[3] - 0.55f
    };
    if (in_rect[2] <= in_rect[0] || in_rect[3] <= in_rect[1]) return;
    float in_rad = (rad > 1.3f) ? (rad - 1.3f) : 0.0f;

    sk_rrect_set_rect_xy(outer_rr, rect, rad, rad);
    sk_rrect_set_rect_xy(inner_rr, in_rect, in_rad, in_rad);

    float rim_rgba[4] = {r_col, g_col, b_col, clamp01(rim_alpha)};
    sk_paint_set_color(paint, rim_rgba, NULL);
    sk_paint_set_blend_mode(paint, 12 /* SkBlendMode::kPlus 纯硬件加色，零读回屏障 */);
    sk_canvas_draw_drrect(canvas, outer_rr, inner_rr, paint);
}

int mi_blur_fallback(void* impl, void* canvas, float elem_alpha) {
    if (!impl || !canvas) return 0;
    if (!(elem_alpha > 0.001f)) return 0;
    if (elem_alpha > 1.0f) elem_alpha = 1.0f;

    uint8_t* b_impl = (uint8_t*)impl;
    uint8_t* node = *(uint8_t**)(b_impl + 0x08);
    if (!node) return 0;

    /* RenderNode::mProperties (+0x40) -> mLayerProperties (+0xe8) -> mBackgroundBBP (+0x40) == +0x168 */
    uint8_t* bbp = *(uint8_t**)(node + 0x168);
    if (!bbp) return 0;

    /* 仅在无父级容器纹理且为背景卡片模式 (mElementMode == 1) 时合成 */
    if (*(int32_t*)(bbp + 0x58) != 1) return 0;

    int32_t mat_type = *(int32_t*)(bbp + 0x2f0);
    const BlendEntry* begin = *(const BlendEntry**)(bbp + 0x28);
    const BlendEntry* end = *(const BlendEntry**)(bbp + 0x30);
    if (mat_type == 0 && (!begin || end <= begin)) return 0;

    /* 提取圆角矩形几何或自定义 SkPath */
    const void* custom_path = NULL;
    uint8_t* path_ref = *(uint8_t**)(bbp + 0x70);
    if (path_ref && *(uint64_t*)(path_ref + 0x58) != 0) {
        custom_path = bbp + 0x70;
    }

    float rect[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    float rad = 0.0f;
    const uint8_t* outline = node + 0xb8;
    int32_t otype = *(const int32_t*)(outline + 0x04);
    if (otype == 3) {
        const float* ob = (const float*)(outline + 0x08);
        rect[0] = ob[0];
        rect[1] = ob[1];
        rect[2] = ob[2];
        rect[3] = ob[3];
        rad = *(const float*)(outline + 0x18);
    } else if (otype == 2) {
        const float* ob = (const float*)(outline + 0x08);
        rect[0] = ob[0];
        rect[1] = ob[1];
        rect[2] = ob[2];
        rect[3] = ob[3];
        rad = 0.0f;
    } else {
        rect[2] = (float)(*(const int32_t*)(node + 0x58));
        rect[3] = (float)(*(const int32_t*)(node + 0x5c));
        float min_wh = (rect[2] < rect[3]) ? rect[2] : rect[3];
        rad = (min_wh > 0.0f) ? (min_wh * 0.25f) : 0.0f;
    }

    float w = rect[2] - rect[0];
    float h = rect[3] - rect[1];
    if (!custom_path && (w <= 0.5f || h <= 0.5f)) return 0;
    if (w > 0.0f && h > 0.0f) {
        float half_min = 0.5f * ((w < h) ? w : h);
        if (rad < 0.0f) rad = 0.0f;
        if (rad > half_min) rad = half_min;
    }

    uint64_t paint[12];
    for (int i = 0; i < 12; ++i) paint[i] = 0;
    sk_paint_init(paint);
    /* 开启 SkPaint::BitFields::fAntiAlias (bit 0) 与 fDither (bit 1) */
    *(uint32_t*)((uint8_t*)paint + 0x5c) |= 0x3U;

    if (mat_type != 0) {
        /*
         * 澎湃 OS 4 通透柔光玻璃 (MaterialMode$Bionics, mMaterialType == 1)：
         * 采用感知均衡透光衬底 (kSrcOver, ~62% 底层模糊色彩直通透射) + 单通道 DRRect 镜面高光边：
         * - 暗色壁纸/应用上方：卡片比底层略亮且完整透出底层暖橙/暗蓝等色调，绝不发灰；
         * - 纯白/高亮应用上方：自动将 191 亮白底层压暗至 ~139 冷调磨砂玻璃，保证纯白文字与图标高对比清晰可读；
         * - 彩色画面上方：62% 实时透射底层色彩，卡片背景随底部颜色动态变换；
         * - 全程仅 1 次 drawRoundRect + 1 次 drawDRRect，零离屏裁剪与零屏障，稳跑 120Hz。
         */
        const float* gp = (const float*)(bbp + 0x20c);
        float darker = 0.25f;
        float gr = 1.0f, gg = 1.0f, gb = 1.0f;
        float inner_mix = 0.30f;
        float overall_a = 1.0f;

        if (gp[19] > 0.0f || gp[0] > 0.0f) {
            overall_a = gp[18];
            if (!(overall_a > 0.001f)) {
                sk_paint_destroy(paint);
                return 0;
            }
            darker = clamp01(gp[7]);
            gr = clamp01(gp[11]);
            gg = clamp01(gp[12]);
            gb = clamp01(gp[13]);
            inner_mix = clamp01(gp[16]);
        }

        float vis_a = clamp01(overall_a) * elem_alpha;
        float t_act = clamp01((inner_mix - 0.30f) * 1.666667f);
        float t_def = 1.0f - t_act;

        if (t_def > 0.001f) {
            float base_rgba[4] = {
                0.19f * gr + 0.01f,
                0.21f * gg + 0.01f,
                0.26f * gb + 0.01f,
                clamp01((0.35f + 0.10f * darker) * vis_a * t_def)
            };
            fill_shape(canvas, custom_path, rect, rad, paint, base_rgba, 3 /* kSrcOver */);
        }

        if (t_act > 0.001f) {
            /* 激活态磁贴与滑轨填充：通透高亮冰白玻璃，匹配深色文字与高亮蓝标 */
            float act_rgba[4] = {
                0.97f * gr + 0.03f,
                0.98f * gg + 0.02f,
                1.00f * gb,
                clamp01(0.90f * vis_a * t_act)
            };
            fill_shape(canvas, custom_path, rect, rad, paint, act_rgba, 3 /* kSrcOver */);
        }

        const float* bp = (const float*)(bbp + 0x1a0);
        float rim_r = 0.96f, rim_g = 0.98f, rim_b = 1.0f;
        float rim_a = (0.42f * t_def + 0.56f * t_act) * vis_a;
        if ((bp[0] > 0.0f || bp[6] > 0.0f) && bp[5] > 0.01f) {
            rim_r = clamp01(bp[2] > 0.05f ? bp[2] : 0.96f);
            rim_g = clamp01(bp[3] > 0.05f ? bp[3] : 0.98f);
            rim_b = clamp01(bp[4] > 0.05f ? bp[4] : 1.0f);
        }
        if (!custom_path) {
            draw_glass_rim_fast(canvas, rect, rad, paint, rim_r, rim_g, rim_b, rim_a);
        }

        sk_paint_destroy(paint);
        return 1;
    }

    /*
     * 通知栏消息卡片与快捷弹窗 (mMaterialType == 0, BlendEntry 列表)：
     * 按 M106 的下限 L*_min (r 通道) 区分浅底黑字悬浮通知与通透白字柔光玻璃通知，
     * 并忽略中性 SoftLight (#ff818181/#ff919191) 的零偏移项，避免在亮白应用上泛白发灰。
     */
    size_t count = (size_t)(end - begin);
    if (count > 16) count = 16;

    int seen_106 = 0;
    const float inv255 = 1.0f / 255.0f;
    for (size_t i = 0; i < count; ++i) {
        uint32_t c = begin[i].argb;
        int32_t mode = begin[i].mode;
        float a = (float)((c >> 24) & 0xff) * inv255;
        if (a <= 0.001f) continue;

        float r = (float)((c >> 16) & 0xff) * inv255;
        float g = (float)((c >> 8) & 0xff) * inv255;
        float b = (float)(c & 0xff) * inv255;
        float rgba[4];

        if (mode == 106) {
            seen_106 = 1;
            float s_min = lab_l_to_srgb(r);
            if (s_min >= 0.50f) {
                /* 浅色悬浮/锁屏通知卡片（深色文字，如 #ffccfa00）：明亮冰白磨砂玻璃 */
                rgba[0] = 0.95f;
                rgba[1] = 0.96f;
                rgba[2] = 0.99f;
                rgba[3] = clamp01(0.82f * a * elem_alpha);
                fill_shape(canvas, custom_path, rect, rad, paint, rgba, 3 /* kSrcOver */);
            } else {
                /* 通透玻璃通知卡片（白色文字，如 #ff128f00）：60% 实时透出底层色彩并在白色应用上方保持高对比度 */
                rgba[0] = 0.19f;
                rgba[1] = 0.21f;
                rgba[2] = 0.26f;
                rgba[3] = clamp01(0.40f * a * elem_alpha);
                fill_shape(canvas, custom_path, rect, rad, paint, rgba, 3 /* kSrcOver */);
            }
        } else if (mode >= 0 && mode <= 12) {
            float eff_a = a * elem_alpha;
            if (seen_106 && mode == 3 && absf_inline(r - g) < 0.06f && absf_inline(g - b) < 0.06f && r < 0.45f) {
                if (eff_a > 0.08f) eff_a = 0.08f;
            }
            rgba[0] = r;
            rgba[1] = g;
            rgba[2] = b;
            rgba[3] = clamp01(eff_a);
            fill_shape(canvas, custom_path, rect, rad, paint, rgba, mode);
        } else if (mode > 12 && mode <= 28) {
            /* SoftLight/Overlay 在 0.50 附近 (#818181/#919191) 为恒等变换，仅对显著偏离中灰的项做轻量叠色 */
            float lum = 0.2126f * r + 0.7152f * g + 0.0722f * b;
            if (lum > 0.62f) {
                rgba[0] = r;
                rgba[1] = g;
                rgba[2] = b;
                rgba[3] = clamp01(0.45f * (lum - 0.50f) * a * elem_alpha);
                fill_shape(canvas, custom_path, rect, rad, paint, rgba, 12 /* kPlus */);
            } else if (lum < 0.38f) {
                rgba[0] = r * 0.5f;
                rgba[1] = g * 0.5f;
                rgba[2] = b * 0.5f;
                rgba[3] = clamp01(0.45f * (0.50f - lum) * a * elem_alpha);
                fill_shape(canvas, custom_path, rect, rad, paint, rgba, 3 /* kSrcOver */);
            }
        } else if (mode == 100 || mode == 107) {
            if (r > 0.58f || g > 0.58f || b > 0.58f) {
                rgba[0] = (r > 0.5f) ? (2.0f * (r - 0.5f)) : 0.0f;
                rgba[1] = (g > 0.5f) ? (2.0f * (g - 0.5f)) : 0.0f;
                rgba[2] = (b > 0.5f) ? (2.0f * (b - 0.5f)) : 0.0f;
                rgba[3] = clamp01(0.40f * a * elem_alpha);
                fill_shape(canvas, custom_path, rect, rad, paint, rgba, 12 /* kPlus */);
            } else if (r < 0.42f || g < 0.42f || b < 0.42f) {
                float avg = (r + g + b) * 0.333333f;
                float dk = clamp01(1.0f - 2.0f * avg);
                rgba[0] = 0.08f;
                rgba[1] = 0.10f;
                rgba[2] = 0.15f;
                rgba[3] = clamp01(0.32f * dk * a * elem_alpha);
                fill_shape(canvas, custom_path, rect, rad, paint, rgba, 3 /* kSrcOver */);
            }
        }
    }

    const float* bp = (const float*)(bbp + 0x1a0);
    if (!custom_path && (seen_106 || bp[0] > 0.0f || bp[6] > 0.0f)) {
        draw_glass_rim_fast(canvas, rect, rad, paint, 0.96f, 0.98f, 1.0f, 0.42f * elem_alpha);
    }

    sk_paint_destroy(paint);
    return 1;
}
"""

LINKER_SCRIPT = f"""
SECTIONS {{
    . = 0x{CAVE_ADDR:x};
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

sk_paint_init            = 0xd13e50;
sk_paint_destroy         = 0xd13eb0;
sk_paint_set_blend_mode  = 0xd12c50;
sk_paint_set_color       = 0xd12c80;
sk_canvas_draw_round_rect = 0xd15200;
sk_canvas_draw_drrect    = 0xd15218;
sk_canvas_draw_path      = 0xd15290;
sk_rrect_set_rect_xy     = 0xd12d58;

ext_451704 = 0x451704;
ext_4517ac = 0x4517ac;
ext_452c08 = 0x452c08;
ext_452ab4 = 0x452ab4;
ext_45849c = 0x45849c;

ext_44996c = 0x44996c;
ext_449990 = 0x449990;
ext_44c7d8 = 0x44c7d8;
ext_44c808 = 0x44c808;
ext_5ffb20 = 0x5ffb20;
ext_5ffb50 = 0x5ffb50;
ext_7353c8 = 0x7353c8;
ext_735010 = 0x735010;
ext_7c9964 = 0x7c9964;
ext_7c9988 = 0x7c9988;
ext_9b5cb0 = 0x9b5cb0;
ext_9b3cf0 = 0x9b3cf0;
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


def build_cave(ndk_bin: str) -> tuple[bytes, dict[str, int], str]:
    clang = os.path.join(ndk_bin, "aarch64-linux-android35-clang")
    lld = os.path.join(ndk_bin, "ld.lld")
    objcopy = os.path.join(ndk_bin, "llvm-objcopy")
    nm = os.path.join(ndk_bin, "llvm-nm")
    objdump = os.path.join(ndk_bin, "llvm-objdump")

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
            f.write(LINKER_SCRIPT)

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
        subprocess.run([lld, "-T", ld_path, asm_o, c_o, "-o", elf_out], check=True)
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

    if syms.get("cave_hook_1") != CAVE_ADDR:
        raise RuntimeError(
            f"Cave 首符号对齐偏移不一致: cave_hook_1=0x{syms.get('cave_hook_1', 0):x} != CAVE_ADDR=0x{CAVE_ADDR:x}"
        )
    if len(cave_bytes) > CAVE_MAX_SIZE:
        raise RuntimeError(f"Cave 超出容量: {len(cave_bytes)} > {CAVE_MAX_SIZE} bytes")
    return cave_bytes, syms, disasm


def write_c_header(
    emit_c_header: str,
    cave_bytes: bytes,
    hook_patches: list[tuple[int, int, int]],
    phdr_filesz_off: int = 0xD0,
    orig_filesz: int = 0x91BBA8,
) -> None:
    os.makedirs(os.path.dirname(os.path.abspath(emit_c_header)), exist_ok=True)
    with open(emit_c_header, "w", encoding="utf-8") as hf:
        hf.write("/* 由 scripts/patch-libhwui-blur.py 自动生成，请勿手工编辑 */\n")
        hf.write("#pragma once\n#include <stdint.h>\n\n")
        hf.write(f"#define HWUI_PHDR_FILESZ_OFF 0x{phdr_filesz_off:x}UL\n")
        hf.write(f"#define HWUI_ORIG_FILESZ 0x{orig_filesz:x}ULL\n")
        hf.write(f"#define HWUI_NEW_FILESZ 0x{LOAD2_NEW_FILESZ:x}ULL\n")
        hf.write(f"#define HWUI_CAVE_OFF 0x{CAVE_ADDR:x}UL\n")
        hf.write(f"#define HWUI_CAVE_END 0x{CAVE_END:x}UL\n\n")
        hf.write("typedef struct { uint32_t off; uint32_t orig; uint32_t repl; } HwuiHookPatch;\n")
        hf.write(f"static const HwuiHookPatch kHwuiHooks[{len(hook_patches)}] = {{\n")
        for addr, orig, repl in hook_patches:
            hf.write(f"    {{ 0x{addr:06x}U, 0x{orig:08x}U, 0x{repl:08x}U }},\n")
        hf.write("};\n\n")
        hf.write(f"static const uint8_t kHwuiCaveBytes[{len(cave_bytes)}] = {{\n    ")
        for idx, b in enumerate(cave_bytes):
            hf.write(f"0x{b:02x}, ")
            if (idx + 1) % 12 == 0 and idx + 1 < len(cave_bytes):
                hf.write("\n    ")
        hf.write("\n};\n")
    print(f"[+] 已生成启动期二进制补丁头文件: {emit_c_header} (cave={len(cave_bytes)} bytes)")


def emit_header_only(emit_c_header: str) -> None:
    ndk_bin = find_ndk_bin()
    cave_bytes, syms, disasm = build_cave(ndk_bin)
    hook_patches = [(addr, orig, encode_b(addr, syms[sym])) for addr, orig, sym in HOOK_SPECS]
    hook_patches.extend(INLINE_PATCH_SPECS)
    write_c_header(emit_c_header, cave_bytes, hook_patches)
    if os.environ.get("DUMP_DISASM") == "1":
        print(disasm)


def patch_elf(src_path: str, dst_path: str, emit_c_header: str | None = None) -> None:
    ndk_bin = find_ndk_bin()
    cave_bytes, syms, disasm = build_cave(ndk_bin)
    print(f"[+] Cave 编译完成: {len(cave_bytes)} / {CAVE_MAX_SIZE} bytes (0x{CAVE_ADDR:x}..0x{CAVE_ADDR + len(cave_bytes):x})")

    with open(src_path, "rb") as f:
        buf = bytearray(f.read())

    if buf[:4] != b"\x7fELF":
        raise RuntimeError("输入文件不是有效 ELF")

    e_phoff = struct.unpack_from("<Q", buf, 0x20)[0]
    e_phentsize, e_phnum = struct.unpack_from("<HH", buf, 0x36)

    # 定位可执行段 LOAD (vaddr=0x400000, flags=R E) 并扩展 filesz/memsz 覆盖整页尾部零空间
    patched_phdr_off = None
    orig_filesz = None
    for i in range(e_phnum):
        ph_off = e_phoff + i * e_phentsize
        p_type, p_flags, p_offset, p_vaddr, p_paddr, p_filesz, p_memsz, p_align = struct.unpack_from(
            "<IIQQQQQQ", buf, ph_off
        )
        if p_type == 1 and p_vaddr == 0x400000 and p_offset == 0x400000:
            if p_filesz != 0x91BBA8:
                raise RuntimeError(f"LOAD[0x400000] p_filesz 不匹配: 0x{p_filesz:x}")
            orig_filesz = p_filesz
            patched_phdr_off = ph_off
            struct.pack_into("<QQ", buf, ph_off + 0x20, LOAD2_NEW_FILESZ, LOAD2_NEW_MEMSZ)
            break

    if patched_phdr_off is None:
        raise RuntimeError("未找到 vaddr=0x400000 的 PT_LOAD 段")

    if any(b != 0 for b in buf[CAVE_ADDR:CAVE_END]):
        raise RuntimeError("目标 Cave 区间非全零，拒绝覆盖")

    hook_patches: list[tuple[int, int, int]] = []
    for addr, expected_insn, sym_name in HOOK_SPECS:
        actual_insn = struct.unpack_from("<I", buf, addr)[0]
        if actual_insn != expected_insn:
            raise RuntimeError(
                f"偏移 0x{addr:x} 指令校验失败: 实际 0x{actual_insn:08x}, 期望 0x{expected_insn:08x}"
            )
        target_addr = syms[sym_name]
        new_insn = encode_b(addr, target_addr)
        struct.pack_into("<I", buf, addr, new_insn)
        hook_patches.append((addr, expected_insn, new_insn))
        print(f"    hook 0x{addr:06x}: 0x{expected_insn:08x} -> 0x{new_insn:08x} (b {sym_name} @ 0x{target_addr:x})")

    for addr, expected_insn, new_insn in INLINE_PATCH_SPECS:
        actual_insn = struct.unpack_from("<I", buf, addr)[0]
        if actual_insn != expected_insn:
            raise RuntimeError(
                f"偏移 0x{addr:x} 指令校验失败: 实际 0x{actual_insn:08x}, 期望 0x{expected_insn:08x}"
            )
        struct.pack_into("<I", buf, addr, new_insn)
        hook_patches.append((addr, expected_insn, new_insn))
        print(f"    inline 0x{addr:06x}: 0x{expected_insn:08x} -> 0x{new_insn:08x}")

    buf[CAVE_ADDR : CAVE_ADDR + len(cave_bytes)] = cave_bytes

    os.makedirs(os.path.dirname(os.path.abspath(dst_path)), exist_ok=True)
    with open(dst_path, "wb") as f:
        f.write(buf)
    print(f"[+] 已写出修补后文件: {dst_path} ({len(buf)} bytes)")

    if emit_c_header:
        write_c_header(emit_c_header, cave_bytes, hook_patches, patched_phdr_off + 0x20, orig_filesz)

    if os.environ.get("DUMP_DISASM") == "1":
        print(disasm)


def main() -> None:
    parser = argparse.ArgumentParser(description="修补 HyperOS 4 libhwui.so 恢复无容器毛玻璃卡片背景")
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
