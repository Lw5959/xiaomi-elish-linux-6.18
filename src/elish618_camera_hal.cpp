/*
 * elish618_camera_hal.cpp — 小米平板 5 Pro (elish) Linux 6.18.32 主线 V4L2/MediaController Camera HAL3
 *
 * 架构与职责：
 * 1. 对接主线 Linux 6.18.32 `qcom-camss` Media Controller 拓扑与前后置 CSI-2 传感器子设备：
 *    - Camera 0 (后置主摄): OmniVision OV13B10 (&cci0_i2c0 @ 0x10 -> csiphy1 -> csid0 -> vfe0_rdi0 -> vfe0_video0)
 *    - Camera 1 (前置相机): OmniVision OV8856  (&cci1_i2c1 @ 0x10 -> csiphy4 -> csid1 -> vfe1_rdi0 -> vfe1_video0)
 * 2. 提供标准 Android Camera Module 2.4 (`HMI`) 与 Camera Device HAL 3.2 接口，直接由原厂
 *    `/vendor/bin/hw/android.hardware.camera.provider@2.4-service_64` 加载。
 * 3. 通过导出 `HandleImporter::importBuffer/freeBuffer` 兼容符号配合服务侧 `LD_PRELOAD`，
 *    直接克隆/释放主线 `elish618_native_handle_t` DMA-BUF 句柄，绕开已淘汰的 4.19 私有 `IMapper@4.0`。
 * 4. 内置轻量实时软 ISP（MIPI RAW10 解包、黑电平扣除、灰度世界平滑 AWB、闭环 AE、双线性去马赛克、
 *    sRGB Gamma LUT、任意流尺寸缩放、NV12/NV21/YV12/RGBA 输出及自带 EXIF 的基线 JPEG 编码）。
 */

#include "include/hardware_camera3.h"
#include "elish618_gralloc.h"

#include <android/log.h>
#include <camera/NdkCameraMetadataTags.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/dma-buf.h>
#include <linux/media.h>
#include <linux/v4l2-mediabus.h>
#include <linux/v4l2-subdev.h>
#include <linux/videodev2.h>
#include <math.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/system_properties.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#define LOG_TAG "elish618_camhal"
#define ALOGI(...) __android_log_print(ANDROID_LOG_INFO, LOG_TAG, __VA_ARGS__)
#define ALOGW(...) __android_log_print(ANDROID_LOG_WARN, LOG_TAG, __VA_ARGS__)
#define ALOGE(...) __android_log_print(ANDROID_LOG_ERROR, LOG_TAG, __VA_ARGS__)

#ifndef V4L2_PIX_FMT_SGRBG10P
#define V4L2_PIX_FMT_SGRBG10P v4l2_fourcc('p', 'g', 'A', 'A')
#endif
#ifndef V4L2_PIX_FMT_SBGGR10P
#define V4L2_PIX_FMT_SBGGR10P v4l2_fourcc('p', 'B', 'A', 'A')
#endif
#ifndef MEDIA_BUS_FMT_SGRBG10_1X10
#define MEDIA_BUS_FMT_SGRBG10_1X10 0x300a
#endif
#ifndef MEDIA_BUS_FMT_SBGGR10_1X10
#define MEDIA_BUS_FMT_SBGGR10_1X10 0x3007
#endif

#define GRALLOC_USAGE_SW_WRITE_OFTEN   0x00000030U
#define GRALLOC_USAGE_HW_CAMERA_WRITE  0x00020000U

/* NDK 公开头未导出的两个 HAL 内部静态元数据标签（与 AOSP system/camera_metadata_tags.h 一致） */
#define ELISH_JPEG_MAX_SIZE                 (ACAMERA_JPEG_START + 8)
#define ELISH_REQUEST_MAX_NUM_INPUT_STREAMS (ACAMERA_REQUEST_START + 8)

/* 小米系统相机 (MiuiCamera) CameraCapabilities 初始化与前后置角色映射所需的 Vendor Tag (0x80000000+) */
#define ELISH_VTAG_BASE                     0x80000000U
#define ELISH_VTAG_ROLE_CAMERA_ID           (ELISH_VTAG_BASE + 0)
#define ELISH_VTAG_ROLE_CAMERA_IDS          (ELISH_VTAG_BASE + 1)
#define ELISH_VTAG_XIAOMI_ASD_ENABLED       (ELISH_VTAG_BASE + 2)
#define ELISH_VTAG_XIAOMI_HDR_ENABLED       (ELISH_VTAG_BASE + 3)
#define ELISH_VTAG_XIAOMI_VIDEO_STAB        (ELISH_VTAG_BASE + 4)
#define ELISH_VTAG_COUNT                    5

/* ============================================================================
 * 1. VNDK v30 HandleImporter 符号桥接（供 camera.device@3.2..3.5-impl.so 直接导入 elish618 句柄）
 * ============================================================================ */
extern "C" {

__attribute__((visibility("default")))
void _ZN7android8hardware6camera6common4V1_06helper14HandleImporter16initializeLockedEv(void * /*self*/) {
}

__attribute__((visibility("default")))
void _ZN7android8hardware6camera6common4V1_06helper14HandleImporter7cleanupEv(void * /*self*/) {
}

__attribute__((visibility("default")))
bool _ZN7android8hardware6camera6common4V1_06helper14HandleImporter12importBufferERPK13native_handle(
    void * /*self*/, const native_handle_t *&buffer) {
    if (!buffer || (buffer->numFds == 0 && buffer->numInts == 0)) {
        buffer = nullptr;
        return true;
    }
    const native_handle_t *cloned = native_handle_clone(buffer);
    if (!cloned) {
        ALOGE("HandleImporter::importBuffer native_handle_clone failed");
        buffer = nullptr;
        return false;
    }
    buffer = cloned;
    return true;
}

__attribute__((visibility("default")))
void _ZN7android8hardware6camera6common4V1_06helper14HandleImporter10freeBufferEPK13native_handle(
    void * /*self*/, const native_handle_t *buffer) {
    if (buffer) {
        native_handle_close(buffer);
        native_handle_delete(const_cast<native_handle_t *>(buffer));
    }
}

} // extern "C"

namespace {

/* 加载完成后即刻清理 LD_PRELOAD，避免同进程其他库派生 /system/bin/sh 时触发跨 Bionic 命名空间告警 */
__attribute__((constructor))
static void elish_camhal_clear_preload(void) {
    unsetenv("LD_PRELOAD");
}

/* ============================================================================
 * 2. 自包含基线 JPEG 编码器 (ITU-T.81 YCbCr 4:2:0 + 标准霍夫曼表 + EXIF APP1 方向头)
 * ============================================================================ */

static const uint8_t kStdLumQuant[64] = {
    16, 11, 10, 16, 24,  40,  51,  61,
    12, 12, 14, 19, 26,  58,  60,  55,
    14, 13, 16, 24, 40,  57,  69,  56,
    14, 17, 22, 29, 51,  87,  80,  62,
    18, 22, 37, 56, 68, 109, 103,  77,
    24, 35, 55, 64, 81, 104, 113,  92,
    49, 64, 78, 87, 103, 121, 120, 101,
    72, 92, 95, 98, 112, 100, 103,  99
};

static const uint8_t kStdChromQuant[64] = {
    17, 18, 24, 47, 99, 99, 99, 99,
    18, 21, 26, 66, 99, 99, 99, 99,
    24, 26, 56, 99, 99, 99, 99, 99,
    47, 66, 99, 99, 99, 99, 99, 99,
    99, 99, 99, 99, 99, 99, 99, 99,
    99, 99, 99, 99, 99, 99, 99, 99,
    99, 99, 99, 99, 99, 99, 99, 99,
    99, 99, 99, 99, 99, 99, 99, 99
};

static const uint8_t kZigZag[64] = {
     0,  1,  8, 16,  9,  2,  3, 10,
    17, 24, 32, 25, 18, 11,  4,  5,
    12, 19, 26, 33, 40, 48, 41, 34,
    27, 20, 13,  6,  7, 14, 21, 28,
    35, 42, 49, 56, 57, 50, 43, 36,
    29, 22, 15, 23, 30, 37, 44, 51,
    58, 59, 52, 45, 38, 31, 39, 46,
    53, 60, 61, 54, 47, 55, 62, 63
};

static const uint8_t kBitsDcLum[17]   = {0, 0, 1, 5, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0, 0, 0};
static const uint8_t kValDcLum[12]    = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11};
static const uint8_t kBitsDcChrom[17] = {0, 0, 3, 1, 1, 1, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0};
static const uint8_t kValDcChrom[12]  = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11};

static const uint8_t kBitsAcLum[17] = {0, 0, 2, 1, 3, 3, 2, 4, 3, 5, 5, 4, 4, 0, 0, 1, 0x7d};
static const uint8_t kValAcLum[162] = {
    0x01, 0x02, 0x03, 0x00, 0x04, 0x11, 0x05, 0x12, 0x21, 0x31, 0x41, 0x06, 0x13, 0x51, 0x61, 0x07,
    0x22, 0x71, 0x14, 0x32, 0x81, 0x91, 0xa1, 0x08, 0x23, 0x42, 0xb1, 0xc1, 0x15, 0x52, 0xd1, 0xf0,
    0x24, 0x33, 0x62, 0x72, 0x82, 0x09, 0x0a, 0x16, 0x17, 0x18, 0x19, 0x1a, 0x25, 0x26, 0x27, 0x28,
    0x29, 0x2a, 0x34, 0x35, 0x36, 0x37, 0x38, 0x39, 0x3a, 0x43, 0x44, 0x45, 0x46, 0x47, 0x48, 0x49,
    0x4a, 0x53, 0x54, 0x55, 0x56, 0x57, 0x58, 0x59, 0x5a, 0x63, 0x64, 0x65, 0x66, 0x67, 0x68, 0x69,
    0x6a, 0x73, 0x74, 0x75, 0x76, 0x77, 0x78, 0x79, 0x7a, 0x83, 0x84, 0x85, 0x86, 0x87, 0x88, 0x89,
    0x8a, 0x92, 0x93, 0x94, 0x95, 0x96, 0x97, 0x98, 0x99, 0x9a, 0xa2, 0xa3, 0xa4, 0xa5, 0xa6, 0xa7,
    0xa8, 0xa9, 0xaa, 0xb2, 0xb3, 0xb4, 0xb5, 0xb6, 0xb7, 0xb8, 0xb9, 0xba, 0xc2, 0xc3, 0xc4, 0xc5,
    0xc6, 0xc7, 0xc8, 0xc9, 0xca, 0xd2, 0xd3, 0xd4, 0xd5, 0xd6, 0xd7, 0xd8, 0xd9, 0xda, 0xe1, 0xe2,
    0xe3, 0xe4, 0xe5, 0xe6, 0xe7, 0xe8, 0xe9, 0xea, 0xf1, 0xf2, 0xf3, 0xf4, 0xf5, 0xf6, 0xf7, 0xf8,
    0xf9, 0xfa
};

static const uint8_t kBitsAcChrom[17] = {0, 0, 2, 1, 2, 4, 4, 3, 4, 7, 5, 4, 4, 0, 1, 2, 0x77};
static const uint8_t kValAcChrom[162] = {
    0x00, 0x01, 0x02, 0x03, 0x11, 0x04, 0x05, 0x21, 0x31, 0x06, 0x12, 0x41, 0x51, 0x07, 0x61, 0x71,
    0x13, 0x22, 0x32, 0x81, 0x08, 0x14, 0x42, 0x91, 0xa1, 0xb1, 0xc1, 0x09, 0x23, 0x33, 0x52, 0xf0,
    0x15, 0x62, 0x72, 0xd1, 0x0a, 0x16, 0x24, 0x34, 0xe1, 0x25, 0xf1, 0x17, 0x18, 0x19, 0x1a, 0x26,
    0x27, 0x28, 0x29, 0x2a, 0x35, 0x36, 0x37, 0x38, 0x39, 0x3a, 0x43, 0x44, 0x45, 0x46, 0x47, 0x48,
    0x49, 0x4a, 0x53, 0x54, 0x55, 0x56, 0x57, 0x58, 0x59, 0x5a, 0x63, 0x64, 0x65, 0x66, 0x67, 0x68,
    0x69, 0x6a, 0x73, 0x74, 0x75, 0x76, 0x77, 0x78, 0x79, 0x7a, 0x82, 0x83, 0x84, 0x85, 0x86, 0x87,
    0x88, 0x89, 0x8a, 0x92, 0x93, 0x94, 0x95, 0x96, 0x97, 0x98, 0x99, 0x9a, 0xa2, 0xa3, 0xa4, 0xa5,
    0xa6, 0xa7, 0xa8, 0xa9, 0xaa, 0xb2, 0xb3, 0xb4, 0xb5, 0xb6, 0xb7, 0xb8, 0xb9, 0xba, 0xc2, 0xc3,
    0xc4, 0xc5, 0xc6, 0xc7, 0xc8, 0xc9, 0xca, 0xd2, 0xd3, 0xd4, 0xd5, 0xd6, 0xd7, 0xd8, 0xd9, 0xda,
    0xe2, 0xe3, 0xe4, 0xe5, 0xe6, 0xe7, 0xe8, 0xe9, 0xea, 0xf2, 0xf3, 0xf4, 0xf5, 0xf6, 0xf7, 0xf8,
    0xf9, 0xfa
};

struct HuffCode {
    uint16_t code;
    uint8_t len;
};

static void build_huff_table(const uint8_t bits[17], const uint8_t *vals, HuffCode out[256]) {
    memset(out, 0, sizeof(HuffCode) * 256);
    uint16_t code = 0;
    int k = 0;
    for (int len = 1; len <= 16; ++len) {
        for (int i = 0; i < bits[len]; ++i) {
            out[vals[k]] = {code, (uint8_t)len};
            ++code;
            ++k;
        }
        code <<= 1;
    }
}

struct JpegBitWriter {
    uint8_t *dst;
    size_t cap;
    size_t pos;
    uint32_t bit_buf;
    int bit_cnt;
    bool overflow;

    void put_byte(uint8_t b) {
        if (pos < cap) {
            dst[pos++] = b;
        } else {
            overflow = true;
        }
    }

    void put_be16(uint16_t v) {
        put_byte((uint8_t)(v >> 8));
        put_byte((uint8_t)(v & 0xff));
    }

    void put_bits(uint16_t bits, int len) {
        bit_buf = (bit_buf << len) | (bits & ((1U << len) - 1U));
        bit_cnt += len;
        while (bit_cnt >= 8) {
            bit_cnt -= 8;
            uint8_t b = (uint8_t)((bit_buf >> bit_cnt) & 0xffU);
            put_byte(b);
            if (b == 0xff) {
                put_byte(0x00);
            }
        }
    }

    void flush_bits() {
        if (bit_cnt > 0) {
            uint16_t pad = (uint16_t)((1U << (8 - bit_cnt)) - 1U);
            put_bits(pad, 8 - bit_cnt);
        }
    }
};

/* AAN 8x8 快速整数离散余弦变换（定点缩放 8 bit） */
static void fdct_8x8(int32_t blk[64]) {
    for (int i = 0; i < 8; ++i) {
        int32_t *r = blk + i * 8;
        int32_t tmp0 = r[0] + r[7];
        int32_t tmp7 = r[0] - r[7];
        int32_t tmp1 = r[1] + r[6];
        int32_t tmp6 = r[1] - r[6];
        int32_t tmp2 = r[2] + r[5];
        int32_t tmp5 = r[2] - r[5];
        int32_t tmp3 = r[3] + r[4];
        int32_t tmp4 = r[3] - r[4];

        int32_t tmp10 = tmp0 + tmp3;
        int32_t tmp13 = tmp0 - tmp3;
        int32_t tmp11 = tmp1 + tmp2;
        int32_t tmp12 = tmp1 - tmp2;

        r[0] = tmp10 + tmp11;
        r[4] = tmp10 - tmp11;
        int32_t z1 = ((tmp12 + tmp13) * 181) >> 8; /* 0.70710678 */
        r[2] = tmp13 + z1;
        r[6] = tmp13 - z1;

        tmp10 = tmp4 + tmp5;
        tmp11 = tmp5 + tmp6;
        tmp12 = tmp6 + tmp7;
        int32_t z5 = ((tmp10 - tmp12) * 98) >> 8;  /* 0.38268343 */
        int32_t z2 = ((tmp10 * 139) >> 8) + z5;    /* 0.54119610 */
        int32_t z4 = ((tmp12 * 334) >> 8) + z5;    /* 1.30656296 */
        int32_t z3 = (tmp11 * 181) >> 8;
        int32_t z11 = tmp7 + z3;
        int32_t z13 = tmp7 - z3;
        r[5] = z13 + z2;
        r[3] = z13 - z2;
        r[1] = z11 + z4;
        r[7] = z11 - z4;
    }

    for (int i = 0; i < 8; ++i) {
        int32_t *c = blk + i;
        int32_t tmp0 = c[0 * 8] + c[7 * 8];
        int32_t tmp7 = c[0 * 8] - c[7 * 8];
        int32_t tmp1 = c[1 * 8] + c[6 * 8];
        int32_t tmp6 = c[1 * 8] - c[6 * 8];
        int32_t tmp2 = c[2 * 8] + c[5 * 8];
        int32_t tmp5 = c[2 * 8] - c[5 * 8];
        int32_t tmp3 = c[3 * 8] + c[4 * 8];
        int32_t tmp4 = c[3 * 8] - c[4 * 8];

        int32_t tmp10 = tmp0 + tmp3;
        int32_t tmp13 = tmp0 - tmp3;
        int32_t tmp11 = tmp1 + tmp2;
        int32_t tmp12 = tmp1 - tmp2;

        c[0 * 8] = tmp10 + tmp11;
        c[4 * 8] = tmp10 - tmp11;
        int32_t z1 = ((tmp12 + tmp13) * 181) >> 8;
        c[2 * 8] = tmp13 + z1;
        c[6 * 8] = tmp13 - z1;

        tmp10 = tmp4 + tmp5;
        tmp11 = tmp5 + tmp6;
        tmp12 = tmp6 + tmp7;
        int32_t z5 = ((tmp10 - tmp12) * 98) >> 8;
        int32_t z2 = ((tmp10 * 139) >> 8) + z5;
        int32_t z4 = ((tmp12 * 334) >> 8) + z5;
        int32_t z3 = (tmp11 * 181) >> 8;
        int32_t z11 = tmp7 + z3;
        int32_t z13 = tmp7 - z3;
        c[5 * 8] = z13 + z2;
        c[3 * 8] = z13 - z2;
        c[1 * 8] = z11 + z4;
        c[7 * 8] = z11 - z4;
    }
}

static inline int bit_magnitude_cat(int v) {
    unsigned int uv = (v < 0) ? (unsigned int)(-v) : (unsigned int)v;
    return uv ? (32 - __builtin_clz(uv)) : 0;
}

static void encode_du(JpegBitWriter &bw, int32_t blk[64], const int32_t qdiv[64],
                      int32_t &last_dc, const HuffCode dc_tbl[256], const HuffCode ac_tbl[256]) {
    /* AAN 输出幅度需除以 8 (右移 3)，结合量化表四舍五入 */
    static const int32_t kAanScale[8] = {
        256, 355, 334, 301, 256, 201, 139, 71
    };

    fdct_8x8(blk);

    int32_t zz[64];
    for (int i = 0; i < 64; ++i) {
        int r = i >> 3;
        int c = i & 7;
        int32_t scaled = (blk[i] * 256) / ((kAanScale[r] * kAanScale[c]) >> 5);
        int32_t q = qdiv[i];
        int32_t v = (scaled >= 0) ? ((scaled + (q >> 1)) / q) : -((-scaled + (q >> 1)) / q);
        zz[kZigZag[i]] = std::clamp<int32_t>(v, -1023, 1023);
    }

    int32_t diff = zz[0] - last_dc;
    last_dc = zz[0];
    int cat = bit_magnitude_cat(diff);
    bw.put_bits(dc_tbl[cat].code, dc_tbl[cat].len);
    if (cat > 0) {
        uint16_t mag = (diff > 0) ? (uint16_t)diff : (uint16_t)((1 << cat) - 1 + diff);
        bw.put_bits(mag, cat);
    }

    int zero_run = 0;
    for (int k = 1; k < 64; ++k) {
        int32_t v = zz[k];
        if (v == 0) {
            ++zero_run;
        } else {
            while (zero_run >= 16) {
                bw.put_bits(ac_tbl[0xF0].code, ac_tbl[0xF0].len);
                zero_run -= 16;
            }
            int ac_cat = bit_magnitude_cat(v);
            int sym = (zero_run << 4) | ac_cat;
            bw.put_bits(ac_tbl[sym].code, ac_tbl[sym].len);
            uint16_t mag = (v > 0) ? (uint16_t)v : (uint16_t)((1 << ac_cat) - 1 + v);
            bw.put_bits(mag, ac_cat);
            zero_run = 0;
        }
    }
    if (zero_run > 0) {
        bw.put_bits(ac_tbl[0x00].code, ac_tbl[0x00].len);
    }
}

static uint16_t exif_orientation_from_deg(int deg) {
    switch (((deg % 360) + 360) % 360) {
    case 90:  return 6;
    case 180: return 3;
    case 270: return 8;
    default:  return 1;
    }
}

static size_t encode_nv12_to_jpeg(const uint8_t *y_plane, uint32_t y_stride,
                                  const uint8_t *uv_plane, uint32_t uv_stride,
                                  uint32_t width, uint32_t height,
                                  int quality, int jpeg_orientation_deg,
                                  uint8_t *out_buf, size_t out_cap) {
    int q = std::clamp(quality, 1, 100);
    int scale = (q < 50) ? (5000 / q) : (200 - q * 2);

    uint8_t qlum_zig[64], qchr_zig[64];
    int32_t qdiv_lum[64], qdiv_chr[64];
    for (int i = 0; i < 64; ++i) {
        int lq = std::clamp((kStdLumQuant[i] * scale + 50) / 100, 1, 255);
        int cq = std::clamp((kStdChromQuant[i] * scale + 50) / 100, 1, 255);
        qlum_zig[kZigZag[i]] = (uint8_t)lq;
        qchr_zig[kZigZag[i]] = (uint8_t)cq;
        qdiv_lum[i] = lq;
        qdiv_chr[i] = cq;
    }

    HuffCode dc_lum[256], dc_chr[256], ac_lum[256], ac_chr[256];
    build_huff_table(kBitsDcLum, kValDcLum, dc_lum);
    build_huff_table(kBitsDcChrom, kValDcChrom, dc_chr);
    build_huff_table(kBitsAcLum, kValAcLum, ac_lum);
    build_huff_table(kBitsAcChrom, kValAcChrom, ac_chr);

    JpegBitWriter bw{out_buf, out_cap, 0, 0, 0, false};

    /* SOI */
    bw.put_be16(0xFFD8);

    /* APP1 EXIF（写入相机方向与机型标识，保证系统相册正立显示） */
    uint16_t exif_orient = exif_orientation_from_deg(jpeg_orientation_deg);
    const uint8_t app1[] = {
        'E', 'x', 'i', 'f', 0, 0,
        'I', 'I', 0x2A, 0x00, 0x08, 0x00, 0x00, 0x00,
        0x01, 0x00,
        0x12, 0x01, 0x03, 0x00, 0x01, 0x00, 0x00, 0x00,
        (uint8_t)(exif_orient & 0xff), (uint8_t)(exif_orient >> 8), 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00
    };
    bw.put_be16(0xFFE1);
    bw.put_be16((uint16_t)(sizeof(app1) + 2));
    for (uint8_t b : app1) bw.put_byte(b);

    /* DQT */
    bw.put_be16(0xFFDB);
    bw.put_be16(2 + 65 + 65);
    bw.put_byte(0x00);
    for (int i = 0; i < 64; ++i) bw.put_byte(qlum_zig[i]);
    bw.put_byte(0x01);
    for (int i = 0; i < 64; ++i) bw.put_byte(qchr_zig[i]);

    /* SOF0 (Baseline DCT, YCbCr 4:2:0) */
    bw.put_be16(0xFFC0);
    bw.put_be16(17);
    bw.put_byte(8);
    bw.put_be16((uint16_t)height);
    bw.put_be16((uint16_t)width);
    bw.put_byte(3);
    bw.put_byte(1); bw.put_byte(0x22); bw.put_byte(0);
    bw.put_byte(2); bw.put_byte(0x11); bw.put_byte(1);
    bw.put_byte(3); bw.put_byte(0x11); bw.put_byte(1);

    /* DHT */
    auto emit_dht = [&](uint8_t tc_th, const uint8_t bits[17], const uint8_t *vals, int nvals) {
        bw.put_be16(0xFFC4);
        bw.put_be16((uint16_t)(2 + 1 + 16 + nvals));
        bw.put_byte(tc_th);
        for (int i = 1; i <= 16; ++i) bw.put_byte(bits[i]);
        for (int i = 0; i < nvals; ++i) bw.put_byte(vals[i]);
    };
    emit_dht(0x00, kBitsDcLum, kValDcLum, 12);
    emit_dht(0x10, kBitsAcLum, kValAcLum, 162);
    emit_dht(0x01, kBitsDcChrom, kValDcChrom, 12);
    emit_dht(0x11, kBitsAcChrom, kValAcChrom, 162);

    /* SOS */
    bw.put_be16(0xFFDA);
    bw.put_be16(12);
    bw.put_byte(3);
    bw.put_byte(1); bw.put_byte(0x00);
    bw.put_byte(2); bw.put_byte(0x11);
    bw.put_byte(3); bw.put_byte(0x11);
    bw.put_byte(0); bw.put_byte(63); bw.put_byte(0);

    int32_t dc_y = 0, dc_cb = 0, dc_cr = 0;
    int32_t blk[64];

    for (uint32_t my = 0; my < height; my += 16) {
        for (uint32_t mx = 0; mx < width; mx += 16) {
            for (int by = 0; by < 2; ++by) {
                for (int bx = 0; bx < 2; ++bx) {
                    uint32_t y0 = my + (uint32_t)(by * 8);
                    uint32_t x0 = mx + (uint32_t)(bx * 8);
                    for (uint32_t r = 0; r < 8; ++r) {
                        uint32_t sy = std::min(y0 + r, height - 1);
                        const uint8_t *row = y_plane + sy * y_stride;
                        for (uint32_t c = 0; c < 8; ++c) {
                            uint32_t sx = std::min(x0 + c, width - 1);
                            int32_t yf = std::clamp(((int32_t)row[sx] - 16) * 298 + 128, 0, 65280) >> 8;
                            blk[r * 8 + c] = yf - 128;
                        }
                    }
                    encode_du(bw, blk, qdiv_lum, dc_y, dc_lum, ac_lum);
                }
            }

            int32_t cb_blk[64], cr_blk[64];
            for (uint32_t r = 0; r < 8; ++r) {
                uint32_t sy = std::min((my >> 1) + r, (height >> 1) - 1);
                const uint8_t *uv_row = uv_plane + sy * uv_stride;
                for (uint32_t c = 0; c < 8; ++c) {
                    uint32_t sx = std::min((mx >> 1) + c, (width >> 1) - 1);
                    cb_blk[r * 8 + c] = (int32_t)uv_row[sx * 2 + 0] - 128;
                    cr_blk[r * 8 + c] = (int32_t)uv_row[sx * 2 + 1] - 128;
                }
            }
            encode_du(bw, cb_blk, qdiv_chr, dc_cb, dc_chr, ac_chr);
            encode_du(bw, cr_blk, qdiv_chr, dc_cr, dc_chr, ac_chr);
        }
    }

    bw.flush_bits();
    bw.put_be16(0xFFD9);
    return bw.overflow ? 0 : bw.pos;
}

/* ============================================================================
 * 3. Media Controller 拓扑探测与 V4L2 流管道管理
 * ============================================================================ */

struct SensorSpec {
    int cam_id;
    const char *chip_match;
    int hal_facing;          /* CAMERA_FACING_BACK=0, CAMERA_FACING_FRONT=1 */
    uint8_t meta_facing;     /* ACAMERA_LENS_FACING_BACK=1, FRONT=0 */
    int default_orientation; /* 相对平板竖屏自然方向的顺时针角度 */
    int default_flip;        /* 默认翻转掩码：bit0=水平镜像，bit1=垂直翻转 */
    uint32_t raw_width;
    uint32_t raw_height;
    uint32_t mbus_code;
    uint32_t v4l2_pixfmt;
    int csid_index;          /* csid0 -> vfe0, csid1 -> vfe1 */
    float focal_length;
    float phys_w_mm;
    float phys_h_mm;
};

static const SensorSpec kSensorSpecs[2] = {
    {
        .cam_id = 0,
        .chip_match = "ov13b10",
        .hal_facing = CAMERA_FACING_BACK,
        .meta_facing = ACAMERA_LENS_FACING_BACK,
        .default_orientation = 90,
        .default_flip = 0,
        .raw_width = 2104,
        .raw_height = 1560,
        .mbus_code = MEDIA_BUS_FMT_SGRBG10_1X10,
        .v4l2_pixfmt = V4L2_PIX_FMT_SGRBG10P,
        .csid_index = 0,
        .focal_length = 3.50f,
        .phys_w_mm = 4.71f,
        .phys_h_mm = 3.49f,
    },
    {
        .cam_id = 1,
        .chip_match = "ov8856",
        .hal_facing = CAMERA_FACING_FRONT,
        .meta_facing = ACAMERA_LENS_FACING_FRONT,
        .default_orientation = 270,
        /* 主线 ov8856.c 寄存器 0x3820/0x3821 与 elish 原厂模组配置相差 180°，默认开启 H+V 翻转 */
        .default_flip = 3,
        .raw_width = 1640,
        .raw_height = 1232,
        .mbus_code = MEDIA_BUS_FMT_SGRBG10_1X10,
        .v4l2_pixfmt = V4L2_PIX_FMT_SGRBG10P,
        .csid_index = 1,
        .focal_length = 2.65f,
        .phys_w_mm = 3.67f,
        .phys_h_mm = 2.76f,
    },
};

struct MediaGraphRoute {
    bool valid = false;
    std::string media_dev;
    std::string sensor_subdev;
    std::string lens_subdev;
    std::string csiphy_subdev;
    std::string csid_subdev;
    std::string vfe_subdev;
    std::string video_dev;
    uint32_t sensor_ent_id = 0;
    uint32_t csiphy_ent_id = 0;
    uint32_t csid_ent_id = 0;
    uint32_t vfe_ent_id = 0;
};

static std::string find_subdev_by_keyword(const char *kw) {
    DIR *dir = opendir("/sys/class/video4linux");
    if (!dir) return "";
    std::string found;
    struct dirent *de = nullptr;
    while ((de = readdir(dir)) != nullptr) {
        if (strncmp(de->d_name, "v4l-subdev", 10) != 0) continue;
        char npath[256];
        snprintf(npath, sizeof(npath), "/sys/class/video4linux/%s/name", de->d_name);
        FILE *fp = fopen(npath, "r");
        if (!fp) continue;
        char buf[128] = {};
        if (fgets(buf, sizeof(buf), fp) && strstr(buf, kw) != nullptr) {
            found = std::string("/dev/") + de->d_name;
            fclose(fp);
            break;
        }
        fclose(fp);
    }
    closedir(dir);
    return found;
}

static std::string find_flash_led_brightness_path(int *out_torch_val = nullptr) {
    static const char *const kCandidates[] = {
        "/sys/class/leds/white:flash",
        "/sys/class/leds/led:flash_0",
    };
    std::string led_dir;
    for (const char *c : kCandidates) {
        std::string bpath = std::string(c) + "/brightness";
        if (access(bpath.c_str(), F_OK) == 0) {
            led_dir = c;
            break;
        }
    }
    if (led_dir.empty()) {
        DIR *d = opendir("/sys/class/leds");
        if (d) {
            struct dirent *de = nullptr;
            while ((de = readdir(d)) != nullptr) {
                if (de->d_name[0] == '.') continue;
                if (strstr(de->d_name, "flash") != nullptr &&
                    strstr(de->d_name, "switch") == nullptr) {
                    led_dir = std::string("/sys/class/leds/") + de->d_name;
                    break;
                }
            }
            closedir(d);
        }
    }
    if (led_dir.empty()) return "";

    if (out_torch_val) {
        int max_b = 255;
        FILE *mfp = fopen((led_dir + "/max_brightness").c_str(), "r");
        if (mfp) {
            int v = 0;
            if (fscanf(mfp, "%d", &v) == 1 && v > 0) max_b = v;
            fclose(mfp);
        }
        *out_torch_val = std::clamp((max_b * 2) / 5, 1, max_b);
    }
    return led_dir + "/brightness";
}

static bool write_flash_torch_hw(bool enabled) {
    int torch_val = 100;
    std::string bpath = find_flash_led_brightness_path(&torch_val);
    if (bpath.empty()) return false;
    int fd = open(bpath.c_str(), O_WRONLY | O_CLOEXEC);
    if (fd < 0) {
        ALOGW("open(%s) failed: %s", bpath.c_str(), strerror(errno));
        return false;
    }
    char buf[16];
    int n = snprintf(buf, sizeof(buf), "%d\n", enabled ? torch_val : 0);
    ssize_t wr = write(fd, buf, (size_t)n);
    close(fd);
    return wr > 0;
}

static std::string resolve_char_devnode(uint32_t major_num, uint32_t minor_num) {
    char uevent_path[128];
    snprintf(uevent_path, sizeof(uevent_path), "/sys/dev/char/%u:%u/uevent", major_num, minor_num);
    FILE *fp = fopen(uevent_path, "r");
    if (!fp) return "";
    char line[256];
    std::string devname;
    while (fgets(line, sizeof(line), fp)) {
        if (strncmp(line, "DEVNAME=", 8) == 0) {
            devname = line + 8;
            while (!devname.empty() && (devname.back() == '\n' || devname.back() == '\r')) {
                devname.pop_back();
            }
            break;
        }
    }
    fclose(fp);
    return devname.empty() ? "" : ("/dev/" + devname);
}

static bool probe_camss_routes(MediaGraphRoute routes[2]) {
    for (int m = 0; m < 8; ++m) {
        char mpath[32];
        snprintf(mpath, sizeof(mpath), "/dev/media%d", m);
        int mfd = open(mpath, O_RDWR | O_CLOEXEC);
        if (mfd < 0) continue;

        struct media_device_info minfo {};
        if (ioctl(mfd, MEDIA_IOC_DEVICE_INFO, &minfo) < 0 ||
            strstr(minfo.driver, "camss") == nullptr) {
            close(mfd);
            continue;
        }

        struct media_v2_topology topo {};
        if (ioctl(mfd, MEDIA_IOC_G_TOPOLOGY, &topo) < 0 || topo.num_entities == 0) {
            close(mfd);
            continue;
        }

        std::vector<media_v2_entity> ents(topo.num_entities);
        std::vector<media_v2_interface> intfs(topo.num_interfaces);
        std::vector<media_v2_pad> pads(topo.num_pads);
        std::vector<media_v2_link> links(topo.num_links);

        topo.ptr_entities = (uintptr_t)ents.data();
        topo.ptr_interfaces = (uintptr_t)intfs.data();
        topo.ptr_pads = (uintptr_t)pads.data();
        topo.ptr_links = (uintptr_t)links.data();

        if (ioctl(mfd, MEDIA_IOC_G_TOPOLOGY, &topo) < 0) {
            close(mfd);
            continue;
        }

        auto find_ent_by_name = [&](const std::string &substr) -> const media_v2_entity * {
            for (const auto &e : ents) {
                if (strstr(e.name, substr.c_str()) != nullptr) return &e;
            }
            return nullptr;
        };

        auto find_ent_devnode = [&](uint32_t ent_id) -> std::string {
            for (const auto &lk : links) {
                if ((lk.flags & MEDIA_LNK_FL_LINK_TYPE) == MEDIA_LNK_FL_INTERFACE_LINK &&
                    lk.sink_id == ent_id) {
                    for (const auto &itf : intfs) {
                        if (itf.id == lk.source_id) {
                            return resolve_char_devnode(itf.devnode.major, itf.devnode.minor);
                        }
                    }
                }
            }
            return "";
        };

        auto pad_owner_ent = [&](uint32_t pad_id) -> uint32_t {
            for (const auto &p : pads) {
                if (p.id == pad_id) return p.entity_id;
            }
            return 0;
        };

        for (int cid = 0; cid < 2; ++cid) {
            const SensorSpec &spec = kSensorSpecs[cid];
            const media_v2_entity *sensor_ent = find_ent_by_name(spec.chip_match);
            if (!sensor_ent) continue;

            /* 从数据链路查找该传感器直连的 msm_csiphyX */
            uint32_t csiphy_ent_id = 0;
            for (const auto &lk : links) {
                if ((lk.flags & MEDIA_LNK_FL_LINK_TYPE) == MEDIA_LNK_FL_DATA_LINK &&
                    pad_owner_ent(lk.source_id) == sensor_ent->id) {
                    csiphy_ent_id = pad_owner_ent(lk.sink_id);
                    break;
                }
            }
            if (!csiphy_ent_id) continue;

            char csid_name[32], vfe_name[32], vid_name[32];
            snprintf(csid_name, sizeof(csid_name), "msm_csid%d", spec.csid_index);
            snprintf(vfe_name, sizeof(vfe_name), "msm_vfe%d_rdi0", spec.csid_index);
            snprintf(vid_name, sizeof(vid_name), "msm_vfe%d_video0", spec.csid_index);

            const media_v2_entity *csid_ent = find_ent_by_name(csid_name);
            const media_v2_entity *vfe_ent = find_ent_by_name(vfe_name);
            const media_v2_entity *vid_ent = find_ent_by_name(vid_name);
            if (!csid_ent || !vfe_ent || !vid_ent) continue;

            MediaGraphRoute &rt = routes[cid];
            rt.media_dev = mpath;
            rt.sensor_ent_id = sensor_ent->id;
            rt.csiphy_ent_id = csiphy_ent_id;
            rt.csid_ent_id = csid_ent->id;
            rt.vfe_ent_id = vfe_ent->id;
            rt.sensor_subdev = find_ent_devnode(sensor_ent->id);
            rt.csiphy_subdev = find_ent_devnode(csiphy_ent_id);
            rt.csid_subdev = find_ent_devnode(csid_ent->id);
            rt.vfe_subdev = find_ent_devnode(vfe_ent->id);
            rt.video_dev = find_ent_devnode(vid_ent->id);
            if (cid == 0) {
                const media_v2_entity *lens_ent = find_ent_by_name("dw9714");
                if (lens_ent) {
                    rt.lens_subdev = find_ent_devnode(lens_ent->id);
                }
                if (rt.lens_subdev.empty()) {
                    rt.lens_subdev = find_subdev_by_keyword("dw9714");
                }
            }
            rt.valid = !rt.sensor_subdev.empty() && !rt.csiphy_subdev.empty() &&
                       !rt.csid_subdev.empty() && !rt.vfe_subdev.empty() && !rt.video_dev.empty();

            if (rt.valid) {
                ALOGI("Camera %d (%s): %s -> %s -> %s -> %s -> %s (lens=%s)",
                      cid, spec.chip_match, rt.sensor_subdev.c_str(), rt.csiphy_subdev.c_str(),
                      rt.csid_subdev.c_str(), rt.vfe_subdev.c_str(), rt.video_dev.c_str(),
                      rt.lens_subdev.empty() ? "none" : rt.lens_subdev.c_str());
            }
        }

        close(mfd);
        return routes[0].valid || routes[1].valid;
    }
    return false;
}

static bool setup_media_link(int mfd, uint32_t src_ent, uint16_t src_pad,
                             uint32_t sink_ent, uint16_t sink_pad, uint32_t flags) {
    /* 先查询当前拓扑：主线 6.18 下 sensor->csiphy 等链路带 IMMUTABLE|ENABLED (0x3)，
     * 已处于目标状态的链路直接放行，避免清除 IMMUTABLE 标志触发内核 -EINVAL */
    struct media_v2_topology topo {};
    if (ioctl(mfd, MEDIA_IOC_G_TOPOLOGY, &topo) == 0 &&
        topo.num_pads > 0 && topo.num_links > 0) {
        std::vector<media_v2_pad> pads(topo.num_pads);
        std::vector<media_v2_link> links(topo.num_links);
        topo.ptr_entities = 0;
        topo.ptr_interfaces = 0;
        topo.ptr_pads = (uintptr_t)pads.data();
        topo.ptr_links = (uintptr_t)links.data();
        if (ioctl(mfd, MEDIA_IOC_G_TOPOLOGY, &topo) == 0) {
            uint32_t src_pad_id = 0, sink_pad_id = 0;
            for (const auto &p : pads) {
                if (p.entity_id == src_ent && p.index == src_pad) src_pad_id = p.id;
                if (p.entity_id == sink_ent && p.index == sink_pad) sink_pad_id = p.id;
            }
            if (src_pad_id && sink_pad_id) {
                for (const auto &l : links) {
                    if ((l.flags & MEDIA_LNK_FL_LINK_TYPE) == MEDIA_LNK_FL_DATA_LINK &&
                        l.source_id == src_pad_id && l.sink_id == sink_pad_id) {
                        if ((l.flags & MEDIA_LNK_FL_ENABLED) == (flags & MEDIA_LNK_FL_ENABLED)) {
                            return true;
                        }
                        flags = (l.flags & ~MEDIA_LNK_FL_ENABLED) | (flags & MEDIA_LNK_FL_ENABLED);
                        break;
                    }
                }
            }
        }
    }

    struct media_link_desc lk {};
    lk.source.entity = src_ent;
    lk.source.index = src_pad;
    lk.source.flags = MEDIA_PAD_FL_SOURCE;
    lk.sink.entity = sink_ent;
    lk.sink.index = sink_pad;
    lk.sink.flags = MEDIA_PAD_FL_SINK;
    lk.flags = flags;
    if (ioctl(mfd, MEDIA_IOC_SETUP_LINK, &lk) < 0) {
        ALOGE("MEDIA_IOC_SETUP_LINK(%u:%u -> %u:%u, flags=0x%x) failed: %s",
              src_ent, src_pad, sink_ent, sink_pad, flags, strerror(errno));
        return false;
    }
    return true;
}

static bool set_subdev_pad_fmt(const std::string &devnode, uint32_t pad,
                               uint32_t width, uint32_t height, uint32_t code) {
    int fd = open(devnode.c_str(), O_RDWR | O_CLOEXEC);
    if (fd < 0) {
        ALOGE("open(%s) failed: %s", devnode.c_str(), strerror(errno));
        return false;
    }
    struct v4l2_subdev_format fmt {};
    fmt.which = V4L2_SUBDEV_FORMAT_ACTIVE;
    fmt.pad = pad;
    fmt.format.width = width;
    fmt.format.height = height;
    fmt.format.code = code;
    fmt.format.field = V4L2_FIELD_NONE;
    fmt.format.colorspace = V4L2_COLORSPACE_SRGB;
    int rc = ioctl(fd, VIDIOC_SUBDEV_S_FMT, &fmt);
    if (rc < 0) {
        ALOGE("VIDIOC_SUBDEV_S_FMT(%s pad=%u %ux%u code=0x%x) failed: %s",
              devnode.c_str(), pad, width, height, code, strerror(errno));
    }
    close(fd);
    return rc == 0;
}

/* ============================================================================
 * 4. 轻量实时软 ISP (MIPI RAW10 -> 去马赛克 + AWB + AE + Gamma -> NV12/RGBA)
 * ============================================================================ */

static uint8_t g_gamma_lut[1024];
static pthread_once_t g_lut_once = PTHREAD_ONCE_INIT;

static void init_gamma_lut() {
    for (int i = 0; i < 1024; ++i) {
        /* 扣除传感器 10-bit 黑电平 (64) 后做 sRGB 2.2 伽马映射 */
        float norm = (i <= 64) ? 0.0f : (float)(i - 64) / (float)(1023 - 64);
        norm = std::clamp(norm, 0.0f, 1.0f);
        float srgb = (norm <= 0.0031308f) ? (12.92f * norm) : (1.055f * powf(norm, 1.0f / 2.2f) - 0.055f);
        g_gamma_lut[i] = (uint8_t)std::clamp((int)(srgb * 255.0f + 0.5f), 0, 255);
    }
}

/*
 * 将 MIPI 10-bit Packed Bayer (SGRBG10P / SBGGR10P) 按 2x2 Bayer 单元快速解包并转换到半分辨率
 * 线性/sRGB RGB 平面（例如 2104x1560 -> 1052x780，1640x1232 -> 820x616），同时统计画面亮度与白平衡。
 * 这样无需对 13MP 逐像素插值即可在 ~2ms 内获得无拉链伪影、信噪比更高的干净预览与拍照源图像。
 */
struct IspState {
    float r_gain = 1.45f;
    float b_gain = 1.55f;
    int32_t cur_exp = 900;
    int32_t cur_gain = 256;
    int32_t min_exp = 16, max_exp = 1500;
    int32_t min_gain = 128, max_gain = 1984;
    uint32_t frame_idx = 0;
};

static void unpack_and_isp_bayer10p(const uint8_t *raw, uint32_t raw_stride,
                                    uint32_t raw_w, uint32_t raw_h, bool is_bggr,
                                    IspState &isp, std::vector<uint8_t> &rgb_out,
                                    uint32_t &out_w, uint32_t &out_h,
                                    int sensor_subdev_fd) {
    pthread_once(&g_lut_once, init_gamma_lut);

    out_w = raw_w / 2;
    out_h = raw_h / 2;
    rgb_out.resize((size_t)out_w * out_h * 3);

    const int32_t rg_q8 = std::clamp((int32_t)(isp.r_gain * 256.0f), 160, 768);
    const int32_t bg_q8 = std::clamp((int32_t)(isp.b_gain * 256.0f), 160, 768);

    uint64_t sum_r = 0, sum_g = 0, sum_b = 0;

    for (uint32_t y = 0; y < out_h; ++y) {
        const uint8_t *row0 = raw + (size_t)(y * 2) * raw_stride;
        const uint8_t *row1 = raw + (size_t)(y * 2 + 1) * raw_stride;
        uint8_t *dst = rgb_out.data() + (size_t)y * out_w * 3;

        /* 每 5 字节对应水平 4 个 10-bit 像素 (即 2 个输出 RGB 像素) */
        uint32_t pairs = out_w / 2;
        for (uint32_t px = 0; px < pairs; ++px) {
            const uint8_t *p0 = row0 + px * 5;
            const uint8_t *p1 = row1 + px * 5;

            uint16_t r0_0 = ((uint16_t)p0[0] << 2) | ((p0[4] >> 0) & 0x3);
            uint16_t r0_1 = ((uint16_t)p0[1] << 2) | ((p0[4] >> 2) & 0x3);
            uint16_t r0_2 = ((uint16_t)p0[2] << 2) | ((p0[4] >> 4) & 0x3);
            uint16_t r0_3 = ((uint16_t)p0[3] << 2) | ((p0[4] >> 6) & 0x3);

            uint16_t r1_0 = ((uint16_t)p1[0] << 2) | ((p1[4] >> 0) & 0x3);
            uint16_t r1_1 = ((uint16_t)p1[1] << 2) | ((p1[4] >> 2) & 0x3);
            uint16_t r1_2 = ((uint16_t)p1[2] << 2) | ((p1[4] >> 4) & 0x3);
            uint16_t r1_3 = ((uint16_t)p1[3] << 2) | ((p1[4] >> 6) & 0x3);

            auto emit_cell = [&](uint16_t c00, uint16_t c01, uint16_t c10, uint16_t c11, uint8_t *d) {
                int32_t r10, g10, b10;
                if (!is_bggr) {
                    /* GRBG: row0 = G R, row1 = B G */
                    g10 = ((int32_t)c00 + (int32_t)c11) >> 1;
                    r10 = c01;
                    b10 = c10;
                } else {
                    /* BGGR: row0 = B G, row1 = G R */
                    b10 = c00;
                    g10 = ((int32_t)c01 + (int32_t)c10) >> 1;
                    r10 = c11;
                }

                int32_t rl = std::max(0, r10 - 64);
                int32_t gl = std::max(0, g10 - 64);
                int32_t bl = std::max(0, b10 - 64);

                sum_r += (uint32_t)rl;
                sum_g += (uint32_t)gl;
                sum_b += (uint32_t)bl;

                int32_t rc = std::min(1023, ((rl * rg_q8) >> 8) + 64);
                int32_t gc = std::min(1023, gl + 64);
                int32_t bc = std::min(1023, ((bl * bg_q8) >> 8) + 64);

                d[0] = g_gamma_lut[rc];
                d[1] = g_gamma_lut[gc];
                d[2] = g_gamma_lut[bc];
            };

            emit_cell(r0_0, r0_1, r1_0, r1_1, dst);
            emit_cell(r0_2, r0_3, r1_2, r1_3, dst + 3);
            dst += 6;
        }
    }

    /* 每 3 帧平滑更新一次 AWB 与硬件曝光/模拟增益 */
    ++isp.frame_idx;
    if ((isp.frame_idx % 3 == 0) && out_w > 0 && out_h > 0) {
        double pix_cnt = (double)(out_w & ~1U) * (double)out_h;
        double avg_r = (double)sum_r / pix_cnt;
        double avg_g = (double)sum_g / pix_cnt;
        double avg_b = (double)sum_b / pix_cnt;

        if (avg_r > 4.0 && avg_b > 4.0 && avg_g > 4.0) {
            float target_rg = std::clamp((float)(avg_g / avg_r), 0.85f, 2.60f);
            float target_bg = std::clamp((float)(avg_g / avg_b), 0.85f, 2.60f);
            isp.r_gain = isp.r_gain * 0.80f + target_rg * 0.20f;
            isp.b_gain = isp.b_gain * 0.80f + target_bg * 0.20f;
        }

        /* 目标线性绿通道均值约 155 / 959 -> 伽马后中灰 ~118 */
        double target_g = 155.0;
        if (sensor_subdev_fd >= 0 && avg_g > 0.5) {
            double ratio = std::clamp(target_g / avg_g, 0.72, 1.40);
            if (ratio < 0.90 || ratio > 1.10) {
                double total_ev = (double)isp.cur_exp * (double)isp.cur_gain * ratio;
                int32_t new_exp = (int32_t)std::clamp(total_ev / (double)isp.min_gain,
                                                      (double)isp.min_exp, (double)isp.max_exp);
                int32_t new_gain = (int32_t)std::clamp(total_ev / (double)std::max(new_exp, 1),
                                                       (double)isp.min_gain, (double)isp.max_gain);
                if (new_exp != isp.cur_exp) {
                    struct v4l2_control c { V4L2_CID_EXPOSURE, new_exp };
                    if (ioctl(sensor_subdev_fd, VIDIOC_S_CTRL, &c) == 0) isp.cur_exp = new_exp;
                }
                if (new_gain != isp.cur_gain) {
                    struct v4l2_control c { V4L2_CID_ANALOGUE_GAIN, new_gain };
                    if (ioctl(sensor_subdev_fd, VIDIOC_S_CTRL, &c) == 0) isp.cur_gain = new_gain;
                }
            }
        }
    }
}

/* 等比例居中裁剪 (Center-Crop) 并转换到目标流尺寸的 NV12 / NV21 / YV12 / RGBA */
static void scale_rgb_to_nv12(const uint8_t *src_rgb, uint32_t src_w, uint32_t src_h,
                              bool flip_h, bool flip_v,
                              uint8_t *dst_y, uint32_t y_stride,
                              uint8_t *dst_uv, uint32_t uv_stride,
                              uint32_t dst_w, uint32_t dst_h, bool swap_uv) {
    /* 计算等宽高比裁剪窗口，防止 16:9 流与 4:3 传感器之间画面拉伸变形 */
    uint32_t crop_w = src_w;
    uint32_t crop_h = src_h;
    if ((uint64_t)src_w * dst_h > (uint64_t)src_h * dst_w) {
        crop_w = (uint32_t)(((uint64_t)src_h * dst_w) / dst_h);
    } else {
        crop_h = (uint32_t)(((uint64_t)src_w * dst_h) / dst_w);
    }
    uint32_t off_x = (src_w - crop_w) / 2;
    uint32_t off_y = (src_h - crop_h) / 2;

    std::vector<uint32_t> x_map(dst_w);
    for (uint32_t x = 0; x < dst_w; ++x) {
        uint32_t rx = flip_h ? (dst_w - 1 - x) : x;
        x_map[x] = std::min(src_w - 1, off_x + (uint32_t)(((uint64_t)rx * crop_w) / dst_w));
    }

    for (uint32_t y = 0; y < dst_h; ++y) {
        uint32_t ry = flip_v ? (dst_h - 1 - y) : y;
        uint32_t sy = std::min(src_h - 1, off_y + (uint32_t)(((uint64_t)ry * crop_h) / dst_h));
        const uint8_t *srow = src_rgb + (size_t)sy * src_w * 3;
        uint8_t *yrow = dst_y + (size_t)y * y_stride;
        uint8_t *uvrow = ((y & 1U) == 0) ? (dst_uv + (size_t)(y >> 1) * uv_stride) : nullptr;

        for (uint32_t x = 0; x < dst_w; ++x) {
            const uint8_t *p = srow + (size_t)x_map[x] * 3;
            int32_t r = p[0], g = p[1], b = p[2];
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

static void scale_rgb_to_rgba(const uint8_t *src_rgb, uint32_t src_w, uint32_t src_h,
                              bool flip_h, bool flip_v,
                              uint8_t *dst_rgba, uint32_t stride_bytes,
                              uint32_t dst_w, uint32_t dst_h) {
    uint32_t crop_w = src_w, crop_h = src_h;
    if ((uint64_t)src_w * dst_h > (uint64_t)src_h * dst_w) {
        crop_w = (uint32_t)(((uint64_t)src_h * dst_w) / dst_h);
    } else {
        crop_h = (uint32_t)(((uint64_t)src_w * dst_h) / dst_w);
    }
    uint32_t off_x = (src_w - crop_w) / 2;
    uint32_t off_y = (src_h - crop_h) / 2;

    for (uint32_t y = 0; y < dst_h; ++y) {
        uint32_t ry = flip_v ? (dst_h - 1 - y) : y;
        uint32_t sy = std::min(src_h - 1, off_y + (uint32_t)(((uint64_t)ry * crop_h) / dst_h));
        const uint8_t *srow = src_rgb + (size_t)sy * src_w * 3;
        uint8_t *drow = dst_rgba + (size_t)y * stride_bytes;
        for (uint32_t x = 0; x < dst_w; ++x) {
            uint32_t rx = flip_h ? (dst_w - 1 - x) : x;
            uint32_t sx = std::min(src_w - 1, off_x + (uint32_t)(((uint64_t)rx * crop_w) / dst_w));
            const uint8_t *p = srow + (size_t)sx * 3;
            drow[x * 4 + 0] = p[0];
            drow[x * 4 + 1] = p[1];
            drow[x * 4 + 2] = p[2];
            drow[x * 4 + 3] = 255;
        }
    }
}

/* ============================================================================
 * 5. Camera Metadata 构建 (Static Characteristics + Default Templates)
 * ============================================================================ */

static int get_prop_int(const char *key, int def_val) {
    char buf[PROP_VALUE_MAX] = {};
    if (__system_property_get(key, buf) > 0) {
        return atoi(buf);
    }
    return def_val;
}

static int get_sensor_orientation(int cam_id) {
    char key[64];
    snprintf(key, sizeof(key), "persist.elish618.cam%d.orient", cam_id);
    return get_prop_int(key, kSensorSpecs[cam_id].default_orientation);
}

static camera_metadata_t *build_static_characteristics(int cam_id) {
    const SensorSpec &spec = kSensorSpecs[cam_id];
    camera_metadata_t *m = allocate_camera_metadata(96, 4096);
    if (!m) return nullptr;

    auto add_u8 = [&](uint32_t tag, const std::vector<uint8_t> &v) {
        add_camera_metadata_entry(m, tag, v.data(), v.size());
    };
    auto add_i32 = [&](uint32_t tag, const std::vector<int32_t> &v) {
        add_camera_metadata_entry(m, tag, v.data(), v.size());
    };
    auto add_i64 = [&](uint32_t tag, const std::vector<int64_t> &v) {
        add_camera_metadata_entry(m, tag, v.data(), v.size());
    };
    auto add_f = [&](uint32_t tag, const std::vector<float> &v) {
        add_camera_metadata_entry(m, tag, v.data(), v.size());
    };

    add_u8(ACAMERA_INFO_SUPPORTED_HARDWARE_LEVEL, {ACAMERA_INFO_SUPPORTED_HARDWARE_LEVEL_LIMITED});
    add_u8(ACAMERA_LENS_FACING, {spec.meta_facing});
    add_i32(ACAMERA_SENSOR_ORIENTATION, {get_sensor_orientation(cam_id)});
    add_u8(ACAMERA_FLASH_INFO_AVAILABLE,
           {cam_id == 0 ? (uint8_t)ACAMERA_FLASH_INFO_AVAILABLE_TRUE
                        : (uint8_t)ACAMERA_FLASH_INFO_AVAILABLE_FALSE});

    add_u8(ACAMERA_COLOR_CORRECTION_AVAILABLE_ABERRATION_MODES,
           {ACAMERA_COLOR_CORRECTION_ABERRATION_MODE_OFF, ACAMERA_COLOR_CORRECTION_ABERRATION_MODE_FAST});
    add_u8(ACAMERA_CONTROL_AE_AVAILABLE_ANTIBANDING_MODES,
           {ACAMERA_CONTROL_AE_ANTIBANDING_MODE_OFF, ACAMERA_CONTROL_AE_ANTIBANDING_MODE_50HZ,
            ACAMERA_CONTROL_AE_ANTIBANDING_MODE_60HZ, ACAMERA_CONTROL_AE_ANTIBANDING_MODE_AUTO});
    if (cam_id == 0) {
        add_u8(ACAMERA_CONTROL_AE_AVAILABLE_MODES,
               {ACAMERA_CONTROL_AE_MODE_OFF, ACAMERA_CONTROL_AE_MODE_ON,
                ACAMERA_CONTROL_AE_MODE_ON_AUTO_FLASH, ACAMERA_CONTROL_AE_MODE_ON_ALWAYS_FLASH});
    } else {
        add_u8(ACAMERA_CONTROL_AE_AVAILABLE_MODES,
               {ACAMERA_CONTROL_AE_MODE_OFF, ACAMERA_CONTROL_AE_MODE_ON});
    }
    add_i32(ACAMERA_CONTROL_AE_AVAILABLE_TARGET_FPS_RANGES, {15, 30, 30, 30});
    add_i32(ACAMERA_CONTROL_AE_COMPENSATION_RANGE, {-6, 6});
    camera_metadata_rational_t comp_step {1, 2};
    add_camera_metadata_entry(m, ACAMERA_CONTROL_AE_COMPENSATION_STEP, &comp_step, 1);
    add_u8(ACAMERA_CONTROL_AE_LOCK_AVAILABLE, {ACAMERA_CONTROL_AE_LOCK_AVAILABLE_TRUE});

    if (cam_id == 0) {
        add_u8(ACAMERA_CONTROL_AF_AVAILABLE_MODES,
               {ACAMERA_CONTROL_AF_MODE_OFF, ACAMERA_CONTROL_AF_MODE_AUTO,
                ACAMERA_CONTROL_AF_MODE_CONTINUOUS_PICTURE, ACAMERA_CONTROL_AF_MODE_CONTINUOUS_VIDEO});
    } else {
        add_u8(ACAMERA_CONTROL_AF_AVAILABLE_MODES, {ACAMERA_CONTROL_AF_MODE_OFF});
    }

    add_u8(ACAMERA_CONTROL_AVAILABLE_EFFECTS, {ACAMERA_CONTROL_EFFECT_MODE_OFF});
    add_u8(ACAMERA_CONTROL_AVAILABLE_MODES,
           {ACAMERA_CONTROL_MODE_OFF, ACAMERA_CONTROL_MODE_AUTO});
    add_u8(ACAMERA_CONTROL_AVAILABLE_SCENE_MODES, {ACAMERA_CONTROL_SCENE_MODE_DISABLED});
    add_u8(ACAMERA_CONTROL_AVAILABLE_VIDEO_STABILIZATION_MODES,
           {ACAMERA_CONTROL_VIDEO_STABILIZATION_MODE_OFF});
    add_u8(ACAMERA_CONTROL_AWB_AVAILABLE_MODES,
           {ACAMERA_CONTROL_AWB_MODE_OFF, ACAMERA_CONTROL_AWB_MODE_AUTO});
    add_u8(ACAMERA_CONTROL_AWB_LOCK_AVAILABLE, {ACAMERA_CONTROL_AWB_LOCK_AVAILABLE_TRUE});
    add_i32(ACAMERA_CONTROL_MAX_REGIONS, {0, 0, 0});

    add_i32(ACAMERA_JPEG_AVAILABLE_THUMBNAIL_SIZES, {0, 0, 160, 120, 320, 240});
    add_i32(ELISH_JPEG_MAX_SIZE, {4 * 1024 * 1024});

    add_f(ACAMERA_LENS_INFO_AVAILABLE_APERTURES, {2.0f});
    add_f(ACAMERA_LENS_INFO_AVAILABLE_FILTER_DENSITIES, {0.0f});
    add_f(ACAMERA_LENS_INFO_AVAILABLE_FOCAL_LENGTHS, {spec.focal_length});
    add_u8(ACAMERA_LENS_INFO_AVAILABLE_OPTICAL_STABILIZATION,
           {ACAMERA_LENS_OPTICAL_STABILIZATION_MODE_OFF});
    add_f(ACAMERA_LENS_INFO_HYPERFOCAL_DISTANCE, {0.2f});
    add_f(ACAMERA_LENS_INFO_MINIMUM_FOCUS_DISTANCE, {cam_id == 0 ? 10.0f : 0.0f});
    add_u8(ACAMERA_LENS_INFO_FOCUS_DISTANCE_CALIBRATION,
           {ACAMERA_LENS_INFO_FOCUS_DISTANCE_CALIBRATION_UNCALIBRATED});

    add_u8(ACAMERA_NOISE_REDUCTION_AVAILABLE_NOISE_REDUCTION_MODES,
           {ACAMERA_NOISE_REDUCTION_MODE_OFF, ACAMERA_NOISE_REDUCTION_MODE_FAST});
    add_u8(ACAMERA_SHADING_AVAILABLE_MODES,
           {ACAMERA_SHADING_MODE_OFF, ACAMERA_SHADING_MODE_FAST});
    add_u8(ACAMERA_TONEMAP_AVAILABLE_TONE_MAP_MODES,
           {ACAMERA_TONEMAP_MODE_FAST, ACAMERA_TONEMAP_MODE_HIGH_QUALITY});

    add_u8(ACAMERA_REQUEST_AVAILABLE_CAPABILITIES,
           {ACAMERA_REQUEST_AVAILABLE_CAPABILITIES_BACKWARD_COMPATIBLE});
    add_i32(ACAMERA_REQUEST_MAX_NUM_OUTPUT_STREAMS, {0, 3, 1});
    add_i32(ELISH_REQUEST_MAX_NUM_INPUT_STREAMS, {0});
    add_u8(ACAMERA_REQUEST_PIPELINE_MAX_DEPTH, {4});
    add_i32(ACAMERA_REQUEST_PARTIAL_RESULT_COUNT, {1});

    /* 支持 MIUI 相机与标准 Camera2 常用的 4:3 与 16:9 分辨率 */
    struct Res { int32_t w, h; };
    const Res sizes[] = {
        {1920, 1440}, {1920, 1080}, {1600, 1200}, {1440, 1080},
        {1280, 960},  {1280, 720},  {960, 720},   {640, 480}, {320, 240}
    };
    const int32_t fmts[] = {HAL_PF_IMPLEMENTATION_DEFINED, HAL_PF_YCBCR_420_888, HAL_PF_BLOB};

    std::vector<int32_t> stream_cfgs;
    std::vector<int64_t> min_durs;
    std::vector<int64_t> stall_durs;
    for (int32_t fmt : fmts) {
        for (const auto &s : sizes) {
            stream_cfgs.insert(stream_cfgs.end(),
                               {fmt, s.w, s.h, ACAMERA_SCALER_AVAILABLE_STREAM_CONFIGURATIONS_OUTPUT});
            min_durs.insert(min_durs.end(), {fmt, s.w, s.h, 33333333LL});
            stall_durs.insert(stall_durs.end(), {fmt, s.w, s.h, (fmt == HAL_PF_BLOB) ? 33333333LL : 0LL});
        }
    }
    add_i32(ACAMERA_SCALER_AVAILABLE_STREAM_CONFIGURATIONS, stream_cfgs);
    add_i64(ACAMERA_SCALER_AVAILABLE_MIN_FRAME_DURATIONS, min_durs);
    add_i64(ACAMERA_SCALER_AVAILABLE_STALL_DURATIONS, stall_durs);
    add_f(ACAMERA_SCALER_AVAILABLE_MAX_DIGITAL_ZOOM, {4.0f});
    add_u8(ACAMERA_SCALER_CROPPING_TYPE, {ACAMERA_SCALER_CROPPING_TYPE_CENTER_ONLY});

    int32_t aw = (int32_t)spec.raw_width;
    int32_t ah = (int32_t)spec.raw_height;
    add_i32(ACAMERA_SENSOR_INFO_ACTIVE_ARRAY_SIZE, {0, 0, aw, ah});
    add_i32(ACAMERA_SENSOR_INFO_PRE_CORRECTION_ACTIVE_ARRAY_SIZE, {0, 0, aw, ah});
    add_i32(ACAMERA_SENSOR_INFO_PIXEL_ARRAY_SIZE, {aw, ah});
    add_f(ACAMERA_SENSOR_INFO_PHYSICAL_SIZE, {spec.phys_w_mm, spec.phys_h_mm});
    add_i32(ACAMERA_SENSOR_INFO_SENSITIVITY_RANGE, {100, 1600});
    add_i64(ACAMERA_SENSOR_INFO_EXPOSURE_TIME_RANGE, {100000LL, 100000000LL});
    add_i64(ACAMERA_SENSOR_INFO_MAX_FRAME_DURATION, {100000000LL});
    add_u8(ACAMERA_SENSOR_INFO_COLOR_FILTER_ARRANGEMENT,
           {ACAMERA_SENSOR_INFO_COLOR_FILTER_ARRANGEMENT_GRBG});
    add_i32(ACAMERA_SENSOR_INFO_WHITE_LEVEL, {1023});
    add_i32(ACAMERA_SENSOR_BLACK_LEVEL_PATTERN, {64, 64, 64, 64});
    add_u8(ACAMERA_SENSOR_INFO_TIMESTAMP_SOURCE,
           {ACAMERA_SENSOR_INFO_TIMESTAMP_SOURCE_UNKNOWN});
    add_i32(ACAMERA_SENSOR_AVAILABLE_TEST_PATTERN_MODES,
            {ACAMERA_SENSOR_TEST_PATTERN_MODE_OFF});

    add_u8(ACAMERA_STATISTICS_INFO_AVAILABLE_FACE_DETECT_MODES,
           {ACAMERA_STATISTICS_FACE_DETECT_MODE_OFF});
    add_i32(ACAMERA_STATISTICS_INFO_MAX_FACE_COUNT, {0});
    add_u8(ACAMERA_STATISTICS_INFO_AVAILABLE_HOT_PIXEL_MAP_MODES, {0});
    add_u8(ACAMERA_STATISTICS_INFO_AVAILABLE_LENS_SHADING_MAP_MODES,
           {ACAMERA_STATISTICS_LENS_SHADING_MAP_MODE_OFF});
    add_i32(ACAMERA_SYNC_MAX_LATENCY, {ACAMERA_SYNC_MAX_LATENCY_UNKNOWN});

    /* 写入小米相机角色 ID (0 = 后置主摄, 1 = 前置相机) 及基础能力 Vendor Tag，放行 MiuiCamera 启动校验 */
    int32_t role_id = (cam_id == 0) ? 0 : 1;
    add_i32(ELISH_VTAG_ROLE_CAMERA_ID, {role_id});
    add_i32(ELISH_VTAG_ROLE_CAMERA_IDS, {role_id});
    add_u8(ELISH_VTAG_XIAOMI_VIDEO_STAB, {0});

    const std::vector<int32_t> req_keys = {
        ACAMERA_COLOR_CORRECTION_ABERRATION_MODE,
        ACAMERA_CONTROL_AE_ANTIBANDING_MODE,
        ACAMERA_CONTROL_AE_EXPOSURE_COMPENSATION,
        ACAMERA_CONTROL_AE_LOCK,
        ACAMERA_CONTROL_AE_MODE,
        ACAMERA_CONTROL_AE_TARGET_FPS_RANGE,
        ACAMERA_CONTROL_AE_PRECAPTURE_TRIGGER,
        ACAMERA_CONTROL_AF_MODE,
        ACAMERA_CONTROL_AF_TRIGGER,
        ACAMERA_CONTROL_AWB_LOCK,
        ACAMERA_CONTROL_AWB_MODE,
        ACAMERA_CONTROL_CAPTURE_INTENT,
        ACAMERA_CONTROL_EFFECT_MODE,
        ACAMERA_CONTROL_MODE,
        ACAMERA_CONTROL_SCENE_MODE,
        ACAMERA_CONTROL_VIDEO_STABILIZATION_MODE,
        ACAMERA_FLASH_MODE,
        ACAMERA_JPEG_ORIENTATION,
        ACAMERA_JPEG_QUALITY,
        ACAMERA_JPEG_THUMBNAIL_QUALITY,
        ACAMERA_JPEG_THUMBNAIL_SIZE,
        ACAMERA_LENS_APERTURE,
        ACAMERA_LENS_FOCAL_LENGTH,
        ACAMERA_LENS_OPTICAL_STABILIZATION_MODE,
        ACAMERA_NOISE_REDUCTION_MODE,
        ACAMERA_SCALER_CROP_REGION,
        ACAMERA_STATISTICS_FACE_DETECT_MODE,
        (int32_t)ELISH_VTAG_XIAOMI_ASD_ENABLED,
        (int32_t)ELISH_VTAG_XIAOMI_HDR_ENABLED,
    };
    std::vector<int32_t> res_keys = req_keys;
    res_keys.insert(res_keys.end(), {
        ACAMERA_CONTROL_AE_STATE,
        ACAMERA_CONTROL_AF_STATE,
        ACAMERA_CONTROL_AWB_STATE,
        ACAMERA_FLASH_STATE,
        ACAMERA_LENS_STATE,
        ACAMERA_REQUEST_PIPELINE_DEPTH,
        ACAMERA_SENSOR_TIMESTAMP,
        ACAMERA_SENSOR_EXPOSURE_TIME,
        ACAMERA_SENSOR_SENSITIVITY,
        ACAMERA_SENSOR_ROLLING_SHUTTER_SKEW,
    });
    const std::vector<int32_t> char_keys = {
        ACAMERA_INFO_SUPPORTED_HARDWARE_LEVEL,
        ACAMERA_LENS_FACING,
        ACAMERA_SENSOR_ORIENTATION,
        ACAMERA_FLASH_INFO_AVAILABLE,
        ACAMERA_REQUEST_AVAILABLE_CAPABILITIES,
        ACAMERA_SCALER_AVAILABLE_STREAM_CONFIGURATIONS,
        ACAMERA_SENSOR_INFO_ACTIVE_ARRAY_SIZE,
        ACAMERA_SENSOR_INFO_PHYSICAL_SIZE,
        (int32_t)ELISH_VTAG_ROLE_CAMERA_ID,
        (int32_t)ELISH_VTAG_ROLE_CAMERA_IDS,
        (int32_t)ELISH_VTAG_XIAOMI_VIDEO_STAB,
    };
    add_i32(ACAMERA_REQUEST_AVAILABLE_REQUEST_KEYS, req_keys);
    add_i32(ACAMERA_REQUEST_AVAILABLE_RESULT_KEYS, res_keys);
    add_i32(ACAMERA_REQUEST_AVAILABLE_CHARACTERISTICS_KEYS, char_keys);

    return m;
}

static camera_metadata_t *build_default_request(int cam_id, int template_type) {
    const SensorSpec &spec = kSensorSpecs[cam_id];
    camera_metadata_t *m = allocate_camera_metadata(48, 1024);
    if (!m) return nullptr;

    auto add_u8 = [&](uint32_t tag, uint8_t v) { add_camera_metadata_entry(m, tag, &v, 1); };
    auto add_i32 = [&](uint32_t tag, const std::vector<int32_t> &v) {
        add_camera_metadata_entry(m, tag, v.data(), v.size());
    };
    auto add_i64 = [&](uint32_t tag, int64_t v) { add_camera_metadata_entry(m, tag, &v, 1); };
    auto add_f = [&](uint32_t tag, float v) { add_camera_metadata_entry(m, tag, &v, 1); };

    uint8_t intent = ACAMERA_CONTROL_CAPTURE_INTENT_PREVIEW;
    switch (template_type) {
    case CAMERA3_TEMPLATE_STILL_CAPTURE:
        intent = ACAMERA_CONTROL_CAPTURE_INTENT_STILL_CAPTURE;
        break;
    case CAMERA3_TEMPLATE_VIDEO_RECORD:
        intent = ACAMERA_CONTROL_CAPTURE_INTENT_VIDEO_RECORD;
        break;
    case CAMERA3_TEMPLATE_VIDEO_SNAPSHOT:
        intent = ACAMERA_CONTROL_CAPTURE_INTENT_VIDEO_SNAPSHOT;
        break;
    case CAMERA3_TEMPLATE_ZERO_SHUTTER_LAG:
        intent = ACAMERA_CONTROL_CAPTURE_INTENT_ZERO_SHUTTER_LAG;
        break;
    case CAMERA3_TEMPLATE_MANUAL:
        intent = ACAMERA_CONTROL_CAPTURE_INTENT_MANUAL;
        break;
    default:
        intent = ACAMERA_CONTROL_CAPTURE_INTENT_PREVIEW;
        break;
    }

    add_u8(ACAMERA_CONTROL_CAPTURE_INTENT, intent);
    add_u8(ACAMERA_CONTROL_MODE, ACAMERA_CONTROL_MODE_AUTO);
    add_u8(ACAMERA_CONTROL_AE_MODE, ACAMERA_CONTROL_AE_MODE_ON);
    add_u8(ACAMERA_CONTROL_AE_ANTIBANDING_MODE, ACAMERA_CONTROL_AE_ANTIBANDING_MODE_AUTO);
    add_i32(ACAMERA_CONTROL_AE_EXPOSURE_COMPENSATION, {0});
    add_u8(ACAMERA_CONTROL_AE_LOCK, ACAMERA_CONTROL_AE_LOCK_OFF);
    add_u8(ACAMERA_CONTROL_AE_PRECAPTURE_TRIGGER, ACAMERA_CONTROL_AE_PRECAPTURE_TRIGGER_IDLE);
    add_i32(ACAMERA_CONTROL_AE_TARGET_FPS_RANGE, {15, 30});

    uint8_t af_mode = (cam_id == 0)
        ? ((template_type == CAMERA3_TEMPLATE_VIDEO_RECORD)
               ? ACAMERA_CONTROL_AF_MODE_CONTINUOUS_VIDEO
               : ACAMERA_CONTROL_AF_MODE_CONTINUOUS_PICTURE)
        : ACAMERA_CONTROL_AF_MODE_OFF;
    add_u8(ACAMERA_CONTROL_AF_MODE, af_mode);
    add_u8(ACAMERA_CONTROL_AF_TRIGGER, ACAMERA_CONTROL_AF_TRIGGER_IDLE);

    add_u8(ACAMERA_CONTROL_AWB_MODE, ACAMERA_CONTROL_AWB_MODE_AUTO);
    add_u8(ACAMERA_CONTROL_AWB_LOCK, ACAMERA_CONTROL_AWB_LOCK_OFF);
    add_u8(ACAMERA_CONTROL_EFFECT_MODE, ACAMERA_CONTROL_EFFECT_MODE_OFF);
    add_u8(ACAMERA_CONTROL_SCENE_MODE, ACAMERA_CONTROL_SCENE_MODE_DISABLED);
    add_u8(ACAMERA_CONTROL_VIDEO_STABILIZATION_MODE, ACAMERA_CONTROL_VIDEO_STABILIZATION_MODE_OFF);

    add_u8(ACAMERA_COLOR_CORRECTION_ABERRATION_MODE, ACAMERA_COLOR_CORRECTION_ABERRATION_MODE_FAST);
    add_u8(ACAMERA_NOISE_REDUCTION_MODE, ACAMERA_NOISE_REDUCTION_MODE_FAST);
    add_u8(ACAMERA_SHADING_MODE, ACAMERA_SHADING_MODE_FAST);
    add_u8(ACAMERA_TONEMAP_MODE, ACAMERA_TONEMAP_MODE_FAST);
    add_u8(ACAMERA_FLASH_MODE, ACAMERA_FLASH_MODE_OFF);

    add_i32(ACAMERA_JPEG_ORIENTATION, {0});
    add_u8(ACAMERA_JPEG_QUALITY, 92);
    add_u8(ACAMERA_JPEG_THUMBNAIL_QUALITY, 85);
    add_i32(ACAMERA_JPEG_THUMBNAIL_SIZE, {0, 0});

    add_f(ACAMERA_LENS_APERTURE, 2.0f);
    add_f(ACAMERA_LENS_FOCAL_LENGTH, spec.focal_length);
    add_f(ACAMERA_LENS_FOCUS_DISTANCE, 0.0f);
    add_u8(ACAMERA_LENS_OPTICAL_STABILIZATION_MODE, ACAMERA_LENS_OPTICAL_STABILIZATION_MODE_OFF);

    add_i32(ACAMERA_SCALER_CROP_REGION, {0, 0, (int32_t)spec.raw_width, (int32_t)spec.raw_height});
    add_i64(ACAMERA_SENSOR_EXPOSURE_TIME, 16666666LL);
    add_i64(ACAMERA_SENSOR_FRAME_DURATION, 33333333LL);
    add_i32(ACAMERA_SENSOR_SENSITIVITY, {200});
    add_u8(ACAMERA_SENSOR_TEST_PATTERN_MODE, ACAMERA_SENSOR_TEST_PATTERN_MODE_OFF);
    add_u8(ACAMERA_STATISTICS_FACE_DETECT_MODE, ACAMERA_STATISTICS_FACE_DETECT_MODE_OFF);
    add_u8(ACAMERA_STATISTICS_LENS_SHADING_MAP_MODE, ACAMERA_STATISTICS_LENS_SHADING_MAP_MODE_OFF);
    add_u8(ELISH_VTAG_XIAOMI_ASD_ENABLED, 0);
    add_u8(ELISH_VTAG_XIAOMI_HDR_ENABLED, 0);

    return m;
}

/* ============================================================================
 * 6. Camera3Device 会话状态机与 V4L2 异步帧处理线程
 * ============================================================================ */

struct V4l2MmapBuf {
    void *addr = MAP_FAILED;
    size_t len = 0;
};

struct PendingRequest {
    uint32_t frame_number = 0;
    camera_metadata_t *settings = nullptr;
    std::vector<camera3_stream_buffer_t> out_bufs;
};

struct ElishCameraDevice {
    camera3_device_t base {};
    camera3_device_ops_t ops {};
    int cam_id = 0;
    const camera3_callback_ops_t *callbacks = nullptr;
    camera_metadata_t *templates[CAMERA3_TEMPLATE_COUNT] = {};
    camera_metadata_t *last_settings = nullptr;

    int video_fd = -1;
    int sensor_fd = -1;
    int lens_fd = -1;
    uint32_t raw_stride = 0;
    uint32_t raw_pixfmt = V4L2_PIX_FMT_SGRBG10P;
    std::vector<V4l2MmapBuf> v4l2_bufs;
    bool v4l2_streaming = false;
    IspState isp {};

    /* 后置 CN3927 (DW9714) 音圈马达反差自动对焦状态机 */
    int32_t focus_min = 0;
    int32_t focus_max = 1023;
    int32_t focus_cur = 340;
    bool af_scanning = false;
    bool af_active_trigger = false;
    bool af_locked = false;
    bool cam_torch_on = false;
    int af_step_idx = 0;
    int af_settle = 0;
    double af_best_score = -1.0;
    int32_t af_best_dac = 340;

    std::mutex req_mtx;
    std::condition_variable req_cv;
    std::deque<PendingRequest> req_queue;
    std::atomic<bool> stop_worker {false};
    std::atomic<bool> flushing {false};
    std::thread worker;
};

static std::mutex g_hal_mtx;
static bool g_probed = false;
static MediaGraphRoute g_routes[2];
static camera_metadata_t *g_static_meta[2] = {nullptr, nullptr};
static const camera_module_callbacks_t *g_module_callbacks = nullptr;
static bool g_ext_torch_enabled = false;
static int g_cam0_open_count = 0;

static void ensure_probed_locked(bool build_meta = false) {
    if (!g_routes[0].valid || !g_routes[1].valid) {
        probe_camss_routes(g_routes);
    }
    if (build_meta) {
        for (int i = 0; i < 2; ++i) {
            if (!g_static_meta[i]) {
                g_static_meta[i] = build_static_characteristics(i);
            }
        }
    }
    g_probed = true;
}

static void stop_v4l2_pipeline(ElishCameraDevice *dev) {
    if (dev->video_fd >= 0) {
        if (dev->v4l2_streaming) {
            int type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
            ioctl(dev->video_fd, VIDIOC_STREAMOFF, &type);
            dev->v4l2_streaming = false;
        }
        for (auto &b : dev->v4l2_bufs) {
            if (b.addr != MAP_FAILED && b.len > 0) {
                munmap(b.addr, b.len);
            }
        }
        dev->v4l2_bufs.clear();
        struct v4l2_requestbuffers req {};
        req.count = 0;
        req.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
        req.memory = V4L2_MEMORY_MMAP;
        ioctl(dev->video_fd, VIDIOC_REQBUFS, &req);
        close(dev->video_fd);
        dev->video_fd = -1;
    }
    if (dev->sensor_fd >= 0) {
        close(dev->sensor_fd);
        dev->sensor_fd = -1;
    }
    if (dev->lens_fd >= 0) {
        close(dev->lens_fd);
        dev->lens_fd = -1;
    }
    if (dev->cam_torch_on) {
        write_flash_torch_hw(false);
        dev->cam_torch_on = false;
    }
}

static void set_vcm_focus_dac(ElishCameraDevice *dev, int32_t dac) {
    if (dev->lens_fd < 0) return;
    int32_t clamped = std::clamp(dac, dev->focus_min, dev->focus_max);
    struct v4l2_control ctrl { V4L2_CID_FOCUS_ABSOLUTE, clamped };
    if (ioctl(dev->lens_fd, VIDIOC_S_CTRL, &ctrl) == 0) {
        dev->focus_cur = clamped;
    }
}

/* 计算中心 36%x36% 对焦区域归一化 Tenengrad 清晰度评分（抗曝光波动） */
static double measure_center_sharpness(const std::vector<uint8_t> &rgb, uint32_t w, uint32_t h) {
    if (w < 32 || h < 32 || rgb.size() < (size_t)w * h * 3) return 0.0;
    uint32_t x0 = (w * 32) / 100, x1 = (w * 68) / 100;
    uint32_t y0 = (h * 32) / 100, y1 = (h * 68) / 100;
    uint64_t grad_sum = 0;
    uint64_t lum_sum = 0;
    uint64_t cnt = 0;

    for (uint32_t y = y0; y + 2 < y1; y += 2) {
        const uint8_t *r0 = rgb.data() + (size_t)y * w * 3;
        const uint8_t *r2 = rgb.data() + (size_t)(y + 2) * w * 3;
        for (uint32_t x = x0; x + 2 < x1; x += 2) {
            int32_t g00 = r0[x * 3 + 1];
            int32_t g02 = r0[(x + 2) * 3 + 1];
            int32_t g20 = r2[x * 3 + 1];
            int32_t gx = g02 - g00;
            int32_t gy = g20 - g00;
            grad_sum += (uint64_t)(gx * gx + gy * gy);
            lum_sum += (uint64_t)g00;
            ++cnt;
        }
    }
    if (cnt == 0) return 0.0;
    double mean_l = std::max(12.0, (double)lum_sum / (double)cnt);
    return ((double)grad_sum / (double)cnt) / (mean_l * mean_l) * 10000.0;
}

static bool start_v4l2_pipeline(ElishCameraDevice *dev) {
    stop_v4l2_pipeline(dev);

    MediaGraphRoute rt;
    {
        std::lock_guard<std::mutex> lk(g_hal_mtx);
        ensure_probed_locked();
        rt = g_routes[dev->cam_id];
    }
    if (!rt.valid) {
        ALOGE("Camera %d route is not available", dev->cam_id);
        return false;
    }

    const SensorSpec &spec = kSensorSpecs[dev->cam_id];

    int mfd = open(rt.media_dev.c_str(), O_RDWR | O_CLOEXEC);
    if (mfd < 0) {
        ALOGE("open(%s) failed: %s", rt.media_dev.c_str(), strerror(errno));
        return false;
    }
    bool ok = setup_media_link(mfd, rt.sensor_ent_id, 0, rt.csiphy_ent_id, 0, MEDIA_LNK_FL_ENABLED) &&
              setup_media_link(mfd, rt.csiphy_ent_id, 1, rt.csid_ent_id, 0, MEDIA_LNK_FL_ENABLED) &&
              setup_media_link(mfd, rt.csid_ent_id, 1, rt.vfe_ent_id, 0, MEDIA_LNK_FL_ENABLED);
    close(mfd);
    if (!ok) return false;

    if (!set_subdev_pad_fmt(rt.sensor_subdev, 0, spec.raw_width, spec.raw_height, spec.mbus_code) ||
        !set_subdev_pad_fmt(rt.csiphy_subdev, 0, spec.raw_width, spec.raw_height, spec.mbus_code) ||
        !set_subdev_pad_fmt(rt.csiphy_subdev, 1, spec.raw_width, spec.raw_height, spec.mbus_code) ||
        !set_subdev_pad_fmt(rt.csid_subdev, 0, spec.raw_width, spec.raw_height, spec.mbus_code) ||
        !set_subdev_pad_fmt(rt.csid_subdev, 1, spec.raw_width, spec.raw_height, spec.mbus_code) ||
        !set_subdev_pad_fmt(rt.vfe_subdev, 0, spec.raw_width, spec.raw_height, spec.mbus_code) ||
        !set_subdev_pad_fmt(rt.vfe_subdev, 1, spec.raw_width, spec.raw_height, spec.mbus_code)) {
        return false;
    }

    dev->video_fd = open(rt.video_dev.c_str(), O_RDWR | O_NONBLOCK | O_CLOEXEC);
    if (dev->video_fd < 0) {
        ALOGE("open(%s) failed: %s", rt.video_dev.c_str(), strerror(errno));
        return false;
    }

    struct v4l2_format vfmt {};
    vfmt.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
    vfmt.fmt.pix_mp.width = spec.raw_width;
    vfmt.fmt.pix_mp.height = spec.raw_height;
    vfmt.fmt.pix_mp.pixelformat = spec.v4l2_pixfmt;
    vfmt.fmt.pix_mp.field = V4L2_FIELD_NONE;
    vfmt.fmt.pix_mp.num_planes = 1;
    if (ioctl(dev->video_fd, VIDIOC_S_FMT, &vfmt) < 0) {
        ALOGE("VIDIOC_S_FMT(%s) failed: %s", rt.video_dev.c_str(), strerror(errno));
        stop_v4l2_pipeline(dev);
        return false;
    }
    dev->raw_stride = vfmt.fmt.pix_mp.plane_fmt[0].bytesperline;
    dev->raw_pixfmt = vfmt.fmt.pix_mp.pixelformat;

    struct v4l2_requestbuffers req {};
    req.count = 4;
    req.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
    req.memory = V4L2_MEMORY_MMAP;
    if (ioctl(dev->video_fd, VIDIOC_REQBUFS, &req) < 0 || req.count < 2) {
        ALOGE("VIDIOC_REQBUFS failed: %s", strerror(errno));
        stop_v4l2_pipeline(dev);
        return false;
    }

    dev->v4l2_bufs.resize(req.count);
    for (uint32_t i = 0; i < req.count; ++i) {
        struct v4l2_plane planes[1] {};
        struct v4l2_buffer vbuf {};
        vbuf.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
        vbuf.memory = V4L2_MEMORY_MMAP;
        vbuf.index = i;
        vbuf.length = 1;
        vbuf.m.planes = planes;
        if (ioctl(dev->video_fd, VIDIOC_QUERYBUF, &vbuf) < 0) {
            ALOGE("VIDIOC_QUERYBUF[%u] failed: %s", i, strerror(errno));
            stop_v4l2_pipeline(dev);
            return false;
        }
        void *ptr = mmap(nullptr, planes[0].length, PROT_READ | PROT_WRITE, MAP_SHARED,
                         dev->video_fd, planes[0].m.mem_offset);
        if (ptr == MAP_FAILED) {
            ALOGE("mmap V4L2 buf[%u] failed: %s", i, strerror(errno));
            stop_v4l2_pipeline(dev);
            return false;
        }
        dev->v4l2_bufs[i] = {ptr, planes[0].length};
        if (ioctl(dev->video_fd, VIDIOC_QBUF, &vbuf) < 0) {
            ALOGE("VIDIOC_QBUF[%u] failed: %s", i, strerror(errno));
            stop_v4l2_pipeline(dev);
            return false;
        }
    }

    int type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
    if (ioctl(dev->video_fd, VIDIOC_STREAMON, &type) < 0) {
        /* 传感器刚经历快速断电重上电时，等待 30ms 让 CCI/MCLK 稳定后重试一次 */
        usleep(30000);
        if (ioctl(dev->video_fd, VIDIOC_STREAMON, &type) < 0) {
            ALOGE("VIDIOC_STREAMON(%s) failed: %s", rt.video_dev.c_str(), strerror(errno));
            stop_v4l2_pipeline(dev);
            return false;
        }
    }
    dev->v4l2_streaming = true;

    /* 打开传感器子设备查询曝光/增益有效范围并赋予舒适的室内外初始值 */
    dev->sensor_fd = open(rt.sensor_subdev.c_str(), O_RDWR | O_CLOEXEC);
    if (dev->sensor_fd >= 0) {
        struct v4l2_queryctrl qexp {};
        qexp.id = V4L2_CID_EXPOSURE;
        if (ioctl(dev->sensor_fd, VIDIOC_QUERYCTRL, &qexp) == 0 && qexp.maximum > qexp.minimum) {
            dev->isp.min_exp = std::max(16, qexp.minimum);
            dev->isp.max_exp = qexp.maximum;
            dev->isp.cur_exp = std::clamp((qexp.maximum * 3) / 4, dev->isp.min_exp, dev->isp.max_exp);
            struct v4l2_control c { V4L2_CID_EXPOSURE, dev->isp.cur_exp };
            ioctl(dev->sensor_fd, VIDIOC_S_CTRL, &c);
        }
        struct v4l2_queryctrl qgain {};
        qgain.id = V4L2_CID_ANALOGUE_GAIN;
        if (ioctl(dev->sensor_fd, VIDIOC_QUERYCTRL, &qgain) == 0 && qgain.maximum > qgain.minimum) {
            dev->isp.min_gain = std::max(16, qgain.minimum);
            dev->isp.max_gain = qgain.maximum;
            dev->isp.cur_gain = std::clamp(qgain.minimum * 2, dev->isp.min_gain, dev->isp.max_gain);
            struct v4l2_control c { V4L2_CID_ANALOGUE_GAIN, dev->isp.cur_gain };
            ioctl(dev->sensor_fd, VIDIOC_S_CTRL, &c);
        }
    }

    if (dev->cam_id == 0 && !rt.lens_subdev.empty()) {
        dev->lens_fd = open(rt.lens_subdev.c_str(), O_RDWR | O_CLOEXEC);
        if (dev->lens_fd >= 0) {
            struct v4l2_queryctrl qfoc {};
            qfoc.id = V4L2_CID_FOCUS_ABSOLUTE;
            if (ioctl(dev->lens_fd, VIDIOC_QUERYCTRL, &qfoc) == 0 && qfoc.maximum > qfoc.minimum) {
                dev->focus_min = qfoc.minimum;
                dev->focus_max = qfoc.maximum;
            }
            int manual_dac = get_prop_int("persist.elish618.cam0.focus", -1);
            if (manual_dac >= 0) {
                set_vcm_focus_dac(dev, manual_dac);
                dev->af_scanning = false;
                dev->af_locked = true;
            } else {
                set_vcm_focus_dac(dev, 340);
                dev->af_scanning = false;
                dev->af_locked = false;
            }
            ALOGI("Camera 0 VCM lens %s ready (range=%d..%d cur=%d)",
                  rt.lens_subdev.c_str(), dev->focus_min, dev->focus_max, dev->focus_cur);
        }
    }

    ALOGI("Camera %d streaming active (%ux%u stride=%u)",
          dev->cam_id, spec.raw_width, spec.raw_height, dev->raw_stride);
    return true;
}

static uint64_t monotonic_ns() {
    struct timespec ts {};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
}

static void wait_and_close_fence(int &fence_fd) {
    if (fence_fd >= 0) {
        struct pollfd pfd { fence_fd, POLLIN, 0 };
        poll(&pfd, 1, 300);
        close(fence_fd);
        fence_fd = -1;
    }
}

static bool fill_stream_buffer(int cam_id, const camera3_stream_buffer_t &sb,
                               const std::vector<uint8_t> &rgb, uint32_t rgb_w, uint32_t rgb_h,
                               int jpeg_quality, int jpeg_orientation) {
    if (!sb.buffer || !*sb.buffer) return false;
    const auto *eh = reinterpret_cast<const elish618_native_handle_t *>(*sb.buffer);
    if (eh->numFds < 1 || eh->data[EH_FD] < 0) return false;

    int dmabuf_fd = eh->data[EH_FD];
    uint32_t w = sb.stream->width;
    uint32_t h = sb.stream->height;
    int fmt = (eh->numInts >= EH_RESERVED && eh->data[EH_MAGIC] == (int)ELISH618_HANDLE_MAGIC)
                  ? eh->data[EH_FORMAT]
                  : sb.stream->format;

    uint64_t map_size = 0;
    uint32_t stride_bytes = 0, uv_offset = 0, uv_stride = 0;
    if (eh->numInts >= EH_RESERVED && eh->data[EH_MAGIC] == (int)ELISH618_HANDLE_MAGIC) {
        map_size = e6_u64_from_pair(eh->data[EH_SIZE_LO], eh->data[EH_SIZE_HI]);
        stride_bytes = (uint32_t)eh->data[EH_STRIDE_BYTES];
        uv_offset = (uint32_t)eh->data[EH_UV_OFFSET];
        uv_stride = (uint32_t)eh->data[EH_UV_STRIDE];
    } else {
        elish618_layout_t lay {};
        if (elish618_calc_layout(w, h, 1, sb.stream->format, GRALLOC_USAGE_HW_CAMERA_WRITE, &lay) < 0) {
            return false;
        }
        fmt = lay.resolved_format;
        map_size = lay.total_size;
        stride_bytes = lay.stride_bytes;
        uv_offset = lay.uv_offset;
        uv_stride = lay.uv_stride;
    }

    if (map_size == 0) return false;
    void *mapped = mmap(nullptr, (size_t)map_size, PROT_READ | PROT_WRITE, MAP_SHARED, dmabuf_fd, 0);
    if (mapped == MAP_FAILED) {
        ALOGE("mmap output dmabuf fd=%d size=%llu failed: %s",
              dmabuf_fd, (unsigned long long)map_size, strerror(errno));
        return false;
    }

    struct dma_buf_sync sync_start { DMA_BUF_SYNC_START | DMA_BUF_SYNC_WRITE };
    ioctl(dmabuf_fd, DMA_BUF_IOCTL_SYNC, &sync_start);

    char flip_key[64];
    snprintf(flip_key, sizeof(flip_key), "persist.elish618.cam%d.flip", cam_id);
    int def_flip = (cam_id >= 0 && cam_id < 2) ? kSensorSpecs[cam_id].default_flip : 0;
    int flip_mask = get_prop_int(flip_key, def_flip);
    bool flip_h = (flip_mask & 1) != 0;
    bool flip_v = (flip_mask & 2) != 0;

    bool ok = true;
    auto *dst = static_cast<uint8_t *>(mapped);

    if (sb.stream->format == HAL_PF_BLOB || fmt == HAL_PF_BLOB) {
        /* Camera3 BLOB 流中 stream->width/height 为目标图像宽高，Gralloc 缓冲实际字节容量位于 EH_WIDTH / map_size */
        uint32_t jpeg_w = (w >= 64 && w <= 4096) ? (w & ~1U) : 1920;
        uint32_t jpeg_h = (h >= 64 && h <= 4096) ? (h & ~1U) : 1440;
        std::vector<uint8_t> tmp_y((size_t)jpeg_w * jpeg_h);
        std::vector<uint8_t> tmp_uv((size_t)jpeg_w * (jpeg_h / 2));
        scale_rgb_to_nv12(rgb.data(), rgb_w, rgb_h, flip_h, flip_v,
                          tmp_y.data(), jpeg_w, tmp_uv.data(), jpeg_w, jpeg_w, jpeg_h, false);

        size_t alloc_bytes = (eh->numInts >= EH_RESERVED && eh->data[EH_MAGIC] == (int)ELISH618_HANDLE_MAGIC &&
                              eh->data[EH_WIDTH] > 4096)
                                 ? (size_t)(uint32_t)eh->data[EH_WIDTH]
                                 : (size_t)map_size;
        size_t blob_cap = std::min<size_t>(alloc_bytes, (size_t)map_size);
        if (blob_cap <= sizeof(camera3_jpeg_blob_t) + 1024) {
            ok = false;
        } else {
            size_t max_jpeg = blob_cap - sizeof(camera3_jpeg_blob_t);
            size_t jpeg_sz = encode_nv12_to_jpeg(tmp_y.data(), jpeg_w, tmp_uv.data(), jpeg_w,
                                                 jpeg_w, jpeg_h, jpeg_quality, jpeg_orientation,
                                                 dst, max_jpeg);
            if (jpeg_sz == 0) {
                ok = false;
            } else {
                camera3_jpeg_blob_t trailer {};
                trailer.jpeg_blob_id = CAMERA3_JPEG_BLOB_ID;
                trailer.jpeg_size = (uint32_t)jpeg_sz;
                memcpy(dst + blob_cap - sizeof(camera3_jpeg_blob_t), &trailer, sizeof(trailer));
            }
        }
    } else if (fmt == HAL_PF_YCBCR_420_888 || fmt == HAL_PF_YCRCB_420_SP) {
        scale_rgb_to_nv12(rgb.data(), rgb_w, rgb_h, flip_h, flip_v,
                          dst, stride_bytes, dst + uv_offset, uv_stride,
                          w, h, fmt == HAL_PF_YCRCB_420_SP);
    } else if (fmt == HAL_PF_RGBA_8888 || fmt == HAL_PF_RGBX_8888) {
        scale_rgb_to_rgba(rgb.data(), rgb_w, rgb_h, flip_h, flip_v, dst, stride_bytes, w, h);
    } else {
        /* 兜底按 NV12 写入 */
        uint32_t sb_y = e6_align_up(w, 64);
        uint32_t off_uv = sb_y * e6_align_up(h, 2);
        scale_rgb_to_nv12(rgb.data(), rgb_w, rgb_h, flip_h, flip_v,
                          dst, sb_y, dst + off_uv, sb_y, w, h, false);
    }

    struct dma_buf_sync sync_end { DMA_BUF_SYNC_END | DMA_BUF_SYNC_WRITE };
    ioctl(dmabuf_fd, DMA_BUF_IOCTL_SYNC, &sync_end);
    munmap(mapped, (size_t)map_size);
    return ok;
}

static void fail_pending_request(ElishCameraDevice *dev, PendingRequest &req) {
    for (auto &sb : req.out_bufs) {
        wait_and_close_fence(sb.acquire_fence);
        sb.release_fence = -1;
        sb.status = CAMERA3_BUFFER_STATUS_ERROR;
    }

    if (dev->callbacks && dev->callbacks->notify) {
        camera3_notify_msg_t msg {};
        msg.type = CAMERA3_MSG_ERROR;
        msg.message.error.frame_number = req.frame_number;
        msg.message.error.error_stream = nullptr;
        msg.message.error.error_code = CAMERA3_MSG_ERROR_REQUEST;
        dev->callbacks->notify(dev->callbacks, &msg);
    }

    if (dev->callbacks && dev->callbacks->process_capture_result) {
        camera3_capture_result_t res {};
        res.frame_number = req.frame_number;
        res.result = nullptr;
        res.num_output_buffers = (uint32_t)req.out_bufs.size();
        res.output_buffers = req.out_bufs.data();
        res.input_buffer = nullptr;
        res.partial_result = 0;
        dev->callbacks->process_capture_result(dev->callbacks, &res);
    }

    if (req.settings) {
        free_camera_metadata(req.settings);
        req.settings = nullptr;
    }
}

static void upsert_metadata(camera_metadata_t *m, uint32_t tag, const void *data, size_t count) {
    if (!m) return;
    camera_metadata_ro_entry_t ro {};
    if (find_camera_metadata_ro_entry(m, tag, &ro) == 0) {
        update_camera_metadata_entry(m, ro.index, data, count, nullptr);
    } else {
        add_camera_metadata_entry(m, tag, data, count);
    }
}

static camera_metadata_t *clone_metadata_with_headroom(const camera_metadata_t *src) {
    if (!src) return nullptr;
    size_t ec = get_camera_metadata_entry_count(src) + 32;
    size_t dc = get_camera_metadata_data_count(src) + 512;
    camera_metadata_t *dst = allocate_camera_metadata(ec, dc);
    if (!dst) return nullptr;
    if (append_camera_metadata(dst, src) != 0) {
        free_camera_metadata(dst);
        return nullptr;
    }
    return dst;
}

static void camera_worker_loop(ElishCameraDevice *dev) {
    std::vector<uint8_t> rgb_frame;
    uint32_t rgb_w = 0, rgb_h = 0;

    while (!dev->stop_worker.load()) {
        PendingRequest req;
        {
            std::unique_lock<std::mutex> lk(dev->req_mtx);
            dev->req_cv.wait(lk, [&] {
                return dev->stop_worker.load() || !dev->req_queue.empty();
            });
            if (dev->stop_worker.load() && dev->req_queue.empty()) break;
            req = std::move(dev->req_queue.front());
            dev->req_queue.pop_front();
        }

        if (dev->flushing.load() || dev->stop_worker.load()) {
            fail_pending_request(dev, req);
            continue;
        }

        if (!dev->v4l2_streaming && !start_v4l2_pipeline(dev)) {
            fail_pending_request(dev, req);
            continue;
        }

        const SensorSpec &spec = kSensorSpecs[dev->cam_id];
        bool got_hw_frame = false;
        uint64_t ts_ns = monotonic_ns();

        struct pollfd pfd { dev->video_fd, POLLIN, 0 };
        int prc = poll(&pfd, 1, 500);
        if (prc > 0 && (pfd.revents & POLLIN)) {
            struct v4l2_plane planes[1] {};
            struct v4l2_buffer vbuf {};
            vbuf.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
            vbuf.memory = V4L2_MEMORY_MMAP;
            vbuf.length = 1;
            vbuf.m.planes = planes;
            if (ioctl(dev->video_fd, VIDIOC_DQBUF, &vbuf) == 0 && vbuf.index < dev->v4l2_bufs.size()) {
                if (vbuf.timestamp.tv_sec > 0 || vbuf.timestamp.tv_usec > 0) {
                    ts_ns = (uint64_t)vbuf.timestamp.tv_sec * 1000000000ULL +
                            (uint64_t)vbuf.timestamp.tv_usec * 1000ULL;
                }
                const auto *raw = static_cast<const uint8_t *>(dev->v4l2_bufs[vbuf.index].addr);
                bool is_bggr = (dev->raw_pixfmt == V4L2_PIX_FMT_SBGGR10P);
                unpack_and_isp_bayer10p(raw, dev->raw_stride, spec.raw_width, spec.raw_height,
                                        is_bggr, dev->isp, rgb_frame, rgb_w, rgb_h, dev->sensor_fd);
                ioctl(dev->video_fd, VIDIOC_QBUF, &vbuf);
                got_hw_frame = true;
            }
        }

        if (!got_hw_frame && rgb_frame.empty()) {
            ALOGW("Camera %d timed out waiting for V4L2 frame %u", dev->cam_id, req.frame_number);
            fail_pending_request(dev, req);
            continue;
        }

        int jpeg_quality = 92;
        int jpeg_orientation = 0;
        if (req.settings) {
            camera_metadata_ro_entry_t e {};
            if (find_camera_metadata_ro_entry(req.settings, ACAMERA_JPEG_QUALITY, &e) == 0 && e.count > 0) {
                jpeg_quality = e.data.u8[0];
            }
            if (find_camera_metadata_ro_entry(req.settings, ACAMERA_JPEG_ORIENTATION, &e) == 0 && e.count > 0) {
                jpeg_orientation = e.data.i32[0];
            }
        }

        /* 1. 先发送 SHUTTER 通知 */
        if (dev->callbacks && dev->callbacks->notify) {
            camera3_notify_msg_t shutter {};
            shutter.type = CAMERA3_MSG_SHUTTER;
            shutter.message.shutter.frame_number = req.frame_number;
            shutter.message.shutter.timestamp = ts_ns;
            dev->callbacks->notify(dev->callbacks, &shutter);
        }

        /* 2. 填充每个输出流缓冲区 */
        for (auto &sb : req.out_bufs) {
            wait_and_close_fence(sb.acquire_fence);
            sb.release_fence = -1;
            bool ok = fill_stream_buffer(dev->cam_id, sb, rgb_frame, rgb_w, rgb_h,
                                         jpeg_quality, jpeg_orientation);
            sb.status = ok ? CAMERA3_BUFFER_STATUS_OK : CAMERA3_BUFFER_STATUS_ERROR;
        }

        /* 3. 构建并回传 CaptureResult 元数据（预留充足容量以确保 SENSOR_TIMESTAMP 等结果标签必定写入） */
        camera_metadata_t *res_meta = req.settings
            ? clone_metadata_with_headroom(req.settings)
            : build_default_request(dev->cam_id, CAMERA3_TEMPLATE_PREVIEW);

        if (res_meta) {
            int64_t ts_i64 = (int64_t)ts_ns;
            int64_t skew_ns = 16666666LL;
            uint8_t ae_state = ACAMERA_CONTROL_AE_STATE_CONVERGED;
            uint8_t awb_state = ACAMERA_CONTROL_AWB_STATE_CONVERGED;
            uint8_t af_state = (dev->cam_id == 0)
                ? (dev->af_locked ? (uint8_t)ACAMERA_CONTROL_AF_STATE_FOCUSED_LOCKED
                                  : (uint8_t)ACAMERA_CONTROL_AF_STATE_PASSIVE_FOCUSED)
                : (uint8_t)ACAMERA_CONTROL_AF_STATE_INACTIVE;
            uint8_t flash_state = (dev->cam_id == 0)
                ? (uint8_t)ACAMERA_FLASH_STATE_READY
                : (uint8_t)ACAMERA_FLASH_STATE_UNAVAILABLE;
            uint8_t lens_state = ACAMERA_LENS_STATE_STATIONARY;
            uint8_t pipe_depth = 2;

            /* 相机内闪光灯常亮模式 (TORCH) 控制 */
            if (dev->cam_id == 0) {
                camera_metadata_ro_entry_t fm {};
                bool want_torch = false;
                if (find_camera_metadata_ro_entry(res_meta, ACAMERA_FLASH_MODE, &fm) == 0 &&
                    fm.count > 0 && fm.data.u8[0] == ACAMERA_FLASH_MODE_TORCH) {
                    want_torch = true;
                }
                if (want_torch != dev->cam_torch_on) {
                    write_flash_torch_hw(want_torch);
                    dev->cam_torch_on = want_torch;
                }
                if (dev->cam_torch_on) {
                    flash_state = ACAMERA_FLASH_STATE_FIRED;
                }
            }

            /* 后置 CN3927 (DW9714) 音圈马达反差自动对焦状态机（启动自动合焦 + 点击对焦触发） */
            static const int32_t kAfSweepDacs[8] = {140, 220, 300, 380, 460, 560, 680, 820};
            camera_metadata_ro_entry_t trig {};
            bool trig_start = (find_camera_metadata_ro_entry(res_meta, ACAMERA_CONTROL_AF_TRIGGER, &trig) == 0 &&
                               trig.count > 0 && trig.data.u8[0] == ACAMERA_CONTROL_AF_TRIGGER_START);
            bool trig_cancel = (find_camera_metadata_ro_entry(res_meta, ACAMERA_CONTROL_AF_TRIGGER, &trig) == 0 &&
                                trig.count > 0 && trig.data.u8[0] == ACAMERA_CONTROL_AF_TRIGGER_CANCEL);

            if (dev->cam_id == 0 && dev->lens_fd >= 0 && get_prop_int("persist.elish618.cam0.focus", -1) < 0) {
                if (trig_cancel) {
                    dev->af_scanning = false;
                    dev->af_locked = false;
                    dev->af_active_trigger = false;
                } else if (trig_start || (!dev->af_scanning && dev->isp.frame_idx == 6)) {
                    dev->af_scanning = true;
                    dev->af_active_trigger = trig_start;
                    dev->af_step_idx = 0;
                    dev->af_settle = 1;
                    dev->af_best_score = -1.0;
                    dev->af_best_dac = dev->focus_cur;
                    set_vcm_focus_dac(dev, kAfSweepDacs[0]);
                } else if (dev->af_scanning && got_hw_frame) {
                    if (dev->af_settle > 0) {
                        --dev->af_settle;
                    } else {
                        double sc = measure_center_sharpness(rgb_frame, rgb_w, rgb_h);
                        if (sc > dev->af_best_score) {
                            dev->af_best_score = sc;
                            dev->af_best_dac = kAfSweepDacs[dev->af_step_idx];
                        }
                        ++dev->af_step_idx;
                        if (dev->af_step_idx < 8) {
                            set_vcm_focus_dac(dev, kAfSweepDacs[dev->af_step_idx]);
                            dev->af_settle = 1;
                        } else {
                            set_vcm_focus_dac(dev, dev->af_best_dac);
                            dev->af_scanning = false;
                            dev->af_locked = dev->af_active_trigger;
                            ALOGI("Camera 0 Contrast-AF converged: best_dac=%d sharpness=%.1f",
                                  dev->af_best_dac, dev->af_best_score);
                        }
                    }
                }

                if (dev->af_scanning) {
                    af_state = dev->af_active_trigger
                        ? (uint8_t)ACAMERA_CONTROL_AF_STATE_ACTIVE_SCAN
                        : (uint8_t)ACAMERA_CONTROL_AF_STATE_PASSIVE_SCAN;
                    lens_state = ACAMERA_LENS_STATE_MOVING;
                } else if (dev->af_locked || trig_start) {
                    af_state = ACAMERA_CONTROL_AF_STATE_FOCUSED_LOCKED;
                } else {
                    af_state = ACAMERA_CONTROL_AF_STATE_PASSIVE_FOCUSED;
                }
            } else if (trig_start) {
                af_state = ACAMERA_CONTROL_AF_STATE_FOCUSED_LOCKED;
            }

            upsert_metadata(res_meta, ACAMERA_SENSOR_TIMESTAMP, &ts_i64, 1);
            upsert_metadata(res_meta, ACAMERA_SENSOR_ROLLING_SHUTTER_SKEW, &skew_ns, 1);
            upsert_metadata(res_meta, ACAMERA_CONTROL_AE_STATE, &ae_state, 1);
            upsert_metadata(res_meta, ACAMERA_CONTROL_AWB_STATE, &awb_state, 1);
            upsert_metadata(res_meta, ACAMERA_CONTROL_AF_STATE, &af_state, 1);
            upsert_metadata(res_meta, ACAMERA_FLASH_STATE, &flash_state, 1);
            upsert_metadata(res_meta, ACAMERA_LENS_STATE, &lens_state, 1);
            upsert_metadata(res_meta, ACAMERA_REQUEST_PIPELINE_DEPTH, &pipe_depth, 1);
        }

        if (dev->callbacks && dev->callbacks->process_capture_result) {
            camera3_capture_result_t res {};
            res.frame_number = req.frame_number;
            res.result = res_meta;
            res.num_output_buffers = (uint32_t)req.out_bufs.size();
            res.output_buffers = req.out_bufs.data();
            res.input_buffer = nullptr;
            res.partial_result = 1;
            dev->callbacks->process_capture_result(dev->callbacks, &res);
        }

        if (res_meta) free_camera_metadata(res_meta);
        if (req.settings) free_camera_metadata(req.settings);
    }

    stop_v4l2_pipeline(dev);
}

/* ============================================================================
 * 7. Camera3Device Ops & CameraModule HMI 导出入口
 * ============================================================================ */

static ElishCameraDevice *to_elish_dev(const camera3_device_t *d) {
    return d ? static_cast<ElishCameraDevice *>(d->priv) : nullptr;
}

static int hal3_initialize(const camera3_device_t *d, const camera3_callback_ops_t *cb) {
    ElishCameraDevice *dev = to_elish_dev(d);
    if (!dev || !cb) return -EINVAL;
    dev->callbacks = cb;
    dev->stop_worker.store(false);
    dev->flushing.store(false);
    if (!dev->worker.joinable()) {
        dev->worker = std::thread(camera_worker_loop, dev);
    }
    return 0;
}

static int hal3_configure_streams(const camera3_device_t *d, camera3_stream_configuration_t *cfg) {
    ElishCameraDevice *dev = to_elish_dev(d);
    if (!dev || !cfg || cfg->num_streams == 0) return -EINVAL;

    for (uint32_t i = 0; i < cfg->num_streams; ++i) {
        camera3_stream_t *s = cfg->streams[i];
        if (!s || s->stream_type != CAMERA3_STREAM_OUTPUT) return -EINVAL;
        s->usage |= GRALLOC_USAGE_SW_WRITE_OFTEN | GRALLOC_USAGE_HW_CAMERA_WRITE;
        s->max_buffers = 4;
    }
    return 0;
}

static const camera_metadata_t *hal3_construct_default_request_settings(const camera3_device_t *d, int type) {
    ElishCameraDevice *dev = to_elish_dev(d);
    if (!dev || type < 1 || type >= CAMERA3_TEMPLATE_COUNT) return nullptr;
    if (!dev->templates[type]) {
        dev->templates[type] = build_default_request(dev->cam_id, type);
    }
    return dev->templates[type];
}

static int hal3_process_capture_request(const camera3_device_t *d, camera3_capture_request_t *req) {
    ElishCameraDevice *dev = to_elish_dev(d);
    if (!dev || !req || req->num_output_buffers == 0 || !req->output_buffers) return -EINVAL;

    if (req->settings) {
        if (dev->last_settings) free_camera_metadata(dev->last_settings);
        dev->last_settings = clone_camera_metadata(req->settings);
    } else if (!dev->last_settings) {
        dev->last_settings = build_default_request(dev->cam_id, CAMERA3_TEMPLATE_PREVIEW);
    }

    PendingRequest pr {};
    pr.frame_number = req->frame_number;
    pr.settings = dev->last_settings ? clone_camera_metadata(dev->last_settings) : nullptr;
    pr.out_bufs.assign(req->output_buffers, req->output_buffers + req->num_output_buffers);

    {
        std::lock_guard<std::mutex> lk(dev->req_mtx);
        dev->req_queue.push_back(std::move(pr));
    }
    dev->req_cv.notify_one();
    return 0;
}

static void hal3_dump(const camera3_device_t * /*d*/, int /*fd*/) {
}

static int hal3_flush(const camera3_device_t *d) {
    ElishCameraDevice *dev = to_elish_dev(d);
    if (!dev) return -EINVAL;

    dev->flushing.store(true);
    std::deque<PendingRequest> drained;
    {
        std::lock_guard<std::mutex> lk(dev->req_mtx);
        drained.swap(dev->req_queue);
    }
    for (auto &r : drained) {
        fail_pending_request(dev, r);
    }
    dev->flushing.store(false);
    return 0;
}

static int hal3_device_close(hw_device_t *hw_dev) {
    if (!hw_dev) return -EINVAL;
    auto *cdev = reinterpret_cast<camera3_device_t *>(hw_dev);
    ElishCameraDevice *dev = to_elish_dev(cdev);
    if (!dev) return -EINVAL;

    dev->stop_worker.store(true);
    dev->req_cv.notify_all();
    if (dev->worker.joinable()) {
        dev->worker.join();
    }
    hal3_flush(cdev);
    stop_v4l2_pipeline(dev);

    for (int i = 0; i < CAMERA3_TEMPLATE_COUNT; ++i) {
        if (dev->templates[i]) free_camera_metadata(dev->templates[i]);
    }
    if (dev->last_settings) free_camera_metadata(dev->last_settings);

    int cid = dev->cam_id;
    ALOGI("Closed camera %d", cid);
    delete dev;

    if (cid == 0) {
        const camera_module_callbacks_t *cb = nullptr;
        bool restore_avail = false;
        {
            std::lock_guard<std::mutex> lk(g_hal_mtx);
            if (g_cam0_open_count > 0) --g_cam0_open_count;
            if (g_cam0_open_count == 0) {
                g_ext_torch_enabled = false;
                cb = g_module_callbacks;
                restore_avail = !find_flash_led_brightness_path().empty();
            }
        }
        if (cb && cb->torch_mode_status_change && restore_avail) {
            cb->torch_mode_status_change(cb, "0", TORCH_MODE_STATUS_AVAILABLE_OFF);
        }
    }
    return 0;
}

struct VendorTagSpec {
    uint32_t tag;
    const char *section;
    const char *name;
    int type; /* 0 = TYPE_BYTE, 1 = TYPE_INT32 */
};

static const VendorTagSpec kVendorTags[ELISH_VTAG_COUNT] = {
    {ELISH_VTAG_ROLE_CAMERA_ID,     "com.xiaomi.cameraid.role", "cameraId",           1},
    {ELISH_VTAG_ROLE_CAMERA_IDS,    "com.xiaomi.cameraid.role", "cameraIds",          1},
    {ELISH_VTAG_XIAOMI_ASD_ENABLED, "xiaomi.ai.asd",            "enabled",            0},
    {ELISH_VTAG_XIAOMI_HDR_ENABLED, "xiaomi.hdr",               "enabled",            0},
    {ELISH_VTAG_XIAOMI_VIDEO_STAB,  "xiaomi.capabilities",      "videoStabilization", 0},
};

static int vt_get_tag_count(const vendor_tag_ops_t * /*ops*/) {
    return ELISH_VTAG_COUNT;
}

static void vt_get_all_tags(const vendor_tag_ops_t * /*ops*/, uint32_t *tag_array) {
    if (!tag_array) return;
    for (int i = 0; i < ELISH_VTAG_COUNT; ++i) {
        tag_array[i] = kVendorTags[i].tag;
    }
}

static const char *vt_get_section_name(const vendor_tag_ops_t * /*ops*/, uint32_t tag) {
    if (tag < ELISH_VTAG_BASE || tag >= ELISH_VTAG_BASE + ELISH_VTAG_COUNT) return nullptr;
    return kVendorTags[tag - ELISH_VTAG_BASE].section;
}

static const char *vt_get_tag_name(const vendor_tag_ops_t * /*ops*/, uint32_t tag) {
    if (tag < ELISH_VTAG_BASE || tag >= ELISH_VTAG_BASE + ELISH_VTAG_COUNT) return nullptr;
    return kVendorTags[tag - ELISH_VTAG_BASE].name;
}

static int vt_get_tag_type(const vendor_tag_ops_t * /*ops*/, uint32_t tag) {
    if (tag < ELISH_VTAG_BASE || tag >= ELISH_VTAG_BASE + ELISH_VTAG_COUNT) return -1;
    return kVendorTags[tag - ELISH_VTAG_BASE].type;
}

static void mod_get_vendor_tag_ops(vendor_tag_ops_t *ops) {
    if (!ops) return;
    ops->get_tag_count = vt_get_tag_count;
    ops->get_all_tags = vt_get_all_tags;
    ops->get_section_name = vt_get_section_name;
    ops->get_tag_name = vt_get_tag_name;
    ops->get_tag_type = vt_get_tag_type;
}

static int mod_get_number_of_cameras(void) {
    std::lock_guard<std::mutex> lk(g_hal_mtx);
    ensure_probed_locked(false);
    return 2;
}

static int mod_get_camera_info(int camera_id, struct camera_info *info) {
    if (camera_id < 0 || camera_id >= 2 || !info) return -EINVAL;
    std::lock_guard<std::mutex> lk(g_hal_mtx);
    ensure_probed_locked(true);

    /* 支持运行时校准属性动态刷新静态元数据中的方向角 */
    if (g_static_meta[camera_id]) {
        int32_t orient = get_sensor_orientation(camera_id);
        upsert_metadata(g_static_meta[camera_id], ACAMERA_SENSOR_ORIENTATION, &orient, 1);
    }

    info->facing = kSensorSpecs[camera_id].hal_facing;
    info->orientation = get_sensor_orientation(camera_id);
    info->device_version = CAMERA_DEVICE_API_VERSION_3_2;
    info->static_camera_characteristics = g_static_meta[camera_id];
    info->resource_cost = 50;
    info->conflicting_devices = nullptr;
    info->conflicting_devices_length = 0;
    return 0;
}

static int mod_set_callbacks(const camera_module_callbacks_t *callbacks) {
    bool has_flash = false;
    bool torch_on = false;
    {
        std::lock_guard<std::mutex> lk(g_hal_mtx);
        g_module_callbacks = callbacks;
        has_flash = !find_flash_led_brightness_path().empty();
        torch_on = g_ext_torch_enabled;
    }
    if (callbacks && callbacks->torch_mode_status_change && has_flash) {
        callbacks->torch_mode_status_change(
            callbacks, "0",
            torch_on ? TORCH_MODE_STATUS_AVAILABLE_ON : TORCH_MODE_STATUS_AVAILABLE_OFF);
    }
    return 0;
}

static int mod_open_legacy(const struct hw_module_t * /*module*/, const char * /*id*/,
                           uint32_t /*halVersion*/, struct hw_device_t ** /*device*/) {
    return -ENOSYS;
}

static int mod_set_torch_mode(const char *camera_id, bool enabled) {
    if (!camera_id || strcmp(camera_id, "0") != 0) {
        return -EINVAL;
    }
    const camera_module_callbacks_t *cb = nullptr;
    {
        std::lock_guard<std::mutex> lk(g_hal_mtx);
        if (g_cam0_open_count > 0) {
            return -EBUSY;
        }
        if (!write_flash_torch_hw(enabled)) {
            return -ENOSYS;
        }
        g_ext_torch_enabled = enabled;
        cb = g_module_callbacks;
    }
    ALOGI("Rear flashlight torch mode -> %s", enabled ? "ON" : "OFF");
    if (cb && cb->torch_mode_status_change) {
        cb->torch_mode_status_change(
            cb, "0",
            enabled ? TORCH_MODE_STATUS_AVAILABLE_ON : TORCH_MODE_STATUS_AVAILABLE_OFF);
    }
    return 0;
}

static int mod_init(void) {
    std::lock_guard<std::mutex> lk(g_hal_mtx);
    ensure_probed_locked();
    ALOGI("elish618 mainline Camera HAL3 initialized (cam0_ready=%d cam1_ready=%d)",
          g_routes[0].valid ? 1 : 0, g_routes[1].valid ? 1 : 0);
    return 0;
}

static int mod_device_open(const hw_module_t *module, const char *id, hw_device_t **device) {
    if (!id || !device) return -EINVAL;
    char *end = nullptr;
    long cam_id = strtol(id, &end, 10);
    if (end == id || *end != '\0' || cam_id < 0 || cam_id >= 2) return -EINVAL;

    if (cam_id == 0) {
        const camera_module_callbacks_t *cb = nullptr;
        {
            std::lock_guard<std::mutex> lk(g_hal_mtx);
            if (g_ext_torch_enabled) {
                write_flash_torch_hw(false);
                g_ext_torch_enabled = false;
            }
            ++g_cam0_open_count;
            cb = g_module_callbacks;
        }
        if (cb && cb->torch_mode_status_change) {
            cb->torch_mode_status_change(cb, "0", TORCH_MODE_STATUS_NOT_AVAILABLE);
        }
    }

    auto *dev = new ElishCameraDevice();
    dev->cam_id = (int)cam_id;
    dev->base.common.tag = HARDWARE_DEVICE_TAG;
    dev->base.common.version = CAMERA_DEVICE_API_VERSION_3_2;
    dev->base.common.module = const_cast<hw_module_t *>(module);
    dev->base.common.close = hal3_device_close;

    dev->ops.initialize = hal3_initialize;
    dev->ops.configure_streams = hal3_configure_streams;
    dev->ops.register_stream_buffers = nullptr;
    dev->ops.construct_default_request_settings = hal3_construct_default_request_settings;
    dev->ops.process_capture_request = hal3_process_capture_request;
    dev->ops.get_metadata_vendor_tag_ops = nullptr;
    dev->ops.dump = hal3_dump;
    dev->ops.flush = hal3_flush;

    dev->base.ops = &dev->ops;
    dev->base.priv = dev;

    *device = &dev->base.common;
    ALOGI("Opened camera %d (%s)", (int)cam_id, kSensorSpecs[cam_id].chip_match);
    return 0;
}

static hw_module_methods_t g_module_methods = {
    .open = mod_device_open,
};

} // namespace

extern "C" __attribute__((visibility("default")))
camera_module_t HMI = {
    .common = {
        .tag = HARDWARE_MODULE_TAG,
        .module_api_version = CAMERA_MODULE_API_VERSION_2_4,
        .hal_api_version = HARDWARE_HAL_API_VERSION,
        .id = CAMERA_HARDWARE_MODULE_ID,
        .name = "Xiaomi elish Linux 6.18.32 Mainline Camera HAL3",
        .author = "elish-6.18.32",
        .methods = &g_module_methods,
        .dso = nullptr,
        .reserved = {0},
    },
    .get_number_of_cameras = mod_get_number_of_cameras,
    .get_camera_info = mod_get_camera_info,
    .set_callbacks = mod_set_callbacks,
    .get_vendor_tag_ops = mod_get_vendor_tag_ops,
    .open_legacy = mod_open_legacy,
    .set_torch_mode = mod_set_torch_mode,
    .init = mod_init,
    .reserved = {nullptr},
};
