#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <linux/dma-buf.h>
#include <linux/dma-heap.h>
#include <math.h>
#include <poll.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/system_properties.h>
#include <time.h>
#include <unistd.h>

#include <atomic>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <android/log.h>
#include <xf86drm.h>
#include <xf86drmMode.h>

#include <aidl/android/hardware/graphics/composer3/BnComposer.h>
#include <aidl/android/hardware/graphics/composer3/BnComposerClient.h>
#include <aidl/android/hardware/graphics/composer3/IComposerCallback.h>

#include "elish618_gralloc.h"

extern "C" {
void AIBinder_markVintfStability(AIBinder* binder);
bool ABinderProcess_setThreadPoolMaxThreadCount(uint32_t numThreads);
void ABinderProcess_startThreadPool(void);
void ABinderProcess_joinThreadPool(void);
binder_status_t AServiceManager_addService(AIBinder* binder, const char* instance);
}

#define LOG_TAG "elish618_composer3"
#define ALOGI(...) __android_log_print(ANDROID_LOG_INFO,  LOG_TAG, __VA_ARGS__)
#define ALOGW(...) __android_log_print(ANDROID_LOG_WARN,  LOG_TAG, __VA_ARGS__)
#define ALOGE(...) __android_log_print(ANDROID_LOG_ERROR, LOG_TAG, __VA_ARGS__)

namespace comp3  = aidl::android::hardware::graphics::composer3;
namespace gcomm  = aidl::android::hardware::graphics::common;
namespace acomm  = aidl::android::hardware::common;

static constexpr int64_t kPrimaryDisplayId = 0;
static constexpr int32_t kDefaultConfigId  = 0;

static int64_t monotonic_ns() {
    struct timespec ts {};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000000LL + ts.tv_nsec;
}

static void write_sysfs_str(const char* path, const char* val) {
    int fd = open(path, O_WRONLY | O_CLOEXEC);
    if (fd >= 0) {
        (void)write(fd, val, strlen(val));
        close(fd);
    }
}

static void wait_fence_fd(int fd) {
    if (fd < 0) return;
    struct pollfd pfd { fd, POLLIN, 0 };
    int r;
    do {
        r = poll(&pfd, 1, 3000);
    } while (r < 0 && errno == EINTR);
}

/* DRM/KMS 输出封装：直接驱动 /dev/dri/card1 (drm/msm DPU + DSI-1) */
struct DrmFb {
    uint32_t fb_id = 0;
    uint32_t gem_handle = 0;
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t stride_bytes = 0;
    uint32_t fourcc = 0;
    int      dmabuf_fd = -1;
};

class DrmDisplay {
public:
    int fd = -1;
    uint32_t conn_id = 0;
    uint32_t crtc_id = 0;
    int crtc_idx = 0;
    uint32_t plane_id = 0;
    uint32_t mode_blob_id = 0;
    drmModeModeInfo mode {};

    /* 原子属性 ID */
    uint32_t prop_conn_crtc_id = 0;
    uint32_t prop_crtc_active = 0;
    uint32_t prop_crtc_mode_id = 0;
    uint32_t prop_crtc_out_fence = 0;
    uint32_t prop_plane_fb_id = 0;
    uint32_t prop_plane_in_fence = 0;
    uint32_t prop_plane_crtc_id = 0;
    uint32_t prop_plane_src_x = 0;
    uint32_t prop_plane_src_y = 0;
    uint32_t prop_plane_src_w = 0;
    uint32_t prop_plane_src_h = 0;
    uint32_t prop_plane_crtc_x = 0;
    uint32_t prop_plane_crtc_y = 0;
    uint32_t prop_plane_crtc_w = 0;
    uint32_t prop_plane_crtc_h = 0;

    int32_t width = 1600;
    int32_t height = 2560;
    int32_t vsync_period_ns = 8333333; /* 120Hz */
    int32_t dpi_x = 276000;            /* milli-DPI */
    int32_t dpi_y = 276000;

    std::atomic<bool> modeset_done { false };
    std::atomic<bool> powered_on { true };
    int last_brightness_ = 1150;
    std::mutex drm_mtx;

    std::vector<DrmFb> slots;
    std::vector<DrmFb> retired_fbs;
    uint32_t active_fb_id = 0;
    int prev_out_fence = -1;
    uint64_t frame_count = 0;

    uint32_t find_prop(uint32_t obj_id, uint32_t obj_type, const char* name) {
        drmModeObjectPropertiesPtr props = drmModeObjectGetProperties(fd, obj_id, obj_type);
        if (!props) return 0;
        uint32_t found = 0;
        for (uint32_t i = 0; i < props->count_props; i++) {
            drmModePropertyPtr p = drmModeGetProperty(fd, props->props[i]);
            if (p) {
                if (strcmp(p->name, name) == 0) {
                    found = p->prop_id;
                    drmModeFreeProperty(p);
                    break;
                }
                drmModeFreeProperty(p);
            }
        }
        drmModeFreeObjectProperties(props);
        return found;
    }

    bool init() {
        const char* paths[] = { "/dev/dri/card1", "/dev/dri/card0" };
        for (int wait_i = 0; wait_i < 60; wait_i++) {
        for (const char* path : paths) {
            int f = open(path, O_RDWR | O_CLOEXEC);
            if (f < 0) continue;
            drmModeResPtr res = drmModeGetResources(f);
            if (!res || res->count_connectors == 0) {
                if (res) drmModeFreeResources(res);
                close(f);
                continue;
            }
            fd = f;
            ALOGI("opened DRM KMS device %s (conns=%d crtcs=%d)", path,
                  res->count_connectors, res->count_crtcs);

            drmSetMaster(fd);
            drmSetClientCap(fd, DRM_CLIENT_CAP_UNIVERSAL_PLANES, 1);
            drmSetClientCap(fd, DRM_CLIENT_CAP_ATOMIC, 1);

            /* 选择已连接的 DSI 连接器 */
            drmModeConnectorPtr chosen = nullptr;
            for (int i = 0; i < res->count_connectors; i++) {
                drmModeConnectorPtr c = drmModeGetConnector(fd, res->connectors[i]);
                if (!c) continue;
                if (c->connection == DRM_MODE_CONNECTED && c->count_modes > 0) {
                    if (!chosen || c->connector_type == DRM_MODE_CONNECTOR_DSI) {
                        if (chosen) drmModeFreeConnector(chosen);
                        chosen = c;
                        if (c->connector_type == DRM_MODE_CONNECTOR_DSI) break;
                        continue;
                    }
                }
                drmModeFreeConnector(c);
            }
            if (!chosen) {
                drmModeFreeResources(res);
                close(fd);
                fd = -1;
                continue;
            }

            conn_id = chosen->connector_id;
            mode = chosen->modes[0];
            for (int i = 0; i < chosen->count_modes; i++) {
                if (chosen->modes[i].type & DRM_MODE_TYPE_PREFERRED) {
                    mode = chosen->modes[i];
                    break;
                }
            }
            width = mode.hdisplay;
            height = mode.vdisplay;
            if (mode.vrefresh > 0) {
                vsync_period_ns = (int32_t)(1000000000LL / mode.vrefresh);
            }
            if (chosen->mmWidth > 0 && chosen->mmHeight > 0) {
                dpi_x = (int32_t)((int64_t)width * 25400 / chosen->mmWidth);
                dpi_y = (int32_t)((int64_t)height * 25400 / chosen->mmHeight);
            }

            /* 绑定 CRTC */
            if (chosen->encoder_id) {
                drmModeEncoderPtr enc = drmModeGetEncoder(fd, chosen->encoder_id);
                if (enc) {
                    crtc_id = enc->crtc_id;
                    drmModeFreeEncoder(enc);
                }
            }
            if (!crtc_id && res->count_crtcs > 0) {
                crtc_id = res->crtcs[0];
            }
            int crtc_index = 0;
            for (int i = 0; i < res->count_crtcs; i++) {
                if (res->crtcs[i] == crtc_id) {
                    crtc_index = i;
                    break;
                }
            }
            crtc_idx = crtc_index;
            drmModeFreeConnector(chosen);
            drmModeFreeResources(res);

            /* 查找绑定该 CRTC 的 PRIMARY plane */
            drmModePlaneResPtr pres = drmModeGetPlaneResources(fd);
            if (pres) {
                for (uint32_t i = 0; i < pres->count_planes; i++) {
                    drmModePlanePtr pl = drmModeGetPlane(fd, pres->planes[i]);
                    if (!pl) continue;
                    if (pl->possible_crtcs & (1u << crtc_index)) {
                        uint64_t ptype = 0;
                        drmModeObjectPropertiesPtr props =
                            drmModeObjectGetProperties(fd, pl->plane_id, DRM_MODE_OBJECT_PLANE);
                        if (props) {
                            for (uint32_t j = 0; j < props->count_props; j++) {
                                drmModePropertyPtr p = drmModeGetProperty(fd, props->props[j]);
                                if (p) {
                                    if (strcmp(p->name, "type") == 0) {
                                        ptype = props->prop_values[j];
                                    }
                                    drmModeFreeProperty(p);
                                }
                            }
                            drmModeFreeObjectProperties(props);
                        }
                        if (ptype == DRM_PLANE_TYPE_PRIMARY) {
                            plane_id = pl->plane_id;
                            drmModeFreePlane(pl);
                            break;
                        }
                    }
                    drmModeFreePlane(pl);
                }
                drmModeFreePlaneResources(pres);
            }

            drmModeCreatePropertyBlob(fd, &mode, sizeof(mode), &mode_blob_id);

            prop_conn_crtc_id   = find_prop(conn_id, DRM_MODE_OBJECT_CONNECTOR, "CRTC_ID");
            prop_crtc_active    = find_prop(crtc_id, DRM_MODE_OBJECT_CRTC, "ACTIVE");
            prop_crtc_mode_id   = find_prop(crtc_id, DRM_MODE_OBJECT_CRTC, "MODE_ID");
            prop_crtc_out_fence = find_prop(crtc_id, DRM_MODE_OBJECT_CRTC, "OUT_FENCE_PTR");
            prop_plane_fb_id    = find_prop(plane_id, DRM_MODE_OBJECT_PLANE, "FB_ID");
            prop_plane_in_fence = find_prop(plane_id, DRM_MODE_OBJECT_PLANE, "IN_FENCE_FD");
            prop_plane_crtc_id  = find_prop(plane_id, DRM_MODE_OBJECT_PLANE, "CRTC_ID");
            prop_plane_src_x    = find_prop(plane_id, DRM_MODE_OBJECT_PLANE, "SRC_X");
            prop_plane_src_y    = find_prop(plane_id, DRM_MODE_OBJECT_PLANE, "SRC_Y");
            prop_plane_src_w    = find_prop(plane_id, DRM_MODE_OBJECT_PLANE, "SRC_W");
            prop_plane_src_h    = find_prop(plane_id, DRM_MODE_OBJECT_PLANE, "SRC_H");
            prop_plane_crtc_x   = find_prop(plane_id, DRM_MODE_OBJECT_PLANE, "CRTC_X");
            prop_plane_crtc_y   = find_prop(plane_id, DRM_MODE_OBJECT_PLANE, "CRTC_Y");
            prop_plane_crtc_w   = find_prop(plane_id, DRM_MODE_OBJECT_PLANE, "CRTC_W");
            prop_plane_crtc_h   = find_prop(plane_id, DRM_MODE_OBJECT_PLANE, "CRTC_H");

            ALOGI("DRM display ready: %dx%d@%dHz (vsync=%dns) conn=%u crtc=%u plane=%u",
                  width, height, mode.vrefresh, vsync_period_ns, conn_id, crtc_id, plane_id);

            /* 临时关闭背光，在 present_boot_splash_unlocked 内完成完整的 1->0(120ms)->1 真实双通道 DSI 重同步 */
            write_sysfs_str("/sys/class/backlight/ktz8866-backlight/brightness", "0");
            slots.resize(16);
            present_boot_splash_unlocked();
            int rfd_ready = open("/dev/elish618_drm_ready", O_CREAT | O_WRONLY | O_CLOEXEC, 0644);
            if (rfd_ready >= 0) close(rfd_ready);
            write_sysfs_str("/sys/class/backlight/ktz8866-backlight/bl_power", "0");
            write_sysfs_str("/sys/class/backlight/ktz8866-backlight/brightness", "1350");
            return true;
        }
        usleep(100000);
        }
        ALOGE("no usable DRM KMS display found");
        return false;
    }

    void present_boot_splash_unlocked() {
        uint32_t stride_px = e6_align_up((uint32_t)width, 64);
        uint32_t stride_b  = stride_px * 4U;
        size_t   buf_sz    = ((size_t)stride_b * (uint32_t)height + 4095U) & ~4095U;

        int hfd = open("/dev/dma_heap/system", O_RDONLY | O_CLOEXEC);
        if (hfd < 0) return;
        struct dma_heap_allocation_data alloc_req {};
        alloc_req.len = buf_sz;
        alloc_req.fd_flags = O_RDWR | O_CLOEXEC;
        if (ioctl(hfd, DMA_HEAP_IOCTL_ALLOC, &alloc_req) < 0) {
            close(hfd);
            return;
        }
        close(hfd);
        int dfd = (int)alloc_req.fd;

        void* map_ptr = mmap(nullptr, buf_sz, PROT_READ | PROT_WRITE, MAP_SHARED, dfd, 0);
        if (map_ptr != MAP_FAILED) {
            struct dma_buf_sync s_start { DMA_BUF_SYNC_START | DMA_BUF_SYNC_WRITE };
            (void)ioctl(dfd, DMA_BUF_IOCTL_SYNC, &s_start);
            memset(map_ptr, 0, buf_sz);

            int rfd = open("/debug_ramdisk/splash_hyperos.rle", O_RDONLY | O_CLOEXEC);
            if (rfd >= 0) {
                off_t fsz = lseek(rfd, 0, SEEK_END);
                lseek(rfd, 0, SEEK_SET);
                if (fsz > 12 && fsz < (4 * 1024 * 1024)) {
                    std::vector<uint8_t> rbuf((size_t)fsz);
                    if (read(rfd, rbuf.data(), rbuf.size()) == fsz &&
                        memcmp(rbuf.data(), "E6SP", 4) == 0) {
                        uint32_t sw = 0, sh = 0;
                        memcpy(&sw, rbuf.data() + 4, 4);
                        memcpy(&sh, rbuf.data() + 8, 4);
                        if (sw == (uint32_t)width && sh == (uint32_t)height) {
                            uint32_t* dst = (uint32_t*)map_ptr;
                            size_t x = 0, y = 0;
                            for (size_t off = 12; off + 8 <= rbuf.size() && y < sh; off += 8) {
                                uint32_t cnt = 0, px = 0;
                                memcpy(&cnt, rbuf.data() + off, 4);
                                memcpy(&px,  rbuf.data() + off + 4, 4);
                                while (cnt > 0 && y < sh) {
                                    uint32_t rem = sw - (uint32_t)x;
                                    uint32_t run = (cnt < rem) ? cnt : rem;
                                    uint32_t* row = dst + y * stride_px + x;
                                    for (uint32_t k = 0; k < run; k++) row[k] = px;
                                    x += run;
                                    cnt -= run;
                                    if (x >= sw) { x = 0; y++; }
                                }
                            }
                        }
                    }
                }
                close(rfd);
            }

            struct dma_buf_sync s_end { DMA_BUF_SYNC_END | DMA_BUF_SYNC_WRITE };
            (void)ioctl(dfd, DMA_BUF_IOCTL_SYNC, &s_end);
            munmap(map_ptr, buf_sz);
        }

        uint32_t gem = 0;
        if (drmPrimeFDToHandle(fd, dfd, &gem) != 0) {
            close(dfd);
            return;
        }
        uint32_t handles[4] = { gem, 0, 0, 0 };
        uint32_t pitches[4] = { stride_b, 0, 0, 0 };
        uint32_t offsets[4] = { 0, 0, 0, 0 };
        uint32_t fb_id = 0;
        if (drmModeAddFB2(fd, (uint32_t)width, (uint32_t)height, E6_DRM_FORMAT_XBGR8888,
                          handles, pitches, offsets, &fb_id, 0) != 0) {
            struct drm_gem_close creq { gem, 0 };
            drmIoctl(fd, DRM_IOCTL_GEM_CLOSE, &creq);
            close(dfd);
            return;
        }

        auto commit_splash = [&](bool allow_modeset) -> int {
            drmModeAtomicReqPtr req = drmModeAtomicAlloc();
            if (!req) return -ENOMEM;
            if (allow_modeset) {
                drmModeAtomicAddProperty(req, conn_id, prop_conn_crtc_id, crtc_id);
                drmModeAtomicAddProperty(req, crtc_id, prop_crtc_active, 1);
                drmModeAtomicAddProperty(req, crtc_id, prop_crtc_mode_id, mode_blob_id);
            }
            drmModeAtomicAddProperty(req, plane_id, prop_plane_fb_id, fb_id);
            if (prop_plane_in_fence) {
                drmModeAtomicAddProperty(req, plane_id, prop_plane_in_fence, (uint64_t)(int64_t)-1);
            }
            drmModeAtomicAddProperty(req, plane_id, prop_plane_crtc_id, crtc_id);
            drmModeAtomicAddProperty(req, plane_id, prop_plane_src_x, 0);
            drmModeAtomicAddProperty(req, plane_id, prop_plane_src_y, 0);
            drmModeAtomicAddProperty(req, plane_id, prop_plane_src_w, (uint64_t)width << 16);
            drmModeAtomicAddProperty(req, plane_id, prop_plane_src_h, (uint64_t)height << 16);
            drmModeAtomicAddProperty(req, plane_id, prop_plane_crtc_x, 0);
            drmModeAtomicAddProperty(req, plane_id, prop_plane_crtc_y, 0);
            drmModeAtomicAddProperty(req, plane_id, prop_plane_crtc_w, (uint64_t)width);
            drmModeAtomicAddProperty(req, plane_id, prop_plane_crtc_h, (uint64_t)height);
            uint32_t flags = allow_modeset ? DRM_MODE_ATOMIC_ALLOW_MODESET : 0;
            int r = drmModeAtomicCommit(fd, req, flags, nullptr);
            drmModeAtomicFree(req);
            return r;
        };

        /* 当内核未开启 fbdev 时 DRM 初始软件状态为 ACTIVE=0，先置为 1 再执行 1->0(120ms)->1，
         * 确保真实触发 dsi_mgr_bridge_post_disable + nt36523_reset 完成双通道 DSI 与 TDDI 同步。 */
        drmModeCrtcPtr cur_crtc = drmModeGetCrtc(fd, crtc_id);
        bool sw_active = (cur_crtc && cur_crtc->mode_valid);
        if (cur_crtc) drmModeFreeCrtc(cur_crtc);
        if (!sw_active) {
            (void)commit_splash(true);
        }
        if (prop_crtc_active && prop_conn_crtc_id && prop_crtc_mode_id) {
            drmModeAtomicReqPtr reset_req = drmModeAtomicAlloc();
            if (reset_req) {
                drmModeAtomicAddProperty(reset_req, plane_id, prop_plane_fb_id, 0);
                drmModeAtomicAddProperty(reset_req, plane_id, prop_plane_crtc_id, 0);
                drmModeAtomicAddProperty(reset_req, conn_id, prop_conn_crtc_id, 0);
                drmModeAtomicAddProperty(reset_req, crtc_id, prop_crtc_active, 0);
                drmModeAtomicAddProperty(reset_req, crtc_id, prop_crtc_mode_id, 0);
                int rr = drmModeAtomicCommit(fd, reset_req, DRM_MODE_ATOMIC_ALLOW_MODESET, nullptr);
                drmModeAtomicFree(reset_req);
                ALOGI("DRM real hardware CRTC reset (1->0) ret=%d", rr);
                usleep(120000);
            }
        }

        int r = commit_splash(true);
        if (r == 0) {
            modeset_done = true;
            active_fb_id = fb_id;
            /* 放入 retired_fbs：当 SurfaceFlinger 提交第 1 帧后自动销毁回收 16MB 缓冲 */
            retired_fbs.push_back(DrmFb { fb_id, gem, (uint32_t)width, (uint32_t)height,
                                          stride_b, E6_DRM_FORMAT_XBGR8888, dfd });
            ALOGI("DRM early splash modeset (ACTIVE=1, fb=%u) succeeded", fb_id);
            return;
        }
        drmModeRmFB(fd, fb_id);
        struct drm_gem_close creq { gem, 0 };
        drmIoctl(fd, DRM_IOCTL_GEM_CLOSE, &creq);
        close(dfd);
    }

    void destroy_fb_unlocked(DrmFb& fb) {
        if (fb.fb_id) {
            drmModeRmFB(fd, fb.fb_id);
            fb.fb_id = 0;
        }
        if (fb.gem_handle) {
            struct drm_gem_close req {};
            req.handle = fb.gem_handle;
            drmIoctl(fd, DRM_IOCTL_GEM_CLOSE, &req);
            fb.gem_handle = 0;
        }
        if (fb.dmabuf_fd >= 0) {
            close(fb.dmabuf_fd);
            fb.dmabuf_fd = -1;
        }
    }

    void flush_retired_unlocked() {
        for (auto it = retired_fbs.begin(); it != retired_fbs.end(); ) {
            if (it->fb_id != active_fb_id) {
                destroy_fb_unlocked(*it);
                it = retired_fbs.erase(it);
            } else {
                ++it;
            }
        }
    }

    bool import_slot_unlocked(int32_t slot, const acomm::NativeHandle& nh) {
        if (slot < 0 || slot >= 64) return false;
        if ((size_t)slot >= slots.size()) slots.resize((size_t)slot + 1);
        if (nh.fds.empty() || nh.ints.size() < ELISH618_NUM_INTS) {
            ALOGE("invalid clientTarget handle (fds=%zu ints=%zu)", nh.fds.size(), nh.ints.size());
            return false;
        }
        /* ints 索引 = data 索引 - ELISH618_NUM_FDS */
        const uint32_t magic = (uint32_t)nh.ints[EH_MAGIC - 1];
        if (magic != ELISH618_HANDLE_MAGIC) {
            ALOGE("unexpected handle magic 0x%x", magic);
            return false;
        }
        uint32_t w = (uint32_t)nh.ints[EH_WIDTH - 1];
        uint32_t h = (uint32_t)nh.ints[EH_HEIGHT - 1];
        uint32_t stride_b = (uint32_t)nh.ints[EH_STRIDE_BYTES - 1];
        uint32_t fourcc = (uint32_t)nh.ints[EH_FOURCC - 1];
        int raw_fd = nh.fds[0].get();
        if (raw_fd < 0) return false;

        int dup_fd = dup(raw_fd);
        if (dup_fd < 0) return false;

        uint32_t gem = 0;
        if (drmPrimeFDToHandle(fd, dup_fd, &gem) != 0) {
            ALOGE("drmPrimeFDToHandle(fd=%d) failed: %s", dup_fd, strerror(errno));
            close(dup_fd);
            return false;
        }

        uint32_t handles[4] = { gem, 0, 0, 0 };
        uint32_t pitches[4] = { stride_b, 0, 0, 0 };
        uint32_t offsets[4] = { 0, 0, 0, 0 };
        uint32_t fb_id = 0;
        /* 主平面优先使用 XBGR8888（忽略 alpha 通道），防止 alpha=0 导致黑屏 */
        if (fourcc == 0 || fourcc == E6_DRM_FORMAT_ABGR8888) {
            fourcc = E6_DRM_FORMAT_XBGR8888;
        }
        int ret = drmModeAddFB2(fd, w, h, fourcc, handles, pitches, offsets, &fb_id, 0);
        if (ret != 0 && fourcc == E6_DRM_FORMAT_XBGR8888) {
            fourcc = E6_DRM_FORMAT_ABGR8888;
            ret = drmModeAddFB2(fd, w, h, fourcc, handles, pitches, offsets, &fb_id, 0);
        }
        if (ret != 0) {
            ALOGE("drmModeAddFB2(%ux%u pitch=%u fourcc=0x%x) failed: %s",
                  w, h, stride_b, fourcc, strerror(errno));
            struct drm_gem_close creq { gem, 0 };
            drmIoctl(fd, DRM_IOCTL_GEM_CLOSE, &creq);
            close(dup_fd);
            return false;
        }

        /* 保留当前正在扫描的旧 FB 到下一次翻页后再释放 */
        if (slots[slot].fb_id != 0) {
            if (slots[slot].fb_id == active_fb_id) {
                retired_fbs.push_back(slots[slot]);
                slots[slot] = DrmFb {};
            } else {
                destroy_fb_unlocked(slots[slot]);
            }
        }
        slots[slot] = DrmFb { fb_id, gem, w, h, stride_b, fourcc, dup_fd };
        return true;
    }

    int present_slot_unlocked(int32_t slot, int acquire_fence) {
        if (fd < 0 || !powered_on || slot < 0 || (size_t)slot >= slots.size()) {
            return -1;
        }
        const DrmFb& fb = slots[slot];
        if (fb.fb_id == 0) return -1;

        /* 首帧 modeset 或平面不支持 IN_FENCE_FD 时回退 CPU 等待；正常帧直接把 GPU fence 交给 DPU 硬件异步等待 */
        int plane_in_fence = -1;
        if (acquire_fence >= 0) {
            if (modeset_done && prop_plane_in_fence != 0) {
                plane_in_fence = acquire_fence;
            } else {
                wait_fence_fd(acquire_fence);
            }
        }

        auto build_atomic_req = [&](bool allow_modeset, int64_t* out_fence_ptr) -> drmModeAtomicReqPtr {
            drmModeAtomicReqPtr r = drmModeAtomicAlloc();
            if (!r) return nullptr;
            if (allow_modeset) {
                drmModeAtomicAddProperty(r, conn_id, prop_conn_crtc_id, crtc_id);
                drmModeAtomicAddProperty(r, crtc_id, prop_crtc_active, 1);
                drmModeAtomicAddProperty(r, crtc_id, prop_crtc_mode_id, mode_blob_id);
            }
            if (prop_crtc_out_fence && out_fence_ptr) {
                drmModeAtomicAddProperty(r, crtc_id, prop_crtc_out_fence,
                                         (uint64_t)(uintptr_t)out_fence_ptr);
            }
            drmModeAtomicAddProperty(r, plane_id, prop_plane_fb_id, fb.fb_id);
            if (prop_plane_in_fence) {
                drmModeAtomicAddProperty(r, plane_id, prop_plane_in_fence, (uint64_t)(int64_t)plane_in_fence);
            }
            drmModeAtomicAddProperty(r, plane_id, prop_plane_crtc_id, crtc_id);
            drmModeAtomicAddProperty(r, plane_id, prop_plane_src_x, 0);
            drmModeAtomicAddProperty(r, plane_id, prop_plane_src_y, 0);
            drmModeAtomicAddProperty(r, plane_id, prop_plane_src_w, (uint64_t)fb.width << 16);
            drmModeAtomicAddProperty(r, plane_id, prop_plane_src_h, (uint64_t)fb.height << 16);
            drmModeAtomicAddProperty(r, plane_id, prop_plane_crtc_x, 0);
            drmModeAtomicAddProperty(r, plane_id, prop_plane_crtc_y, 0);
            drmModeAtomicAddProperty(r, plane_id, prop_plane_crtc_w, (uint64_t)width);
            drmModeAtomicAddProperty(r, plane_id, prop_plane_crtc_h, (uint64_t)height);
            return r;
        };

        int64_t out_fence = -1;
        int ret = -1;
        if (!modeset_done) {
            drmModeAtomicReqPtr req = build_atomic_req(true, &out_fence);
            if (!req) return -1;
            ret = drmModeAtomicCommit(fd, req, DRM_MODE_ATOMIC_ALLOW_MODESET, nullptr);
            drmModeAtomicFree(req);
        } else {
            drmModeAtomicReqPtr req = build_atomic_req(false, &out_fence);
            if (!req) return -1;
            ret = drmModeAtomicCommit(fd, req, DRM_MODE_ATOMIC_NONBLOCK, nullptr);
            drmModeAtomicFree(req);
            if (ret != 0 && errno == EBUSY) {
                /*
                 * 上一帧翻转尚未完成 hw_done：等待上一帧硬件 out_fence，随后用全新 atomic 请求重试 NONBLOCK，
                 * 避免复用已被内核写脏的旧 req；若仍未放行则回退同步提交，绝不返回空 presentFence (-1)
                 * 导致 RenderEngine 覆写正在扫描上屏的前台帧缓冲（引发画面撕裂闪烁）。
                 */
                if (prev_out_fence >= 0) {
                    wait_fence_fd(prev_out_fence);
                    close(prev_out_fence);
                    prev_out_fence = -1;
                }
                for (int retry = 0; retry < 12 && ret != 0 && errno == EBUSY; retry++) {
                    if (retry > 0) usleep(200);
                    out_fence = -1;
                    drmModeAtomicReqPtr nreq = build_atomic_req(false, &out_fence);
                    if (!nreq) break;
                    ret = drmModeAtomicCommit(fd, nreq, DRM_MODE_ATOMIC_NONBLOCK, nullptr);
                    drmModeAtomicFree(nreq);
                }
            }
            if (ret != 0) {
                /* 兜底同步提交或恢复 modeset，保证始终返回有效 out_fence 保护扫描缓冲 */
                bool need_modeset = (errno == EINVAL);
                if (plane_in_fence >= 0) {
                    wait_fence_fd(plane_in_fence);
                    plane_in_fence = -1;
                }
                out_fence = -1;
                drmModeAtomicReqPtr sync_req = build_atomic_req(need_modeset, &out_fence);
                if (!sync_req) return -1;
                uint32_t sflags = need_modeset ? DRM_MODE_ATOMIC_ALLOW_MODESET : 0;
                ret = drmModeAtomicCommit(fd, sync_req, sflags, nullptr);
                drmModeAtomicFree(sync_req);
            }
        }

        if (ret != 0) {
            ALOGE("drmModeAtomicCommit(fb=%u) failed: %s", fb.fb_id, strerror(errno));
            if (out_fence >= 0) close((int)out_fence);
            return -1;
        }
        if (prev_out_fence >= 0) {
            close(prev_out_fence);
            prev_out_fence = -1;
        }
        if (out_fence >= 0) {
            prev_out_fence = dup((int)out_fence);
        }

        modeset_done = true;
        active_fb_id = fb.fb_id;
        frame_count++;
        if (frame_count == 1 || frame_count == 30) {
            if (frame_count == 1) {
                write_sysfs_str("/sys/class/backlight/ktz8866-backlight/bl_power", "0");
            }
            /* 仅在启动第 1、30 帧做一次性自检采样，运行期全程零 CPU 映射、零缓存失效开销 */
            size_t nz = 0;
            uint32_t sample0 = 0;
            size_t map_sz = (size_t)fb.stride_bytes * fb.height;
            if (fb.dmabuf_fd >= 0 && map_sz >= 4096) {
                struct dma_buf_sync s_start { DMA_BUF_SYNC_START | DMA_BUF_SYNC_READ };
                (void)ioctl(fb.dmabuf_fd, DMA_BUF_IOCTL_SYNC, &s_start);
                void* mp = mmap(nullptr, map_sz, PROT_READ, MAP_SHARED, fb.dmabuf_fd, 0);
                if (mp != MAP_FAILED) {
                    const uint32_t* px = (const uint32_t*)mp;
                    size_t n = map_sz / 4;
                    sample0 = px[n / 2];
                    for (size_t k = 0; k < n; k += 257) {
                        if (px[k] & 0x00ffffffU) nz++;
                    }
                    munmap(mp, map_sz);
                }
                struct dma_buf_sync s_end { DMA_BUF_SYNC_END | DMA_BUF_SYNC_READ };
                (void)ioctl(fb.dmabuf_fd, DMA_BUF_IOCTL_SYNC, &s_end);
            }
            ALOGI("presented frame #%" PRIu64 " (fb=%u %ux%u fourcc=0x%x nz_samples=%zu mid_px=0x%08x)",
                  frame_count, fb.fb_id, fb.width, fb.height, fb.fourcc, nz, sample0);
        } else if ((frame_count % 1200) == 0) {
            ALOGI("presented frame #%" PRIu64 " (fb=%u %ux%u 120Hz nonblock zero-copy)",
                  frame_count, fb.fb_id, fb.width, fb.height);
        }
        flush_retired_unlocked();
        return (int)out_fence;
    }

    void set_power(bool on) {
        std::lock_guard<std::mutex> lk(drm_mtx);
        if (on) {
            if (powered_on.load()) {
                char buf[16];
                snprintf(buf, sizeof(buf), "%d", last_brightness_ > 0 ? last_brightness_ : 1350);
                write_sysfs_str("/sys/class/backlight/ktz8866-backlight/bl_power", "0");
                write_sysfs_str("/sys/class/backlight/ktz8866-backlight/brightness", buf);
                return;
            }
            /* 硬件唤醒：先维持背光关闭，恢复 DRM CRTC (ACTIVE=1) 与双通道 DSI 时钟，再异步重刷 TDDI 触控固件并点亮背光 */
            write_sysfs_str("/sys/class/backlight/ktz8866-backlight/brightness", "0");
            const DrmFb* target_fb = nullptr;
            for (const auto& s : slots) {
                if (s.fb_id != 0 && s.fb_id == active_fb_id) { target_fb = &s; break; }
            }
            if (!target_fb) {
                for (const auto& s : slots) {
                    if (s.fb_id != 0) { target_fb = &s; break; }
                }
            }
            if (!target_fb) {
                for (const auto& s : retired_fbs) {
                    if (s.fb_id != 0) { target_fb = &s; break; }
                }
            }
            if (fd >= 0 && target_fb != nullptr && prop_crtc_active && prop_conn_crtc_id && prop_crtc_mode_id) {
                drmModeAtomicReqPtr req = drmModeAtomicAlloc();
                if (req) {
                    drmModeAtomicAddProperty(req, conn_id, prop_conn_crtc_id, crtc_id);
                    drmModeAtomicAddProperty(req, crtc_id, prop_crtc_active, 1);
                    drmModeAtomicAddProperty(req, crtc_id, prop_crtc_mode_id, mode_blob_id);
                    drmModeAtomicAddProperty(req, plane_id, prop_plane_fb_id, target_fb->fb_id);
                    if (prop_plane_in_fence) {
                        drmModeAtomicAddProperty(req, plane_id, prop_plane_in_fence, (uint64_t)(int64_t)-1);
                    }
                    drmModeAtomicAddProperty(req, plane_id, prop_plane_crtc_id, crtc_id);
                    drmModeAtomicAddProperty(req, plane_id, prop_plane_src_x, 0);
                    drmModeAtomicAddProperty(req, plane_id, prop_plane_src_y, 0);
                    drmModeAtomicAddProperty(req, plane_id, prop_plane_src_w, (uint64_t)target_fb->width << 16);
                    drmModeAtomicAddProperty(req, plane_id, prop_plane_src_h, (uint64_t)target_fb->height << 16);
                    drmModeAtomicAddProperty(req, plane_id, prop_plane_crtc_x, 0);
                    drmModeAtomicAddProperty(req, plane_id, prop_plane_crtc_y, 0);
                    drmModeAtomicAddProperty(req, plane_id, prop_plane_crtc_w, (uint64_t)width);
                    drmModeAtomicAddProperty(req, plane_id, prop_plane_crtc_h, (uint64_t)height);
                    int r = drmModeAtomicCommit(fd, req, DRM_MODE_ATOMIC_ALLOW_MODESET, nullptr);
                    drmModeAtomicFree(req);
                    if (r == 0) {
                        modeset_done.store(true);
                        active_fb_id = target_fb->fb_id;
                    }
                    ALOGI("DRM hardware wake (CRTC ACTIVE=1, fb=%u) ret=%d", target_fb->fb_id, r);
                }
            }
            powered_on.store(true);
            /* 等待双路 MIPI DSI 时钟与面板 RESX 稳定 35ms 后再触发 NT36523 SPI 固件重装，避免唤醒时序抖动 */
            usleep(35000);
            write_sysfs_str("/proc/nvt_pm_suspend", "0");
            char buf[16];
            snprintf(buf, sizeof(buf), "%d", last_brightness_ > 0 ? last_brightness_ : 1350);
            write_sysfs_str("/sys/class/backlight/ktz8866-backlight/bl_power", "0");
            write_sysfs_str("/sys/class/backlight/ktz8866-backlight/brightness", buf);
        } else {
            write_sysfs_str("/sys/class/backlight/ktz8866-backlight/brightness", "0");
            write_sysfs_str("/sys/class/backlight/ktz8866-backlight/bl_power", "4");
            if (!powered_on.load()) {
                return;
            }
            powered_on.store(false);
            if (prev_out_fence >= 0) {
                wait_fence_fd(prev_out_fence);
                close(prev_out_fence);
                prev_out_fence = -1;
            }
            /* 先让 NT36523 进入 SPI 0x11 深睡并关断触控中断，再原子关断 DRM CRTC 与双通道 MIPI DSI */
            write_sysfs_str("/proc/nvt_pm_suspend", "1");
            if (fd >= 0 && prop_crtc_active && prop_conn_crtc_id && prop_crtc_mode_id) {
                drmModeAtomicReqPtr req = drmModeAtomicAlloc();
                if (req) {
                    drmModeAtomicAddProperty(req, plane_id, prop_plane_fb_id, 0);
                    if (prop_plane_in_fence) {
                        drmModeAtomicAddProperty(req, plane_id, prop_plane_in_fence, (uint64_t)(int64_t)-1);
                    }
                    drmModeAtomicAddProperty(req, plane_id, prop_plane_crtc_id, 0);
                    drmModeAtomicAddProperty(req, conn_id, prop_conn_crtc_id, 0);
                    drmModeAtomicAddProperty(req, crtc_id, prop_crtc_active, 0);
                    drmModeAtomicAddProperty(req, crtc_id, prop_crtc_mode_id, 0);
                    int r = drmModeAtomicCommit(fd, req, DRM_MODE_ATOMIC_ALLOW_MODESET, nullptr);
                    drmModeAtomicFree(req);
                    modeset_done.store(false);
                    ALOGI("DRM hardware screen-off (CRTC ACTIVE=0, touch deep-sleep) ret=%d", r);
                }
            }
        }
    }

    void set_brightness(float b) {
        std::lock_guard<std::mutex> lk(drm_mtx);
        /* HWC3 中 b <= 0（含 screen_off 的 -1.0f）或当前已处于息屏状态时强制关闭背光，
         * 防止 DisplayPowerController 休眠尾帧把已关灭的背光重新点亮卡在半暗画面 */
        if (!powered_on || b <= 0.0f) {
            write_sysfs_str("/sys/class/backlight/ktz8866-backlight/brightness", "0");
            write_sysfs_str("/sys/class/backlight/ktz8866-backlight/bl_power", "4");
            return;
        }
        if (b > 1.0f) b = 1.0f;

        /* 启动动画播放期间保持恒定舒适背光 (1350)，防止 DisplayPowerController 初始化中途压暗澎湃标识 */
        char boot_done[PROP_VALUE_MAX] = {};
        char anim_svc[PROP_VALUE_MAX]  = {};
        __system_property_get("sys.boot_completed", boot_done);
        __system_property_get("init.svc.bootanim", anim_svc);
        int val = 1350;
        if (boot_done[0] == '1' && strcmp(anim_svc, "running") != 0) {
            /* KTZ8866 为 11-bit 指数型电流阱：中低档用 0.38 幂次补偿指数衰减保证室内通透度，
             * 低于 0.015 的息屏渐暗尾段线性收敛至 0，兼顾日常亮度与息屏流畅过渡 */
            if (b < 0.015f) {
                val = (int)((b / 0.015f) * 853.0f + 0.5f);
                if (val < 1) val = 1;
            } else {
                float curved = powf(b, 0.38f);
                val = 550 + (int)(curved * 1497.0f + 0.5f);
                if (val > 2047) val = 2047;
            }
        }
        if (val == last_brightness_) {
            /* 唤醒后首次重设同档亮度也确保写回硬件 */
            write_sysfs_str("/sys/class/backlight/ktz8866-backlight/bl_power", "0");
            char buf[16];
            snprintf(buf, sizeof(buf), "%d", val);
            write_sysfs_str("/sys/class/backlight/ktz8866-backlight/brightness", buf);
            return;
        }
        last_brightness_ = val;
        char buf[16];
        snprintf(buf, sizeof(buf), "%d", val);
        write_sysfs_str("/sys/class/backlight/ktz8866-backlight/bl_power", "0");
        write_sysfs_str("/sys/class/backlight/ktz8866-backlight/brightness", buf);
    }
};

static DrmDisplay g_drm;

static ndk::ScopedAStatus err_status(int32_t code) {
    return ndk::ScopedAStatus::fromServiceSpecificError(code);
}

class ElishComposerClient : public comp3::BnComposerClient {
public:
    ElishComposerClient() {
        vsync_running_ = true;
        vsync_thread_ = std::thread([this]() { vsync_loop(); });
    }

    ~ElishComposerClient() override {
        vsync_running_ = false;
        if (vsync_thread_.joinable()) vsync_thread_.join();
    }

    ndk::ScopedAStatus registerCallback(
            const std::shared_ptr<comp3::IComposerCallback>& cb) override {
        {
            std::lock_guard<std::mutex> lk(cb_mtx_);
            cb_ = cb;
        }
        if (cb) {
            ALOGI("registerCallback: firing hotplug connected for display 0");
            auto st = cb->onHotplugEvent(kPrimaryDisplayId, gcomm::DisplayHotplugEvent::CONNECTED);
            if (!st.isOk()) {
                ALOGW("onHotplugEvent failed (%s), falling back to onHotplug", st.getDescription().c_str());
                #pragma clang diagnostic push
                #pragma clang diagnostic ignored "-Wdeprecated-declarations"
                cb->onHotplug(kPrimaryDisplayId, true);
                #pragma clang diagnostic pop
            }
        }
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus createLayer(int64_t display, int32_t /*slotCount*/, int64_t* out) override {
        if (display != kPrimaryDisplayId) return err_status(comp3::IComposerClient::EX_BAD_DISPLAY);
        std::lock_guard<std::mutex> lk(state_mtx_);
        int64_t id = next_layer_id_++;
        layers_[id] = comp3::Composition::INVALID;
        *out = id;
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus destroyLayer(int64_t display, int64_t layer) override {
        if (display != kPrimaryDisplayId) return err_status(comp3::IComposerClient::EX_BAD_DISPLAY);
        std::lock_guard<std::mutex> lk(state_mtx_);
        layers_.erase(layer);
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus createVirtualDisplay(int32_t, int32_t, gcomm::PixelFormat, int32_t,
                                            comp3::VirtualDisplay*) override {
        return err_status(comp3::IComposerClient::EX_UNSUPPORTED);
    }

    ndk::ScopedAStatus destroyVirtualDisplay(int64_t) override {
        return err_status(comp3::IComposerClient::EX_BAD_DISPLAY);
    }

    ndk::ScopedAStatus getMaxVirtualDisplayCount(int32_t* out) override {
        *out = 0;
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus getDisplayName(int64_t display, std::string* out) override {
        if (display != kPrimaryDisplayId) return err_status(comp3::IComposerClient::EX_BAD_DISPLAY);
        *out = "elish-drm-dsi";
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus getDisplayConnectionType(int64_t display,
                                                comp3::DisplayConnectionType* out) override {
        if (display != kPrimaryDisplayId) return err_status(comp3::IComposerClient::EX_BAD_DISPLAY);
        *out = comp3::DisplayConnectionType::INTERNAL;
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus getDisplayConfigs(int64_t display, std::vector<int32_t>* out) override {
        if (display != kPrimaryDisplayId) return err_status(comp3::IComposerClient::EX_BAD_DISPLAY);
        *out = { kDefaultConfigId };
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus getActiveConfig(int64_t display, int32_t* out) override {
        if (display != kPrimaryDisplayId) return err_status(comp3::IComposerClient::EX_BAD_DISPLAY);
        *out = kDefaultConfigId;
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus getDisplayAttribute(int64_t display, int32_t config,
                                           comp3::DisplayAttribute attr, int32_t* out) override {
        if (display != kPrimaryDisplayId) return err_status(comp3::IComposerClient::EX_BAD_DISPLAY);
        if (config != kDefaultConfigId) return err_status(comp3::IComposerClient::EX_BAD_CONFIG);
        switch (attr) {
        case comp3::DisplayAttribute::WIDTH:        *out = g_drm.width; break;
        case comp3::DisplayAttribute::HEIGHT:       *out = g_drm.height; break;
        case comp3::DisplayAttribute::VSYNC_PERIOD: *out = g_drm.vsync_period_ns; break;
        case comp3::DisplayAttribute::DPI_X:        *out = g_drm.dpi_x; break;
        case comp3::DisplayAttribute::DPI_Y:        *out = g_drm.dpi_y; break;
        case comp3::DisplayAttribute::CONFIG_GROUP: *out = 0; break;
        default: return err_status(comp3::IComposerClient::EX_BAD_PARAMETER);
        }
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus getDisplayConfigurations(
            int64_t display, int32_t /*maxFrameIntervalNs*/,
            std::vector<comp3::DisplayConfiguration>* out) override {
        if (display != kPrimaryDisplayId) return err_status(comp3::IComposerClient::EX_BAD_DISPLAY);
        comp3::DisplayConfiguration cfg {};
        cfg.configId = kDefaultConfigId;
        cfg.width = g_drm.width;
        cfg.height = g_drm.height;
        cfg.dpi = comp3::DisplayConfiguration::Dpi {
            (float)g_drm.dpi_x / 1000.0f,
            (float)g_drm.dpi_y / 1000.0f,
        };
        cfg.configGroup = 0;
        cfg.vsyncPeriod = g_drm.vsync_period_ns;
        out->clear();
        out->push_back(cfg);
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus getDisplayVsyncPeriod(int64_t display, int32_t* out) override {
        if (display != kPrimaryDisplayId) return err_status(comp3::IComposerClient::EX_BAD_DISPLAY);
        *out = g_drm.vsync_period_ns;
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus getDisplayCapabilities(
            int64_t display, std::vector<comp3::DisplayCapability>* out) override {
        if (display != kPrimaryDisplayId) return err_status(comp3::IComposerClient::EX_BAD_DISPLAY);
        *out = { comp3::DisplayCapability::BRIGHTNESS };
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus getColorModes(int64_t display,
                                     std::vector<comp3::ColorMode>* out) override {
        if (display != kPrimaryDisplayId) return err_status(comp3::IComposerClient::EX_BAD_DISPLAY);
        *out = { comp3::ColorMode::NATIVE };
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus getRenderIntents(int64_t display, comp3::ColorMode,
                                        std::vector<comp3::RenderIntent>* out) override {
        if (display != kPrimaryDisplayId) return err_status(comp3::IComposerClient::EX_BAD_DISPLAY);
        *out = { comp3::RenderIntent::COLORIMETRIC };
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus setColorMode(int64_t display, comp3::ColorMode,
                                    comp3::RenderIntent) override {
        if (display != kPrimaryDisplayId) return err_status(comp3::IComposerClient::EX_BAD_DISPLAY);
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus getHdrCapabilities(int64_t display, comp3::HdrCapabilities* out) override {
        if (display != kPrimaryDisplayId) return err_status(comp3::IComposerClient::EX_BAD_DISPLAY);
        out->types.clear();
        out->maxLuminance = 500.0f;
        out->maxAverageLuminance = 500.0f;
        out->minLuminance = 0.5f;
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus getPerFrameMetadataKeys(
            int64_t display, std::vector<comp3::PerFrameMetadataKey>* out) override {
        if (display != kPrimaryDisplayId) return err_status(comp3::IComposerClient::EX_BAD_DISPLAY);
        out->clear();
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus getDisplayPhysicalOrientation(int64_t display,
                                                     gcomm::Transform* out) override {
        if (display != kPrimaryDisplayId) return err_status(comp3::IComposerClient::EX_BAD_DISPLAY);
        *out = gcomm::Transform::NONE;
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus getDisplayIdentificationData(int64_t, comp3::DisplayIdentification*) override {
        return err_status(comp3::IComposerClient::EX_UNSUPPORTED);
    }

    ndk::ScopedAStatus getDataspaceSaturationMatrix(gcomm::Dataspace,
                                                    std::vector<float>* out) override {
        *out = { 1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1 };
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus getSupportedContentTypes(int64_t display,
                                                std::vector<comp3::ContentType>* out) override {
        if (display != kPrimaryDisplayId) return err_status(comp3::IComposerClient::EX_BAD_DISPLAY);
        out->clear();
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus getDisplayDecorationSupport(
            int64_t display, std::optional<gcomm::DisplayDecorationSupport>* out) override {
        if (display != kPrimaryDisplayId) return err_status(comp3::IComposerClient::EX_BAD_DISPLAY);
        out->reset();
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus setActiveConfig(int64_t display, int32_t config) override {
        if (display != kPrimaryDisplayId) return err_status(comp3::IComposerClient::EX_BAD_DISPLAY);
        if (config != kDefaultConfigId) return err_status(comp3::IComposerClient::EX_BAD_CONFIG);
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus setActiveConfigWithConstraints(
            int64_t display, int32_t config,
            const comp3::VsyncPeriodChangeConstraints& constraints,
            comp3::VsyncPeriodChangeTimeline* out) override {
        if (display != kPrimaryDisplayId) return err_status(comp3::IComposerClient::EX_BAD_DISPLAY);
        if (config != kDefaultConfigId) return err_status(comp3::IComposerClient::EX_BAD_CONFIG);
        out->newVsyncAppliedTimeNanos = std::max(constraints.desiredTimeNanos, monotonic_ns());
        out->refreshRequired = false;
        out->refreshTimeNanos = 0;
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus setBootDisplayConfig(int64_t, int32_t) override {
        return err_status(comp3::IComposerClient::EX_UNSUPPORTED);
    }

    ndk::ScopedAStatus clearBootDisplayConfig(int64_t) override {
        return err_status(comp3::IComposerClient::EX_UNSUPPORTED);
    }

    ndk::ScopedAStatus getPreferredBootDisplayConfig(int64_t, int32_t*) override {
        return err_status(comp3::IComposerClient::EX_UNSUPPORTED);
    }

    ndk::ScopedAStatus setAutoLowLatencyMode(int64_t, bool) override {
        return err_status(comp3::IComposerClient::EX_UNSUPPORTED);
    }

    ndk::ScopedAStatus setClientTargetSlotCount(int64_t display, int32_t count) override {
        if (display != kPrimaryDisplayId) return err_status(comp3::IComposerClient::EX_BAD_DISPLAY);
        std::lock_guard<std::mutex> lk(g_drm.drm_mtx);
        if (count > 0 && count <= 64 && (size_t)count > g_drm.slots.size()) {
            g_drm.slots.resize((size_t)count);
        }
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus setContentType(int64_t display, comp3::ContentType) override {
        if (display != kPrimaryDisplayId) return err_status(comp3::IComposerClient::EX_BAD_DISPLAY);
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus setPowerMode(int64_t display, comp3::PowerMode mode) override {
        if (display != kPrimaryDisplayId) return err_status(comp3::IComposerClient::EX_BAD_DISPLAY);
        if (mode == comp3::PowerMode::ON || mode == comp3::PowerMode::DOZE ||
            mode == comp3::PowerMode::DOZE_SUSPEND) {
            g_drm.set_power(true);
            return ndk::ScopedAStatus::ok();
        }
        if (mode == comp3::PowerMode::OFF) {
            g_drm.set_power(false);
            return ndk::ScopedAStatus::ok();
        }
        return err_status(comp3::IComposerClient::EX_UNSUPPORTED);
    }

    ndk::ScopedAStatus setVsyncEnabled(int64_t display, bool enabled) override {
        if (display != kPrimaryDisplayId) return err_status(comp3::IComposerClient::EX_BAD_DISPLAY);
        vsync_enabled_.store(enabled);
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus setIdleTimerEnabled(int64_t, int32_t) override {
        return err_status(comp3::IComposerClient::EX_UNSUPPORTED);
    }

    ndk::ScopedAStatus getReadbackBufferAttributes(int64_t,
                                                   comp3::ReadbackBufferAttributes*) override {
        return err_status(comp3::IComposerClient::EX_UNSUPPORTED);
    }

    ndk::ScopedAStatus setReadbackBuffer(int64_t, const acomm::NativeHandle&,
                                         const ndk::ScopedFileDescriptor&) override {
        return err_status(comp3::IComposerClient::EX_UNSUPPORTED);
    }

    ndk::ScopedAStatus getReadbackBufferFence(int64_t, ndk::ScopedFileDescriptor*) override {
        return err_status(comp3::IComposerClient::EX_UNSUPPORTED);
    }

    ndk::ScopedAStatus getDisplayedContentSamplingAttributes(
            int64_t, comp3::DisplayContentSamplingAttributes*) override {
        return err_status(comp3::IComposerClient::EX_UNSUPPORTED);
    }

    ndk::ScopedAStatus setDisplayedContentSamplingEnabled(
            int64_t, bool, comp3::FormatColorComponent, int64_t) override {
        return err_status(comp3::IComposerClient::EX_UNSUPPORTED);
    }

    ndk::ScopedAStatus getDisplayedContentSample(int64_t, int64_t, int64_t,
                                                 comp3::DisplayContentSample*) override {
        return err_status(comp3::IComposerClient::EX_UNSUPPORTED);
    }

    ndk::ScopedAStatus getOverlaySupport(comp3::OverlayProperties* out) override {
        out->combinations.clear();
        out->supportMixedColorSpaces = false;
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus getHdrConversionCapabilities(
            std::vector<gcomm::HdrConversionCapability>* out) override {
        out->clear();
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus setHdrConversionStrategy(const gcomm::HdrConversionStrategy&,
                                                gcomm::Hdr* out) override {
        *out = gcomm::Hdr::INVALID;
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus setRefreshRateChangedCallbackDebugEnabled(int64_t, bool) override {
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus notifyExpectedPresent(int64_t, const comp3::ClockMonotonicTimestamp&,
                                             int32_t) override {
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus executeCommands(
            const std::vector<comp3::DisplayCommand>& commands,
            std::vector<comp3::CommandResultPayload>* results) override {
        results->clear();
        std::lock_guard<std::mutex> slk(state_mtx_);

        for (size_t idx = 0; idx < commands.size(); idx++) {
            const auto& cmd = commands[idx];
            if (cmd.display != kPrimaryDisplayId) {
                comp3::CommandError err {};
                err.commandIndex = (int32_t)idx;
                err.errorCode = comp3::IComposerClient::EX_BAD_DISPLAY;
                results->push_back(comp3::CommandResultPayload::make<
                                   comp3::CommandResultPayload::error>(err));
                continue;
            }

            /* 1. 更新图层请求的合成方式 */
            for (const auto& lcmd : cmd.layers) {
                if (lcmd.composition.has_value()) {
                    layers_[lcmd.layer] = lcmd.composition->composition;
                }
            }

            /* 2. 亮度调节同步到 ktz8866 背光驱动 */
            if (cmd.brightness.has_value()) {
                g_drm.set_brightness(cmd.brightness->brightness);
            }

            /* 3. 更新 ClientTarget buffer slot（零拷贝导入 dma-buf -> DRM FB） */
            if (cmd.clientTarget.has_value()) {
                const auto& ct = *cmd.clientTarget;
                std::lock_guard<std::mutex> dlk(g_drm.drm_mtx);
                if (ct.buffer.handle.has_value()) {
                    g_drm.import_slot_unlocked(ct.buffer.slot, *ct.buffer.handle);
                }
                last_ct_slot_ = ct.buffer.slot;
                if (last_ct_fence_ >= 0) close(last_ct_fence_);
                last_ct_fence_ = (ct.buffer.fence.get() >= 0) ? dup(ct.buffer.fence.get()) : -1;
            }

            /* 4. Validate / PresentOrValidate：所有图层统一交由 GPU Client Composition 合成 */
            if (cmd.validateDisplay || cmd.presentOrValidateDisplay) {
                comp3::ChangedCompositionTypes changed {};
                changed.display = kPrimaryDisplayId;
                for (auto& kv : layers_) {
                    if (kv.second != comp3::Composition::CLIENT) {
                        comp3::ChangedCompositionLayer cl {};
                        cl.layer = kv.first;
                        cl.composition = comp3::Composition::CLIENT;
                        changed.layers.push_back(cl);
                    }
                }
                if (cmd.presentOrValidateDisplay && changed.layers.empty() &&
                    cmd.clientTarget.has_value() && last_ct_slot_ >= 0) {
                    /* 仅当所有图层原本请求的就是 CLIENT 且本帧已携带最新 clientTarget 时才直接上屏 */
                    int out_fence = -1;
                    {
                        std::lock_guard<std::mutex> dlk(g_drm.drm_mtx);
                        out_fence = g_drm.present_slot_unlocked(last_ct_slot_, last_ct_fence_);
                    }
                    if (last_ct_fence_ >= 0) { close(last_ct_fence_); last_ct_fence_ = -1; }

                    comp3::PresentOrValidate pov {};
                    pov.display = kPrimaryDisplayId;
                    pov.result = comp3::PresentOrValidate::Result::Presented;
                    results->push_back(comp3::CommandResultPayload::make<
                                       comp3::CommandResultPayload::presentOrValidateResult>(pov));

                    comp3::PresentFence pf {};
                    pf.display = kPrimaryDisplayId;
                    pf.fence.set(out_fence);
                    results->push_back(comp3::CommandResultPayload::make<
                                       comp3::CommandResultPayload::presentFence>(std::move(pf)));
                    continue;
                }

                if (cmd.presentOrValidateDisplay) {
                    comp3::PresentOrValidate pov {};
                    pov.display = kPrimaryDisplayId;
                    pov.result = comp3::PresentOrValidate::Result::Validated;
                    results->push_back(comp3::CommandResultPayload::make<
                                       comp3::CommandResultPayload::presentOrValidateResult>(pov));
                }
                if (!changed.layers.empty()) {
                    results->push_back(comp3::CommandResultPayload::make<
                                       comp3::CommandResultPayload::changedCompositionTypes>(
                                       std::move(changed)));
                }
            }

            /*
             * 5. AcceptDisplayChanges：
             * 注意：绝不能在此处把 layers_[id] 改写为 CLIENT！
             * SurfaceFlinger 的 CommandWriter 仅在 mRequestedType 变化时下发 lcmd.composition；
             * 若服务端把 layers_[id] 改为 CLIENT，下一帧 SF 仍按 DEVICE 提交且未重发 composition 时，
             * 服务端会漏报 changedCompositionTypes，导致 GaneshVk 不执行、一直重复扫描首帧黑屏！
             */
            if (cmd.acceptDisplayChanges) {
                /* 保持 layers_ 记录客户端真实请求的合成类型 */
            }

            /* 6. PresentDisplay：将 GPU 合成好的 clientTarget 提交到 /dev/dri/card1 */
            if (cmd.presentDisplay) {
                int out_fence = -1;
                if (last_ct_slot_ >= 0) {
                    std::lock_guard<std::mutex> dlk(g_drm.drm_mtx);
                    out_fence = g_drm.present_slot_unlocked(last_ct_slot_, last_ct_fence_);
                }
                if (last_ct_fence_ >= 0) { close(last_ct_fence_); last_ct_fence_ = -1; }

                comp3::PresentFence pf {};
                pf.display = kPrimaryDisplayId;
                pf.fence.set(out_fence);
                results->push_back(comp3::CommandResultPayload::make<
                                   comp3::CommandResultPayload::presentFence>(std::move(pf)));
            }
        }
        return ndk::ScopedAStatus::ok();
    }

private:
    void vsync_loop() {
        int64_t next_ts = monotonic_ns();
        while (vsync_running_) {
            int32_t period = g_drm.vsync_period_ns;
            if (period < 4000000 || period > 50000000) period = 8333333;

            if (vsync_enabled_.load() && g_drm.powered_on && g_drm.modeset_done && g_drm.fd >= 0) {
                drmVBlank vbl {};
                uint32_t crtc_mask = (g_drm.crtc_idx > 0)
                    ? ((uint32_t)(g_drm.crtc_idx << DRM_VBLANK_HIGH_CRTC_SHIFT) & DRM_VBLANK_HIGH_CRTC_MASK)
                    : 0u;
                vbl.request.type = (drmVBlankSeqType)(DRM_VBLANK_RELATIVE | crtc_mask);
                vbl.request.sequence = 1;
                if (drmWaitVBlank(g_drm.fd, &vbl) == 0) {
                    if (!vsync_running_) break;
                    int64_t hw_ts = (int64_t)vbl.reply.tval_sec * 1000000000LL +
                                    (int64_t)vbl.reply.tval_usec * 1000LL;
                    int64_t now = monotonic_ns();
                    if (hw_ts <= 0 || hw_ts > now + 20000000LL || hw_ts < now - 50000000LL) {
                        hw_ts = now;
                    }
                    next_ts = hw_ts;
                    std::shared_ptr<comp3::IComposerCallback> cb;
                    {
                        std::lock_guard<std::mutex> lk(cb_mtx_);
                        cb = cb_;
                    }
                    if (cb && vsync_enabled_.load()) {
                        cb->onVsync(kPrimaryDisplayId, hw_ts, period);
                    }
                    continue;
                }
            }

            next_ts += period;
            int64_t now = monotonic_ns();
            if (next_ts < now) next_ts = now + period;

            struct timespec ts {};
            ts.tv_sec = next_ts / 1000000000LL;
            ts.tv_nsec = next_ts % 1000000000LL;
            clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, nullptr);

            if (!vsync_running_) break;
            if (vsync_enabled_.load()) {
                std::shared_ptr<comp3::IComposerCallback> cb;
                {
                    std::lock_guard<std::mutex> lk(cb_mtx_);
                    cb = cb_;
                }
                if (cb) {
                    cb->onVsync(kPrimaryDisplayId, monotonic_ns(), period);
                }
            }
        }
    }

    std::mutex cb_mtx_;
    std::shared_ptr<comp3::IComposerCallback> cb_;

    std::mutex state_mtx_;
    int64_t next_layer_id_ = 1;
    std::map<int64_t, comp3::Composition> layers_;
    int32_t last_ct_slot_ = -1;
    int last_ct_fence_ = -1;

    std::atomic<bool> vsync_running_ { false };
    std::atomic<bool> vsync_enabled_ { false };
    std::thread vsync_thread_;
};

class ElishComposer : public comp3::BnComposer {
public:
    ndk::ScopedAStatus createClient(std::shared_ptr<comp3::IComposerClient>* out) override {
        std::lock_guard<std::mutex> lk(mtx_);
        ALOGI("createClient called by SurfaceFlinger");
        auto client = ndk::SharedRefBase::make<ElishComposerClient>();
        client_ = client;
        *out = client;
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus getCapabilities(std::vector<comp3::Capability>* out) override {
        out->clear();
        return ndk::ScopedAStatus::ok();
    }

private:
    std::mutex mtx_;
    std::weak_ptr<ElishComposerClient> client_;
};

int main() {
    ALOGI("starting elish618 AIDL IComposer3 V3 DRM/KMS service");
    if (!g_drm.init()) {
        ALOGE("DRM KMS init failed, exiting");
        return 1;
    }

    /* early-init 阶段 (~3.4s) 提前点亮澎湃启动帧后，轮询等待 binderfs 与 servicemanager 就绪再注册，不退出重启 */
    for (int w = 0; w < 400; w++) {
        char sm_st[PROP_VALUE_MAX] = {};
        __system_property_get("init.svc.servicemanager", sm_st);
        if (access("/dev/binderfs/binder", R_OK | W_OK) == 0 && strcmp(sm_st, "running") == 0) {
            break;
        }
        usleep(100000);
    }

    ABinderProcess_setThreadPoolMaxThreadCount(4);
    ABinderProcess_startThreadPool();

    auto service = ndk::SharedRefBase::make<ElishComposer>();
    auto binder = service->asBinder();
    AIBinder_markVintfStability(binder.get());

    const char* instance = "android.hardware.graphics.composer3.IComposer/default";
    binder_status_t st = STATUS_FAILED_TRANSACTION;
    for (int retry = 0; retry < 100; retry++) {
        st = AServiceManager_addService(binder.get(), instance);
        if (st == STATUS_OK) break;
        usleep(100000);
    }
    ALOGI("AServiceManager_addService(%s) = %d", instance, (int)st);
    if (st != STATUS_OK) {
        return 2;
    }

    ABinderProcess_joinThreadPool();
    return 0;
}
