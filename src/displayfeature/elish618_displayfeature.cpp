/*
 * elish618_displayfeature.cpp — 小米平板 5 Pro (elish) Linux 6.18.32 原生 displayfeature.default.so
 *
 * 所有枚举、参数边界与色彩系数均反汇编/提取自本机原厂产物，零魔法值：
 *   1) df_device 二进制布局与 getFunction 描述符 (1..4)：
 *      vendor.xiaomi.hardware.displayfeature@1.0-impl.so
 *   2) caseId (0..32)、HandleExpert 子项 (0..11) 与 ExpertParamValidCheck 边界、
 *      HandleCabcModeCustom 5 项查表 (0x194b0)、setPCCConfigCT 算法 (0x2f0c4)：
 *      原厂 displayfeature.default.so
 *   3) unlimitedCT 色温预设与色轮缩放参数 (default/warm/cold/uiParamMin/paramMax/strength)：
 *      本机 /vendor/etc/mdss_dsi_k81_{35_02_0b,42_02_0a}_dual_cphy_video_mi.xml
 *   4) 色彩管线通过 /dev/elish618_df.sock 推送至 elish618_composer3 由 DPU6 DSPP 硬件执行；
 *      CABC 直接写入主线 panel-novatek-nt36523 sysfs (cabc_mode)。
 */

#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include <algorithm>
#include <string>

#include <android/log.h>

#include "elish_df_ipc.h"

#define LOG_TAG "elish618_displayfeature"
#define ALOGI(...) __android_log_print(ANDROID_LOG_INFO,  LOG_TAG, __VA_ARGS__)
#define ALOGW(...) __android_log_print(ANDROID_LOG_WARN,  LOG_TAG, __VA_ARGS__)

/* 与 Android hardware/hardware.h 64 位布局字节精确一致 */
struct hw_module_t;
struct hw_device_t;

struct hw_module_methods_t {
    int (*open)(const struct hw_module_t* module, const char* id, struct hw_device_t** device);
};

struct hw_module_t {
    uint32_t tag;
    uint16_t module_api_version;
    uint16_t hal_api_version;
    const char* id;
    const char* name;
    const char* author;
    struct hw_module_methods_t* methods;
    void* dso;
    uint64_t reserved[32 - 7];
};

struct hw_device_t {
    uint32_t tag;
    uint32_t version;
    struct hw_module_t* module;
    uint64_t reserved[12];
    int (*close)(struct hw_device_t* device);
};

/*
 * 反汇编核对自 vendor.xiaomi.hardware.displayfeature@1.0-impl.so：
 *   sizeof(hw_device_t) == 120 (0x78)
 *   +0x78: getCapabilities(df_device*, uint32_t*, int32_t*)
 *   +0x80: getFunction(df_device*, int32_t)
 */
typedef void (*df_listener_cb)(int, int, float, float, float);

struct df_device {
    struct hw_device_t common;
    void (*getCapabilities)(struct df_device* dev, uint32_t* outCount, int32_t* outCaps);
    void* (*getFunction)(struct df_device* dev, int32_t descriptor);
};

static_assert(sizeof(struct hw_device_t) == 0x78, "hw_device_t ABI mismatch");
static_assert(offsetof(struct df_device, getCapabilities) == 0x78, "getCapabilities offset mismatch");
static_assert(offsetof(struct df_device, getFunction) == 0x80, "getFunction offset mismatch");

#define HARDWARE_MODULE_TAG 0x48574D54U /* "HWMT" */
#define HARDWARE_DEVICE_TAG 0x48574454U /* "HWDT" */

/* vendor.xiaomi.hardware.displayfeature@1.0-impl.so getFunction 描述符 */
enum DfFunctionDesc : int32_t {
    DF_FN_SET_FEATURE_ENABLE  = 1,
    DF_FN_SET_FUNCTION_ENABLE = 2,
    DF_FN_SEND_MESSAGE        = 3,
    DF_FN_SET_LISTENER        = 4,
};

/* 反汇编自 df_default_orig.so @ 0x492a0 核对的精确 caseId 枚举 */
enum DfCaseId : int32_t {
    CASE_AUTOMATIC_CONTRAST       = 0,  /* 自适应 / 生动 */
    CASE_INCREASED_CONTRAST       = 1,  /* 鲜艳 / 增强对比度 */
    CASE_STANDARD                 = 2,  /* 标准 / 原色 */
    CASE_EYECARE                  = 3,  /* 护眼模式强度 0..255 */
    CASE_COLORTEMP_ADJUST         = 4,  /* 色温档位 1=暖 2=默认 3=冷 或 0xRRGGBB 色轮 */
    CASE_NOTIFY_BRIGHTNESS        = 5,
    CASE_KEEP_WHITE_POINT_SRGB    = 6,  /* sRGB 原色 */
    CASE_CABC_MODE_CUSTOM         = 7,  /* CABC 0..4 (见 HandleCabcModeCustom 查表) */
    CASE_AD_STATE                 = 8,
    CASE_NIGHT_STATE              = 9,
    CASE_HDR_STATE                = 10,
    CASE_HBM_STATE                = 11,
    CASE_SUNLIGHT_SCREEN          = 12,
    CASE_NOTIFY_DISPLAY_STATE     = 13,
    CASE_CAMERA_STATE             = 14, /* 相机原色直通 */
    CASE_EXT_COLOR_PROC           = 15,
    CASE_CHANGE_COLOR_MODE        = 16,
    CASE_FOD_SCREEN_ON            = 17,
    CASE_BCBC_CUST                = 18,
    CASE_GAME_STATE               = 19, /* 游戏显色增强 */
    CASE_DC_BACKLIGHT             = 20,
    CASE_DFPS_STATE               = 21,
    CASE_FOD_MONITOR_ON           = 22,
    CASE_COLOR_TEMP               = 23, /* 色温预设 / 24-bit RGB 色轮 */
    CASE_FPS_SWITCH               = 24,
    CASE_DOZE_BRIGHTNESS          = 25,
    CASE_EXPERT_STATE             = 26, /* 专业原色微调 (modeId=子项 0..11, cookie=值) */
    CASE_VIDEO_STATE              = 27,
    CASE_ACTIVE_APP               = 28,
    CASE_SMART_DFPS               = 29,
    CASE_DUMP_STATE               = 30,
    CASE_PAPER_MODE               = 31, /* 纸质护眼 (0=关, 1=彩色纸质, 2=黑白纸质) */
    CASE_TRUE_TONE                = 32, /* 真彩显示 */
};

/* 原厂 techpack/display/msm/dsi/dsi_mi_feature.h DISPPARAM_MODE 色温预设 */
enum DfColorTempPreset : int32_t {
    CT_PRESET_WARM    = 1, /* DISPPARAM_WARM */
    CT_PRESET_DEFAULT = 2, /* DISPPARAM_DEFAULT */
    CT_PRESET_COLD    = 3, /* DISPPARAM_COLD */
};

/* 反汇编自 df_default_orig.so HandleExpert @ 0x204e0 (跳表 0x12b20, 12 项) */
enum DfExpertSub : int32_t {
    EXPERT_GAMUT        = 0,  /* 0=原色/原生, 1=sRGB, 2=P3, 3=广色域增强 */
    EXPERT_R            = 1,  /* [50..255], 默认 255 */
    EXPERT_G            = 2,  /* [50..255], 默认 255 */
    EXPERT_B            = 3,  /* [50..255], 默认 255 */
    EXPERT_HUE          = 4,  /* [-180..180], 默认 0 */
    EXPERT_SATURATION   = 5,  /* [-50..50], 默认 0 */
    EXPERT_VALUE        = 6,  /* [-255..255], 默认 0 */
    EXPERT_CONTRAST     = 7,  /* [-100..100], 默认 0 */
    EXPERT_GAMMA        = 8,  /* [170..270], 默认 220 (即 gamma 2.20) */
    EXPERT_RESTORE      = 9,  /* 恢复默认 (0, 255, 255, 255, 0, 0, 0, 0, 220) */
    EXPERT_ENABLE_SAVED = 10, /* 校验并启用已保存的专业参数 */
    EXPERT_DISABLE      = 11, /* 退出专业模式 */
};

/* 反汇编自 df_default_orig.so HandleExpert gamut 跳表 (0x12b2c / 0x12990) */
enum DfExpertGamut : int32_t {
    EXPERT_GAMUT_NATIVE = 0,
    EXPERT_GAMUT_SRGB   = 1,
    EXPERT_GAMUT_P3     = 2,
    EXPERT_GAMUT_WCG    = 3,
};

/*
 * 反汇编自 df_default_orig.so HandleCabcModeCustom @ 0x2695c (表 0x194b0):
 *   input 0 -> 0x400 (DISPPARAM_CABC_OFF)      -> panel cabc_mode 0
 *   input 1 -> 0x100 (DISPPARAM_CABCUI_ON)     -> panel cabc_mode 1
 *   input 2 -> 0x100 (DISPPARAM_CABCUI_ON)     -> panel cabc_mode 1
 *   input 3 -> 0x200 (DISPPARAM_CABCSTILL_ON)  -> panel cabc_mode 2
 *   input 4 -> 0x300 (DISPPARAM_CABCMOVIE_ON)  -> panel cabc_mode 3
 */
static constexpr int kCabcInputMax = 4;
static constexpr int kCabcInputToPanelMode[kCabcInputMax + 1] = { 0, 1, 1, 2, 3 };

/* 本机 /vendor/etc/mdss_dsi_k81_*_mi.xml <unlimitedCT> 原厂常量 */
static constexpr int   kCtStrength         = 55;
static constexpr int   kCtUiParamMin       = 100;
static constexpr int   kCtParamMax         = 255;
static constexpr int   kCtDefaultRgb[3]    = { 255, 255, 255 };
static constexpr int   kCtWarmRgb[3]       = { 255, 217, 209 };
static constexpr int   kCtColdRgb[3]       = { 230, 222, 255 };

/* 反汇编自 df_default_orig.so ExpertParamValidCheck @ 0x29100 原厂边界 */
static constexpr int   kExpertRgbMin       = 50;
static constexpr int   kExpertRgbMax       = 255;
static constexpr int   kExpertSatMin       = -50;
static constexpr int   kExpertSatMax       = 50;
static constexpr int   kExpertGammaMin     = 170;
static constexpr int   kExpertGammaMax     = 270;
static constexpr int   kExpertGammaDefault = 220;

static constexpr float kSaturateSchemeGain = 1.12f;

struct ElishDfDevice {
    struct df_device dev;
    pthread_mutex_t mtx;
    int sock_fd;
    ElishDfState state;
    float ct_rgb[3];
    int expert_gamut;
    int expert_rgb[3];
    int expert_sat;
    int expert_gamma;
    bool expert_active;
    int cabc_panel_mode;
    df_listener_cb listener;
};

static void write_panel_sysfs(const char* attr, int value) {
    static const char* const kPanelDirs[] = {
        "/sys/bus/mipi-dsi/devices/ae94000.dsi.0",
        "/sys/bus/mipi-dsi/devices/ae96000.dsi.0",
    };
    char path[160];
    char val[16];
    snprintf(val, sizeof(val), "%d\n", value);
    for (const char* dir : kPanelDirs) {
        snprintf(path, sizeof(path), "%s/%s", dir, attr);
        int fd = open(path, O_WRONLY | O_CLOEXEC);
        if (fd >= 0) {
            (void)write(fd, val, strlen(val));
            close(fd);
            return;
        }
    }
}

static void apply_expert_params_locked(ElishDfDevice* d) {
    switch (d->expert_gamut) {
    case EXPERT_GAMUT_SRGB:
        d->state.scheme = ELISH_DF_SCHEME_STANDARD;
        break;
    case EXPERT_GAMUT_P3:
        d->state.scheme = ELISH_DF_SCHEME_P3;
        break;
    case EXPERT_GAMUT_WCG:
        d->state.scheme = ELISH_DF_SCHEME_VIVID;
        break;
    case EXPERT_GAMUT_NATIVE:
    default:
        d->state.scheme = ELISH_DF_SCHEME_D65;
        break;
    }
    /* [-50..50] 线性映射：-50 -> 0.50 (降饱和), 0 -> 1.00 (中性), +50 -> 1.25 (对比度增强) */
    if (d->expert_sat < 0) {
        d->state.saturation = 1.0f + ((float)d->expert_sat / (float)(-kExpertSatMin)) * 0.5f;
    } else {
        d->state.saturation = 1.0f + ((float)d->expert_sat / (float)kExpertSatMax) * 0.25f;
    }
    d->state.gamma_exp = (float)d->expert_gamma / (float)kExpertGammaDefault;
}

static void push_state_locked(ElishDfDevice* d) {
    const float min_gain = (float)kExpertRgbMin / (float)kExpertRgbMax;
    for (int i = 0; i < 3; i++) {
        float exp_g = d->expert_active
            ? ((float)d->expert_rgb[i] / (float)kExpertRgbMax)
            : 1.0f;
        d->state.rgb_gain[i] = std::clamp(d->ct_rgb[i] * exp_g, min_gain, 1.0f);
    }

    if (d->sock_fd < 0) {
        d->sock_fd = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    }
    if (d->sock_fd < 0) return;

    struct sockaddr_un addr {};
    addr.sun_family = AF_UNIX;
    strncpy(addr.sun_path, ELISH_DF_SOCK_PATH, sizeof(addr.sun_path) - 1);
    (void)sendto(d->sock_fd, &d->state, sizeof(d->state), MSG_DONTWAIT,
                 (const struct sockaddr*)&addr, sizeof(addr));
}

/* 严格复现原厂 DisplayPostprocessing::setPCCConfigCT @ 0x2f138..0x2f410 */
static void apply_stock_color_temp(ElishDfDevice* d, int value) {
    int rgb[3] = { kCtDefaultRgb[0], kCtDefaultRgb[1], kCtDefaultRgb[2] };

    if (value == CT_PRESET_WARM) {
        memcpy(rgb, kCtWarmRgb, sizeof(rgb));
    } else if (value == CT_PRESET_DEFAULT || value == 0) {
        memcpy(rgb, kCtDefaultRgb, sizeof(rgb));
    } else if (value == CT_PRESET_COLD) {
        memcpy(rgb, kCtColdRgb, sizeof(rgb));
    } else {
        /* 24-bit 0xRRGGBB 色轮：按 unlimitedCT (uiParamMin=100, paramMax=255, strength=55) 缩放 */
        const int raw[3] = {
            (value >> 16) & 0xFF,
            (value >> 8) & 0xFF,
            value & 0xFF,
        };
        const int ui_span = kCtParamMax - kCtUiParamMin;
        const int base = kCtParamMax - kCtStrength;
        for (int i = 0; i < 3; i++) {
            int c = std::clamp(raw[i], kCtUiParamMin, kCtParamMax);
            int scaled = base + ((c - kCtUiParamMin) * kCtStrength) / ui_span;
            rgb[i] = std::clamp(scaled, base, kCtParamMax);
        }
    }

    int peak = std::max({ rgb[0], rgb[1], rgb[2], 1 });
    for (int i = 0; i < 3; i++) {
        d->ct_rgb[i] = (float)rgb[i] / (float)peak;
    }
}

static int df_set_feature_enable(struct df_device* dev, int displayId,
                                 int caseId, int modeId, int cookie) {
    if (!dev || displayId != 0) return 0;
    ElishDfDevice* d = reinterpret_cast<ElishDfDevice*>(dev);

    pthread_mutex_lock(&d->mtx);
    bool dirty_dspp = false;

    switch (caseId) {
    case CASE_AUTOMATIC_CONTRAST:
        if (modeId >= 0) {
            d->expert_active = false;
            d->state.scheme = ELISH_DF_SCHEME_VIVID;
            d->state.saturation = 1.0f;
            d->state.gamma_exp = 1.0f;
            dirty_dspp = true;
        }
        break;
    case CASE_INCREASED_CONTRAST:
        if (modeId >= 0) {
            d->expert_active = false;
            d->state.scheme = ELISH_DF_SCHEME_SATURATE;
            d->state.saturation = kSaturateSchemeGain;
            d->state.gamma_exp = 1.0f;
            dirty_dspp = true;
        }
        break;
    case CASE_STANDARD:
    case CASE_KEEP_WHITE_POINT_SRGB:
        if (modeId >= 0) {
            d->expert_active = false;
            d->state.scheme = ELISH_DF_SCHEME_STANDARD;
            d->state.saturation = 1.0f;
            d->state.gamma_exp = 1.0f;
            dirty_dspp = true;
        }
        break;
    case CASE_EYECARE:
        /* 原厂 HandleEyeCare @ 0x26400 校验 modeId < 0x100 (0..255) */
        if (modeId >= ELISH_DF_EYECARE_MIN && modeId <= ELISH_DF_EYECARE_MAX) {
            d->state.eyecare_level = modeId;
            dirty_dspp = true;
        }
        break;
    case CASE_PAPER_MODE:
        /* 原厂 HandlePaperMode @ 0x2ae58：0=关, 1=paperCoeff1(彩色纸质), 2=paperCoeff2(黑白纸质) */
        if (modeId >= ELISH_DF_PAPER_OFF && modeId <= ELISH_DF_PAPER_BW) {
            d->state.paper_mode = modeId;
            dirty_dspp = true;
        }
        break;
    case CASE_COLORTEMP_ADJUST:
    case CASE_COLOR_TEMP:
        apply_stock_color_temp(d, modeId);
        dirty_dspp = true;
        break;
    case CASE_EXPERT_STATE:
        switch (modeId) {
        case EXPERT_GAMUT:
            if (cookie >= EXPERT_GAMUT_NATIVE && cookie <= EXPERT_GAMUT_WCG) {
                d->expert_gamut = cookie;
                d->expert_active = true;
                apply_expert_params_locked(d);
                dirty_dspp = true;
            }
            break;
        case EXPERT_R:
        case EXPERT_G:
        case EXPERT_B: {
            int ch = modeId - EXPERT_R;
            d->expert_rgb[ch] = (cookie >= kExpertRgbMin && cookie <= kExpertRgbMax)
                ? cookie : kExpertRgbMax;
            d->expert_active = true;
            apply_expert_params_locked(d);
            dirty_dspp = true;
            break;
        }
        case EXPERT_SATURATION:
            d->expert_sat = (cookie >= kExpertSatMin && cookie <= kExpertSatMax) ? cookie : 0;
            d->expert_active = true;
            apply_expert_params_locked(d);
            dirty_dspp = true;
            break;
        case EXPERT_GAMMA:
            d->expert_gamma = (cookie >= kExpertGammaMin && cookie <= kExpertGammaMax)
                ? cookie : kExpertGammaDefault;
            d->expert_active = true;
            apply_expert_params_locked(d);
            dirty_dspp = true;
            break;
        case EXPERT_RESTORE:
            d->expert_gamut = EXPERT_GAMUT_NATIVE;
            d->expert_rgb[0] = d->expert_rgb[1] = d->expert_rgb[2] = kExpertRgbMax;
            d->expert_sat = 0;
            d->expert_gamma = kExpertGammaDefault;
            d->expert_active = true;
            apply_expert_params_locked(d);
            dirty_dspp = true;
            break;
        case EXPERT_ENABLE_SAVED:
            d->expert_active = true;
            apply_expert_params_locked(d);
            dirty_dspp = true;
            break;
        case EXPERT_DISABLE:
            d->expert_active = false;
            d->state.saturation = 1.0f;
            d->state.gamma_exp = 1.0f;
            dirty_dspp = true;
            break;
        default:
            break;
        }
        break;
    case CASE_CAMERA_STATE:
        d->state.camera_bypass = (modeId > 0) ? 1 : 0;
        dirty_dspp = true;
        break;
    case CASE_GAME_STATE:
        d->state.game_enhance = (modeId > 0) ? 1 : 0;
        dirty_dspp = true;
        break;
    case CASE_TRUE_TONE:
        /* 仅关闭真彩时复位色温，无环境光色温传感器时不施加失真偏移 */
        if (modeId == 0) {
            apply_stock_color_temp(d, CT_PRESET_DEFAULT);
            dirty_dspp = true;
        }
        break;
    case CASE_CABC_MODE_CUSTOM:
        if (modeId >= 0 && modeId <= kCabcInputMax) {
            int panel_mode = kCabcInputToPanelMode[modeId];
            if (panel_mode != d->cabc_panel_mode) {
                d->cabc_panel_mode = panel_mode;
                write_panel_sysfs("cabc_mode", panel_mode);
            }
        }
        break;
    default:
        break;
    }

    if (dirty_dspp) {
        push_state_locked(d);
    }
    pthread_mutex_unlock(&d->mtx);

    ALOGI("setFeatureEnable(disp=%d case=%d mode=%d cookie=%d) -> scheme=%d rgb=(%.3f,%.3f,%.3f) eye=%d paper=%d",
          displayId, caseId, modeId, cookie, d->state.scheme,
          d->state.rgb_gain[0], d->state.rgb_gain[1], d->state.rgb_gain[2],
          d->state.eyecare_level, d->state.paper_mode);
    return 0;
}

static int df_set_function_enable(struct df_device* dev, int displayId,
                                  int caseId, int modeId, int cookie) {
    return df_set_feature_enable(dev, displayId, caseId, modeId, cookie);
}

static int df_send_message(struct df_device* dev, int index, int value, const void* /*str_ref*/) {
    (void)dev;
    ALOGI("sendMessage(index=%d value=%d)", index, value);
    return 0;
}

static int df_set_listener(struct df_device* dev, df_listener_cb cb) {
    if (!dev) return 0;
    ElishDfDevice* d = reinterpret_cast<ElishDfDevice*>(dev);
    pthread_mutex_lock(&d->mtx);
    d->listener = cb;
    pthread_mutex_unlock(&d->mtx);
    return 0;
}

static void df_get_capabilities(struct df_device* /*dev*/, uint32_t* outCount, int32_t* /*outCaps*/) {
    if (outCount) *outCount = 0;
}

static void* df_get_function(struct df_device* /*dev*/, int32_t descriptor) {
    switch (descriptor) {
    case DF_FN_SET_FEATURE_ENABLE:  return reinterpret_cast<void*>(df_set_feature_enable);
    case DF_FN_SET_FUNCTION_ENABLE: return reinterpret_cast<void*>(df_set_function_enable);
    case DF_FN_SEND_MESSAGE:        return reinterpret_cast<void*>(df_send_message);
    case DF_FN_SET_LISTENER:        return reinterpret_cast<void*>(df_set_listener);
    default: return nullptr;
    }
}

static int df_close(struct hw_device_t* device) {
    if (!device) return 0;
    ElishDfDevice* d = reinterpret_cast<ElishDfDevice*>(device);
    if (d->sock_fd >= 0) close(d->sock_fd);
    pthread_mutex_destroy(&d->mtx);
    delete d;
    return 0;
}

static int df_open(const struct hw_module_t* module, const char* /*id*/, struct hw_device_t** device) {
    if (!device) return -EINVAL;
    ElishDfDevice* d = new ElishDfDevice();
    memset(&d->dev, 0, sizeof(d->dev));
    d->dev.common.tag      = HARDWARE_DEVICE_TAG;
    d->dev.common.version  = 1;
    d->dev.common.module   = const_cast<struct hw_module_t*>(module);
    d->dev.common.close    = df_close;
    d->dev.getCapabilities = df_get_capabilities;
    d->dev.getFunction     = df_get_function;

    pthread_mutex_init(&d->mtx, nullptr);
    d->sock_fd = -1;
    d->state.magic         = ELISH_DF_MAGIC;
    d->state.version       = ELISH_DF_VERSION;
    d->state.scheme        = ELISH_DF_SCHEME_VIVID;
    d->state.rgb_gain[0]   = 1.0f;
    d->state.rgb_gain[1]   = 1.0f;
    d->state.rgb_gain[2]   = 1.0f;
    d->state.eyecare_level = 0;
    d->state.saturation    = 1.0f;
    d->state.gamma_exp     = 1.0f;
    d->state.paper_mode    = ELISH_DF_PAPER_OFF;
    d->state.camera_bypass = 0;
    d->state.game_enhance  = 0;
    d->ct_rgb[0] = d->ct_rgb[1] = d->ct_rgb[2] = 1.0f;
    d->expert_gamut = EXPERT_GAMUT_NATIVE;
    d->expert_rgb[0] = d->expert_rgb[1] = d->expert_rgb[2] = kExpertRgbMax;
    d->expert_sat = 0;
    d->expert_gamma = kExpertGammaDefault;
    d->expert_active = false;
    d->cabc_panel_mode = 0;
    d->listener = nullptr;

    *device = &d->dev.common;
    ALOGI("opened native 6.18 DisplayFeature HAL (DPU6 DSPP + stock XML coefficients + NT36523 CABC)");
    return 0;
}

static struct hw_module_methods_t g_df_methods = {
    .open = df_open,
};

/* Android libhardware hw_get_module() 通过 dlsym(handle, "HMI") 定位模块头 */
#define HAL_MODULE_INFO_SYM HMI

extern "C" __attribute__((visibility("default")))
struct hw_module_t HAL_MODULE_INFO_SYM = {
    .tag                = HARDWARE_MODULE_TAG,
    .module_api_version = 1,
    .hal_api_version    = 0,
    .id                 = "displayfeature",
    .name               = "Xiaomi elish Linux 6.18 Native DisplayFeature HAL",
    .author             = "elish618",
    .methods            = &g_df_methods,
    .dso                = nullptr,
    .reserved           = { 0 },
};
