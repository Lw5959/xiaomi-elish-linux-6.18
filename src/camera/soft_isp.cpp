/*
 * soft_isp.cpp — 实时软 ISP (MIPI RAW10 -> CCM + Gamma + 锐化 + 防拖影 AE + 两阶段 VCM 对焦)
 */

#include "camera_common.h"

#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <sys/ioctl.h>
#include <algorithm>

namespace elish_cam {
namespace {

static uint8_t g_gamma_lut[1024];
static pthread_once_t g_lut_once = PTHREAD_ONCE_INIT;

/* 按摄像头缓存最近一次收敛的 3A 参数，前后摄切换重开时直接沿用，避免首帧爆白/偏色 */
struct Cached3A {
    bool valid = false;
    uint64_t ts_ns = 0;
    int32_t exp = 0;
    int32_t gain = 0;
    float r_gain = 1.45f;
    float b_gain = 1.55f;
};
static std::mutex g_3a_cache_mtx;
static Cached3A g_3a_cache[2];
static constexpr uint64_t kCached3ATtlNs = 300ULL * 1000000000ULL;

static void init_gamma_lut() {
    for (int i = 0; i < 1024; ++i) {
        /* 扣除传感器 10-bit 黑电平 (64) 后做标准 sRGB 分段伽马映射 */
        float norm = (i <= 64) ? 0.0f : (float)(i - 64) / (float)(1023 - 64);
        norm = std::clamp(norm, 0.0f, 1.0f);
        float srgb = (norm <= 0.0031308f) ? (12.92f * norm) : (1.055f * powf(norm, 1.0f / 2.2f) - 0.055f);
        g_gamma_lut[i] = (uint8_t)std::clamp((int)(srgb * 255.0f + 0.5f), 0, 255);
    }
}

} // namespace

const uint8_t *get_isp_gamma_lut() {
    pthread_once(&g_lut_once, init_gamma_lut);
    return g_gamma_lut;
}

void save_cached_3a(int cam_id, const IspState &isp) {
    if (cam_id < 0 || cam_id >= 2) return;
    std::lock_guard<std::mutex> lk(g_3a_cache_mtx);
    Cached3A &c = g_3a_cache[cam_id];
    c.valid = true;
    c.ts_ns = monotonic_ns();
    c.exp = isp.cur_exp;
    c.gain = isp.cur_gain;
    c.r_gain = isp.r_gain;
    c.b_gain = isp.b_gain;
}

void init_sensor_ae_controls(int cam_id, int sensor_fd, IspState &isp) {
    if (sensor_fd < 0) return;

    Cached3A cached {};
    if (cam_id >= 0 && cam_id < 2) {
        std::lock_guard<std::mutex> lk(g_3a_cache_mtx);
        uint64_t now = monotonic_ns();
        if (g_3a_cache[cam_id].valid && now >= g_3a_cache[cam_id].ts_ns &&
            (now - g_3a_cache[cam_id].ts_ns) < kCached3ATtlNs) {
            cached = g_3a_cache[cam_id];
        }
    }

    if (cached.valid) {
        isp.r_gain = std::clamp(cached.r_gain, 0.85f, 2.50f);
        isp.b_gain = std::clamp(cached.b_gain, 0.85f, 2.50f);
    }

    struct v4l2_queryctrl qexp {};
    qexp.id = V4L2_CID_EXPOSURE;
    if (ioctl(sensor_fd, VIDIOC_QUERYCTRL, &qexp) == 0 && qexp.maximum > qexp.minimum) {
        isp.min_exp = std::max(16, qexp.minimum);
        isp.max_exp = qexp.maximum;
        /* 优先恢复上次收敛快门；冷启动对齐 50Hz 工频 20ms (0.60*max_exp)，防止首帧过曝与室内频闪 */
        int32_t init_exp = cached.valid
            ? cached.exp
            : (int32_t)lround((double)qexp.maximum * 0.60);
        isp.cur_exp = std::clamp(init_exp, isp.min_exp, isp.max_exp);
        struct v4l2_control c { V4L2_CID_EXPOSURE, isp.cur_exp };
        ioctl(sensor_fd, VIDIOC_S_CTRL, &c);
    }
    struct v4l2_queryctrl qgain {};
    qgain.id = V4L2_CID_ANALOGUE_GAIN;
    if (ioctl(sensor_fd, VIDIOC_QUERYCTRL, &qgain) == 0 && qgain.maximum > qgain.minimum) {
        isp.min_gain = std::max(16, qgain.minimum);
        isp.max_gain = qgain.maximum;
        /* 冷启动保守使用 2x 起步增益，避免高亮场景开镜首帧过曝发白 */
        int32_t init_gain = cached.valid ? cached.gain : (qgain.minimum * 2);
        isp.cur_gain = std::clamp(init_gain, isp.min_gain, isp.max_gain);
        struct v4l2_control c { V4L2_CID_ANALOGUE_GAIN, isp.cur_gain };
        ioctl(sensor_fd, VIDIOC_S_CTRL, &c);
    }
}

void unpack_and_isp_bayer10p(const uint8_t *raw, uint32_t raw_stride,
                             uint32_t raw_w, uint32_t raw_h, bool is_bggr,
                             IspState &isp, std::vector<uint8_t> &rgb_out,
                             uint32_t &out_w, uint32_t &out_h,
                             int sensor_subdev_fd) {
    const uint8_t *lut = get_isp_gamma_lut();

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
                    g10 = ((int32_t)c00 + (int32_t)c11) >> 1;
                    r10 = c01;
                    b10 = c10;
                } else {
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

                int32_t rw = (rl * rg_q8) >> 8;
                int32_t bw = (bl * bg_q8) >> 8;

                int32_t rc = ((346 * rw - 66 * gl - 24 * bw + 128) >> 8) + 64;
                int32_t gc = ((-38 * rw + 332 * gl - 38 * bw + 128) >> 8) + 64;
                int32_t bc = ((-18 * rw - 74 * gl + 348 * bw + 128) >> 8) + 64;

                d[0] = lut[std::clamp(rc, 0, 1023)];
                d[1] = lut[std::clamp(gc, 0, 1023)];
                d[2] = lut[std::clamp(bc, 0, 1023)];
            };

            emit_cell(r0_0, r0_1, r1_0, r1_1, dst);
            emit_cell(r0_2, r0_3, r1_2, r1_3, dst + 3);
            dst += 6;
        }
    }

    /* 实时预览流叠加轻量 3x3 亮度锐化 (strength_q4 = 9 -> 0.56x)，保持 30fps 与人脸解锁低延迟 */
    sharpen_rgb_luma(rgb_out, out_w, out_h, 9);

    /* 每 3 帧平滑更新一次 AWB 与防抖拐点 AE (优先保 ~1/60s 快门抑制手持运动模糊) */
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

        double target_g = 165.0;
        if (sensor_subdev_fd >= 0 && avg_g > 0.5) {
            double ratio = std::clamp(target_g / avg_g, 0.72, 1.40);
            if (ratio < 0.91 || ratio > 1.09) {
                double total_ev = (double)isp.cur_exp * (double)isp.cur_gain * ratio;
                double knee_exp = (double)std::max(isp.min_exp, isp.max_exp / 2);
                double knee_gain = (double)std::min(isp.max_gain, isp.min_gain * 4);
                int32_t new_exp = isp.cur_exp;
                int32_t new_gain = isp.cur_gain;

                if (total_ev <= knee_exp * (double)isp.min_gain) {
                    new_gain = isp.min_gain;
                    new_exp = (int32_t)std::clamp(total_ev / (double)new_gain,
                                                  (double)isp.min_exp, knee_exp);
                } else if (total_ev <= knee_exp * knee_gain) {
                    new_exp = (int32_t)knee_exp;
                    new_gain = (int32_t)std::clamp(total_ev / knee_exp,
                                                   (double)isp.min_gain, knee_gain);
                } else {
                    new_exp = (int32_t)std::clamp(total_ev / knee_gain,
                                                  knee_exp, (double)isp.max_exp);
                    new_gain = (int32_t)std::clamp(total_ev / (double)std::max(new_exp, 1),
                                                   (double)isp.min_gain, (double)isp.max_gain);
                }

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

/* 计算中心 36%x36% 对焦区域归一化 Tenengrad 清晰度评分（抗曝光波动） */
double measure_center_sharpness(const std::vector<uint8_t> &rgb, uint32_t w, uint32_t h,
                                double *out_mean_luma) {
    if (w < 32 || h < 32 || rgb.size() < (size_t)w * h * 3) {
        if (out_mean_luma) *out_mean_luma = 0.0;
        return 0.0;
    }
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
    if (cnt == 0) {
        if (out_mean_luma) *out_mean_luma = 0.0;
        return 0.0;
    }
    double mean_l = std::max(12.0, (double)lum_sum / (double)cnt);
    if (out_mean_luma) *out_mean_luma = mean_l;
    return ((double)grad_sum / (double)cnt) / (mean_l * mean_l) * 10000.0;
}

/* 后置 CN3927 (DW9714) 两阶段 (粗扫+精扫+抛物线插值) 音圈马达反差自动对焦状态机 + 抗抖连续追焦 */
void update_contrast_af(ElishCameraDevice *dev, const camera_metadata_t *res_meta,
                        bool got_hw_frame, uint64_t frame_ts_ns,
                        const std::vector<uint8_t> &rgb_frame,
                        uint32_t rgb_w, uint32_t rgb_h,
                        uint8_t &af_state, uint8_t &lens_state) {
    static constexpr int32_t kCoarseDacs[8] = {120, 210, 300, 390, 480, 580, 680, 780};
    static constexpr int32_t kFineOffsets[5] = {-50, -25, 0, 25, 50};
    static constexpr int32_t kLocalOffsets[5] = {-60, -30, 0, 30, 60};
    static constexpr uint32_t kAfInitialFrame = 24;
    static constexpr uint32_t kAfCafCooldownFrames = 240; /* ~8s 冷却，避免频繁重聚焦 */
    static constexpr uint32_t kAfCafCheckStride = 10;     /* 每 10 帧采样一次 */
    static constexpr int kAfPostSettleFrames = 10;        /* 收敛后等待 10 帧稳定再采基线 */
    static constexpr int kAfBlurConfirmCount = 5;         /* 连续 5 次确认失焦/换景 (~1.6s) 才重对焦 */
    static constexpr double kAfSharpDropRatio = 0.52;     /* 仅清晰度实质跌破 52% 才视为失焦 */
    static constexpr double kAfLumaShiftRatio = 0.45;
    static constexpr double kAfLumaShiftMin = 28.0;
    /* af_move_done_ns 已包含 DW9714 硬件 LSC 到位时间；再叠加 OV13B10 曝光(30ms)+读出(33ms)=65ms */
    static constexpr uint64_t kAfExposureReadoutNs = 65000000ULL;

    camera_metadata_ro_entry_t mode_entry {};
    uint8_t af_mode = ACAMERA_CONTROL_AF_MODE_CONTINUOUS_PICTURE;
    if (find_camera_metadata_ro_entry(res_meta, ACAMERA_CONTROL_AF_MODE, &mode_entry) == 0 &&
        mode_entry.count > 0) {
        af_mode = mode_entry.data.u8[0];
    }
    const bool is_caf = (af_mode == ACAMERA_CONTROL_AF_MODE_CONTINUOUS_PICTURE ||
                         af_mode == ACAMERA_CONTROL_AF_MODE_CONTINUOUS_VIDEO);

    camera_metadata_ro_entry_t trig {};
    bool trig_start = (find_camera_metadata_ro_entry(res_meta, ACAMERA_CONTROL_AF_TRIGGER, &trig) == 0 &&
                       trig.count > 0 && trig.data.u8[0] == ACAMERA_CONTROL_AF_TRIGGER_START);
    bool trig_cancel = (find_camera_metadata_ro_entry(res_meta, ACAMERA_CONTROL_AF_TRIGGER, &trig) == 0 &&
                        trig.count > 0 && trig.data.u8[0] == ACAMERA_CONTROL_AF_TRIGGER_CANCEL);

    auto read_sharpness = [&](double *out_luma) -> double {
        if (dev->gpu_af_valid) {
            if (out_luma) *out_luma = dev->gpu_af_luma;
            return dev->gpu_af_sharpness;
        }
        return measure_center_sharpness(rgb_frame, rgb_w, rgb_h, out_luma);
    };

    /* 单次直写目标 DAC 并结合硬件 LSC 到位时间戳与帧下限等待完整新曝光帧 */
    auto step_vcm_and_arm = [&](int32_t target_dac) {
        int32_t clamped = std::clamp(target_dac, dev->focus_min, dev->focus_max);
        int32_t delta = abs(clamped - dev->focus_cur);
        set_vcm_focus_dac(dev, clamped);
        dev->af_settle = (delta > 160) ? 5 : 3;
        dev->af_wait_frames = 0;
    };

    if (dev->cam_id == 0 && dev->lens_fd >= 0 && af_mode != ACAMERA_CONTROL_AF_MODE_OFF &&
        get_prop_int("persist.elish618.cam0.focus", -1) < 0) {
        /* 对焦落定后等待镜头机械阻尼与 AE 稳定，再采样真实的稳态清晰度/亮度基线 */
        if (!dev->af_scanning && got_hw_frame && dev->af_post_settle > 0) {
            --dev->af_post_settle;
            if (dev->af_post_settle == 0) {
                double base_luma = 0.0;
                double base_sc = read_sharpness(&base_luma);
                if (base_sc > 0.5) dev->af_ref_sharpness = base_sc;
                if (base_luma > 0.5) dev->af_ref_luma = base_luma;
                dev->af_blur_streak = 0;
            }
        }

        bool passive_retrigger = false;
        if (is_caf && !dev->af_scanning && !dev->af_locked && dev->af_post_settle == 0 && got_hw_frame &&
            dev->isp.frame_idx > dev->af_last_scan_frame + kAfCafCooldownFrames &&
            (dev->isp.frame_idx % kAfCafCheckStride == 0)) {
            double cur_luma = 0.0;
            double cur_sc = read_sharpness(&cur_luma);
            bool sharp_dropped = (dev->af_ref_sharpness > 2.0 && cur_sc < dev->af_ref_sharpness * kAfSharpDropRatio);
            bool luma_shifted = (dev->af_ref_luma > 1.0 &&
                                 fabs(cur_luma - dev->af_ref_luma) > std::max(kAfLumaShiftMin, dev->af_ref_luma * kAfLumaShiftRatio));
            if (sharp_dropped || luma_shifted) {
                if (++dev->af_blur_streak >= kAfBlurConfirmCount) {
                    passive_retrigger = true;
                    dev->af_blur_streak = 0;
                }
            } else {
                dev->af_blur_streak = 0;
                /* 场景清晰稳定时用慢速 EMA 跟踪轻微光照变化，避免 AE 微调累积误触发 */
                if (cur_sc > dev->af_ref_sharpness * 0.85 && cur_sc < dev->af_ref_sharpness * 1.4) {
                    dev->af_ref_sharpness = dev->af_ref_sharpness * 0.90 + cur_sc * 0.10;
                    dev->af_ref_luma = dev->af_ref_luma * 0.90 + cur_luma * 0.10;
                }
            }
        }

        if (trig_cancel) {
            dev->af_scanning = false;
            dev->af_fine_stage = false;
            dev->af_local_only = false;
            dev->af_locked = false;
            dev->af_active_trigger = false;
            dev->af_blur_streak = 0;
        } else if (trig_start ||
                   (!dev->af_scanning && is_caf && (dev->isp.frame_idx == kAfInitialFrame || passive_retrigger))) {
            dev->af_scanning = true;
            dev->af_active_trigger = trig_start;
            dev->af_blur_streak = 0;
            dev->af_post_settle = 0;
            dev->af_step_idx = 0;
            dev->af_best_score = -1.0;
            dev->af_best_dac = dev->focus_cur;

            if (trig_start) {
                ALOGI("Camera 0 AF trigger START: mode=%u roi=%d[%u,%u-%u,%u] cur_dac=%d",
                      af_mode, dev->af_roi_valid ? 1 : 0,
                      dev->af_roi_x0, dev->af_roi_y0, dev->af_roi_x1, dev->af_roi_y1, dev->focus_cur);
            }

            /* 被动追焦优先在当前对焦位附近小幅局部微调（±60 DAC），避免动辄全行程风箱；
             * 手动点按对焦或首帧开机对焦走完整粗扫+精扫+抛物线插值。 */
            if (passive_retrigger && !trig_start) {
                dev->af_local_only = true;
                dev->af_fine_stage = true;
                dev->af_fine_center = dev->focus_cur;
                step_vcm_and_arm(dev->af_fine_center + kLocalOffsets[0]);
            } else {
                dev->af_local_only = false;
                dev->af_fine_stage = false;
                step_vcm_and_arm(kCoarseDacs[0]);
            }
        } else if (dev->af_scanning && got_hw_frame) {
            ++dev->af_wait_frames;
            bool ts_ready = (dev->af_move_done_ns == 0 || frame_ts_ns == 0 ||
                             frame_ts_ns >= dev->af_move_done_ns + kAfExposureReadoutNs);
            if (dev->af_wait_frames < dev->af_settle || (!ts_ready && dev->af_wait_frames < 12)) {
                /* 等待本步 VCM 硬件 LSC 到位且新曝光帧完整读出 */
            } else if (!dev->af_fine_stage) {
                double sc = read_sharpness(nullptr);
                if (sc > dev->af_best_score) {
                    dev->af_best_score = sc;
                    dev->af_best_dac = kCoarseDacs[dev->af_step_idx];
                }
                ++dev->af_step_idx;
                if (dev->af_step_idx < 8) {
                    step_vcm_and_arm(kCoarseDacs[dev->af_step_idx]);
                } else {
                    dev->af_fine_stage = true;
                    dev->af_fine_center = dev->af_best_dac;
                    dev->af_step_idx = 0;
                    dev->af_best_score = -1.0;
                    step_vcm_and_arm(dev->af_fine_center + kFineOffsets[0]);
                }
            } else if (dev->af_local_only) {
                double mean_l = 0.0;
                double sc = read_sharpness(&mean_l);
                int32_t cur_dac = std::clamp(dev->af_fine_center + kLocalOffsets[dev->af_step_idx],
                                             dev->focus_min, dev->focus_max);
                dev->af_fine_dacs[dev->af_step_idx] = cur_dac;
                dev->af_fine_scores[dev->af_step_idx] = sc;
                if (sc > dev->af_best_score) {
                    dev->af_best_score = sc;
                    dev->af_best_dac = cur_dac;
                    dev->af_ref_luma = mean_l;
                }
                ++dev->af_step_idx;
                if (dev->af_step_idx < 5) {
                    step_vcm_and_arm(dev->af_fine_center + kLocalOffsets[dev->af_step_idx]);
                } else if (dev->af_best_score < dev->af_ref_sharpness * 0.65 &&
                           (dev->af_best_dac == std::clamp(dev->af_fine_center + kLocalOffsets[0], dev->focus_min, dev->focus_max) ||
                            dev->af_best_dac == std::clamp(dev->af_fine_center + kLocalOffsets[4], dev->focus_min, dev->focus_max))) {
                    /* 局部搜索触及边界且清晰度仍未恢复（物体大幅拉近/拉远），再平滑降级为全行程扫焦 */
                    dev->af_local_only = false;
                    dev->af_fine_stage = false;
                    dev->af_step_idx = 0;
                    dev->af_best_score = -1.0;
                    step_vcm_and_arm(kCoarseDacs[0]);
                } else {
                    set_vcm_focus_dac(dev, dev->af_best_dac);
                    dev->af_scanning = false;
                    dev->af_fine_stage = false;
                    dev->af_local_only = false;
                    dev->af_locked = false;
                    dev->af_post_settle = kAfPostSettleFrames;
                    dev->af_last_scan_frame = dev->isp.frame_idx;
                    ALOGI("Camera 0 Local AF converged: best_dac=%d sharpness=%.1f",
                          dev->af_best_dac, dev->af_best_score);
                }
            } else {
                double mean_l = 0.0;
                double sc = read_sharpness(&mean_l);
                int32_t cur_dac = std::clamp(dev->af_fine_center + kFineOffsets[dev->af_step_idx],
                                             dev->focus_min, dev->focus_max);
                dev->af_fine_dacs[dev->af_step_idx] = cur_dac;
                dev->af_fine_scores[dev->af_step_idx] = sc;
                if (sc > dev->af_best_score) {
                    dev->af_best_score = sc;
                    dev->af_best_dac = cur_dac;
                    dev->af_ref_luma = mean_l;
                }
                ++dev->af_step_idx;
                if (dev->af_step_idx < 5) {
                    step_vcm_and_arm(dev->af_fine_center + kFineOffsets[dev->af_step_idx]);
                } else {
                    /* 在 5 点精扫曲线的内部峰值处做三点抛物线插值，实现亚步 (~5 DAC) 对焦精度 */
                    int best_i = 0;
                    for (int i = 1; i < 5; ++i) {
                        if (dev->af_fine_scores[i] > dev->af_fine_scores[best_i]) best_i = i;
                    }
                    int32_t final_dac = dev->af_fine_dacs[best_i];
                    if (best_i >= 1 && best_i <= 3) {
                        double y0 = dev->af_fine_scores[best_i - 1];
                        double y1 = dev->af_fine_scores[best_i];
                        double y2 = dev->af_fine_scores[best_i + 1];
                        double denom = 2.0 * (y0 - 2.0 * y1 + y2);
                        if (denom < -1e-6) {
                            double shift = std::clamp((y0 - y2) / denom, -0.5, 0.5);
                            final_dac = std::clamp(final_dac + (int32_t)lround(shift * 25.0),
                                                   dev->focus_min, dev->focus_max);
                        }
                    }
                    dev->af_best_dac = final_dac;
                    set_vcm_focus_dac(dev, final_dac);
                    dev->af_scanning = false;
                    dev->af_fine_stage = false;
                    dev->af_local_only = false;
                    dev->af_locked = dev->af_active_trigger;
                    dev->af_post_settle = kAfPostSettleFrames;
                    dev->af_last_scan_frame = dev->isp.frame_idx;
                    ALOGI("Camera 0 2-Stage AF converged: best_dac=%d (coarse=%d fine=[%d:%.1f %d:%.1f %d:%.1f %d:%.1f %d:%.1f] roi=%d[%u,%u-%u,%u])",
                          final_dac, dev->af_fine_center,
                          dev->af_fine_dacs[0], dev->af_fine_scores[0],
                          dev->af_fine_dacs[1], dev->af_fine_scores[1],
                          dev->af_fine_dacs[2], dev->af_fine_scores[2],
                          dev->af_fine_dacs[3], dev->af_fine_scores[3],
                          dev->af_fine_dacs[4], dev->af_fine_scores[4],
                          dev->af_roi_valid ? 1 : 0,
                          dev->af_roi_x0, dev->af_roi_y0, dev->af_roi_x1, dev->af_roi_y1);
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
}

bool poll_and_isp_frame(ElishCameraDevice *dev, bool need_fullres_still,
                        std::vector<uint8_t> &rgb_frame, uint32_t &rgb_w, uint32_t &rgb_h,
                        std::vector<uint8_t> &still_rgb, uint32_t &still_w, uint32_t &still_h,
                        uint64_t &ts_ns) {
    const SensorSpec &spec = kSensorSpecs[dev->cam_id];
    uint32_t rw = dev->active_raw_w ? dev->active_raw_w : spec.raw_width;
    uint32_t rh = dev->active_raw_h ? dev->active_raw_h : spec.raw_height;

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
            unpack_and_isp_bayer10p(raw, dev->raw_stride, rw, rh,
                                    is_bggr, dev->isp, rgb_frame, rgb_w, rgb_h, dev->sensor_fd);
            if (need_fullres_still) {
                still_w = rw;
                still_h = rh;
                demosaic_fullres_bayer10p(raw, dev->raw_stride, rw, rh, is_bggr, dev->isp, still_rgb);
            }
            ioctl(dev->video_fd, VIDIOC_QBUF, &vbuf);
            return true;
        }
    }
    return false;
}

bool render_rgb_to_stream(int cam_id, const elish618_native_handle_t *eh,
                          const camera3_stream_t *stream, int fmt, uint64_t map_size,
                          uint32_t stride_bytes, uint32_t uv_offset, uint32_t uv_stride,
                          const std::vector<uint8_t> &rgb, uint32_t rgb_w, uint32_t rgb_h,
                          int jpeg_quality, int jpeg_orientation, uint8_t *dst) {
    uint32_t w = stream->width;
    uint32_t h = stream->height;
    char flip_key[64];
    snprintf(flip_key, sizeof(flip_key), "persist.elish618.cam%d.flip", cam_id);
    int def_flip = (cam_id >= 0 && cam_id < 2) ? kSensorSpecs[cam_id].default_flip : 0;
    int flip_mask = get_prop_int(flip_key, def_flip);
    bool flip_h = (flip_mask & 1) != 0;
    bool flip_v = (flip_mask & 2) != 0;

    if (stream->format == HAL_PF_BLOB || fmt == HAL_PF_BLOB) {
        size_t alloc_bytes = (eh->numInts >= EH_RESERVED && eh->data[EH_MAGIC] == (int)ELISH618_HANDLE_MAGIC &&
                              eh->data[EH_WIDTH] > 65536)
                                 ? (size_t)(uint32_t)eh->data[EH_WIDTH]
                                 : (size_t)map_size;
        size_t blob_cap = std::min<size_t>(alloc_bytes, (size_t)map_size);
        return encode_rgb_to_jpeg_blob(rgb, rgb_w, rgb_h, flip_h, flip_v, w, h,
                                       jpeg_quality, jpeg_orientation, dst, blob_cap);
    }
    if (fmt == HAL_PF_YCBCR_420_888 || fmt == HAL_PF_YCRCB_420_SP) {
        scale_rgb_to_nv12(rgb.data(), rgb_w, rgb_h, flip_h, flip_v,
                          dst, stride_bytes, dst + uv_offset, uv_stride,
                          w, h, fmt == HAL_PF_YCRCB_420_SP);
    } else if (fmt == HAL_PF_RGBA_8888 || fmt == HAL_PF_RGBX_8888) {
        scale_rgb_to_rgba(rgb.data(), rgb_w, rgb_h, flip_h, flip_v, dst, stride_bytes, w, h);
    } else {
        uint32_t sb_y = e6_align_up(w, 64);
        uint32_t off_uv = sb_y * e6_align_up(h, 2);
        scale_rgb_to_nv12(rgb.data(), rgb_w, rgb_h, flip_h, flip_v,
                          dst, sb_y, dst + off_uv, sb_y, w, h, false);
    }
    return true;
}

} // namespace elish_cam
