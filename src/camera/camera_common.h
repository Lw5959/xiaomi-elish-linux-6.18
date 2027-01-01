/*
 * camera_common.h — 小米平板 5 Pro (elish) Linux 6.18.32 Camera HAL3 公共结构与跨模块声明
 */

#ifndef ELISH618_CAMERA_COMMON_H_
#define ELISH618_CAMERA_COMMON_H_

#include "include/hardware_camera3.h"
#include "graphics/elish618_gralloc.h"

#include <android/log.h>
#include <camera/NdkCameraMetadataTags.h>
#include <linux/media.h>
#include <linux/v4l2-mediabus.h>
#include <linux/v4l2-subdev.h>
#include <linux/videodev2.h>
#include <poll.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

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

namespace elish_cam {
#pragma GCC visibility push(hidden)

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

inline const SensorSpec kSensorSpecs[2] = {
    {
        .cam_id = 0,
        .chip_match = "ov13b10",
        .hal_facing = CAMERA_FACING_BACK,
        .meta_facing = ACAMERA_LENS_FACING_BACK,
        .default_orientation = 90,
        .default_flip = 0,
        .raw_width = 4208,
        .raw_height = 3120,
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
        .raw_width = 3280,
        .raw_height = 2464,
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
    uint32_t active_raw_w = 0;
    uint32_t active_raw_h = 0;
    uint32_t raw_stride = 0;
    uint32_t raw_pixfmt = V4L2_PIX_FMT_SGRBG10P;
    std::vector<V4l2MmapBuf> v4l2_bufs;
    bool v4l2_streaming = false;
    IspState isp {};

    /* 后置 CN3927 (DW9714) 两阶段 (粗扫+精扫) 音圈马达反差自动对焦状态机 */
    int32_t focus_min = 0;
    int32_t focus_max = 1023;
    int32_t focus_cur = 340;
    bool af_scanning = false;
    bool af_fine_stage = false;
    bool af_active_trigger = false;
    bool af_locked = false;
    bool cam_torch_on = false;
    int af_step_idx = 0;
    int af_settle = 0;
    int af_post_settle = 0;
    int af_blur_streak = 0;
    bool af_local_only = false;
    int32_t af_fine_center = 340;
    double af_best_score = -1.0;
    int32_t af_best_dac = 340;
    double af_ref_sharpness = 0.0;
    double af_ref_luma = 0.0;
    uint32_t af_last_scan_frame = 0;
    uint64_t af_vcm_busy_until_ns = 0; /* DW9714 硬件 LSC 斜坡预计完成时间戳，防止在 BUSY 期间写入被芯片忽略 */
    uint64_t af_move_done_ns = 0;      /* 本步 VCM 硬件到位时间戳，用于过滤移动前已入队的 V4L2 旧帧 */
    int af_wait_frames = 0;            /* 当前对焦步已等待帧数 */
    double af_fine_scores[5] = {}; /* 精扫 5 点清晰度曲线，供抛物线亚步插值 */
    int32_t af_fine_dacs[5] = {};

    /* 当前点按对焦区域（预览 2104x1560 像素坐标）；无效时回退中心 36%x36% */
    bool af_roi_valid = false;
    uint32_t af_roi_x0 = 0;
    uint32_t af_roi_y0 = 0;
    uint32_t af_roi_x1 = 0;
    uint32_t af_roi_y1 = 0;

    /* GPU ISP 阶段 2 并行计算出的中心区域清晰度与均值亮度，免 CPU 整帧回读 */
    bool gpu_af_valid = false;
    double gpu_af_sharpness = 0.0;
    double gpu_af_luma = 0.0;

    std::mutex req_mtx;
    std::condition_variable req_cv;
    std::deque<PendingRequest> req_queue;
    std::atomic<bool> stop_worker {false};
    std::atomic<bool> flushing {false};
    std::thread worker;
};

extern std::mutex g_hal_mtx;
extern MediaGraphRoute g_routes[2];
void ensure_probed_locked(bool build_meta = false);

/* jpeg_encoder.cpp */
size_t encode_nv12_to_jpeg(const uint8_t *y_plane, uint32_t y_stride,
                           const uint8_t *uv_plane, uint32_t uv_stride,
                           uint32_t width, uint32_t height,
                           int quality, int jpeg_orientation_deg,
                           uint8_t *out_buf, size_t out_cap);
bool encode_rgb_to_jpeg_blob(const std::vector<uint8_t> &rgb, uint32_t rgb_w, uint32_t rgb_h,
                             bool flip_h, bool flip_v, uint32_t w, uint32_t h,
                             int jpeg_quality, int jpeg_orientation,
                             uint8_t *dst, size_t blob_cap);

/* media_topology.cpp */
std::string find_flash_led_brightness_path(int *out_torch_val = nullptr);
bool write_flash_torch_hw(bool enabled);
bool probe_camss_routes(MediaGraphRoute routes[2]);
void stop_v4l2_pipeline(ElishCameraDevice *dev);
void set_vcm_focus_dac(ElishCameraDevice *dev, int32_t dac);
bool start_v4l2_pipeline(ElishCameraDevice *dev);

/* gpu_isp.cpp — Adreno 650 Vulkan Compute GPU ISP 引擎 */
bool gpu_isp_process_frame(ElishCameraDevice *dev,
                           const uint8_t *raw, uint32_t raw_stride,
                           uint32_t rw, uint32_t rh, bool is_bggr,
                           std::vector<camera3_stream_buffer_t> &out_bufs,
                           int jpeg_quality, int jpeg_orientation);

/* soft_isp.cpp & isp_enhance.cpp */
const uint8_t *get_isp_gamma_lut();
void init_sensor_ae_controls(int cam_id, int sensor_fd, IspState &isp);
void save_cached_3a(int cam_id, const IspState &isp);
void unpack_and_isp_bayer10p(const uint8_t *raw, uint32_t raw_stride,
                             uint32_t raw_w, uint32_t raw_h, bool is_bggr,
                             IspState &isp, std::vector<uint8_t> &rgb_out,
                             uint32_t &out_w, uint32_t &out_h,
                             int sensor_subdev_fd);
void demosaic_fullres_bayer10p(const uint8_t *raw, uint32_t raw_stride,
                               uint32_t raw_w, uint32_t raw_h, bool is_bggr,
                               const IspState &isp, std::vector<uint8_t> &rgb_out);
void sharpen_rgb_luma(std::vector<uint8_t> &rgb, uint32_t w, uint32_t h, int strength_q4);
bool poll_and_isp_frame(ElishCameraDevice *dev, bool need_fullres_still,
                        std::vector<uint8_t> &rgb_frame, uint32_t &rgb_w, uint32_t &rgb_h,
                        std::vector<uint8_t> &still_rgb, uint32_t &still_w, uint32_t &still_h,
                        uint64_t &ts_ns);
double measure_center_sharpness(const std::vector<uint8_t> &rgb, uint32_t w, uint32_t h,
                                double *out_mean_luma = nullptr);
void update_contrast_af(ElishCameraDevice *dev, const camera_metadata_t *res_meta,
                        bool got_hw_frame, uint64_t frame_ts_ns,
                        const std::vector<uint8_t> &rgb_frame,
                        uint32_t rgb_w, uint32_t rgb_h,
                        uint8_t &af_state, uint8_t &lens_state);
void scale_rgb_to_nv12(const uint8_t *src_rgb, uint32_t src_w, uint32_t src_h,
                       bool flip_h, bool flip_v,
                       uint8_t *dst_y, uint32_t y_stride,
                       uint8_t *dst_uv, uint32_t uv_stride,
                       uint32_t dst_w, uint32_t dst_h, bool swap_uv);
void scale_rgb_to_rgba(const uint8_t *src_rgb, uint32_t src_w, uint32_t src_h,
                       bool flip_h, bool flip_v,
                       uint8_t *dst_rgba, uint32_t stride_bytes,
                       uint32_t dst_w, uint32_t dst_h);
bool render_rgb_to_stream(int cam_id, const elish618_native_handle_t *eh,
                          const camera3_stream_t *stream, int fmt, uint64_t map_size,
                          uint32_t stride_bytes, uint32_t uv_offset, uint32_t uv_stride,
                          const std::vector<uint8_t> &rgb, uint32_t rgb_w, uint32_t rgb_h,
                          int jpeg_quality, int jpeg_orientation, uint8_t *dst);

/* camera_metadata.cpp */
int get_prop_int(const char *key, int def_val);
int get_sensor_orientation(int cam_id);
void upsert_metadata(camera_metadata_t *m, uint32_t tag, const void *data, size_t count);
camera_metadata_t *clone_metadata_with_headroom(const camera_metadata_t *src);
void extract_jpeg_request_params(const camera_metadata_t *settings,
                                 int &jpeg_quality, int &jpeg_orientation);
camera_metadata_t *populate_capture_result_metadata(ElishCameraDevice *dev,
                                                    const camera_metadata_t *req_settings,
                                                    uint64_t ts_ns, bool got_hw_frame,
                                                    const std::vector<uint8_t> &rgb_frame,
                                                    uint32_t rgb_w, uint32_t rgb_h);
camera_metadata_t *build_static_characteristics(int cam_id);
camera_metadata_t *build_default_request(int cam_id, int template_type);
void mod_get_vendor_tag_ops(vendor_tag_ops_t *ops);

/* 轻量内联辅助函数 */
inline ElishCameraDevice *to_elish_dev(const camera3_device_t *d) {
    return d ? static_cast<ElishCameraDevice *>(d->priv) : nullptr;
}

inline uint64_t monotonic_ns() {
    struct timespec ts {};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
}

inline void wait_and_close_fence(int &fence_fd) {
    if (fence_fd >= 0) {
        struct pollfd pfd { fence_fd, POLLIN, 0 };
        poll(&pfd, 1, 300);
        close(fence_fd);
        fence_fd = -1;
    }
}

inline bool resolve_stream_buffer_layout(const elish618_native_handle_t *eh,
                                         const camera3_stream_t *stream,
                                         int &fmt, uint64_t &map_size,
                                         uint32_t &stride_bytes, uint32_t &uv_offset,
                                         uint32_t &uv_stride) {
    fmt = (eh->numInts >= EH_RESERVED && eh->data[EH_MAGIC] == (int)ELISH618_HANDLE_MAGIC)
              ? eh->data[EH_FORMAT]
              : stream->format;
    if (eh->numInts >= EH_RESERVED && eh->data[EH_MAGIC] == (int)ELISH618_HANDLE_MAGIC) {
        map_size = e6_u64_from_pair(eh->data[EH_SIZE_LO], eh->data[EH_SIZE_HI]);
        stride_bytes = (uint32_t)eh->data[EH_STRIDE_BYTES];
        uv_offset = (uint32_t)eh->data[EH_UV_OFFSET];
        uv_stride = (uint32_t)eh->data[EH_UV_STRIDE];
        return map_size > 0;
    }
    elish618_layout_t lay {};
    if (elish618_calc_layout(stream->width, stream->height, 1, stream->format,
                             GRALLOC_USAGE_HW_CAMERA_WRITE, &lay) < 0) {
        return false;
    }
    fmt = lay.resolved_format;
    map_size = lay.total_size;
    stride_bytes = lay.stride_bytes;
    uv_offset = lay.uv_offset;
    uv_stride = lay.uv_stride;
    return map_size > 0;
}

inline void fail_pending_request(ElishCameraDevice *dev, PendingRequest &req) {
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

#pragma GCC visibility pop
} // namespace elish_cam

#endif // ELISH618_CAMERA_COMMON_H_
