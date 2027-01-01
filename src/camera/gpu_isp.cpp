/*
 * gpu_isp.cpp — Adreno 650 Vulkan 1.1+ Compute GPU ISP 引擎
 *
 * 通过运行时 dlopen("libvulkan.so") 直调 Mesa 26.3.3 Turnip 计算管线（零新增 ELF 链接依赖），
 * 在 GPU 上完成三阶段摄影级管线：
 *   Pass 1 (isp_demosaic_3a): MIPI RAW10 解包 + 预览 2x2 / 拍照 5x5 Malvar-He-Cutler 去马赛克 +
 *                             径向镜头阴影校正 LSC + 高光保色 AWB + CCM + 柔肩高光压缩 + sRGB Gamma + 并行 3A 统计
 *   Pass 2 (isp_denoise_sharpen): 按模拟增益自适应的 3x3 联合双边色度/亮度保边降噪 + 软阈值 USM + GPU 并行 AF 清晰度
 *   Pass 3 (isp_scale_output): 居中裁剪 + 翻转 + 双线性缩放 + 32 位对齐直出 NV12/NV21/RGBA8
 *
 * 若 Vulkan 不可用或 persist.elish618.cam.gpu_isp=0，自动回退至 soft_isp.cpp CPU 路径。
 */

#include "camera_common.h"
#include "camera_chromatix_elish.h"
#include "camera_isp_shaders.inc"

#define VK_NO_PROTOTYPES 1
#include <vulkan/vulkan.h>

#include <dlfcn.h>
#include <errno.h>
#include <linux/dma-buf.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <algorithm>
#include <mutex>

namespace elish_cam {
namespace {

struct Pass1Push {
    uint32_t raw_w;
    uint32_t raw_h;
    uint32_t raw_stride;
    uint32_t out_w;
    uint32_t out_h;
    uint32_t is_bggr;
    uint32_t mode;
    float black_level;
    float r_gain;
    float b_gain;
    float lsc_k1;
    float lsc_k2;
};

struct Pass2Push {
    uint32_t w;
    uint32_t h;
    float inv_2sigma_y2_log2;
    float inv_2sigma_c2_log2;
    float sharp_strength;
    float coring;
    uint32_t compute_af;
    float tnr_alpha;
    float inv_2sigma_t2_log2;
    uint32_t af_roi_xy0;
    uint32_t af_roi_xy1;
};

struct Pass3Push {
    uint32_t src_w;
    uint32_t src_h;
    uint32_t dst_w;
    uint32_t dst_h;
    uint32_t off_x;
    uint32_t off_y;
    uint32_t crop_w;
    uint32_t crop_h;
    uint32_t y_stride;
    uint32_t uv_offset;
    uint32_t uv_stride;
    uint32_t flip_mask;
    uint32_t out_mode;
};

struct GpuBuf {
    VkBuffer buf = VK_NULL_HANDLE;
    VkDeviceMemory mem = VK_NULL_HANDLE;
    VkDeviceSize size = 0;
    void *mapped = nullptr;
    bool coherent = true;
};

static inline void compute_center_crop_u32(uint32_t src_w, uint32_t src_h,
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

class GpuIspEngine {
public:
    bool ensure_ready() {
        if (ready_) return true;
        if (init_failed_) return false;
        if (!init_vulkan()) {
            init_failed_ = true;
            destroy();
            return false;
        }
        ready_ = true;
        return true;
    }

    bool process_frame(ElishCameraDevice *dev,
                       const uint8_t *raw, uint32_t raw_stride,
                       uint32_t rw, uint32_t rh, bool is_bggr,
                       std::vector<camera3_stream_buffer_t> &out_bufs,
                       int jpeg_quality, int jpeg_orientation) {
        if (!raw || rw < 16 || rh < 16 || raw_stride < (rw * 5U) / 4U) return false;
        if (!ensure_ready()) return false;

        /* 先校验本帧所有输出缓冲是否可映射且跨距满足 GPU 32 位整字写入约束 */
        struct StreamTarget {
            size_t idx = 0;
            bool is_blob = false;
            int fmt = 0;
            uint32_t w = 0;
            uint32_t h = 0;
            uint32_t stride_bytes = 0;
            uint32_t uv_offset = 0;
            uint32_t uv_stride = 0;
            uint64_t map_size = 0;
            size_t blob_cap = 0;
            int dmabuf_fd = -1;
            uint32_t out_mode = 0; /* 0=NV12, 1=NV21, 2=RGBA8 */
            uint32_t gpu_bytes = 0;
        };

        std::vector<StreamTarget> targets;
        targets.reserve(out_bufs.size());
        bool need_still = false;
        bool need_preview = false;

        for (size_t i = 0; i < out_bufs.size(); ++i) {
            const auto &sb = out_bufs[i];
            if (!sb.stream || !sb.buffer || !*sb.buffer) return false;
            const auto *eh = reinterpret_cast<const elish618_native_handle_t *>(*sb.buffer);
            if (eh->numFds < 1 || eh->data[EH_FD] < 0) return false;

            StreamTarget t {};
            t.idx = i;
            t.dmabuf_fd = eh->data[EH_FD];
            if (!resolve_stream_buffer_layout(eh, sb.stream, t.fmt, t.map_size,
                                              t.stride_bytes, t.uv_offset, t.uv_stride)) {
                return false;
            }
            t.w = sb.stream->width;
            t.h = sb.stream->height;
            t.is_blob = (sb.stream->format == HAL_PF_BLOB || t.fmt == HAL_PF_BLOB);
            if (t.is_blob) {
                need_still = true;
                size_t alloc_bytes = (eh->numInts >= EH_RESERVED &&
                                      eh->data[EH_MAGIC] == (int)ELISH618_HANDLE_MAGIC &&
                                      eh->data[EH_WIDTH] > 65536)
                                         ? (size_t)(uint32_t)eh->data[EH_WIDTH]
                                         : (size_t)t.map_size;
                t.blob_cap = std::min<size_t>(alloc_bytes, (size_t)t.map_size);
                t.w = (t.w >= 64 && t.w <= 8192) ? (t.w & ~3U) : 1920U;
                t.h = (t.h >= 64 && t.h <= 8192) ? (t.h & ~1U) : 1440U;
                t.stride_bytes = e6_align_up(t.w, 4U);
                t.uv_stride = t.stride_bytes;
                t.uv_offset = t.stride_bytes * t.h;
                t.out_mode = 0;
                t.gpu_bytes = t.uv_offset + t.uv_stride * (t.h / 2U);
            } else {
                need_preview = true;
                if (t.fmt == HAL_PF_RGBA_8888 || t.fmt == HAL_PF_RGBX_8888) {
                    if ((t.stride_bytes & 3U) != 0) return false;
                    t.out_mode = 2;
                    t.gpu_bytes = t.stride_bytes * t.h;
                } else {
                    if (t.fmt != HAL_PF_YCBCR_420_888 && t.fmt != HAL_PF_YCRCB_420_SP) {
                        t.stride_bytes = e6_align_up(t.w, 64U);
                        t.uv_stride = t.stride_bytes;
                        t.uv_offset = t.stride_bytes * e6_align_up(t.h, 2U);
                    }
                    if ((t.stride_bytes & 3U) != 0 || (t.uv_offset & 3U) != 0 ||
                        (t.uv_stride & 3U) != 0 || (t.w & 1U) != 0 || (t.h & 1U) != 0) {
                        return false;
                    }
                    t.out_mode = (t.fmt == HAL_PF_YCRCB_420_SP) ? 1U : 0U;
                    t.gpu_bytes = t.uv_offset + t.uv_stride * (t.h / 2U);
                }
                if ((uint64_t)t.gpu_bytes > t.map_size) return false;
            }
            targets.push_back(t);
        }

        const uint64_t t_start_ns = monotonic_ns();
        const size_t raw_bytes = (size_t)raw_stride * rh;
        const VkDeviceSize raw_buf_sz = ((VkDeviceSize)raw_bytes + 63ULL) & ~63ULL;
        const uint32_t prev_w = rw / 2U;
        const uint32_t prev_h = rh / 2U;
        const uint32_t max_w = need_still ? rw : prev_w;
        const uint32_t max_h = need_still ? rh : prev_h;
        const VkDeviceSize rgba_sz = (VkDeviceSize)max_w * max_h * 4ULL;

        uint32_t max_out_bytes = 4096U;
        for (const auto &t : targets) {
            max_out_bytes = std::max(max_out_bytes, t.gpu_bytes);
        }
        const VkDeviceSize out_sz = ((VkDeviceSize)max_out_bytes + 4095ULL) & ~4095ULL;

        if (!ensure_buf(raw_buf_, raw_buf_sz, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, true, false) ||
            !ensure_buf(stats_buf_, 64ULL,
                        VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                        true, true) ||
            !ensure_buf(calib_buf_, sizeof(GpuIspCalibBlock), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, true, false) ||
            !ensure_buf(rgba_p1_, rgba_sz, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, false, false) ||
            !ensure_buf(rgba_p2_, rgba_sz, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, false, false) ||
            !ensure_buf(rgba_prev_, (VkDeviceSize)prev_w * prev_h * 4ULL, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, false, false) ||
            !ensure_buf(out_buf_, out_sz, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, true, true)) {
            return false;
        }

        /* 1. 拷贝原始 MIPI RAW10 至 GPU 缓冲并清零 3A/AF 统计槽 */
        memcpy(raw_buf_.mapped, raw, raw_bytes);
        flush_buf(raw_buf_, raw_buf_sz);
        memset(stats_buf_.mapped, 0, 32);
        flush_buf(stats_buf_, 64);

        char flip_key[64];
        snprintf(flip_key, sizeof(flip_key), "persist.elish618.cam%d.flip", dev->cam_id);
        int def_flip = (dev->cam_id >= 0 && dev->cam_id < 2) ? kSensorSpecs[dev->cam_id].default_flip : 0;
        uint32_t flip_mask = (uint32_t)(get_prop_int(flip_key, def_flip) & 3);

        /* 增益自适应 5x5 空域降噪 + 3D 时域降噪 + Coring 锐化：
         * 低 ISO 保留锐利细节，高 ISO 显著放大亮度/色度带宽并抑制 USM 锐化避免放大颗粒 */
        float gain_span = (float)std::max(1, dev->isp.max_gain - dev->isp.min_gain);
        float gain_norm = std::clamp((float)(dev->isp.cur_gain - dev->isp.min_gain) / gain_span, 0.0f, 1.0f);
        float sigma_y = 0.030f + 0.068f * gain_norm;
        float sigma_c = 0.140f + 0.160f * gain_norm;
        float sharp_prev = 0.28f * (1.0f - 0.72f * gain_norm);
        float coring_prev = 0.018f + 0.042f * gain_norm;

        /* 构造并上传本帧原厂 Chromatix 实时标定块（17x13x3 LSC + 多色温 CCM + Gamma16） */
        const bool use_chromatix = (get_prop_int("persist.elish618.cam.chromatix", 1) != 0);
        const float black_level = use_chromatix ? 60.0f : 64.0f;
        GpuIspCalibBlock calib_blk {};
        build_gpu_isp_calib(dev->cam_id, dev->isp.r_gain, dev->isp.b_gain, gain_norm,
                            use_chromatix, &calib_blk);
        memcpy(calib_buf_.mapped, &calib_blk, sizeof(calib_blk));
        flush_buf(calib_buf_, sizeof(calib_blk));

        /* 2. 先跑预览管线（若本帧含预览流，或需要更新 3A/AF 统计） */
        bool ran_preview_isp = false;
        if (need_preview || !need_still) {
            /* 对焦扫焦期间关闭 TNR，防止焦点移动时的历史帧残影拉偏清晰度或产生拖尾 */
            bool can_tnr = prev_valid_ && prev_cam_id_ == dev->cam_id &&
                           prev_w_ == prev_w && prev_h_ == prev_h &&
                           dev->isp.frame_idx >= 1 && !dev->af_scanning;
            float tnr_alpha = can_tnr ? (0.25f + 0.30f * gain_norm) : 0.0f;
            float sigma_t = 0.045f + 0.055f * gain_norm;
            uint32_t af_xy0 = 0U, af_xy1 = 0U;
            if (dev->cam_id == 0 && dev->af_roi_valid &&
                dev->af_roi_x1 > dev->af_roi_x0 + 16 && dev->af_roi_y1 > dev->af_roi_y0 + 16) {
                af_xy0 = ((dev->af_roi_y0 & 0xffffU) << 16) | (dev->af_roi_x0 & 0xffffU);
                af_xy1 = ((dev->af_roi_y1 & 0xffffU) << 16) | (dev->af_roi_x1 & 0xffffU);
            }

            if (!run_isp_stages(rw, rh, raw_stride, prev_w, prev_h, is_bggr, 0U,
                                black_level, dev->isp.r_gain, dev->isp.b_gain,
                                sigma_y, sigma_c, sharp_prev, coring_prev,
                                (dev->cam_id == 0) ? 1U : 0U, tnr_alpha, sigma_t,
                                af_xy0, af_xy1)) {
                return false;
            }
            ran_preview_isp = true;

            /* 从 GPU 3A/AF 统计回读更新 AWB、低 ISO 防抖拐点 AE 与后置 AF 清晰度 */
            invalidate_buf(stats_buf_, 64);
            const auto *st = static_cast<const uint32_t *>(stats_buf_.mapped);
            update_3a_from_stats(dev, st);

            for (const auto &t : targets) {
                if (t.is_blob) continue;
                if (!run_scale_stage(prev_w, prev_h, t.w, t.h,
                                     t.stride_bytes, t.uv_offset, t.uv_stride,
                                     flip_mask, t.out_mode)) {
                    return false;
                }
                invalidate_buf(out_buf_, t.gpu_bytes);
                if (!copy_to_dmabuf(t.dmabuf_fd, t.map_size, out_buf_.mapped, t.gpu_bytes)) {
                    return false;
                }
                out_bufs[t.idx].status = CAMERA3_BUFFER_STATUS_OK;
            }

            /* 零拷贝乒乓交换预览输出缓冲作为下一帧 TNR 参考帧 */
            std::swap(rgba_p2_, rgba_prev_);
            prev_valid_ = true;
            prev_cam_id_ = dev->cam_id;
            prev_w_ = prev_w;
            prev_h_ = prev_h;
        }

        /* 3. 若本帧含 BLOB 拍照流，在 GPU 上执行 1:1 全分辨率 5x5 Malvar-He-Cutler + 5x5 联合双边降噪 + 缩放直出 NV12 */
        if (need_still) {
            (void)ran_preview_isp;
            float sharp_still = 0.26f * (1.0f - 0.65f * gain_norm);
            float coring_still = 0.020f + 0.045f * gain_norm;
            if (!ensure_buf(rgba_p2_, rgba_sz, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, false, false)) {
                return false;
            }
            if (!run_isp_stages(rw, rh, raw_stride, rw, rh, is_bggr, 1U,
                                black_level, dev->isp.r_gain, dev->isp.b_gain,
                                sigma_y * 1.15f, sigma_c * 1.15f, sharp_still, coring_still,
                                0U, 0.0f, 0.05f, 0U, 0U)) {
                return false;
            }

            for (const auto &t : targets) {
                if (!t.is_blob) continue;
                if (!run_scale_stage(rw, rh, t.w, t.h,
                                     t.stride_bytes, t.uv_offset, t.uv_stride,
                                     flip_mask, 0U)) {
                    return false;
                }
                invalidate_buf(out_buf_, t.gpu_bytes);
                const auto *nv12 = static_cast<const uint8_t *>(out_buf_.mapped);
                bool ok = write_nv12_jpeg_to_dmabuf(t.dmabuf_fd, t.map_size, t.blob_cap,
                                                    nv12, t.stride_bytes,
                                                    nv12 + t.uv_offset, t.uv_stride,
                                                    t.w, t.h, jpeg_quality, jpeg_orientation);
                if (!ok) return false;
                out_bufs[t.idx].status = CAMERA3_BUFFER_STATUS_OK;
            }
        }

        const uint64_t elapsed_us = (monotonic_ns() - t_start_ns) / 1000ULL;
        if (dev->isp.frame_idx <= 2 || (dev->isp.frame_idx % 120) == 0 || need_still) {
            ALOGI("Adreno GPU ISP cam%d frame=%u raw=%ux%u still=%d chromatix=%d cct=%.0fK time=%.2fms (rg=%.2f bg=%.2f gain=%d)",
                  dev->cam_id, dev->isp.frame_idx, rw, rh, need_still ? 1 : 0,
                  use_chromatix ? 1 : 0, calib_blk.ccm_row2[3],
                  (double)elapsed_us / 1000.0, dev->isp.r_gain, dev->isp.b_gain, dev->isp.cur_gain);
        }
        return true;
    }

    ~GpuIspEngine() {
        destroy();
    }

private:
    bool init_vulkan() {
        vk_lib_ = dlopen("libvulkan.so", RTLD_NOW | RTLD_LOCAL);
        if (!vk_lib_) {
            ALOGW("GPU ISP: dlopen(libvulkan.so) failed: %s (fallback CPU ISP)", dlerror());
            return false;
        }
        get_inst_proc_ = reinterpret_cast<PFN_vkGetInstanceProcAddr>(dlsym(vk_lib_, "vkGetInstanceProcAddr"));
        if (!get_inst_proc_) {
            ALOGW("GPU ISP: missing vkGetInstanceProcAddr");
            return false;
        }

        auto pCreateInstance = reinterpret_cast<PFN_vkCreateInstance>(get_inst_proc_(VK_NULL_HANDLE, "vkCreateInstance"));
        if (!pCreateInstance) return false;

        VkApplicationInfo app {};
        app.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
        app.pApplicationName = "elish618_gpu_isp";
        app.applicationVersion = 1;
        app.pEngineName = "elish618_camhal";
        app.engineVersion = 1;
        app.apiVersion = VK_API_VERSION_1_1;

        VkInstanceCreateInfo ici {};
        ici.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
        ici.pApplicationInfo = &app;

        if (pCreateInstance(&ici, nullptr, &instance_) != VK_SUCCESS || instance_ == VK_NULL_HANDLE) {
            ALOGW("GPU ISP: vkCreateInstance failed");
            return false;
        }

#define LOAD_INST(fn) do { \
    fn##_ = reinterpret_cast<PFN_##fn>(get_inst_proc_(instance_, #fn)); \
    if (!fn##_) { ALOGW("GPU ISP: missing %s", #fn); return false; } \
} while (0)

        LOAD_INST(vkDestroyInstance);
        LOAD_INST(vkEnumeratePhysicalDevices);
        LOAD_INST(vkGetPhysicalDeviceProperties);
        LOAD_INST(vkGetPhysicalDeviceQueueFamilyProperties);
        LOAD_INST(vkGetPhysicalDeviceMemoryProperties);
        LOAD_INST(vkCreateDevice);
        LOAD_INST(vkGetDeviceProcAddr);
#undef LOAD_INST

        uint32_t dev_cnt = 0;
        if (vkEnumeratePhysicalDevices_(instance_, &dev_cnt, nullptr) != VK_SUCCESS || dev_cnt == 0) {
            ALOGW("GPU ISP: no Vulkan physical device");
            return false;
        }
        std::vector<VkPhysicalDevice> pdevs(dev_cnt);
        if (vkEnumeratePhysicalDevices_(instance_, &dev_cnt, pdevs.data()) != VK_SUCCESS) return false;

        VkPhysicalDeviceProperties chosen_props {};
        for (VkPhysicalDevice pd : pdevs) {
            uint32_t qf_cnt = 0;
            vkGetPhysicalDeviceQueueFamilyProperties_(pd, &qf_cnt, nullptr);
            std::vector<VkQueueFamilyProperties> qfs(qf_cnt);
            vkGetPhysicalDeviceQueueFamilyProperties_(pd, &qf_cnt, qfs.data());
            for (uint32_t qi = 0; qi < qf_cnt; ++qi) {
                if (qfs[qi].queueFlags & VK_QUEUE_COMPUTE_BIT) {
                    VkPhysicalDeviceProperties props {};
                    vkGetPhysicalDeviceProperties_(pd, &props);
                    if (phys_dev_ == VK_NULL_HANDLE ||
                        props.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU ||
                        props.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU) {
                        phys_dev_ = pd;
                        compute_qf_ = qi;
                        chosen_props = props;
                    }
                    break;
                }
            }
        }
        if (phys_dev_ == VK_NULL_HANDLE) {
            ALOGW("GPU ISP: no compute-capable Vulkan queue");
            return false;
        }
        vkGetPhysicalDeviceMemoryProperties_(phys_dev_, &mem_props_);

        float prio = 1.0f;
        VkDeviceQueueCreateInfo qci {};
        qci.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
        qci.queueFamilyIndex = compute_qf_;
        qci.queueCount = 1;
        qci.pQueuePriorities = &prio;

        VkDeviceCreateInfo dci {};
        dci.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
        dci.queueCreateInfoCount = 1;
        dci.pQueueCreateInfos = &qci;

        if (vkCreateDevice_(phys_dev_, &dci, nullptr, &device_) != VK_SUCCESS || device_ == VK_NULL_HANDLE) {
            ALOGW("GPU ISP: vkCreateDevice failed");
            return false;
        }

#define LOAD_DEV(fn) do { \
    fn##_ = reinterpret_cast<PFN_##fn>(vkGetDeviceProcAddr_(device_, #fn)); \
    if (!fn##_) { ALOGW("GPU ISP: missing %s", #fn); return false; } \
} while (0)

        LOAD_DEV(vkDestroyDevice);
        LOAD_DEV(vkGetDeviceQueue);
        LOAD_DEV(vkCreateCommandPool);
        LOAD_DEV(vkDestroyCommandPool);
        LOAD_DEV(vkAllocateCommandBuffers);
        LOAD_DEV(vkBeginCommandBuffer);
        LOAD_DEV(vkEndCommandBuffer);
        LOAD_DEV(vkResetCommandBuffer);
        LOAD_DEV(vkQueueSubmit);
        LOAD_DEV(vkDeviceWaitIdle);
        LOAD_DEV(vkCreateFence);
        LOAD_DEV(vkDestroyFence);
        LOAD_DEV(vkWaitForFences);
        LOAD_DEV(vkResetFences);
        LOAD_DEV(vkCreateBuffer);
        LOAD_DEV(vkDestroyBuffer);
        LOAD_DEV(vkGetBufferMemoryRequirements);
        LOAD_DEV(vkAllocateMemory);
        LOAD_DEV(vkFreeMemory);
        LOAD_DEV(vkBindBufferMemory);
        LOAD_DEV(vkMapMemory);
        LOAD_DEV(vkUnmapMemory);
        LOAD_DEV(vkFlushMappedMemoryRanges);
        LOAD_DEV(vkInvalidateMappedMemoryRanges);
        LOAD_DEV(vkCreateDescriptorSetLayout);
        LOAD_DEV(vkDestroyDescriptorSetLayout);
        LOAD_DEV(vkCreateDescriptorPool);
        LOAD_DEV(vkDestroyDescriptorPool);
        LOAD_DEV(vkAllocateDescriptorSets);
        LOAD_DEV(vkUpdateDescriptorSets);
        LOAD_DEV(vkCreatePipelineLayout);
        LOAD_DEV(vkDestroyPipelineLayout);
        LOAD_DEV(vkCreateShaderModule);
        LOAD_DEV(vkDestroyShaderModule);
        LOAD_DEV(vkCreateComputePipelines);
        LOAD_DEV(vkDestroyPipeline);
        LOAD_DEV(vkCmdBindPipeline);
        LOAD_DEV(vkCmdBindDescriptorSets);
        LOAD_DEV(vkCmdPushConstants);
        LOAD_DEV(vkCmdDispatch);
        LOAD_DEV(vkCmdPipelineBarrier);
#undef LOAD_DEV

        vkGetDeviceQueue_(device_, compute_qf_, 0, &queue_);

        VkCommandPoolCreateInfo cpci {};
        cpci.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
        cpci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
        cpci.queueFamilyIndex = compute_qf_;
        if (vkCreateCommandPool_(device_, &cpci, nullptr, &cmd_pool_) != VK_SUCCESS) return false;

        VkCommandBufferAllocateInfo cbai {};
        cbai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
        cbai.commandPool = cmd_pool_;
        cbai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        cbai.commandBufferCount = 1;
        if (vkAllocateCommandBuffers_(device_, &cbai, &cmd_buf_) != VK_SUCCESS) return false;

        VkFenceCreateInfo fci {};
        fci.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
        if (vkCreateFence_(device_, &fci, nullptr, &fence_) != VK_SUCCESS) return false;

        /* 4 槽位 Layout（阶段 1 含 Chromatix 标定块，阶段 2 含 TNR 历史帧）与 2 槽位（阶段 3） */
        if (!create_ds_layout(4, &dsl4_) || !create_ds_layout(2, &dsl2_)) return false;

        VkDescriptorPoolSize psz { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 16 };
        VkDescriptorPoolCreateInfo dpci {};
        dpci.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
        dpci.maxSets = 4;
        dpci.poolSizeCount = 1;
        dpci.pPoolSizes = &psz;
        if (vkCreateDescriptorPool_(device_, &dpci, nullptr, &desc_pool_) != VK_SUCCESS) return false;

        VkDescriptorSetLayout dsls[3] = { dsl4_, dsl4_, dsl2_ };
        VkDescriptorSet sets[3] = {};
        VkDescriptorSetAllocateInfo dsai {};
        dsai.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
        dsai.descriptorPool = desc_pool_;
        dsai.descriptorSetCount = 3;
        dsai.pSetLayouts = dsls;
        if (vkAllocateDescriptorSets_(device_, &dsai, sets) != VK_SUCCESS) return false;
        ds_p1_ = sets[0];
        ds_p2_ = sets[1];
        ds_p3_ = sets[2];

        if (!create_compute_pipeline(dsl4_, sizeof(Pass1Push),
                                     kSpvIspDemosaic3a, sizeof(kSpvIspDemosaic3a),
                                     &pl_p1_, &pipe_p1_) ||
            !create_compute_pipeline(dsl4_, sizeof(Pass2Push),
                                     kSpvIspDenoiseSharpen, sizeof(kSpvIspDenoiseSharpen),
                                     &pl_p2_, &pipe_p2_) ||
            !create_compute_pipeline(dsl2_, sizeof(Pass3Push),
                                     kSpvIspScaleOutput, sizeof(kSpvIspScaleOutput),
                                     &pl_p3_, &pipe_p3_)) {
            ALOGW("GPU ISP: failed to create Vulkan compute pipelines");
            return false;
        }

        ALOGI("Adreno GPU ISP ready: %s (Vulkan %u.%u.%u, compute_qf=%u)",
              chosen_props.deviceName,
              VK_API_VERSION_MAJOR(chosen_props.apiVersion),
              VK_API_VERSION_MINOR(chosen_props.apiVersion),
              VK_API_VERSION_PATCH(chosen_props.apiVersion),
              compute_qf_);
        return true;
    }

    bool create_ds_layout(uint32_t binding_count, VkDescriptorSetLayout *out_dsl) {
        VkDescriptorSetLayoutBinding bindings[4] {};
        for (uint32_t i = 0; i < binding_count; ++i) {
            bindings[i].binding = i;
            bindings[i].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            bindings[i].descriptorCount = 1;
            bindings[i].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
        }
        VkDescriptorSetLayoutCreateInfo ci {};
        ci.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
        ci.bindingCount = binding_count;
        ci.pBindings = bindings;
        return vkCreateDescriptorSetLayout_(device_, &ci, nullptr, out_dsl) == VK_SUCCESS;
    }

    bool create_compute_pipeline(VkDescriptorSetLayout dsl, uint32_t push_size,
                                 const uint32_t *spv, size_t spv_bytes,
                                 VkPipelineLayout *out_pl, VkPipeline *out_pipe) {
        VkPushConstantRange pcr { VK_SHADER_STAGE_COMPUTE_BIT, 0, push_size };
        VkPipelineLayoutCreateInfo plci {};
        plci.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
        plci.setLayoutCount = 1;
        plci.pSetLayouts = &dsl;
        plci.pushConstantRangeCount = 1;
        plci.pPushConstantRanges = &pcr;
        if (vkCreatePipelineLayout_(device_, &plci, nullptr, out_pl) != VK_SUCCESS) return false;

        VkShaderModuleCreateInfo smci {};
        smci.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
        smci.codeSize = spv_bytes;
        smci.pCode = spv;
        VkShaderModule sm = VK_NULL_HANDLE;
        if (vkCreateShaderModule_(device_, &smci, nullptr, &sm) != VK_SUCCESS) return false;

        VkComputePipelineCreateInfo cpci {};
        cpci.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
        cpci.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        cpci.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
        cpci.stage.module = sm;
        cpci.stage.pName = "main";
        cpci.layout = *out_pl;

        VkResult r = vkCreateComputePipelines_(device_, VK_NULL_HANDLE, 1, &cpci, nullptr, out_pipe);
        vkDestroyShaderModule_(device_, sm, nullptr);
        return r == VK_SUCCESS;
    }

    uint32_t pick_mem_type(uint32_t type_bits, bool host_visible, bool prefer_cached, bool *out_coherent) {
        if (host_visible) {
            /* 优先为回读缓冲挑选 HOST_CACHED，使 LPDDR5 memcpy 跑满 CPU 缓存带宽 */
            const VkMemoryPropertyFlags prefs[3] = {
                static_cast<VkMemoryPropertyFlags>(
                    prefer_cached
                        ? (VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT)
                        : (VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)),
                static_cast<VkMemoryPropertyFlags>(
                    prefer_cached
                        ? (VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT)
                        : (VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)),
                static_cast<VkMemoryPropertyFlags>(VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT),
            };
            for (VkMemoryPropertyFlags want : prefs) {
                for (uint32_t i = 0; i < mem_props_.memoryTypeCount; ++i) {
                    if ((type_bits & (1U << i)) &&
                        (mem_props_.memoryTypes[i].propertyFlags & want) == want) {
                        *out_coherent = (mem_props_.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) != 0;
                        return i;
                    }
                }
            }
        } else {
            for (uint32_t i = 0; i < mem_props_.memoryTypeCount; ++i) {
                if ((type_bits & (1U << i)) &&
                    (mem_props_.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)) {
                    *out_coherent = true;
                    return i;
                }
            }
            for (uint32_t i = 0; i < mem_props_.memoryTypeCount; ++i) {
                if (type_bits & (1U << i)) {
                    *out_coherent = true;
                    return i;
                }
            }
        }
        return UINT32_MAX;
    }

    void destroy_buf(GpuBuf &b) {
        if (device_ == VK_NULL_HANDLE) return;
        if (b.mapped) {
            vkUnmapMemory_(device_, b.mem);
            b.mapped = nullptr;
        }
        if (b.buf != VK_NULL_HANDLE) {
            vkDestroyBuffer_(device_, b.buf, nullptr);
            b.buf = VK_NULL_HANDLE;
        }
        if (b.mem != VK_NULL_HANDLE) {
            vkFreeMemory_(device_, b.mem, nullptr);
            b.mem = VK_NULL_HANDLE;
        }
        b.size = 0;
    }

    bool ensure_buf(GpuBuf &b, VkDeviceSize need, VkBufferUsageFlags usage,
                    bool host_visible, bool prefer_cached) {
        if (b.buf != VK_NULL_HANDLE && b.size >= need) return true;
        destroy_buf(b);

        VkBufferCreateInfo bci {};
        bci.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
        bci.size = need;
        bci.usage = usage;
        bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        if (vkCreateBuffer_(device_, &bci, nullptr, &b.buf) != VK_SUCCESS) return false;

        VkMemoryRequirements mr {};
        vkGetBufferMemoryRequirements_(device_, b.buf, &mr);
        uint32_t mt = pick_mem_type(mr.memoryTypeBits, host_visible, prefer_cached, &b.coherent);
        if (mt == UINT32_MAX) {
            destroy_buf(b);
            return false;
        }

        VkMemoryAllocateInfo mai {};
        mai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        mai.allocationSize = mr.size;
        mai.memoryTypeIndex = mt;
        if (vkAllocateMemory_(device_, &mai, nullptr, &b.mem) != VK_SUCCESS ||
            vkBindBufferMemory_(device_, b.buf, b.mem, 0) != VK_SUCCESS) {
            destroy_buf(b);
            return false;
        }
        if (host_visible) {
            if (vkMapMemory_(device_, b.mem, 0, VK_WHOLE_SIZE, 0, &b.mapped) != VK_SUCCESS) {
                destroy_buf(b);
                return false;
            }
        }
        b.size = need;
        return true;
    }

    void flush_buf(const GpuBuf &b, VkDeviceSize len) {
        if (b.coherent || !b.mapped) return;
        VkMappedMemoryRange rng { VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE, nullptr, b.mem, 0, VK_WHOLE_SIZE };
        (void)len;
        vkFlushMappedMemoryRanges_(device_, 1, &rng);
    }

    void invalidate_buf(const GpuBuf &b, VkDeviceSize len) {
        if (b.coherent || !b.mapped) return;
        VkMappedMemoryRange rng { VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE, nullptr, b.mem, 0, VK_WHOLE_SIZE };
        (void)len;
        vkInvalidateMappedMemoryRanges_(device_, 1, &rng);
    }

    void bind_ds4(VkDescriptorSet ds, VkBuffer b0, VkBuffer b1, VkBuffer b2, VkBuffer b3) {
        VkDescriptorBufferInfo bi[4] = {
            { b0, 0, VK_WHOLE_SIZE },
            { b1, 0, VK_WHOLE_SIZE },
            { b2, 0, VK_WHOLE_SIZE },
            { b3, 0, VK_WHOLE_SIZE },
        };
        VkWriteDescriptorSet w[4] {};
        for (uint32_t i = 0; i < 4; ++i) {
            w[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            w[i].dstSet = ds;
            w[i].dstBinding = i;
            w[i].descriptorCount = 1;
            w[i].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            w[i].pBufferInfo = &bi[i];
        }
        vkUpdateDescriptorSets_(device_, 4, w, 0, nullptr);
    }

    void bind_ds2(VkDescriptorSet ds, VkBuffer b0, VkBuffer b1) {
        VkDescriptorBufferInfo bi[2] = {
            { b0, 0, VK_WHOLE_SIZE },
            { b1, 0, VK_WHOLE_SIZE },
        };
        VkWriteDescriptorSet w[2] {};
        for (uint32_t i = 0; i < 2; ++i) {
            w[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            w[i].dstSet = ds;
            w[i].dstBinding = i;
            w[i].descriptorCount = 1;
            w[i].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            w[i].pBufferInfo = &bi[i];
        }
        vkUpdateDescriptorSets_(device_, 2, w, 0, nullptr);
    }

    bool submit_and_wait() {
        if (vkEndCommandBuffer_(cmd_buf_) != VK_SUCCESS) return false;
        vkResetFences_(device_, 1, &fence_);
        VkSubmitInfo si {};
        si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
        si.commandBufferCount = 1;
        si.pCommandBuffers = &cmd_buf_;
        if (vkQueueSubmit_(queue_, 1, &si, fence_) != VK_SUCCESS) return false;
        return vkWaitForFences_(device_, 1, &fence_, VK_TRUE, 2000000000ULL) == VK_SUCCESS;
    }

    bool run_isp_stages(uint32_t rw, uint32_t rh, uint32_t raw_stride,
                        uint32_t out_w, uint32_t out_h, bool is_bggr, uint32_t mode,
                        float black_level, float r_gain, float b_gain,
                        float sigma_y, float sigma_c, float sharp_strength, float coring,
                        uint32_t compute_af, float tnr_alpha, float sigma_t,
                        uint32_t af_roi_xy0, uint32_t af_roi_xy1) {
        bind_ds4(ds_p1_, raw_buf_.buf, rgba_p1_.buf, stats_buf_.buf, calib_buf_.buf);
        bind_ds4(ds_p2_, rgba_p1_.buf, rgba_p2_.buf, stats_buf_.buf, rgba_prev_.buf);

        vkResetCommandBuffer_(cmd_buf_, 0);
        VkCommandBufferBeginInfo bi { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, nullptr,
                                      VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, nullptr };
        if (vkBeginCommandBuffer_(cmd_buf_, &bi) != VK_SUCCESS) return false;

        Pass1Push p1 {};
        p1.raw_w = rw;
        p1.raw_h = rh;
        p1.raw_stride = raw_stride;
        p1.out_w = out_w;
        p1.out_h = out_h;
        p1.is_bggr = is_bggr ? 1U : 0U;
        p1.mode = mode;
        p1.black_level = black_level;
        p1.r_gain = std::clamp(r_gain, 0.65f, 3.0f);
        p1.b_gain = std::clamp(b_gain, 0.65f, 3.0f);
        /* 仅在 persist.elish618.cam.chromatix=0 回退模式下生效 */
        p1.lsc_k1 = 0.12f;
        p1.lsc_k2 = 0.02f;

        vkCmdBindPipeline_(cmd_buf_, VK_PIPELINE_BIND_POINT_COMPUTE, pipe_p1_);
        vkCmdBindDescriptorSets_(cmd_buf_, VK_PIPELINE_BIND_POINT_COMPUTE, pl_p1_, 0, 1, &ds_p1_, 0, nullptr);
        vkCmdPushConstants_(cmd_buf_, pl_p1_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(p1), &p1);
        vkCmdDispatch_(cmd_buf_, (out_w + 15U) / 16U, (out_h + 15U) / 16U, 1U);

        VkMemoryBarrier mb {
            VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr,
            VK_ACCESS_SHADER_WRITE_BIT,
            VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT
        };
        vkCmdPipelineBarrier_(cmd_buf_,
                              VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                              VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                              0, 1, &mb, 0, nullptr, 0, nullptr);

        constexpr float kLog2E = 1.44269504f;
        Pass2Push p2 {};
        p2.w = out_w;
        p2.h = out_h;
        p2.inv_2sigma_y2_log2 = kLog2E / std::max(1e-5f, 2.0f * sigma_y * sigma_y);
        p2.inv_2sigma_c2_log2 = kLog2E / std::max(1e-5f, 2.0f * sigma_c * sigma_c);
        p2.sharp_strength = sharp_strength;
        p2.coring = coring;
        p2.compute_af = compute_af;
        p2.tnr_alpha = tnr_alpha;
        p2.inv_2sigma_t2_log2 = kLog2E / std::max(1e-5f, 2.0f * sigma_t * sigma_t);
        p2.af_roi_xy0 = af_roi_xy0;
        p2.af_roi_xy1 = af_roi_xy1;

        vkCmdBindPipeline_(cmd_buf_, VK_PIPELINE_BIND_POINT_COMPUTE, pipe_p2_);
        vkCmdBindDescriptorSets_(cmd_buf_, VK_PIPELINE_BIND_POINT_COMPUTE, pl_p2_, 0, 1, &ds_p2_, 0, nullptr);
        vkCmdPushConstants_(cmd_buf_, pl_p2_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(p2), &p2);
        vkCmdDispatch_(cmd_buf_, (out_w + 15U) / 16U, (out_h + 15U) / 16U, 1U);

        return submit_and_wait();
    }

    bool run_scale_stage(uint32_t src_w, uint32_t src_h,
                         uint32_t dst_w, uint32_t dst_h,
                         uint32_t y_stride, uint32_t uv_offset, uint32_t uv_stride,
                         uint32_t flip_mask, uint32_t out_mode) {
        bind_ds2(ds_p3_, rgba_p2_.buf, out_buf_.buf);

        vkResetCommandBuffer_(cmd_buf_, 0);
        VkCommandBufferBeginInfo bi { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, nullptr,
                                      VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, nullptr };
        if (vkBeginCommandBuffer_(cmd_buf_, &bi) != VK_SUCCESS) return false;

        uint32_t off_x = 0, off_y = 0, crop_w = src_w, crop_h = src_h;
        compute_center_crop_u32(src_w, src_h, dst_w, dst_h, off_x, off_y, crop_w, crop_h);

        Pass3Push p3 {};
        p3.src_w = src_w;
        p3.src_h = src_h;
        p3.dst_w = dst_w;
        p3.dst_h = dst_h;
        p3.off_x = off_x;
        p3.off_y = off_y;
        p3.crop_w = crop_w;
        p3.crop_h = crop_h;
        p3.y_stride = y_stride;
        p3.uv_offset = uv_offset;
        p3.uv_stride = uv_stride;
        p3.flip_mask = flip_mask;
        p3.out_mode = out_mode;

        vkCmdBindPipeline_(cmd_buf_, VK_PIPELINE_BIND_POINT_COMPUTE, pipe_p3_);
        vkCmdBindDescriptorSets_(cmd_buf_, VK_PIPELINE_BIND_POINT_COMPUTE, pl_p3_, 0, 1, &ds_p3_, 0, nullptr);
        vkCmdPushConstants_(cmd_buf_, pl_p3_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(p3), &p3);
        if (out_mode == 2U) {
            vkCmdDispatch_(cmd_buf_, (dst_w + 15U) / 16U, (dst_h + 7U) / 8U, 1U);
        } else {
            uint32_t blocks_x = (dst_w + 3U) / 4U;
            uint32_t blocks_y = (dst_h + 1U) / 2U;
            vkCmdDispatch_(cmd_buf_, (blocks_x + 15U) / 16U, (blocks_y + 7U) / 8U, 1U);
        }

        return submit_and_wait();
    }

    static void update_3a_from_stats(ElishCameraDevice *dev, const uint32_t st[8]) {
        IspState &isp = dev->isp;
        ++isp.frame_idx;

        /* 开镜前 12 帧每 3 帧加速收敛，稳态后每 6 帧 (~200ms) 平滑更新消除曝光振荡；
         * 对焦扫焦期间冻结 AE/AWB，确保各 DAC 档位清晰度在相同曝光与增益下可比。 */
        const bool fast_startup = (isp.frame_idx <= 12);
        const uint32_t stride = fast_startup ? 3U : 6U;
        if (!dev->af_scanning && (isp.frame_idx % stride == 0) && st[3] > 0) {
            double cnt = (double)st[3];
            double avg_r = (double)st[0] / cnt;
            double avg_g = (double)st[1] / cnt;
            double avg_b = (double)st[2] / cnt;

            if (avg_r > 6.0 && avg_b > 6.0 && avg_g > 6.0) {
                float awb_w = fast_startup ? 0.25f : 0.12f;
                float target_rg = std::clamp((float)(avg_g / avg_r), 0.85f, 2.50f);
                float target_bg = std::clamp((float)(avg_g / avg_b), 0.85f, 2.50f);
                isp.r_gain = isp.r_gain * (1.0f - awb_w) + target_rg * awb_w;
                isp.b_gain = isp.b_gain * (1.0f - awb_w) + target_bg * awb_w;
            }

            /* 50Hz 工频防频闪 + 低 ISO 优先 AE：30fps 满帧=33.3ms，10/20/30ms 整数倍抗灯管频闪；
             * 拐点增益压低至 2x，优先拉长快门至 30ms 再提升 ISO，直接降低室内高增益原始噪点。 */
            double target_g = 165.0;
            if (dev->sensor_fd >= 0 && avg_g > 0.5) {
                double raw_ratio = std::clamp(target_g / avg_g, 0.70, 1.40);
                if (raw_ratio < 0.90 || raw_ratio > 1.10) {
                    double ae_damp = fast_startup ? 0.72 : 0.55;
                    double ratio = 1.0 + ae_damp * (raw_ratio - 1.0);
                    double total_ev = (double)isp.cur_exp * (double)isp.cur_gain * ratio;
                    int32_t band10 = std::max(isp.min_exp, (int32_t)lround((double)isp.max_exp * 0.30));
                    int32_t exp_10ms = std::clamp(band10, isp.min_exp, isp.max_exp);
                    int32_t exp_20ms = std::clamp(band10 * 2, isp.min_exp, isp.max_exp);
                    int32_t exp_30ms = std::clamp(band10 * 3, isp.min_exp, isp.max_exp);
                    double knee_gain = (double)std::min(isp.max_gain, isp.min_gain * 2);
                    int32_t new_exp = isp.cur_exp;
                    int32_t new_gain = isp.cur_gain;

                    if (total_ev <= (double)exp_10ms * (double)isp.min_gain) {
                        new_gain = isp.min_gain;
                        new_exp = (int32_t)std::clamp(total_ev / (double)new_gain,
                                                      (double)isp.min_exp, (double)exp_10ms);
                    } else if (total_ev <= (double)exp_10ms * (double)isp.min_gain * 1.5) {
                        new_exp = exp_10ms;
                        new_gain = (int32_t)std::clamp(total_ev / (double)new_exp,
                                                       (double)isp.min_gain, (double)isp.max_gain);
                    } else if (total_ev <= (double)exp_20ms * knee_gain) {
                        new_exp = exp_20ms;
                        new_gain = (int32_t)std::clamp(total_ev / (double)new_exp,
                                                       (double)isp.min_gain, (double)isp.max_gain);
                    } else {
                        new_exp = exp_30ms;
                        new_gain = (int32_t)std::clamp(total_ev / (double)new_exp,
                                                       (double)isp.min_gain, (double)isp.max_gain);
                    }

                    if (new_exp != isp.cur_exp) {
                        struct v4l2_control c { V4L2_CID_EXPOSURE, new_exp };
                        if (ioctl(dev->sensor_fd, VIDIOC_S_CTRL, &c) == 0) isp.cur_exp = new_exp;
                    }
                    if (new_gain != isp.cur_gain) {
                        struct v4l2_control c { V4L2_CID_ANALOGUE_GAIN, new_gain };
                        if (ioctl(dev->sensor_fd, VIDIOC_S_CTRL, &c) == 0) isp.cur_gain = new_gain;
                    }
                }
            }
            save_cached_3a(dev->cam_id, isp);
        }

        if (st[6] > 0) {
            double mean_l = std::max(12.0, (double)st[5] / (double)st[6]);
            dev->gpu_af_luma = mean_l;
            dev->gpu_af_sharpness = (((double)st[4] * 16.0) / (double)st[6]) / (mean_l * mean_l) * 10000.0;
            dev->gpu_af_valid = true;
        } else {
            dev->gpu_af_valid = false;
        }
    }

    static bool copy_to_dmabuf(int dmabuf_fd, uint64_t map_size, const void *src, size_t bytes) {
        void *mapped = mmap(nullptr, (size_t)map_size, PROT_READ | PROT_WRITE, MAP_SHARED, dmabuf_fd, 0);
        if (mapped == MAP_FAILED) {
            ALOGE("GPU ISP mmap output fd=%d failed: %s", dmabuf_fd, strerror(errno));
            return false;
        }
        struct dma_buf_sync s0 { DMA_BUF_SYNC_START | DMA_BUF_SYNC_WRITE };
        ioctl(dmabuf_fd, DMA_BUF_IOCTL_SYNC, &s0);
        memcpy(mapped, src, bytes);
        struct dma_buf_sync s1 { DMA_BUF_SYNC_END | DMA_BUF_SYNC_WRITE };
        ioctl(dmabuf_fd, DMA_BUF_IOCTL_SYNC, &s1);
        munmap(mapped, (size_t)map_size);
        return true;
    }

    static bool write_nv12_jpeg_to_dmabuf(int dmabuf_fd, uint64_t map_size, size_t blob_cap,
                                          const uint8_t *y_plane, uint32_t y_stride,
                                          const uint8_t *uv_plane, uint32_t uv_stride,
                                          uint32_t jpeg_w, uint32_t jpeg_h,
                                          int jpeg_quality, int jpeg_orientation) {
        if (blob_cap <= sizeof(camera3_jpeg_blob_t) + 1024) return false;
        void *mapped = mmap(nullptr, (size_t)map_size, PROT_READ | PROT_WRITE, MAP_SHARED, dmabuf_fd, 0);
        if (mapped == MAP_FAILED) return false;

        struct dma_buf_sync s0 { DMA_BUF_SYNC_START | DMA_BUF_SYNC_WRITE };
        ioctl(dmabuf_fd, DMA_BUF_IOCTL_SYNC, &s0);

        auto *dst = static_cast<uint8_t *>(mapped);
        size_t max_jpeg = blob_cap - sizeof(camera3_jpeg_blob_t);
        size_t jpeg_sz = encode_nv12_to_jpeg(y_plane, y_stride, uv_plane, uv_stride,
                                             jpeg_w, jpeg_h, jpeg_quality, jpeg_orientation,
                                             dst, max_jpeg);
        bool ok = (jpeg_sz > 0);
        if (ok) {
            camera3_jpeg_blob_t trailer {};
            trailer.jpeg_blob_id = CAMERA3_JPEG_BLOB_ID;
            trailer.jpeg_size = (uint32_t)jpeg_sz;
            memcpy(dst + blob_cap - sizeof(camera3_jpeg_blob_t), &trailer, sizeof(trailer));
        }

        struct dma_buf_sync s1 { DMA_BUF_SYNC_END | DMA_BUF_SYNC_WRITE };
        ioctl(dmabuf_fd, DMA_BUF_IOCTL_SYNC, &s1);
        munmap(mapped, (size_t)map_size);
        return ok;
    }

    void destroy() {
        if (device_ != VK_NULL_HANDLE) {
            if (vkDeviceWaitIdle_) vkDeviceWaitIdle_(device_);
            destroy_buf(raw_buf_);
            destroy_buf(stats_buf_);
            destroy_buf(calib_buf_);
            destroy_buf(rgba_p1_);
            destroy_buf(rgba_p2_);
            destroy_buf(rgba_prev_);
            destroy_buf(out_buf_);
            prev_valid_ = false;
            if (pipe_p1_ != VK_NULL_HANDLE && vkDestroyPipeline_) vkDestroyPipeline_(device_, pipe_p1_, nullptr);
            if (pipe_p2_ != VK_NULL_HANDLE && vkDestroyPipeline_) vkDestroyPipeline_(device_, pipe_p2_, nullptr);
            if (pipe_p3_ != VK_NULL_HANDLE && vkDestroyPipeline_) vkDestroyPipeline_(device_, pipe_p3_, nullptr);
            if (pl_p1_ != VK_NULL_HANDLE && vkDestroyPipelineLayout_) vkDestroyPipelineLayout_(device_, pl_p1_, nullptr);
            if (pl_p2_ != VK_NULL_HANDLE && vkDestroyPipelineLayout_) vkDestroyPipelineLayout_(device_, pl_p2_, nullptr);
            if (pl_p3_ != VK_NULL_HANDLE && vkDestroyPipelineLayout_) vkDestroyPipelineLayout_(device_, pl_p3_, nullptr);
            if (desc_pool_ != VK_NULL_HANDLE && vkDestroyDescriptorPool_) vkDestroyDescriptorPool_(device_, desc_pool_, nullptr);
            if (dsl4_ != VK_NULL_HANDLE && vkDestroyDescriptorSetLayout_) vkDestroyDescriptorSetLayout_(device_, dsl4_, nullptr);
            if (dsl2_ != VK_NULL_HANDLE && vkDestroyDescriptorSetLayout_) vkDestroyDescriptorSetLayout_(device_, dsl2_, nullptr);
            if (fence_ != VK_NULL_HANDLE && vkDestroyFence_) vkDestroyFence_(device_, fence_, nullptr);
            if (cmd_pool_ != VK_NULL_HANDLE && vkDestroyCommandPool_) vkDestroyCommandPool_(device_, cmd_pool_, nullptr);
            if (vkDestroyDevice_) vkDestroyDevice_(device_, nullptr);
            device_ = VK_NULL_HANDLE;
        }
        if (instance_ != VK_NULL_HANDLE && vkDestroyInstance_) {
            vkDestroyInstance_(instance_, nullptr);
            instance_ = VK_NULL_HANDLE;
        }
        if (vk_lib_) {
            dlclose(vk_lib_);
            vk_lib_ = nullptr;
        }
        ready_ = false;
    }

    bool ready_ = false;
    bool init_failed_ = false;
    void *vk_lib_ = nullptr;
    PFN_vkGetInstanceProcAddr get_inst_proc_ = nullptr;

    VkInstance instance_ = VK_NULL_HANDLE;
    VkPhysicalDevice phys_dev_ = VK_NULL_HANDLE;
    VkPhysicalDeviceMemoryProperties mem_props_ {};
    uint32_t compute_qf_ = 0;
    VkDevice device_ = VK_NULL_HANDLE;
    VkQueue queue_ = VK_NULL_HANDLE;
    VkCommandPool cmd_pool_ = VK_NULL_HANDLE;
    VkCommandBuffer cmd_buf_ = VK_NULL_HANDLE;
    VkFence fence_ = VK_NULL_HANDLE;

    VkDescriptorSetLayout dsl4_ = VK_NULL_HANDLE;
    VkDescriptorSetLayout dsl2_ = VK_NULL_HANDLE;
    VkDescriptorPool desc_pool_ = VK_NULL_HANDLE;
    VkDescriptorSet ds_p1_ = VK_NULL_HANDLE;
    VkDescriptorSet ds_p2_ = VK_NULL_HANDLE;
    VkDescriptorSet ds_p3_ = VK_NULL_HANDLE;

    VkPipelineLayout pl_p1_ = VK_NULL_HANDLE;
    VkPipelineLayout pl_p2_ = VK_NULL_HANDLE;
    VkPipelineLayout pl_p3_ = VK_NULL_HANDLE;
    VkPipeline pipe_p1_ = VK_NULL_HANDLE;
    VkPipeline pipe_p2_ = VK_NULL_HANDLE;
    VkPipeline pipe_p3_ = VK_NULL_HANDLE;

    GpuBuf raw_buf_;
    GpuBuf stats_buf_;
    GpuBuf calib_buf_;
    GpuBuf rgba_p1_;
    GpuBuf rgba_p2_;
    GpuBuf rgba_prev_;
    GpuBuf out_buf_;
    bool prev_valid_ = false;
    int prev_cam_id_ = -1;
    uint32_t prev_w_ = 0;
    uint32_t prev_h_ = 0;

    PFN_vkDestroyInstance vkDestroyInstance_ = nullptr;
    PFN_vkEnumeratePhysicalDevices vkEnumeratePhysicalDevices_ = nullptr;
    PFN_vkGetPhysicalDeviceProperties vkGetPhysicalDeviceProperties_ = nullptr;
    PFN_vkGetPhysicalDeviceQueueFamilyProperties vkGetPhysicalDeviceQueueFamilyProperties_ = nullptr;
    PFN_vkGetPhysicalDeviceMemoryProperties vkGetPhysicalDeviceMemoryProperties_ = nullptr;
    PFN_vkCreateDevice vkCreateDevice_ = nullptr;
    PFN_vkGetDeviceProcAddr vkGetDeviceProcAddr_ = nullptr;

    PFN_vkDestroyDevice vkDestroyDevice_ = nullptr;
    PFN_vkGetDeviceQueue vkGetDeviceQueue_ = nullptr;
    PFN_vkCreateCommandPool vkCreateCommandPool_ = nullptr;
    PFN_vkDestroyCommandPool vkDestroyCommandPool_ = nullptr;
    PFN_vkAllocateCommandBuffers vkAllocateCommandBuffers_ = nullptr;
    PFN_vkBeginCommandBuffer vkBeginCommandBuffer_ = nullptr;
    PFN_vkEndCommandBuffer vkEndCommandBuffer_ = nullptr;
    PFN_vkResetCommandBuffer vkResetCommandBuffer_ = nullptr;
    PFN_vkQueueSubmit vkQueueSubmit_ = nullptr;
    PFN_vkDeviceWaitIdle vkDeviceWaitIdle_ = nullptr;
    PFN_vkCreateFence vkCreateFence_ = nullptr;
    PFN_vkDestroyFence vkDestroyFence_ = nullptr;
    PFN_vkWaitForFences vkWaitForFences_ = nullptr;
    PFN_vkResetFences vkResetFences_ = nullptr;
    PFN_vkCreateBuffer vkCreateBuffer_ = nullptr;
    PFN_vkDestroyBuffer vkDestroyBuffer_ = nullptr;
    PFN_vkGetBufferMemoryRequirements vkGetBufferMemoryRequirements_ = nullptr;
    PFN_vkAllocateMemory vkAllocateMemory_ = nullptr;
    PFN_vkFreeMemory vkFreeMemory_ = nullptr;
    PFN_vkBindBufferMemory vkBindBufferMemory_ = nullptr;
    PFN_vkMapMemory vkMapMemory_ = nullptr;
    PFN_vkUnmapMemory vkUnmapMemory_ = nullptr;
    PFN_vkFlushMappedMemoryRanges vkFlushMappedMemoryRanges_ = nullptr;
    PFN_vkInvalidateMappedMemoryRanges vkInvalidateMappedMemoryRanges_ = nullptr;
    PFN_vkCreateDescriptorSetLayout vkCreateDescriptorSetLayout_ = nullptr;
    PFN_vkDestroyDescriptorSetLayout vkDestroyDescriptorSetLayout_ = nullptr;
    PFN_vkCreateDescriptorPool vkCreateDescriptorPool_ = nullptr;
    PFN_vkDestroyDescriptorPool vkDestroyDescriptorPool_ = nullptr;
    PFN_vkAllocateDescriptorSets vkAllocateDescriptorSets_ = nullptr;
    PFN_vkUpdateDescriptorSets vkUpdateDescriptorSets_ = nullptr;
    PFN_vkCreatePipelineLayout vkCreatePipelineLayout_ = nullptr;
    PFN_vkDestroyPipelineLayout vkDestroyPipelineLayout_ = nullptr;
    PFN_vkCreateShaderModule vkCreateShaderModule_ = nullptr;
    PFN_vkDestroyShaderModule vkDestroyShaderModule_ = nullptr;
    PFN_vkCreateComputePipelines vkCreateComputePipelines_ = nullptr;
    PFN_vkDestroyPipeline vkDestroyPipeline_ = nullptr;
    PFN_vkCmdBindPipeline vkCmdBindPipeline_ = nullptr;
    PFN_vkCmdBindDescriptorSets vkCmdBindDescriptorSets_ = nullptr;
    PFN_vkCmdPushConstants vkCmdPushConstants_ = nullptr;
    PFN_vkCmdDispatch vkCmdDispatch_ = nullptr;
    PFN_vkCmdPipelineBarrier vkCmdPipelineBarrier_ = nullptr;
};

static std::mutex g_gpu_isp_mtx;
static GpuIspEngine g_gpu_isp;

} // namespace

bool gpu_isp_process_frame(ElishCameraDevice *dev,
                           const uint8_t *raw, uint32_t raw_stride,
                           uint32_t rw, uint32_t rh, bool is_bggr,
                           std::vector<camera3_stream_buffer_t> &out_bufs,
                           int jpeg_quality, int jpeg_orientation) {
    if (get_prop_int("persist.elish618.cam.gpu_isp", 1) == 0) {
        return false;
    }
    std::lock_guard<std::mutex> lk(g_gpu_isp_mtx);
    return g_gpu_isp.process_frame(dev, raw, raw_stride, rw, rh, is_bggr,
                                   out_bufs, jpeg_quality, jpeg_orientation);
}

} // namespace elish_cam
