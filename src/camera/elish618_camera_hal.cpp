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

#include "camera_common.h"

#include <errno.h>
#include <linux/dma-buf.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <algorithm>
#include <utility>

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

namespace elish_cam {

std::mutex g_hal_mtx;
MediaGraphRoute g_routes[2];

namespace {

/* 加载完成后即刻清理 LD_PRELOAD，避免同进程其他库派生 /system/bin/sh 时触发跨 Bionic 命名空间告警 */
__attribute__((constructor))
static void elish_camhal_clear_preload(void) {
    unsetenv("LD_PRELOAD");
}

static bool g_probed = false;
static camera_metadata_t *g_static_meta[2] = {nullptr, nullptr};
static const camera_module_callbacks_t *g_module_callbacks = nullptr;
static bool g_ext_torch_enabled = false;
static int g_cam0_open_count = 0;

} // namespace

void ensure_probed_locked(bool build_meta) {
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

namespace {

static bool fill_stream_buffer(int cam_id, const camera3_stream_buffer_t &sb,
                               const std::vector<uint8_t> &rgb, uint32_t rgb_w, uint32_t rgb_h,
                               int jpeg_quality, int jpeg_orientation) {
    if (!sb.buffer || !*sb.buffer) return false;
    const auto *eh = reinterpret_cast<const elish618_native_handle_t *>(*sb.buffer);
    if (eh->numFds < 1 || eh->data[EH_FD] < 0) return false;

    int dmabuf_fd = eh->data[EH_FD];
    int fmt = sb.stream->format;
    uint64_t map_size = 0;
    uint32_t stride_bytes = 0, uv_offset = 0, uv_stride = 0;
    if (!resolve_stream_buffer_layout(eh, sb.stream, fmt, map_size, stride_bytes, uv_offset, uv_stride)) {
        return false;
    }

    void *mapped = mmap(nullptr, (size_t)map_size, PROT_READ | PROT_WRITE, MAP_SHARED, dmabuf_fd, 0);
    if (mapped == MAP_FAILED) {
        ALOGE("mmap output dmabuf fd=%d size=%llu failed: %s",
              dmabuf_fd, (unsigned long long)map_size, strerror(errno));
        return false;
    }

    struct dma_buf_sync sync_start { DMA_BUF_SYNC_START | DMA_BUF_SYNC_WRITE };
    ioctl(dmabuf_fd, DMA_BUF_IOCTL_SYNC, &sync_start);

    bool ok = render_rgb_to_stream(cam_id, eh, sb.stream, fmt, map_size, stride_bytes, uv_offset, uv_stride,
                                   rgb, rgb_w, rgb_h, jpeg_quality, jpeg_orientation,
                                   static_cast<uint8_t *>(mapped));

    struct dma_buf_sync sync_end { DMA_BUF_SYNC_END | DMA_BUF_SYNC_WRITE };
    ioctl(dmabuf_fd, DMA_BUF_IOCTL_SYNC, &sync_end);
    munmap(mapped, (size_t)map_size);
    return ok;
}

static void camera_worker_loop(ElishCameraDevice *dev) {
    std::vector<uint8_t> rgb_frame;
    uint32_t rgb_w = 0, rgb_h = 0;
    std::vector<uint8_t> still_rgb;
    uint32_t still_w = 0, still_h = 0;

    while (!dev->stop_worker.load()) {
        PendingRequest req;
        {
            std::unique_lock<std::mutex> lk(dev->req_mtx);
            dev->req_cv.wait(lk, [&] { return dev->stop_worker.load() || !dev->req_queue.empty(); });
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

        bool need_fullres_still = false;
        for (const auto &sb : req.out_bufs) {
            if (sb.stream && sb.stream->format == HAL_PF_BLOB) {
                need_fullres_still = true;
                break;
            }
        }

        uint64_t ts_ns = monotonic_ns();
        int jpeg_quality = 94, jpeg_orientation = 0;
        extract_jpeg_request_params(req.settings, jpeg_quality, jpeg_orientation);

        /* 优先走 Adreno 650 Vulkan Compute GPU ISP 直出全部输出流；失败或关闭时无感回退 CPU 软 ISP */
        bool gpu_done = false;
        bool got_hw_frame = false;
        dev->gpu_af_valid = false;

        const SensorSpec &spec = kSensorSpecs[dev->cam_id];
        uint32_t rw = dev->active_raw_w ? dev->active_raw_w : spec.raw_width;
        uint32_t rh = dev->active_raw_h ? dev->active_raw_h : spec.raw_height;
        struct pollfd pfd { dev->video_fd, POLLIN, 0 };
        if (poll(&pfd, 1, 500) > 0 && (pfd.revents & POLLIN)) {
            struct v4l2_plane planes[1] {};
            struct v4l2_buffer vbuf {};
            vbuf.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
            vbuf.memory = V4L2_MEMORY_MMAP;
            vbuf.length = 1;
            vbuf.m.planes = planes;
            if (ioctl(dev->video_fd, VIDIOC_DQBUF, &vbuf) == 0 && vbuf.index < dev->v4l2_bufs.size()) {
                got_hw_frame = true;
                if (vbuf.timestamp.tv_sec > 0 || vbuf.timestamp.tv_usec > 0) {
                    ts_ns = (uint64_t)vbuf.timestamp.tv_sec * 1000000000ULL +
                            (uint64_t)vbuf.timestamp.tv_usec * 1000ULL;
                }
                if (dev->callbacks && dev->callbacks->notify) {
                    camera3_notify_msg_t shutter {};
                    shutter.type = CAMERA3_MSG_SHUTTER;
                    shutter.message.shutter.frame_number = req.frame_number;
                    shutter.message.shutter.timestamp = ts_ns;
                    dev->callbacks->notify(dev->callbacks, &shutter);
                }
                for (auto &sb : req.out_bufs) {
                    wait_and_close_fence(sb.acquire_fence);
                    sb.release_fence = -1;
                }

                /* 解析用户点按对焦区域 (Active Array -> Pass 2 半分辨率预览坐标)，供 GPU 精准测量目标区域清晰度 */
                if (dev->cam_id == 0 && req.settings) {
                    camera_metadata_ro_entry_t reg {};
                    if (find_camera_metadata_ro_entry(req.settings, ACAMERA_CONTROL_AF_REGIONS, &reg) == 0 &&
                        reg.count >= 5) {
                        int32_t rx0 = reg.data.i32[0];
                        int32_t ry0 = reg.data.i32[1];
                        int32_t rx1 = reg.data.i32[2];
                        int32_t ry1 = reg.data.i32[3];
                        int32_t wt  = reg.data.i32[4];
                        if (wt > 0 && rx1 > rx0 + 16 && ry1 > ry0 + 16) {
                            uint32_t pw = rw / 2U;
                            uint32_t ph = rh / 2U;
                            int32_t px0 = (int32_t)(((int64_t)std::clamp(rx0, 0, (int32_t)rw) * pw) / rw);
                            int32_t py0 = (int32_t)(((int64_t)std::clamp(ry0, 0, (int32_t)rh) * ph) / rh);
                            int32_t px1 = (int32_t)(((int64_t)std::clamp(rx1, 0, (int32_t)rw) * pw) / rw);
                            int32_t py1 = (int32_t)(((int64_t)std::clamp(ry1, 0, (int32_t)rh) * ph) / rh);
                            /* 确保对焦采样窗至少 240x240 预览像素，避免极小点按框受噪声起伏影响 */
                            int32_t cx = (px0 + px1) / 2;
                            int32_t cy = (py0 + py1) / 2;
                            int32_t hw = std::max(120, (px1 - px0) / 2);
                            int32_t hh = std::max(120, (py1 - py0) / 2);
                            px0 = std::clamp(cx - hw, 8, (int32_t)pw - 16);
                            py0 = std::clamp(cy - hh, 8, (int32_t)ph - 16);
                            px1 = std::clamp(cx + hw, px0 + 16, (int32_t)pw - 8);
                            py1 = std::clamp(cy + hh, py0 + 16, (int32_t)ph - 8);
                            dev->af_roi_x0 = (uint32_t)px0;
                            dev->af_roi_y0 = (uint32_t)py0;
                            dev->af_roi_x1 = (uint32_t)px1;
                            dev->af_roi_y1 = (uint32_t)py1;
                            dev->af_roi_valid = true;
                        } else {
                            dev->af_roi_valid = false;
                        }
                    }
                }

                const auto *raw = static_cast<const uint8_t *>(dev->v4l2_bufs[vbuf.index].addr);
                bool is_bggr = (dev->raw_pixfmt == V4L2_PIX_FMT_SBGGR10P);
                gpu_done = gpu_isp_process_frame(dev, raw, dev->raw_stride, rw, rh, is_bggr,
                                                 req.out_bufs, jpeg_quality, jpeg_orientation);
                if (!gpu_done) {
                    dev->gpu_af_valid = false;
                    unpack_and_isp_bayer10p(raw, dev->raw_stride, rw, rh,
                                            is_bggr, dev->isp, rgb_frame, rgb_w, rgb_h, dev->sensor_fd);
                    if (need_fullres_still) {
                        still_w = rw;
                        still_h = rh;
                        demosaic_fullres_bayer10p(raw, dev->raw_stride, rw, rh, is_bggr, dev->isp, still_rgb);
                    }
                }
                ioctl(dev->video_fd, VIDIOC_QBUF, &vbuf);
            }
        }

        if (!got_hw_frame && rgb_frame.empty()) {
            ALOGW("Camera %d timed out waiting for V4L2 frame %u", dev->cam_id, req.frame_number);
            fail_pending_request(dev, req);
            continue;
        }

        if (!got_hw_frame) {
            if (dev->callbacks && dev->callbacks->notify) {
                camera3_notify_msg_t shutter {};
                shutter.type = CAMERA3_MSG_SHUTTER;
                shutter.message.shutter.frame_number = req.frame_number;
                shutter.message.shutter.timestamp = ts_ns;
                dev->callbacks->notify(dev->callbacks, &shutter);
            }
            for (auto &sb : req.out_bufs) {
                wait_and_close_fence(sb.acquire_fence);
                sb.release_fence = -1;
            }
        }

        if (!gpu_done) {
            /* CPU 回退路径：填充每个输出流缓冲区（拍照 BLOB 流采用 1:1 全尺寸边缘去马赛克源图像） */
            for (auto &sb : req.out_bufs) {
                bool is_blob = (sb.stream && sb.stream->format == HAL_PF_BLOB && !still_rgb.empty());
                const auto &src_rgb = is_blob ? still_rgb : rgb_frame;
                uint32_t sw = is_blob ? still_w : rgb_w;
                uint32_t sh = is_blob ? still_h : rgb_h;
                bool ok = fill_stream_buffer(dev->cam_id, sb, src_rgb, sw, sh,
                                             jpeg_quality, jpeg_orientation);
                sb.status = ok ? CAMERA3_BUFFER_STATUS_OK : CAMERA3_BUFFER_STATUS_ERROR;
            }
        }

        /* 3. 构建并回传 CaptureResult 元数据（预留充足容量以确保 SENSOR_TIMESTAMP 等结果标签必定写入） */
        camera_metadata_t *res_meta = populate_capture_result_metadata(
            dev, req.settings, ts_ns, got_hw_frame, rgb_frame, rgb_w, rgb_h);

        if (dev->callbacks && dev->callbacks->process_capture_result) {
            camera3_capture_result_t res {
                req.frame_number, res_meta, (uint32_t)req.out_bufs.size(),
                req.out_bufs.data(), nullptr, 1
            };
            dev->callbacks->process_capture_result(dev->callbacks, &res);
        }

        if (res_meta) free_camera_metadata(res_meta);
        if (req.settings) free_camera_metadata(req.settings);
    }

    stop_v4l2_pipeline(dev);
}

/* ============================================================================
 * 2. Camera3Device Ops & CameraModule HMI 导出入口
 * ============================================================================ */

static int hal3_initialize(const camera3_device_t *d, const camera3_callback_ops_t *cb) {
    ElishCameraDevice *dev = to_elish_dev(d);
    if (!dev || !cb) return -EINVAL;
    dev->callbacks = cb;
    dev->stop_worker.store(false);
    dev->flushing.store(false);
    if (!dev->worker.joinable()) dev->worker = std::thread(camera_worker_loop, dev);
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
    if (!dev->templates[type]) dev->templates[type] = build_default_request(dev->cam_id, type);
    return dev->templates[type];
}

static int hal3_process_capture_request(const camera3_device_t *d, camera3_capture_request_t *req) {
    ElishCameraDevice *dev = to_elish_dev(d);
    if (!dev || !req || req->num_output_buffers == 0 || !req->output_buffers) return -EINVAL;

    camera_metadata_t *req_settings = nullptr;
    if (req->settings) {
        /* 当前帧完整保留原始触发标签；写入 last_settings 供后续重复帧复用前必须清零一次性触发器，
         * 否则单次点按对焦会把 AF_TRIGGER_START 永久带到每一帧重复请求，导致马达反复拉风箱。 */
        req_settings = clone_camera_metadata(req->settings);
        if (dev->last_settings) free_camera_metadata(dev->last_settings);
        dev->last_settings = clone_camera_metadata(req->settings);
        if (dev->last_settings) {
            uint8_t af_idle = ACAMERA_CONTROL_AF_TRIGGER_IDLE;
            uint8_t ae_idle = ACAMERA_CONTROL_AE_PRECAPTURE_TRIGGER_IDLE;
            camera_metadata_ro_entry_t e {};
            if (find_camera_metadata_ro_entry(dev->last_settings, ACAMERA_CONTROL_AF_TRIGGER, &e) == 0 &&
                e.count > 0 && e.data.u8[0] != af_idle) {
                upsert_metadata(dev->last_settings, ACAMERA_CONTROL_AF_TRIGGER, &af_idle, 1);
            }
            if (find_camera_metadata_ro_entry(dev->last_settings, ACAMERA_CONTROL_AE_PRECAPTURE_TRIGGER, &e) == 0 &&
                e.count > 0 && e.data.u8[0] != ae_idle) {
                upsert_metadata(dev->last_settings, ACAMERA_CONTROL_AE_PRECAPTURE_TRIGGER, &ae_idle, 1);
            }
        }
    } else {
        if (!dev->last_settings) {
            dev->last_settings = build_default_request(dev->cam_id, CAMERA3_TEMPLATE_PREVIEW);
        }
        req_settings = dev->last_settings ? clone_camera_metadata(dev->last_settings) : nullptr;
    }

    PendingRequest pr {};
    pr.frame_number = req->frame_number;
    pr.settings = req_settings;
    pr.out_bufs.assign(req->output_buffers, req->output_buffers + req->num_output_buffers);

    {
        std::lock_guard<std::mutex> lk(dev->req_mtx);
        dev->req_queue.push_back(std::move(pr));
    }
    dev->req_cv.notify_one();
    return 0;
}

static void hal3_dump(const camera3_device_t * /*d*/, int /*fd*/) {}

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
    if (dev->worker.joinable()) dev->worker.join();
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
    /* 前后摄共享 TITAN_TOP_GDSC / vreg_l1c_1p8 与 camss，设为 100 强制系统串行关闭旧相机再开新相机 */
    info->resource_cost = 100;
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
    if (!camera_id || strcmp(camera_id, "0") != 0) return -EINVAL;
    const camera_module_callbacks_t *cb = nullptr;
    {
        std::lock_guard<std::mutex> lk(g_hal_mtx);
        if (g_cam0_open_count > 0) return -EBUSY;
        if (!write_flash_torch_hw(enabled)) return -ENOSYS;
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
    (void)g_probed;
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
} // namespace elish_cam

extern "C" __attribute__((visibility("default")))
camera_module_t HMI = {
    .common = {
        .tag = HARDWARE_MODULE_TAG,
        .module_api_version = CAMERA_MODULE_API_VERSION_2_4,
        .hal_api_version = HARDWARE_HAL_API_VERSION,
        .id = CAMERA_HARDWARE_MODULE_ID,
        .name = "Xiaomi elish Linux 6.18.32 Mainline Camera HAL3",
        .author = "elish-6.18.32",
        .methods = &elish_cam::g_module_methods,
        .dso = nullptr,
        .reserved = {0},
    },
    .get_number_of_cameras = elish_cam::mod_get_number_of_cameras,
    .get_camera_info = elish_cam::mod_get_camera_info,
    .set_callbacks = elish_cam::mod_set_callbacks,
    .get_vendor_tag_ops = elish_cam::mod_get_vendor_tag_ops,
    .open_legacy = elish_cam::mod_open_legacy,
    .set_torch_mode = elish_cam::mod_set_torch_mode,
    .init = elish_cam::mod_init,
    .reserved = {nullptr},
};
