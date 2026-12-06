#pragma once

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include <dirent.h>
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

#define LOG_TAG "elish618_composer3"
#define ALOGI(...) __android_log_print(ANDROID_LOG_INFO,  LOG_TAG, __VA_ARGS__)
#define ALOGW(...) __android_log_print(ANDROID_LOG_WARN,  LOG_TAG, __VA_ARGS__)
#define ALOGE(...) __android_log_print(ANDROID_LOG_ERROR, LOG_TAG, __VA_ARGS__)

namespace comp3 = aidl::android::hardware::graphics::composer3;
namespace gcomm = aidl::android::hardware::graphics::common;
namespace acomm = aidl::android::hardware::common;

static constexpr int64_t kPrimaryDisplayId = 0;
static constexpr int32_t kDefaultConfigId  = 0;

inline int64_t monotonic_ns() {
    struct timespec ts {};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000000LL + ts.tv_nsec;
}

inline void write_sysfs_str(const char* path, const char* val) {
    int fd = open(path, O_WRONLY | O_CLOEXEC);
    if (fd >= 0) {
        (void)write(fd, val, strlen(val));
        close(fd);
    }
}

inline void wait_fence_fd(int fd) {
    if (fd < 0) return;
    struct pollfd pfd { fd, POLLIN, 0 };
    int r;
    do {
        r = poll(&pfd, 1, 3000);
    } while (r < 0 && errno == EINTR);
}

inline bool wait_fence_fd_ms(int fd, int timeout_ms) {
    if (fd < 0) return true;
    const int64_t deadline = monotonic_ns() + (int64_t)timeout_ms * 1000000LL;
    struct pollfd pfd { fd, POLLIN, 0 };
    int remaining_ms = timeout_ms;
    for (;;) {
        int r = poll(&pfd, 1, remaining_ms);
        if (r >= 0 || errno != EINTR) {
            return r > 0 && (pfd.revents & (POLLIN | POLLERR | POLLHUP));
        }
        const int64_t remaining_ns = deadline - monotonic_ns();
        if (remaining_ns <= 0) return false;
        remaining_ms = (int)((remaining_ns + 999999LL) / 1000000LL);
    }
}

/**
 * 通过 Linux input_core 原生 inhibited 属性静默屏蔽/恢复电容触控与手写笔上报。
 */
inline void set_nvt_touch_inhibited(bool inhibit) {
    DIR* dir = opendir("/sys/class/input");
    if (!dir) return;
    const char* flag = inhibit ? "1" : "0";
    struct dirent* de = nullptr;
    while ((de = readdir(dir)) != nullptr) {
        if (strncmp(de->d_name, "input", 5) != 0) continue;
        char name_path[128];
        snprintf(name_path, sizeof(name_path), "/sys/class/input/%s/name", de->d_name);
        int nfd = open(name_path, O_RDONLY | O_CLOEXEC);
        if (nfd < 0) continue;
        char nbuf[64] = {};
        ssize_t n = read(nfd, nbuf, sizeof(nbuf) - 1);
        close(nfd);
        if (n > 0 && strncmp(nbuf, "NVTCapacitive", 13) == 0) {
            char inh_path[128];
            snprintf(inh_path, sizeof(inh_path), "/sys/class/input/%s/inhibited", de->d_name);
            write_sysfs_str(inh_path, flag);
        }
    }
    closedir(dir);
}

/**
 * 同步控制 NT36523 TDDI 触控芯片休眠与唤醒固件加载：
 * - suspend=true : 在关闭 MIPI-DSI 时钟前同步停中断、停 ESD 并进入 0x11 深睡；
 * - suspend=false: 在双路 DSI 视频流稳定且背光全黑时触发固件加载，轮询等待 tx_auto_copy_mode
 *                  及手写笔恢复完整结束，避免重刷期间并发翻转或亮背光导致锁屏闪屏与花屏。
 */
inline void sync_nvt_touch_pm(bool suspend) {
    if (access("/proc/nvt_pm_suspend", F_OK) != 0) {
        return;
    }
    if (suspend) {
        write_sysfs_str("/proc/nvt_pm_suspend", "1");
        return;
    }
    write_sysfs_str("/proc/nvt_pm_suspend", "0");
    for (int i = 0; i < 80; i++) {
        usleep(5000);
        int fd = open("/proc/nvt_pm_suspend", O_RDONLY | O_CLOEXEC);
        if (fd >= 0) {
            char ch = '1';
            ssize_t n = read(fd, &ch, 1);
            close(fd);
            if (n > 0 && ch == '0') {
                usleep(45000);
                break;
            }
        }
    }
}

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
    int32_t vsync_period_ns = 8333333;
    int32_t dpi_x = 276000;
    int32_t dpi_y = 276000;

    std::atomic<bool> modeset_done { false };
    std::atomic<bool> powered_on { true };
    bool boot_splash_active_ = false;
    uint32_t boot_black_skipped_ = 0;

    /* 息屏纯黑驻留缓冲与首帧唤醒揭幕控制 */
    DrmFb blank_fb_ {};
    std::atomic<bool> wake_backlight_pending_ { false };
    int64_t wake_request_ns_ = 0;
    int32_t last_valid_slot_ = -1;

    int last_brightness_ = 1350;
    int saved_wake_brightness_ = 1350;
    std::mutex drm_mtx;

    std::vector<DrmFb> slots;
    std::vector<DrmFb> retired_fbs;
    uint32_t active_fb_id = 0;
    int prev_out_fence = -1;
    uint64_t frame_count = 0;

    uint32_t find_prop(uint32_t obj_id, uint32_t obj_type, const char* name);
    bool init();
    void allocate_blank_fb_unlocked();
    void present_boot_splash_unlocked();
    void destroy_fb_unlocked(DrmFb& fb);
    void flush_retired_unlocked();

    bool import_slot_unlocked(int32_t slot, const acomm::NativeHandle& nh);
    int present_slot_unlocked(int32_t slot, int acquire_fence);
    void commit_plane_fb_unlocked(const DrmFb& fb);
    void reveal_wake_backlight_unlocked();
    void check_wake_backlight_timeout();
    void set_power(bool on);
    void set_brightness(float b);
};

extern DrmDisplay g_drm;
