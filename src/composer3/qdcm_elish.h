#pragma once

#include <fcntl.h>
#include <math.h>
#include <stdint.h>
#include <string.h>
#include <unistd.h>
#include <algorithm>

/*
 * qdcm_elish.h — 小米平板 5 Pro Wi-Fi (elish) 原厂 QDCM 与 DisplayFeature DPU6 DSPP 硬件校色
 *
 * 所有矩阵与多项式均取自本机原厂只读配置文件：
 *   1) QDCM 3D LUT / D65 白点：
 *      - /vendor/etc/qdcm_calib_data_xiaomi_42_02_0a_video_mode_dual_dsi_cphy_panel.xml (CSOT)
 *      - /vendor/etc/qdcm_calib_data_xiaomi_35_02_0b_video_mode_dual_dsi_cphy_panel.xml (BOE)
 *   2) 护眼 3x3 多项式与纸质模式 3x3 矩阵：
 *      - /vendor/etc/mdss_dsi_k81_42_02_0a_dual_cphy_video_mi.xml (BOE/CSOT 一致)
 *      - 公式核对自原厂 displayfeature.default.so:
 *          DisplayPostprocessing::setPCCConfigEyeCare() @ 0x2f798
 *          DisplayPostprocessing::setPCCConfigPaperMode() @ 0x304cc
 */

namespace elish_qdcm {

enum class PanelProfile : int {
    NATIVE     = 0,   /* 原生广色域（单位矩阵） */
    SRGB       = 7,   /* AIDL ColorMode::SRGB (7) */
    DISPLAY_P3 = 9,   /* AIDL ColorMode::DISPLAY_P3 (9) */
    D65_WHITE  = 100, /* 仅做 D65 白点校准（保留原生广色域，供 persist.elish618.qdcm=d65 使用） */
};

/* 与 UAPI struct drm_color_ctm 完全一致：S31.32 符号幅值格式 */
struct DrmColorCtmBlob {
    uint64_t matrix[9];
};

/* 与 UAPI struct drm_color_lut 完全一致：16-bit 无符号定点数 */
struct DrmColorLutEntry {
    uint16_t red;
    uint16_t green;
    uint16_t blue;
    uint16_t reserved;
};

/* DPU6 DSPP 硬件 LUT 点数（核对自 Linux 6.18 dpu_hw_dspp.c） */
static constexpr uint32_t kDpuDegammaLutSize = 256;
static constexpr uint32_t kDpuGammaLutSize   = 1024;
static constexpr double   kDrmLutMaxU16      = 65535.0;

/* IEC 61966-2-1 标准 sRGB 传输函数常量 */
static constexpr double kSrgbEotfThreshold = 0.04045;
static constexpr double kSrgbOetfThreshold = 0.0031308;
static constexpr double kSrgbLinearSlope   = 12.92;
static constexpr double kSrgbOffset        = 0.055;
static constexpr double kSrgbScale         = 1.055;
static constexpr double kSrgbGamma         = 2.4;

/* ITU-R BT.709-6 线性亮度权重（用于饱和度矩阵） */
static constexpr float kBt709LumaR = 0.2126f;
static constexpr float kBt709LumaG = 0.7152f;
static constexpr float kBt709LumaB = 0.0722f;

/* UAPI DRM CTM S31.32 与主线 DPU6 CONVERT_S3_15 边界 */
static constexpr double   kDrmCtmS31_32Scale = 4294967296.0; /* 2^32 */
static constexpr uint64_t kDrmCtmMagMask     = 0x7FFFFFFFFFFFFFFFULL;
static constexpr float    kDpuS3_15MaxCoeff  = 3.95f;
static constexpr float    kDpuNonNegTol      = -0.02f;

/* 专业模式合法边界（核对自 df_default_orig.so ExpertParamValidCheck @ 0x29100） */
static constexpr float kExpertRgbGainMin  = 50.0f / 255.0f;
static constexpr float kExpertGammaMinExp = 170.0f / 220.0f;
static constexpr float kExpertGammaMaxExp = 270.0f / 220.0f;
static constexpr float kDsppSCurveMax     = 0.16f;

/* 原厂 /vendor/etc/mdss_dsi_k81_*_mi.xml <eyeCare> 参数 */
static constexpr int    kStockEyeCareMaxLevel   = 255;
static constexpr int    kStockEyeCareStartLevel = 58;
static constexpr double kStockEyeCareMaxCct     = 7000.0;
static constexpr double kStockEyeCareMinCct     = 4000.0;
static constexpr double kStockEyeCareCubic[9][4] = {
    { -4.928e-12,  7.184e-08, -2.851e-04,  1.145e+00 }, /* eyeCareCoeff0 */
    { -6.080e-13,  1.734e-08, -1.774e-04,  6.187e-01 }, /* eyeCareCoeff1 */
    {  5.632e-14, -9.018e-10,  1.132e-06,  1.822e-02 }, /* eyeCareCoeff2 */
    {  2.429e-14, -6.914e-10,  7.057e-06, -2.457e-02 }, /* eyeCareCoeff3 */
    { -4.356e-12,  5.555e-08, -1.188e-04,  5.654e-01 }, /* eyeCareCoeff4 */
    {  2.303e-15, -4.873e-11,  3.038e-07, -5.263e-04 }, /* eyeCareCoeff5 */
    { -9.717e-15,  1.705e-10, -5.199e-07, -1.541e-03 }, /* eyeCareCoeff6 */
    { -1.324e-13,  2.436e-09, -9.525e-06, -8.931e-03 }, /* eyeCareCoeff7 */
    { -7.213e-12,  1.086e-07, -3.350e-04,  4.252e-01 }, /* eyeCareCoeff8 */
};

/* 原厂 /vendor/etc/mdss_dsi_k81_*_mi.xml <PaperMode> 3x3 矩阵（全非负） */
static constexpr float kStockPaperColor[9] = {
    0.686f, 0.262f, 0.052f,
    0.146f, 0.816f, 0.038f,
    0.080f, 0.268f, 0.652f,
};
static constexpr float kStockPaperBw[9] = {
    0.218f, 0.693f, 0.089f,
    0.218f, 0.693f, 0.089f,
    0.218f, 0.693f, 0.089f,
};

/* 生成标准 IEC 61966-2-1 sRGB EOTF（非线性 -> 线性光），用于 DSPP IGC 256 点 1D LUT */
static inline void fill_srgb_degamma_lut(DrmColorLutEntry* lut, uint32_t count) {
    if (!lut || count < 2) return;
    for (uint32_t i = 0; i < count; i++) {
        const double x = (double)i / (double)(count - 1);
        const double y = (x <= kSrgbEotfThreshold)
            ? (x / kSrgbLinearSlope)
            : pow((x + kSrgbOffset) / kSrgbScale, kSrgbGamma);
        const double clamped = std::clamp(y, 0.0, 1.0);
        const uint16_t v = (uint16_t)llround(clamped * kDrmLutMaxU16);
        lut[i] = { v, v, v, 0 };
    }
}

/* 生成标准 IEC 61966-2-1 sRGB OETF（线性光 -> 面板伽马），支持专业伽马与对比度平滑 S 曲线 */
static inline void fill_srgb_gamma_lut(DrmColorLutEntry* lut, uint32_t count,
                                       float gamma_exp = 1.0f, float s_curve = 0.0f) {
    if (!lut || count < 2) return;
    const double g = std::clamp((double)gamma_exp, (double)kExpertGammaMinExp, (double)kExpertGammaMaxExp);
    const double sc = std::clamp((double)s_curve, 0.0, (double)kDsppSCurveMax);
    for (uint32_t i = 0; i < count; i++) {
        const double x = (double)i / (double)(count - 1);
        double y = (x <= kSrgbOetfThreshold)
            ? (kSrgbLinearSlope * x)
            : (kSrgbScale * pow(x, 1.0 / kSrgbGamma) - kSrgbOffset);
        if (fabs(g - 1.0) > 1e-3 && y > 0.0 && y < 1.0) {
            y = pow(y, g);
        }
        if (sc > 1e-4 && y > 0.0 && y < 1.0) {
            /* 三次 Hermite S 曲线 (3y^2 - 2y^3)，端点 0/1 严格不动 */
            const double smooth = y * y * (3.0 - 2.0 * y);
            y = y * (1.0 - sc) + smooth * sc;
        }
        const double clamped = std::clamp(y, 0.0, 1.0);
        const uint16_t v = (uint16_t)llround(clamped * kDrmLutMaxU16);
        lut[i] = { v, v, v, 0 };
    }
}

static inline void mul_mat3(const float a[9], const float b[9], float out[9]) {
    float tmp[9] = {};
    for (int r = 0; r < 3; r++) {
        for (int c = 0; c < 3; c++) {
            float sum = 0.0f;
            for (int k = 0; k < 3; k++) {
                sum += a[r * 3 + k] * b[k * 3 + c];
            }
            tmp[r * 3 + c] = std::max(0.0f, sum);
        }
    }
    memcpy(out, tmp, sizeof(tmp));
}

/* 按原厂 DisplayPostprocessing::setPCCConfigEyeCare (0x2f798) 精确计算护眼 3x3 矩阵 */
static inline void build_stock_eyecare_matrix(int level, float out[9]) {
    const int lv = std::clamp(level, 0, kStockEyeCareMaxLevel);
    if (lv == 0) {
        static constexpr float kEyeId[9] = { 1,0,0, 0,1,0, 0,0,1 };
        memcpy(out, kEyeId, sizeof(kEyeId));
        return;
    }

    auto eval_cubic = [](double cct, float m[9]) {
        for (int i = 0; i < 9; i++) {
            const auto& c = kStockEyeCareCubic[i];
            double v = ((c[0] * cct + c[1]) * cct + c[2]) * cct + c[3];
            /* DPU6 CONVERT_S3_15 要求非负；原厂交叉负项极小（> -0.017），归零误差 <0.004 */
            m[i] = (float)std::max(0.0, v);
        }
    };

    if (lv > kStockEyeCareStartLevel) {
        const double span = (double)(kStockEyeCareMaxLevel - kStockEyeCareStartLevel);
        const double cct = kStockEyeCareMaxCct -
            ((kStockEyeCareMaxCct - kStockEyeCareMinCct) / span) * (double)(lv - kStockEyeCareStartLevel);
        eval_cubic(cct, out);
    } else {
        float m_start[9] = {};
        eval_cubic(kStockEyeCareMaxCct, m_start);
        const float t = (float)lv / (float)kStockEyeCareStartLevel;
        for (int i = 0; i < 9; i++) {
            const float id = (i % 4 == 0) ? 1.0f : 0.0f;
            out[i] = std::max(0.0f, id + (m_start[i] - id) * t);
        }
    }
}

/* 在非负线性空间将原厂色温、护眼多项式、纸质矩阵与饱和度叠加到面板 3x3 矩阵 */
static inline void apply_df_tuning_to_matrix(float m[9],
                                             const float rgb_gain[3],
                                             int eyecare_level,
                                             int paper_mode,
                                             float saturation) {
    /* 1. 色温与专业 RGB 增益（对角阵） */
    const float diag_m[9] = {
        std::clamp(rgb_gain[0], kExpertRgbGainMin, 1.0f), 0.0f, 0.0f,
        0.0f, std::clamp(rgb_gain[1], kExpertRgbGainMin, 1.0f), 0.0f,
        0.0f, 0.0f, std::clamp(rgb_gain[2], kExpertRgbGainMin, 1.0f),
    };
    mul_mat3(m, diag_m, m);

    /* 2. 原厂护眼 3x3 多项式矩阵 */
    if (eyecare_level > 0) {
        float eye_m[9] = {};
        build_stock_eyecare_matrix(eyecare_level, eye_m);
        mul_mat3(m, eye_m, m);
    }

    /* 3. 原厂纸质护眼 3x3 矩阵（1=彩色纸质 paperCoeff1，2=黑白纸质 paperCoeff2） */
    if (paper_mode == 1) {
        mul_mat3(m, kStockPaperColor, m);
    } else if (paper_mode == 2) {
        mul_mat3(m, kStockPaperBw, m);
    }

    /* 4. 降低饱和度时通过非负 BT.709 混合矩阵在 PCC 硬件直出（增饱和度走 GC S 曲线） */
    const float sat = std::clamp(saturation, 0.0f, 1.0f);
    if (sat < 0.999f) {
        const float inv = 1.0f - sat;
        const float sat_m[9] = {
            sat + inv * kBt709LumaR, inv * kBt709LumaG,       inv * kBt709LumaB,
            inv * kBt709LumaR,       sat + inv * kBt709LumaG, inv * kBt709LumaB,
            inv * kBt709LumaR,       inv * kBt709LumaG,       sat + inv * kBt709LumaB,
        };
        mul_mat3(m, sat_m, m);
    }
}

static inline bool detect_boe_panel_from_cmdline() {
    int fd = open("/proc/cmdline", O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    char buf[4096] = {};
    ssize_t n = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if (n <= 0) return false;
    buf[n] = '\0';
    return strstr(buf, "35_02_0b") != nullptr;
}

static inline void get_panel_qdcm_matrix(bool is_boe, PanelProfile mode, float out[9]) {
    static constexpr float kIdentity[9] = {
        1.0f, 0.0f, 0.0f,
        0.0f, 1.0f, 0.0f,
        0.0f, 0.0f, 1.0f,
    };
    /* CSOT 42_02_0a 原厂 D65 sRGB 色域收敛矩阵（每行和精确匹配 D65 白点 1.0000 / 0.9648 / 0.9140） */
    static constexpr float kCsotSrgb[9] = {
        0.77487f, 0.18792f, 0.03721f,
        0.03454f, 0.93026f, 0.00000f,
        0.01650f, 0.05262f, 0.84488f,
    };
    /* CSOT 42_02_0a 原厂 D65 DCI-P3 校准矩阵 */
    static constexpr float kCsotP3[9] = {
        0.94745f, 0.01598f, 0.03657f,
        0.00577f, 0.95903f, 0.00000f,
        0.00102f, 0.00000f, 0.91298f,
    };
    static constexpr float kCsotD65[9] = {
        1.00000f, 0.00000f, 0.00000f,
        0.00000f, 0.96480f, 0.00000f,
        0.00000f, 0.00000f, 0.91400f,
    };

    /* BOE 35_02_0b 原厂 D65 sRGB 色域收敛矩阵（每行和精确匹配 D65 白点 1.0000 / 0.9765 / 0.8983） */
    static constexpr float kBoeSrgb[9] = {
        0.76794f, 0.19812f, 0.03394f,
        0.03542f, 0.94108f, 0.00000f,
        0.01608f, 0.05865f, 0.82357f,
    };
    /* BOE 35_02_0b 原厂 D65 DCI-P3 校准矩阵 */
    static constexpr float kBoeP3[9] = {
        0.93163f, 0.03210f, 0.03627f,
        0.00645f, 0.97005f, 0.00000f,
        0.00087f, 0.00000f, 0.89743f,
    };
    static constexpr float kBoeD65[9] = {
        1.00000f, 0.00000f, 0.00000f,
        0.00000f, 0.97650f, 0.00000f,
        0.00000f, 0.00000f, 0.89830f,
    };

    const float* src = kIdentity;
    switch (mode) {
        case PanelProfile::SRGB:
            src = is_boe ? kBoeSrgb : kCsotSrgb;
            break;
        case PanelProfile::DISPLAY_P3:
            src = is_boe ? kBoeP3 : kCsotP3;
            break;
        case PanelProfile::D65_WHITE:
            src = is_boe ? kBoeD65 : kCsotD65;
            break;
        case PanelProfile::NATIVE:
        default:
            src = kIdentity;
            break;
    }
    memcpy(out, src, sizeof(float) * 9);
}

/*
 * 复合 Android HWC 4x4 列主序色彩变换矩阵与面板 3x3 行主序 QDCM 矩阵。
 * Linux 6.18 主线 dpu_crtc.c 的 CONVERT_S3_15 不支持负系数，也无平移偏移寄存器。
 */
static inline bool compose_dpu_ctm(const float panel_m[9],
                                   const float* android_m16,
                                   DrmColorCtmBlob* out_blob) {
    float a[9] = {
        1.0f, 0.0f, 0.0f,
        0.0f, 1.0f, 0.0f,
        0.0f, 0.0f, 1.0f,
    };
    if (android_m16) {
        /* Android HWC 4x4 为列主序：平移向量在 [12..14]，底行在 [3,7,11,15] */
        if (fabsf(android_m16[12]) > 1e-4f || fabsf(android_m16[13]) > 1e-4f ||
            fabsf(android_m16[14]) > 1e-4f || fabsf(android_m16[15] - 1.0f) > 1e-3f) {
            return false;
        }
        for (int r = 0; r < 3; r++) {
            for (int c = 0; c < 3; c++) {
                a[r * 3 + c] = android_m16[c * 4 + r];
            }
        }
    }

    float c[9] = {};
    for (int r = 0; r < 3; r++) {
        for (int col = 0; col < 3; col++) {
            float sum = 0.0f;
            for (int k = 0; k < 3; k++) {
                sum += panel_m[r * 3 + k] * a[k * 3 + col];
            }
            if (sum < kDpuNonNegTol || sum > kDpuS3_15MaxCoeff) return false;
            c[r * 3 + col] = std::max(0.0f, sum);
        }
    }

    for (int i = 0; i < 9; i++) {
        uint64_t mag = (uint64_t)llround((double)c[i] * kDrmCtmS31_32Scale);
        out_blob->matrix[i] = mag & kDrmCtmMagMask;
    }
    return true;
}

} // namespace elish_qdcm
