#pragma once

#include <C2Component.h>
#include <C2Config.h>
#include <linux/videodev2.h>

#include <cstdint>
#include <initializer_list>
#include <string>
#include <vector>

namespace elish618 {

enum class ElishCodecId {
    Avc = 0,
    Hevc,
    Vp9,
    Vp8,
    Mpeg2,
};

struct ElishCodecDesc {
    ElishCodecId id;
    const char* name;
    const char* alias;
    const char* mediaType;
    uint32_t v4l2Fourcc;
    uint32_t minWidth;
    uint32_t minHeight;
    uint32_t maxWidth;
    uint32_t maxHeight;
    uint32_t defaultMaxInputSize;
    uint32_t defaultOutputDelay;
    uint32_t maxOutputDelay;
    uint32_t rank;
    bool needsAnnexBCsd;
    C2Config::profile_t defaultProfile;
    C2Config::level_t defaultLevel;
    std::vector<uint32_t> profiles;
    std::vector<uint32_t> levels;
};

// 返回 SM8250 主线 Venus (/dev/video* qcom-venus-decoder) 支持的全部 5 种硬件解码器描述表。
// rank=100 优先于软件 Codec2 默认值 (512)，由 Android 17 MediaCodecList 自动作为默认首选硬解器。
inline const std::vector<ElishCodecDesc>& getSupportedDecoders() {
    static const std::vector<ElishCodecDesc> kDecoders = {
        {
            ElishCodecId::Avc,
            "c2.qti.avc.decoder",
            "OMX.qcom.video.decoder.avc",
            "video/avc",
            V4L2_PIX_FMT_H264,
            128, 128, 8192, 8192,
            4U * 1024U * 1024U,
            18, 20,
            100,
            true,
            C2Config::PROFILE_AVC_MAIN,
            C2Config::LEVEL_AVC_5_2,
            {
                C2Config::PROFILE_AVC_BASELINE,
                C2Config::PROFILE_AVC_CONSTRAINED_BASELINE,
                C2Config::PROFILE_AVC_MAIN,
                C2Config::PROFILE_AVC_EXTENDED,
                C2Config::PROFILE_AVC_HIGH,
                C2Config::PROFILE_AVC_PROGRESSIVE_HIGH,
                C2Config::PROFILE_AVC_CONSTRAINED_HIGH,
            },
            {
                C2Config::LEVEL_AVC_1,   C2Config::LEVEL_AVC_1B,  C2Config::LEVEL_AVC_1_1,
                C2Config::LEVEL_AVC_1_2, C2Config::LEVEL_AVC_1_3, C2Config::LEVEL_AVC_2,
                C2Config::LEVEL_AVC_2_1, C2Config::LEVEL_AVC_2_2, C2Config::LEVEL_AVC_3,
                C2Config::LEVEL_AVC_3_1, C2Config::LEVEL_AVC_3_2, C2Config::LEVEL_AVC_4,
                C2Config::LEVEL_AVC_4_1, C2Config::LEVEL_AVC_4_2, C2Config::LEVEL_AVC_5,
                C2Config::LEVEL_AVC_5_1, C2Config::LEVEL_AVC_5_2, C2Config::LEVEL_AVC_6,
            },
        },
        {
            ElishCodecId::Hevc,
            "c2.qti.hevc.decoder",
            "OMX.qcom.video.decoder.hevc",
            "video/hevc",
            V4L2_PIX_FMT_HEVC,
            128, 128, 8192, 8192,
            4U * 1024U * 1024U,
            18, 20,
            100,
            true,
            C2Config::PROFILE_HEVC_MAIN,
            C2Config::LEVEL_HEVC_MAIN_5_2,
            {
                C2Config::PROFILE_HEVC_MAIN,
                C2Config::PROFILE_HEVC_MAIN_10,
                C2Config::PROFILE_HEVC_MAIN_STILL,
            },
            {
                C2Config::LEVEL_HEVC_MAIN_1,   C2Config::LEVEL_HEVC_MAIN_2,
                C2Config::LEVEL_HEVC_MAIN_2_1, C2Config::LEVEL_HEVC_MAIN_3,
                C2Config::LEVEL_HEVC_MAIN_3_1, C2Config::LEVEL_HEVC_MAIN_4,
                C2Config::LEVEL_HEVC_MAIN_4_1, C2Config::LEVEL_HEVC_MAIN_5,
                C2Config::LEVEL_HEVC_MAIN_5_1, C2Config::LEVEL_HEVC_MAIN_5_2,
                C2Config::LEVEL_HEVC_MAIN_6,
                C2Config::LEVEL_HEVC_HIGH_4,   C2Config::LEVEL_HEVC_HIGH_4_1,
                C2Config::LEVEL_HEVC_HIGH_5,   C2Config::LEVEL_HEVC_HIGH_5_1,
                C2Config::LEVEL_HEVC_HIGH_5_2, C2Config::LEVEL_HEVC_HIGH_6,
            },
        },
        {
            ElishCodecId::Vp9,
            "c2.qti.vp9.decoder",
            "OMX.qcom.video.decoder.vp9",
            "video/x-vnd.on2.vp9",
            V4L2_PIX_FMT_VP9,
            128, 128, 8192, 8192,
            4U * 1024U * 1024U,
            12, 16,
            100,
            false,
            C2Config::PROFILE_VP9_0,
            C2Config::LEVEL_VP9_5_1,
            {
                C2Config::PROFILE_VP9_0,
                C2Config::PROFILE_VP9_2,
            },
            {
                C2Config::LEVEL_VP9_1,   C2Config::LEVEL_VP9_1_1, C2Config::LEVEL_VP9_2,
                C2Config::LEVEL_VP9_2_1, C2Config::LEVEL_VP9_3,   C2Config::LEVEL_VP9_3_1,
                C2Config::LEVEL_VP9_4,   C2Config::LEVEL_VP9_4_1, C2Config::LEVEL_VP9_5,
                C2Config::LEVEL_VP9_5_1, C2Config::LEVEL_VP9_5_2, C2Config::LEVEL_VP9_6,
            },
        },
        {
            ElishCodecId::Vp8,
            "c2.qti.vp8.decoder",
            "OMX.qcom.video.decoder.vp8",
            "video/x-vnd.on2.vp8",
            V4L2_PIX_FMT_VP8,
            128, 128, 4096, 4096,
            2U * 1024U * 1024U,
            8, 12,
            100,
            false,
            C2Config::PROFILE_VP8_0,
            C2Config::LEVEL_UNUSED,
            {
                C2Config::PROFILE_VP8_0,
            },
            {
                C2Config::LEVEL_UNUSED,
            },
        },
        {
            ElishCodecId::Mpeg2,
            "c2.qti.mpeg2.decoder",
            "OMX.qcom.video.decoder.mpeg2",
            "video/mpeg2",
            V4L2_PIX_FMT_MPEG2,
            128, 128, 1920, 1920,
            2U * 1024U * 1024U,
            8, 12,
            100,
            true,
            C2Config::PROFILE_MP2V_MAIN,
            C2Config::LEVEL_MP2V_HIGH,
            {
                C2Config::PROFILE_MP2V_SIMPLE,
                C2Config::PROFILE_MP2V_MAIN,
                C2Config::PROFILE_MP2V_HIGH,
            },
            {
                C2Config::LEVEL_MP2V_LOW,
                C2Config::LEVEL_MP2V_MAIN,
                C2Config::LEVEL_MP2V_HIGH_1440,
                C2Config::LEVEL_MP2V_HIGH,
            },
        },
    };
    return kDecoders;
}

inline const ElishCodecDesc* findDecoderByName(const std::string& name) {
    for (const auto& d : getSupportedDecoders()) {
        if (name == d.name || (d.alias && name == d.alias)) {
            return &d;
        }
    }
    return nullptr;
}

struct ElishEncoderDesc {
    ElishCodecId id;
    const char* name;
    const char* alias;
    const char* mediaType;
    uint32_t v4l2Fourcc;
    uint32_t minWidth;
    uint32_t minHeight;
    uint32_t maxWidth;
    uint32_t maxHeight;
    uint32_t maxBitrate;
    uint32_t rank;
    bool hasAnnexBCsd;
    C2Config::profile_t defaultProfile;
    C2Config::level_t defaultLevel;
    std::vector<uint32_t> profiles;
    std::vector<uint32_t> levels;
};

// 返回 SM8250 主线 Venus (/dev/video* qcom-venus-encoder) 支持的硬件编码器描述表。
// 与 /vendor/etc/media_codecs_c2.xml 对齐，rank=100 优先于软件编码器 (512)。
inline const std::vector<ElishEncoderDesc>& getSupportedEncoders() {
    static const std::vector<ElishEncoderDesc> kEncoders = {
        {
            ElishCodecId::Avc,
            "c2.qti.avc.encoder",
            "OMX.qcom.video.encoder.avc",
            "video/avc",
            V4L2_PIX_FMT_H264,
            128, 128, 4096, 2304,
            120000000u,
            100,
            true,
            C2Config::PROFILE_AVC_HIGH,
            C2Config::LEVEL_AVC_4_1,
            {
                C2Config::PROFILE_AVC_BASELINE,
                C2Config::PROFILE_AVC_CONSTRAINED_BASELINE,
                C2Config::PROFILE_AVC_MAIN,
                C2Config::PROFILE_AVC_HIGH,
                C2Config::PROFILE_AVC_CONSTRAINED_HIGH,
            },
            {
                C2Config::LEVEL_AVC_1,   C2Config::LEVEL_AVC_1B,  C2Config::LEVEL_AVC_1_1,
                C2Config::LEVEL_AVC_1_2, C2Config::LEVEL_AVC_1_3, C2Config::LEVEL_AVC_2,
                C2Config::LEVEL_AVC_2_1, C2Config::LEVEL_AVC_2_2, C2Config::LEVEL_AVC_3,
                C2Config::LEVEL_AVC_3_1, C2Config::LEVEL_AVC_3_2, C2Config::LEVEL_AVC_4,
                C2Config::LEVEL_AVC_4_1, C2Config::LEVEL_AVC_4_2, C2Config::LEVEL_AVC_5,
                C2Config::LEVEL_AVC_5_1, C2Config::LEVEL_AVC_5_2,
            },
        },
        {
            ElishCodecId::Hevc,
            "c2.qti.hevc.encoder",
            "OMX.qcom.video.encoder.hevc",
            "video/hevc",
            V4L2_PIX_FMT_HEVC,
            128, 128, 4096, 2304,
            120000000u,
            100,
            true,
            C2Config::PROFILE_HEVC_MAIN,
            C2Config::LEVEL_HEVC_MAIN_4_1,
            {
                C2Config::PROFILE_HEVC_MAIN,
                C2Config::PROFILE_HEVC_MAIN_STILL,
            },
            {
                C2Config::LEVEL_HEVC_MAIN_1,   C2Config::LEVEL_HEVC_MAIN_2,
                C2Config::LEVEL_HEVC_MAIN_2_1, C2Config::LEVEL_HEVC_MAIN_3,
                C2Config::LEVEL_HEVC_MAIN_3_1, C2Config::LEVEL_HEVC_MAIN_4,
                C2Config::LEVEL_HEVC_MAIN_4_1, C2Config::LEVEL_HEVC_MAIN_5,
                C2Config::LEVEL_HEVC_MAIN_5_1, C2Config::LEVEL_HEVC_MAIN_5_2,
                C2Config::LEVEL_HEVC_HIGH_4,   C2Config::LEVEL_HEVC_HIGH_4_1,
                C2Config::LEVEL_HEVC_HIGH_5,   C2Config::LEVEL_HEVC_HIGH_5_1,
                C2Config::LEVEL_HEVC_HIGH_5_2,
            },
        },
        {
            ElishCodecId::Vp8,
            "c2.qti.vp8.encoder",
            "OMX.qcom.video.encoder.vp8",
            "video/x-vnd.on2.vp8",
            V4L2_PIX_FMT_VP8,
            128, 128, 4096, 2304,
            70000000u,
            100,
            false,
            C2Config::PROFILE_VP8_0,
            C2Config::LEVEL_UNUSED,
            {
                C2Config::PROFILE_VP8_0,
            },
            {
                C2Config::LEVEL_UNUSED,
            },
        },
    };
    return kEncoders;
}

inline const ElishEncoderDesc* findEncoderByName(const std::string& name) {
    for (const auto& e : getSupportedEncoders()) {
        if (name == e.name || (e.alias && name == e.alias)) {
            return &e;
        }
    }
    return nullptr;
}

}  // namespace elish618
