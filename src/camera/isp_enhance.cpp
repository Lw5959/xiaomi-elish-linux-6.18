/*
 * isp_enhance.cpp — 全分辨率边缘自适应去马赛克、3x3 亮度反锐化掩模 (USM) 与定点双线性缩放
 */

#include "camera_common.h"

#include <stdlib.h>
#include <string.h>
#include <algorithm>

namespace elish_cam {
namespace {

static inline void unpack_raw10_row(const uint8_t *src, uint32_t raw_w, uint16_t *dst) {
    uint32_t groups = raw_w / 4;
    for (uint32_t g = 0; g < groups; ++g) {
        const uint8_t *p = src + (size_t)g * 5;
        uint8_t lsb = p[4];
        dst[g * 4 + 0] = (uint16_t)(((uint16_t)p[0] << 2) | ((lsb >> 0) & 0x3U));
        dst[g * 4 + 1] = (uint16_t)(((uint16_t)p[1] << 2) | ((lsb >> 2) & 0x3U));
        dst[g * 4 + 2] = (uint16_t)(((uint16_t)p[2] << 2) | ((lsb >> 4) & 0x3U));
        dst[g * 4 + 3] = (uint16_t)(((uint16_t)p[3] << 2) | ((lsb >> 6) & 0x3U));
    }
}

/* 线性域白平衡 + 传感器到 sRGB 3x3 色彩校正矩阵 (Q8 定点) + Gamma 查表 */
static inline void apply_awb_ccm_gamma(int32_t r10, int32_t g10, int32_t b10,
                                       int32_t rg_q8, int32_t bg_q8,
                                       const uint8_t *lut, uint8_t *out_rgb) {
    int32_t rl = (std::max(0, r10 - 64) * rg_q8) >> 8;
    int32_t gl = std::max(0, g10 - 64);
    int32_t bl = (std::max(0, b10 - 64) * bg_q8) >> 8;

    /* 温和饱和度还原矩阵 (行和均为 256，中性灰白平衡严格保持不变):
     * [  346  -66  -24 ]
     * [  -38  332  -38 ]
     * [  -18  -74  348 ]
     */
    int32_t rc = ((346 * rl - 66 * gl - 24 * bl + 128) >> 8) + 64;
    int32_t gc = ((-38 * rl + 332 * gl - 38 * bl + 128) >> 8) + 64;
    int32_t bc = ((-18 * rl - 74 * gl + 348 * bl + 128) >> 8) + 64;

    out_rgb[0] = lut[std::clamp(rc, 0, 1023)];
    out_rgb[1] = lut[std::clamp(gc, 0, 1023)];
    out_rgb[2] = lut[std::clamp(bc, 0, 1023)];
}

} // namespace

/*
 * 拍照流 (HAL_PF_BLOB) 专用 1:1 原生全分辨率 (4208x3120 / 3280x2464) 边缘方向去马赛克：
 * 在 R/B 像素位置利用水平与垂直二阶拉普拉斯梯度自适应选择插值方向，消除文字与线条拉链伪影。
 */
void demosaic_fullres_bayer10p(const uint8_t *raw, uint32_t raw_stride,
                               uint32_t raw_w, uint32_t raw_h, bool is_bggr,
                               const IspState &isp, std::vector<uint8_t> &rgb_out) {
    if (!raw || raw_w < 8 || raw_h < 8) return;
    const uint8_t *lut = get_isp_gamma_lut();
    const int32_t rg_q8 = std::clamp((int32_t)(isp.r_gain * 256.0f), 160, 768);
    const int32_t bg_q8 = std::clamp((int32_t)(isp.b_gain * 256.0f), 160, 768);

    rgb_out.resize((size_t)raw_w * raw_h * 3);

    /* 5 行环形行缓冲，仅占用 ~42KB L1 缓存即可流式处理整幅 13MP RAW10 */
    std::vector<uint16_t> ring(5 * (size_t)raw_w);
    auto row_buf = [&](int slot) -> uint16_t * {
        return ring.data() + (size_t)(slot % 5) * raw_w;
    };

    for (uint32_t init_y = 0; init_y < 4 && init_y < raw_h; ++init_y) {
        unpack_raw10_row(raw + (size_t)init_y * raw_stride, raw_w, row_buf((int)init_y));
    }

    for (uint32_t y = 0; y < raw_h; ++y) {
        if (y + 2 < raw_h) {
            unpack_raw10_row(raw + (size_t)(y + 2) * raw_stride, raw_w, row_buf((int)(y + 2)));
        }
        const uint16_t *rm2 = row_buf((int)(y >= 2 ? y - 2 : y));
        const uint16_t *rm1 = row_buf((int)(y >= 1 ? y - 1 : y + 1));
        const uint16_t *r0  = row_buf((int)y);
        const uint16_t *rp1 = row_buf((int)(y + 1 < raw_h ? y + 1 : y - 1));
        const uint16_t *rp2 = row_buf((int)(y + 2 < raw_h ? y + 2 : y));

        uint8_t *dst = rgb_out.data() + (size_t)y * raw_w * 3;
        bool even_y = ((y & 1U) == 0);

        for (uint32_t x = 0; x < raw_w; ++x) {
            uint32_t xm2 = (x >= 2) ? (x - 2) : x;
            uint32_t xm1 = (x >= 1) ? (x - 1) : (x + 1);
            uint32_t xp1 = (x + 1 < raw_w) ? (x + 1) : (x - 1);
            uint32_t xp2 = (x + 2 < raw_w) ? (x + 2) : x;
            bool even_x = ((x & 1U) == 0);

            /*
             * GRBG (!is_bggr): (even_y, even_x)=G, (even_y, odd_x)=R, (odd_y, even_x)=B, (odd_y, odd_x)=G
             * BGGR ( is_bggr): (even_y, even_x)=B, (even_y, odd_x)=G, (odd_y, even_x)=G, (odd_y, odd_x)=R
             */
            bool at_g = (!is_bggr) ? (even_y == even_x) : (even_y != even_x);
            int32_t r10 = 0, g10 = 0, b10 = 0;

            if (at_g) {
                g10 = r0[x];
                int32_t h_avg = ((int32_t)r0[xm1] + (int32_t)r0[xp1]) >> 1;
                int32_t v_avg = ((int32_t)rm1[x] + (int32_t)rp1[x]) >> 1;
                bool h_is_r = (!is_bggr) ? even_y : !even_y;
                if (h_is_r) {
                    r10 = h_avg;
                    b10 = v_avg;
                } else {
                    r10 = v_avg;
                    b10 = h_avg;
                }
            } else {
                int32_t c = r0[x];
                int32_t dh = abs((int32_t)r0[xm1] - (int32_t)r0[xp1]) * 2 +
                             abs(2 * c - (int32_t)r0[xm2] - (int32_t)r0[xp2]);
                int32_t dv = abs((int32_t)rm1[x] - (int32_t)rp1[x]) * 2 +
                             abs(2 * c - (int32_t)rm2[x] - (int32_t)rp2[x]);
                if (dh * 4 < dv * 3) {
                    g10 = (((int32_t)r0[xm1] + (int32_t)r0[xp1]) >> 1) +
                          ((2 * c - (int32_t)r0[xm2] - (int32_t)r0[xp2]) >> 3);
                } else if (dv * 4 < dh * 3) {
                    g10 = (((int32_t)rm1[x] + (int32_t)rp1[x]) >> 1) +
                          ((2 * c - (int32_t)rm2[x] - (int32_t)rp2[x]) >> 3);
                } else {
                    g10 = ((int32_t)r0[xm1] + (int32_t)r0[xp1] +
                           (int32_t)rm1[x] + (int32_t)rp1[x] + 2) >> 2;
                }
                g10 = std::clamp(g10, 0, 1023);

                int32_t diag = ((int32_t)rm1[xm1] + (int32_t)rm1[xp1] +
                                (int32_t)rp1[xm1] + (int32_t)rp1[xp1] + 2) >> 2;
                bool is_r = (!is_bggr) ? even_y : !even_y;
                if (is_r) {
                    r10 = c;
                    b10 = diag;
                } else {
                    b10 = c;
                    r10 = diag;
                }
            }

            apply_awb_ccm_gamma(r10, g10, b10, rg_q8, bg_q8, lut, dst + (size_t)x * 3);
        }
    }

    /* 对全尺寸图像施加带噪声门限的 3x3 亮度锐化 (strength_q4 = 12 -> 0.75x) */
    sharpen_rgb_luma(rgb_out, raw_w, raw_h, 12);
}

/*
 * 仅针对亮度分量的带阈值 (coring=6) 3x3 反锐化掩模：
 * 强化文字笔画、睫毛与边缘对比度，同时抑制暗部平坦区域的传感器散粒噪声放大。
 */
void sharpen_rgb_luma(std::vector<uint8_t> &rgb, uint32_t w, uint32_t h, int strength_q4) {
    if (w < 4 || h < 4 || strength_q4 <= 0 || rgb.size() < (size_t)w * h * 3) return;

    std::vector<uint8_t> luma((size_t)w * h);
    const uint8_t *src = rgb.data();
    for (size_t i = 0, n = (size_t)w * h; i < n; ++i) {
        luma[i] = (uint8_t)((77U * src[i * 3 + 0] + 150U * src[i * 3 + 1] + 29U * src[i * 3 + 2]) >> 8);
    }

    for (uint32_t y = 1; y + 1 < h; ++y) {
        const uint8_t *lm1 = luma.data() + (size_t)(y - 1) * w;
        const uint8_t *l0  = luma.data() + (size_t)y * w;
        const uint8_t *lp1 = luma.data() + (size_t)(y + 1) * w;
        uint8_t *row = rgb.data() + (size_t)y * w * 3;

        for (uint32_t x = 1; x + 1 < w; ++x) {
            int32_t center = l0[x];
            int32_t blur = (center * 4 +
                            ((int32_t)l0[x - 1] + (int32_t)l0[x + 1] +
                             (int32_t)lm1[x] + (int32_t)lp1[x]) * 2 +
                            (int32_t)lm1[x - 1] + (int32_t)lm1[x + 1] +
                            (int32_t)lp1[x - 1] + (int32_t)lp1[x + 1] + 8) >> 4;
            int32_t diff = center - blur;
            if (diff > -6 && diff < 6) continue;
            int32_t delta = std::clamp((diff * strength_q4) >> 4, -38, 38);
            uint8_t *p = row + (size_t)x * 3;
            p[0] = (uint8_t)std::clamp((int32_t)p[0] + delta, 0, 255);
            p[1] = (uint8_t)std::clamp((int32_t)p[1] + delta, 0, 255);
            p[2] = (uint8_t)std::clamp((int32_t)p[2] + delta, 0, 255);
        }
    }
}

namespace {

struct BilinearAxisMap {
    std::vector<uint32_t> idx0;
    std::vector<uint32_t> idx1;
    std::vector<uint16_t> w1_q8;
};

static BilinearAxisMap build_bilinear_map(uint32_t src_len, uint32_t off, uint32_t crop_len,
                                          uint32_t dst_len, bool flip) {
    BilinearAxisMap m;
    m.idx0.resize(dst_len);
    m.idx1.resize(dst_len);
    m.w1_q8.resize(dst_len);
    for (uint32_t d = 0; d < dst_len; ++d) {
        uint32_t rd = flip ? (dst_len - 1 - d) : d;
        int64_t num = ((int64_t)(2 * rd + 1) * (int64_t)crop_len * 128) / (int64_t)dst_len - 128;
        int64_t pos_q8 = (int64_t)off * 256 + std::max<int64_t>(0, num);
        uint32_t i0 = std::min(src_len - 1, (uint32_t)(pos_q8 >> 8));
        uint32_t i1 = std::min(src_len - 1, i0 + 1);
        m.idx0[d] = i0;
        m.idx1[d] = i1;
        m.w1_q8[d] = (uint16_t)(pos_q8 & 0xff);
    }
    return m;
}

static inline void compute_center_crop(uint32_t src_w, uint32_t src_h,
                                       uint32_t dst_w, uint32_t dst_h,
                                       uint32_t &off_x, uint32_t &off_y,
                                       uint32_t &crop_w, uint32_t &crop_h) {
    crop_w = src_w;
    crop_h = src_h;
    if ((uint64_t)src_w * dst_h > (uint64_t)src_h * dst_w) {
        crop_w = std::max(1U, (uint32_t)(((uint64_t)src_h * dst_w) / dst_h));
    } else {
        crop_h = std::max(1U, (uint32_t)(((uint64_t)src_w * dst_h) / dst_w));
    }
    off_x = (src_w - crop_w) / 2;
    off_y = (src_h - crop_h) / 2;
}

} // namespace

/* 等宽高比居中裁剪 + Q8 定点双线性插值转换到 NV12 / NV21（消除最近邻锯齿与模糊感） */
void scale_rgb_to_nv12(const uint8_t *src_rgb, uint32_t src_w, uint32_t src_h,
                       bool flip_h, bool flip_v,
                       uint8_t *dst_y, uint32_t y_stride,
                       uint8_t *dst_uv, uint32_t uv_stride,
                       uint32_t dst_w, uint32_t dst_h, bool swap_uv) {
    if (!src_rgb || src_w == 0 || src_h == 0 || dst_w == 0 || dst_h == 0) return;
    uint32_t off_x = 0, off_y = 0, crop_w = src_w, crop_h = src_h;
    compute_center_crop(src_w, src_h, dst_w, dst_h, off_x, off_y, crop_w, crop_h);

    BilinearAxisMap xm = build_bilinear_map(src_w, off_x, crop_w, dst_w, flip_h);
    BilinearAxisMap ym = build_bilinear_map(src_h, off_y, crop_h, dst_h, flip_v);

    for (uint32_t y = 0; y < dst_h; ++y) {
        const uint8_t *srow0 = src_rgb + (size_t)ym.idx0[y] * src_w * 3;
        const uint8_t *srow1 = src_rgb + (size_t)ym.idx1[y] * src_w * 3;
        int32_t wy1 = ym.w1_q8[y];
        int32_t wy0 = 256 - wy1;
        uint8_t *yrow = dst_y + (size_t)y * y_stride;
        uint8_t *uvrow = ((y & 1U) == 0) ? (dst_uv + (size_t)(y >> 1) * uv_stride) : nullptr;

        for (uint32_t x = 0; x < dst_w; ++x) {
            size_t o0 = (size_t)xm.idx0[x] * 3;
            size_t o1 = (size_t)xm.idx1[x] * 3;
            int32_t wx1 = xm.w1_q8[x];
            int32_t wx0 = 256 - wx1;

            int32_t w00 = wx0 * wy0, w01 = wx1 * wy0;
            int32_t w10 = wx0 * wy1, w11 = wx1 * wy1;

            int32_t r = (srow0[o0 + 0] * w00 + srow0[o1 + 0] * w01 +
                         srow1[o0 + 0] * w10 + srow1[o1 + 0] * w11 + 32768) >> 16;
            int32_t g = (srow0[o0 + 1] * w00 + srow0[o1 + 1] * w01 +
                         srow1[o0 + 1] * w10 + srow1[o1 + 1] * w11 + 32768) >> 16;
            int32_t b = (srow0[o0 + 2] * w00 + srow0[o1 + 2] * w01 +
                         srow1[o0 + 2] * w10 + srow1[o1 + 2] * w11 + 32768) >> 16;

            int32_t yv = ((66 * r + 129 * g + 25 * b + 128) >> 8) + 16;
            yrow[x] = (uint8_t)std::clamp(yv, 16, 235);

            if (uvrow && ((x & 1U) == 0)) {
                int32_t cb = ((-38 * r - 74 * g + 112 * b + 128) >> 8) + 128;
                int32_t cr = ((112 * r - 94 * g - 18 * b + 128) >> 8) + 128;
                uint8_t u8 = (uint8_t)std::clamp(cb, 16, 240);
                uint8_t v8 = (uint8_t)std::clamp(cr, 16, 240);
                uvrow[x + 0] = swap_uv ? v8 : u8;
                uvrow[x + 1] = swap_uv ? u8 : v8;
            }
        }
    }
}

void scale_rgb_to_rgba(const uint8_t *src_rgb, uint32_t src_w, uint32_t src_h,
                       bool flip_h, bool flip_v,
                       uint8_t *dst_rgba, uint32_t stride_bytes,
                       uint32_t dst_w, uint32_t dst_h) {
    if (!src_rgb || src_w == 0 || src_h == 0 || dst_w == 0 || dst_h == 0) return;
    uint32_t off_x = 0, off_y = 0, crop_w = src_w, crop_h = src_h;
    compute_center_crop(src_w, src_h, dst_w, dst_h, off_x, off_y, crop_w, crop_h);

    BilinearAxisMap xm = build_bilinear_map(src_w, off_x, crop_w, dst_w, flip_h);
    BilinearAxisMap ym = build_bilinear_map(src_h, off_y, crop_h, dst_h, flip_v);

    for (uint32_t y = 0; y < dst_h; ++y) {
        const uint8_t *srow0 = src_rgb + (size_t)ym.idx0[y] * src_w * 3;
        const uint8_t *srow1 = src_rgb + (size_t)ym.idx1[y] * src_w * 3;
        int32_t wy1 = ym.w1_q8[y];
        int32_t wy0 = 256 - wy1;
        uint8_t *drow = dst_rgba + (size_t)y * stride_bytes;

        for (uint32_t x = 0; x < dst_w; ++x) {
            size_t o0 = (size_t)xm.idx0[x] * 3;
            size_t o1 = (size_t)xm.idx1[x] * 3;
            int32_t wx1 = xm.w1_q8[x];
            int32_t wx0 = 256 - wx1;

            int32_t w00 = wx0 * wy0, w01 = wx1 * wy0;
            int32_t w10 = wx0 * wy1, w11 = wx1 * wy1;

            drow[x * 4 + 0] = (uint8_t)((srow0[o0 + 0] * w00 + srow0[o1 + 0] * w01 +
                                         srow1[o0 + 0] * w10 + srow1[o1 + 0] * w11 + 32768) >> 16);
            drow[x * 4 + 1] = (uint8_t)((srow0[o0 + 1] * w00 + srow0[o1 + 1] * w01 +
                                         srow1[o0 + 1] * w10 + srow1[o1 + 1] * w11 + 32768) >> 16);
            drow[x * 4 + 2] = (uint8_t)((srow0[o0 + 2] * w00 + srow0[o1 + 2] * w01 +
                                         srow1[o0 + 2] * w10 + srow1[o1 + 2] * w11 + 32768) >> 16);
            drow[x * 4 + 3] = 255;
        }
    }
}

} // namespace elish_cam
