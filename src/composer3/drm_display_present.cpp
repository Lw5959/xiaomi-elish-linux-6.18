#include "drm_display.h"

bool DrmDisplay::import_slot_unlocked(int32_t slot, const acomm::NativeHandle& nh) {
    if (slot < 0 || slot >= 64) return false;
    if ((size_t)slot >= slots.size()) slots.resize((size_t)slot + 1);
    if (nh.fds.empty() || nh.ints.size() < ELISH618_NUM_INTS) {
        ALOGE("invalid clientTarget handle (fds=%zu ints=%zu)", nh.fds.size(), nh.ints.size());
        return false;
    }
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

void DrmDisplay::commit_plane_fb_unlocked(const DrmFb& fb) {
    if (fd < 0 || fb.fb_id == 0 || !modeset_done) return;
    drmModeAtomicReqPtr req = drmModeAtomicAlloc();
    if (!req) return;
    drmModeAtomicAddProperty(req, plane_id, prop_plane_fb_id, fb.fb_id);
    if (prop_plane_in_fence) {
        drmModeAtomicAddProperty(req, plane_id, prop_plane_in_fence, (uint64_t)(int64_t)-1);
    }
    drmModeAtomicAddProperty(req, plane_id, prop_plane_crtc_id, crtc_id);
    drmModeAtomicAddProperty(req, plane_id, prop_plane_src_x, 0);
    drmModeAtomicAddProperty(req, plane_id, prop_plane_src_y, 0);
    drmModeAtomicAddProperty(req, plane_id, prop_plane_src_w, (uint64_t)fb.width << 16);
    drmModeAtomicAddProperty(req, plane_id, prop_plane_src_h, (uint64_t)fb.height << 16);
    drmModeAtomicAddProperty(req, plane_id, prop_plane_crtc_x, 0);
    drmModeAtomicAddProperty(req, plane_id, prop_plane_crtc_y, 0);
    drmModeAtomicAddProperty(req, plane_id, prop_plane_crtc_w, (uint64_t)width);
    drmModeAtomicAddProperty(req, plane_id, prop_plane_crtc_h, (uint64_t)height);
    if (drmModeAtomicCommit(fd, req, 0, nullptr) == 0) {
        active_fb_id = fb.fb_id;
    }
    drmModeAtomicFree(req);
}

void DrmDisplay::reveal_wake_backlight_unlocked() {
    wake_backlight_pending_.store(false, std::memory_order_release);
    int restore_val = saved_wake_brightness_ > 0 ? saved_wake_brightness_ : 1350;
    last_brightness_ = restore_val;
    char buf[16];
    snprintf(buf, sizeof(buf), "%d", restore_val);
    write_sysfs_str("/sys/class/backlight/ktz8866-backlight/bl_power", "0");
    write_sysfs_str("/sys/class/backlight/ktz8866-backlight/brightness", buf);
}

void DrmDisplay::check_wake_backlight_timeout() {
    if (!powered_on.load(std::memory_order_relaxed) ||
        !wake_backlight_pending_.load(std::memory_order_acquire)) return;
    std::unique_lock<std::mutex> lk(drm_mtx, std::try_to_lock);
    if (!lk.owns_lock() || !powered_on.load() || !wake_backlight_pending_.load()) return;
    if (monotonic_ns() - wake_request_ns_ >= 180000000LL) {
        if (active_fb_id == blank_fb_.fb_id &&
            last_valid_slot_ >= 0 && (size_t)last_valid_slot_ < slots.size() &&
            slots[last_valid_slot_].fb_id != 0) {
            commit_plane_fb_unlocked(slots[last_valid_slot_]);
        }
        reveal_wake_backlight_unlocked();
    }
}

int DrmDisplay::present_slot_unlocked(int32_t slot, int acquire_fence) {
    if (fd < 0 || !powered_on || slot < 0 || (size_t)slot >= slots.size()) {
        return -1;
    }
    const DrmFb& fb = slots[slot];
    if (fb.fb_id == 0) return -1;

    if (boot_splash_active_) {
        char boot_done[PROP_VALUE_MAX] = {};
        __system_property_get("sys.boot_completed", boot_done);
        if (boot_done[0] == '1' || boot_black_skipped_ >= 600) {
            boot_splash_active_ = false;
        } else {
            if (acquire_fence >= 0) {
                wait_fence_fd(acquire_fence);
                acquire_fence = -1;
            }
            size_t nz = 0;
            size_t map_sz = (size_t)fb.stride_bytes * fb.height;
            if (fb.dmabuf_fd >= 0 && map_sz >= 4096) {
                struct dma_buf_sync s_start { DMA_BUF_SYNC_START | DMA_BUF_SYNC_READ };
                (void)ioctl(fb.dmabuf_fd, DMA_BUF_IOCTL_SYNC, &s_start);
                void* mp = mmap(nullptr, map_sz, PROT_READ, MAP_SHARED, fb.dmabuf_fd, 0);
                if (mp != MAP_FAILED) {
                    const uint32_t* px = (const uint32_t*)mp;
                    size_t n = map_sz / 4;
                    for (size_t k = n / 8; k < (n * 7) / 8; k += 389) {
                        if (px[k] & 0x00ffffffU) {
                            nz++;
                            break;
                        }
                    }
                    munmap(mp, map_sz);
                }
                struct dma_buf_sync s_end { DMA_BUF_SYNC_END | DMA_BUF_SYNC_READ };
                (void)ioctl(fb.dmabuf_fd, DMA_BUF_IOCTL_SYNC, &s_end);
            }
            if (nz == 0) {
                boot_black_skipped_++;
                return -1;
            }
            ALOGI("first non-black frame arrived after skipping %u black frames", boot_black_skipped_);
            boot_splash_active_ = false;
        }
    }

    int plane_in_fence = -1;
    if (acquire_fence >= 0) {
        if (modeset_done && prop_plane_in_fence != 0) {
            plane_in_fence = acquire_fence;
        } else {
            wait_fence_fd(acquire_fence);
        }
    }

    // OUT_FENCE_PTR 的内核 ABI 写入 s32，必须使用 32 位有符号 fd。
    auto build_atomic_req = [&](bool allow_modeset, int32_t* out_fence_ptr) -> drmModeAtomicReqPtr {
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

    int32_t out_fence = -1;
    int ret = -1;
    int commit_errno = 0;
    if (!modeset_done) {
        drmModeAtomicReqPtr req = build_atomic_req(true, &out_fence);
        if (!req) return -1;
        ret = drmModeAtomicCommit(fd, req, DRM_MODE_ATOMIC_ALLOW_MODESET, nullptr);
        commit_errno = errno;
        drmModeAtomicFree(req);
    } else {
        drmModeAtomicReqPtr req = build_atomic_req(false, &out_fence);
        if (!req) return -1;
        ret = drmModeAtomicCommit(fd, req, DRM_MODE_ATOMIC_NONBLOCK, nullptr);
        commit_errno = errno;
        drmModeAtomicFree(req);
        if (ret != 0 && commit_errno == EBUSY) {
            // 等待上一帧的 VBlank fence（常规 2-4ms 唤醒，冷启着色器编译放宽至 36ms），唤醒后立即非阻塞重试。
            const int64_t deadline = monotonic_ns() + 36000000LL;
            bool waited_fence = false;
            if (prev_out_fence >= 0) {
                waited_fence = wait_fence_fd_ms(prev_out_fence, 36);
                if (waited_fence) {
                    close(prev_out_fence);
                    prev_out_fence = -1;
                }
            }
            bool first_retry = waited_fence;
            while (ret != 0 && commit_errno == EBUSY && (first_retry || monotonic_ns() < deadline)) {
                if (!first_retry) {
                    usleep(200);
                }
                first_retry = false;
                if (out_fence >= 0) close(out_fence);
                out_fence = -1;
                drmModeAtomicReqPtr nreq = build_atomic_req(false, &out_fence);
                if (!nreq) break;
                ret = drmModeAtomicCommit(fd, nreq, DRM_MODE_ATOMIC_NONBLOCK, nullptr);
                commit_errno = errno;
                drmModeAtomicFree(nreq);
            }
        }
        if (ret != 0 && commit_errno == EINVAL) {
            if (plane_in_fence >= 0) {
                wait_fence_fd_ms(plane_in_fence, 100);
                plane_in_fence = -1;
            }
            if (out_fence >= 0) close(out_fence);
            out_fence = -1;
            drmModeAtomicReqPtr sync_req = build_atomic_req(true, &out_fence);
            if (!sync_req) return -1;
            ret = drmModeAtomicCommit(fd, sync_req, DRM_MODE_ATOMIC_ALLOW_MODESET, nullptr);
            commit_errno = errno;
            drmModeAtomicFree(sync_req);
        }
    }

    if (ret != 0) {
        ALOGE("drmModeAtomicCommit(fb=%u) failed: %s", fb.fb_id, strerror(commit_errno));
        if (out_fence >= 0) close(out_fence);
        return -1;
    }
    if (prev_out_fence >= 0) {
        close(prev_out_fence);
        prev_out_fence = -1;
    }
    if (out_fence >= 0) {
        prev_out_fence = dup(out_fence);
    }

    modeset_done = true;
    active_fb_id = fb.fb_id;
    last_valid_slot_ = slot;
    frame_count++;

    if (wake_backlight_pending_) {
        reveal_wake_backlight_unlocked();
    } else if (frame_count == 1) {
        write_sysfs_str("/sys/class/backlight/ktz8866-backlight/bl_power", "0");
    }
    if ((frame_count % 2400) == 0) {
        ALOGI("presented frame #%" PRIu64 " (fb=%u %ux%u 120Hz zero-copy)",
              frame_count, fb.fb_id, fb.width, fb.height);
    }
    flush_retired_unlocked();
    return out_fence;
}

/**
 * 串行化双通道 MIPI-DSI 与 NT36523 主从级联 TDDI 电源时序：
 * - 息屏：先关背光 -> 排空在途原子翻转 -> 同步挂起触控固件 (0x11 深睡) -> 关闭 CRTC ACTIVE=0，
 *   消除息屏期间低功耗降频引发的 dsi_err_worker FIFO 欠载与 0xFD 看门狗复位死循环；
 * - 唤醒：全程保持背光全黑 -> 先开启 CRTC ACTIVE=1 建立稳定 120Hz 双路 DSI 时钟 ->
 *   静默重刷触控固件并等待 tx_auto_copy_mode 完全结束 -> 待锁屏首帧上屏后再点亮背光，彻底根除闪屏与花屏。
 */
static void apply_display_perf_floors(bool active) {
    if (active) {
        write_sysfs_str("/sys/class/devfreq/3d00000.gpu/polling_interval", "10");
        write_sysfs_str("/sys/class/devfreq/3d00000.gpu/min_freq", "670000000");
        write_sysfs_str("/sys/devices/system/cpu/cpufreq/policy0/scaling_min_freq", "1248000");
        write_sysfs_str("/sys/devices/system/cpu/cpufreq/policy4/scaling_min_freq", "1958400");
        write_sysfs_str("/sys/devices/system/cpu/cpufreq/policy7/scaling_min_freq", "2265600");
        write_sysfs_str("/sys/class/devfreq/1d84000.ufshc/min_freq", "300000000");
    } else {
        write_sysfs_str("/sys/class/devfreq/3d00000.gpu/min_freq", "305000000");
        write_sysfs_str("/sys/devices/system/cpu/cpufreq/policy0/scaling_min_freq", "300000");
        write_sysfs_str("/sys/devices/system/cpu/cpufreq/policy4/scaling_min_freq", "710400");
        write_sysfs_str("/sys/devices/system/cpu/cpufreq/policy7/scaling_min_freq", "844800");
        write_sysfs_str("/sys/class/devfreq/1d84000.ufshc/min_freq", "37500000");
    }
}

void DrmDisplay::set_power(bool on) {
    std::lock_guard<std::mutex> lk(drm_mtx);
    if (on) {
        apply_display_perf_floors(true);
        if (powered_on.load()) {
            set_nvt_touch_inhibited(false);
            reveal_wake_backlight_unlocked();
            return;
        }
        write_sysfs_str("/sys/class/backlight/ktz8866-backlight/brightness", "0");
        write_sysfs_str("/sys/class/backlight/ktz8866-backlight/bl_power", "4");

        if (fd >= 0 && !modeset_done.load() && blank_fb_.fb_id != 0) {
            drmModeAtomicReqPtr on_req = drmModeAtomicAlloc();
            if (on_req) {
                drmModeAtomicAddProperty(on_req, conn_id, prop_conn_crtc_id, crtc_id);
                drmModeAtomicAddProperty(on_req, crtc_id, prop_crtc_active, 1);
                drmModeAtomicAddProperty(on_req, crtc_id, prop_crtc_mode_id, mode_blob_id);
                drmModeAtomicAddProperty(on_req, plane_id, prop_plane_fb_id, blank_fb_.fb_id);
                if (prop_plane_in_fence) {
                    drmModeAtomicAddProperty(on_req, plane_id, prop_plane_in_fence, (uint64_t)(int64_t)-1);
                }
                drmModeAtomicAddProperty(on_req, plane_id, prop_plane_crtc_id, crtc_id);
                drmModeAtomicAddProperty(on_req, plane_id, prop_plane_src_x, 0);
                drmModeAtomicAddProperty(on_req, plane_id, prop_plane_src_y, 0);
                drmModeAtomicAddProperty(on_req, plane_id, prop_plane_src_w, (uint64_t)blank_fb_.width << 16);
                drmModeAtomicAddProperty(on_req, plane_id, prop_plane_src_h, (uint64_t)blank_fb_.height << 16);
                drmModeAtomicAddProperty(on_req, plane_id, prop_plane_crtc_x, 0);
                drmModeAtomicAddProperty(on_req, plane_id, prop_plane_crtc_y, 0);
                drmModeAtomicAddProperty(on_req, plane_id, prop_plane_crtc_w, (uint64_t)width);
                drmModeAtomicAddProperty(on_req, plane_id, prop_plane_crtc_h, (uint64_t)height);
                int rr = drmModeAtomicCommit(fd, on_req, DRM_MODE_ATOMIC_ALLOW_MODESET, nullptr);
                drmModeAtomicFree(on_req);
                if (rr == 0) {
                    modeset_done.store(true);
                    active_fb_id = blank_fb_.fb_id;
                } else {
                    ALOGE("DRM CRTC wake modeset failed: %s", strerror(errno));
                }
            }
        }
        usleep(18000);
        sync_nvt_touch_pm(false);
        set_nvt_touch_inhibited(false);

        powered_on.store(true);
        wake_request_ns_ = monotonic_ns();
        wake_backlight_pending_.store(true, std::memory_order_release);
        ALOGI("display wake ready (DSI 120Hz + TDDI fw synced while dark, awaiting lockscreen frame)");
    } else {
        boot_splash_active_ = false;
        wake_backlight_pending_.store(false, std::memory_order_relaxed);
        write_sysfs_str("/sys/class/backlight/ktz8866-backlight/brightness", "0");
        write_sysfs_str("/sys/class/backlight/ktz8866-backlight/bl_power", "4");
        set_nvt_touch_inhibited(true);
        if (!powered_on.load()) {
            return;
        }
        powered_on.store(false);
        if (prev_out_fence >= 0) {
            wait_fence_fd(prev_out_fence);
            close(prev_out_fence);
            prev_out_fence = -1;
        }
        usleep(12000);
        sync_nvt_touch_pm(true);
        if (fd >= 0 && modeset_done.load() && prop_crtc_active && prop_conn_crtc_id && prop_crtc_mode_id) {
            drmModeAtomicReqPtr off_req = drmModeAtomicAlloc();
            if (off_req) {
                drmModeAtomicAddProperty(off_req, plane_id, prop_plane_fb_id, 0);
                drmModeAtomicAddProperty(off_req, plane_id, prop_plane_crtc_id, 0);
                drmModeAtomicAddProperty(off_req, conn_id, prop_conn_crtc_id, 0);
                drmModeAtomicAddProperty(off_req, crtc_id, prop_crtc_active, 0);
                drmModeAtomicAddProperty(off_req, crtc_id, prop_crtc_mode_id, 0);
                int rr = drmModeAtomicCommit(fd, off_req, DRM_MODE_ATOMIC_ALLOW_MODESET, nullptr);
                drmModeAtomicFree(off_req);
                if (rr == 0) {
                    modeset_done.store(false);
                    active_fb_id = 0;
                } else {
                    ALOGW("DRM CRTC power-off commit failed: %s", strerror(errno));
                }
            }
        }
        flush_retired_unlocked();
        apply_display_perf_floors(false);
        ALOGI("display off (backlight=0, touch suspended, CRTC powered down)");
    }
}

void DrmDisplay::set_brightness(float b) {
    std::lock_guard<std::mutex> lk(drm_mtx);
    if (!powered_on.load()) {
        write_sysfs_str("/sys/class/backlight/ktz8866-backlight/brightness", "0");
        write_sysfs_str("/sys/class/backlight/ktz8866-backlight/bl_power", "4");
        return;
    }
    if (b <= 0.0f) {
        return;
    }
    if (b > 1.0f) b = 1.0f;

    char boot_done[PROP_VALUE_MAX] = {};
    char anim_svc[PROP_VALUE_MAX]  = {};
    __system_property_get("sys.boot_completed", boot_done);
    __system_property_get("init.svc.bootanim", anim_svc);
    int val = 1350;
    if (boot_done[0] == '1' && strcmp(anim_svc, "running") != 0) {
        if (b < 0.015f) {
            val = (int)((b / 0.015f) * 853.0f + 0.5f);
            if (val < 1) val = 1;
        } else {
            float curved = powf(b, 0.38f);
            val = 550 + (int)(curved * 1497.0f + 0.5f);
            if (val > 2047) val = 2047;
        }
    }
    if (b >= 0.08f) {
        saved_wake_brightness_ = val;
    }
    last_brightness_ = val;
    if (wake_backlight_pending_) {
        return;
    }
    char buf[16];
    snprintf(buf, sizeof(buf), "%d", val);
    write_sysfs_str("/sys/class/backlight/ktz8866-backlight/bl_power", "0");
    write_sysfs_str("/sys/class/backlight/ktz8866-backlight/brightness", buf);
}
