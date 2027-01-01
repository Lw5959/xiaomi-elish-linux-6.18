#pragma once

#include <stdint.h>

/*
 * elish_df_ipc.h — 6.18 原生 DisplayFeature HAL 与 elish618_composer3 DPU6 DSPP 之间的本地 IPC 协议
 *
 * 使用 SOCK_DGRAM (/dev/elish618_df.sock) 无连接数据报：
 *   - 任意一方重启后自动恢复，无断管/阻塞风险；
 *   - DisplayFeature 将色彩风格、色温 RGB、护眼档位 (0..255)、纸质模式 (0/1/2)、专业饱和度/伽马
 *     打包发送给 Composer3，由 DPU6 DSPP 硬件 (IGC + PCC 3x3 + GC 1D LUT) 零 GPU 开销执行。
 */

#define ELISH_DF_SOCK_PATH     "/dev/elish618_df.sock"
#define ELISH_DF_MAGIC         0x454C4446U /* "ELDF" */
#define ELISH_DF_VERSION       2U
#define ELISH_DF_EYECARE_MIN   0
#define ELISH_DF_EYECARE_MAX   255

enum ElishDfScheme : int32_t {
    ELISH_DF_SCHEME_VIVID    = 0, /* 自适应 / 生动（原生广色域） */
    ELISH_DF_SCHEME_SATURATE = 1, /* 鲜艳 / 增强对比度 */
    ELISH_DF_SCHEME_STANDARD = 2, /* 标准 / sRGB 原色 */
    ELISH_DF_SCHEME_P3       = 3, /* 专业 DCI-P3 原色 */
    ELISH_DF_SCHEME_D65      = 4, /* 原生广色域 + D65 白点 */
};

/* 对应原厂 /vendor/etc/mdss_dsi_k81_*_mi.xml <PaperMode> 的 paperCoeff0/1/2 */
enum ElishDfPaperMode : int32_t {
    ELISH_DF_PAPER_OFF   = 0, /* 单位矩阵 */
    ELISH_DF_PAPER_COLOR = 1, /* 经典彩色纸质护眼 (paperCoeff1) */
    ELISH_DF_PAPER_BW    = 2, /* 黑白纸质护眼 (paperCoeff2) */
};

struct ElishDfState {
    uint32_t magic;
    uint32_t version;
    int32_t  scheme;        /* enum ElishDfScheme */
    float    rgb_gain[3];   /* 白点色温增益（按原厂 unlimitedCT 与专业 RGB 计算） */
    int32_t  eyecare_level; /* 原厂护眼强度 0..255（对应 mdss_dsi_k81_*_mi.xml eyeCareCoeff0..8） */
    float    saturation;    /* 饱和度倍率（1.0 为中性，专业模式 [-50..50] 映射） */
    float    gamma_exp;     /* 相对 2.20 的伽马指数（专业模式 170..270 -> value/220.0） */
    int32_t  paper_mode;    /* enum ElishDfPaperMode (0/1/2) */
    int32_t  camera_bypass; /* 相机原色直通 (0/1) */
    int32_t  game_enhance;  /* 游戏显色增强 (0/1) */
};
