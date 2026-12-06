"""注入 libhwui.so Cave 区间的 CIE-LAB 毛玻璃半透明背景 C 合成源码。"""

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
            /*
             * 双边界自适应玻璃合成 (兼顾纯黑深色模式、高饱和彩色壁纸与纯白浅色应用)：
             * 1) kPlus (12) 暗部柔光提亮：在纯黑背景 (0,0,0) 上抬升至 ~(38,41,49) 冰雾暗玻璃，绝不死黑或泛灰；
             * 2) kDarken (16) 亮部上限收敛：在纯白应用上方将刺眼白底收敛至 ~(164,168,178) 冷银磨砂玻璃，
             *    确保纯白文字与图标锐利可读，而对暗部与彩色中低通道完全零衰减、完整透出底层鲜艳色度。
             */
            float lift_rgba[4] = {
                0.148f * gr,
                0.160f * gg,
                0.190f * gb,
                clamp01(vis_a * t_def)
            };
            fill_shape(canvas, custom_path, rect, rad, paint, lift_rgba, 12 /* kPlus */);

            float ceil_rgba[4] = {
                0.60f * gr,
                0.62f * gg,
                0.67f * gb,
                clamp01((0.78f + 0.12f * darker) * vis_a * t_def)
            };
            fill_shape(canvas, custom_path, rect, rad, paint, ceil_rgba, 16 /* kDarken */);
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
            float s_max = lab_l_to_srgb(g);
            if (s_min >= 0.50f) {
                /* 浅色悬浮/锁屏通知卡片（深色文字，如 #ffccfa00）：明亮冰白磨砂玻璃 */
                rgba[0] = 0.95f;
                rgba[1] = 0.96f;
                rgba[2] = 0.99f;
                rgba[3] = clamp01(0.84f * a * elem_alpha);
                fill_shape(canvas, custom_path, rect, rad, paint, rgba, 3 /* kSrcOver */);
            } else {
                /* 通透玻璃通知卡片（白色文字，如 #ff128f00）：按 [L*_min, L*_max] 双边界自适应黑白与彩色背景 */
                float lift = (s_min > 0.145f) ? s_min : 0.145f;
                rgba[0] = lift * 0.96f;
                rgba[1] = lift * 1.02f;
                rgba[2] = lift * 1.18f;
                rgba[3] = clamp01(a * elem_alpha);
                fill_shape(canvas, custom_path, rect, rad, paint, rgba, 12 /* kPlus */);

                float ceil_v = (s_max > 0.50f && s_max < 0.72f) ? (s_max + 0.06f) : 0.60f;
                rgba[0] = ceil_v * 0.97f;
                rgba[1] = ceil_v;
                rgba[2] = ceil_v * 1.07f;
                rgba[3] = clamp01(0.82f * a * elem_alpha);
                fill_shape(canvas, custom_path, rect, rad, paint, rgba, 16 /* kDarken */);
            }
        } else if (mode >= 0 && mode <= 12) {
            float eff_a = a * elem_alpha;
            if (seen_106 && mode == 3 && absf_inline(r - g) < 0.06f && absf_inline(g - b) < 0.06f && r < 0.52f) {
                continue;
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
