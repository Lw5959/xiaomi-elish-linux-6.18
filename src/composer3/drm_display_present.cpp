#include "drm_display.h"

#include <algorithm>

bool DrmDisplay::is_fb_active_unlocked(uint32_t fb_id) const {
    if (fb_id == 0) return false;
    if (fb_id == active_fb_id) return true;
    return std::find(active_fb_ids.begin(), active_fb_ids.end(), fb_id) != active_fb_ids.end();
}

void DrmDisplay::retire_or_destroy_fb_unlocked(DrmFb& fb) {
    if (fb.fb_id == 0) return;
    if (is_fb_active_unlocked(fb.fb_id)) {
        retired_fbs.push_back(fb);
        fb = DrmFb {};
    } else {
        destroy_fb_unlocked(fb);
    }
}

bool DrmDisplay::create_fb_unlocked(const acomm::NativeHandle& nh, bool force_opaque, DrmFb* out_fb) {
    if (!out_fb) return false;
    *out_fb = DrmFb {};
    if (nh.fds.empty() || nh.ints.size() < ELISH618_NUM_INTS) {
        return false;
    }
    const uint32_t magic = (uint32_t)nh.ints[EH_MAGIC - 1];
    if (magic != ELISH618_HANDLE_MAGIC) {
        return false;
    }
    uint32_t w = (uint32_t)nh.ints[EH_WIDTH - 1];
    uint32_t h = (uint32_t)nh.ints[EH_HEIGHT - 1];
    uint32_t stride_b = (uint32_t)nh.ints[EH_STRIDE_BYTES - 1];
    uint32_t fourcc = (uint32_t)nh.ints[EH_FOURCC - 1];
    uint32_t uv_off = (uint32_t)nh.ints[EH_UV_OFFSET - 1];
    uint32_t uv_stride = (uint32_t)nh.ints[EH_UV_STRIDE - 1];
    uint32_t v_off = (uint32_t)nh.ints[EH_V_OFFSET - 1];
    int raw_fd = nh.fds[0].get();
    if (raw_fd < 0 || w == 0 || h == 0 || stride_b == 0) return false;

    // 支持 DPU 线性平面直出的常见 RGB 以及 VIG 硬件平面支持的线性 NV12/NV21/YV12。
    if (fourcc == 0) fourcc = E6_DRM_FORMAT_ABGR8888;
    if (force_opaque && fourcc == E6_DRM_FORMAT_ABGR8888) {
        fourcc = E6_DRM_FORMAT_XBGR8888;
    }
    const bool is_nv = (fourcc == E6_DRM_FORMAT_NV12 || fourcc == E6_DRM_FORMAT_NV21);
    const bool is_yv12 = (fourcc == E6_DRM_FORMAT_YVU420);
    if (!is_nv && !is_yv12 &&
        fourcc != E6_DRM_FORMAT_ABGR8888 &&
        fourcc != E6_DRM_FORMAT_XBGR8888 &&
        fourcc != E6_DRM_FORMAT_ARGB8888 &&
        fourcc != E6_DRM_FORMAT_RGB565) {
        return false;
    }
    if ((is_nv || is_yv12) && (uv_off == 0 || uv_stride == 0)) return false;
    if (is_yv12 && v_off == 0) return false;

    int dup_fd = dup(raw_fd);
    if (dup_fd < 0) return false;

    uint32_t gem = 0;
    if (drmPrimeFDToHandle(fd, dup_fd, &gem) != 0) {
        ALOGE("drmPrimeFDToHandle(fd=%d) failed: %s", dup_fd, strerror(errno));
        close(dup_fd);
        return false;
    }

    const uint64_t mod = e6_u64_from_pair(nh.ints[EH_MOD_LO - 1], nh.ints[EH_MOD_HI - 1]);
    uint32_t handles[4] = { gem, 0, 0, 0 };
    uint32_t pitches[4] = { stride_b, 0, 0, 0 };
    uint32_t offsets[4] = { 0, 0, 0, 0 };
    uint64_t modifiers[4] = { mod, 0, 0, 0 };
    if (is_nv) {
        handles[1] = gem;
        pitches[1] = uv_stride;
        offsets[1] = uv_off;
        modifiers[1] = mod;
    } else if (is_yv12) {
        // DRM YVU420 平面顺序为 Y、V、U；handle 中 EH_UV_OFFSET 存第二平面(V)，EH_V_OFFSET 存第三平面(U)。
        handles[1] = gem;
        pitches[1] = uv_stride;
        offsets[1] = uv_off;
        modifiers[1] = mod;
        handles[2] = gem;
        pitches[2] = uv_stride;
        offsets[2] = v_off;
        modifiers[2] = mod;
    }
    uint32_t fb_id = 0;
    int ret = (mod != 0)
        ? drmModeAddFB2WithModifiers(fd, w, h, fourcc, handles, pitches, offsets, modifiers, &fb_id, DRM_MODE_FB_MODIFIERS)
        : drmModeAddFB2(fd, w, h, fourcc, handles, pitches, offsets, &fb_id, 0);
    if (ret != 0 && fourcc == E6_DRM_FORMAT_XBGR8888) {
        fourcc = E6_DRM_FORMAT_ABGR8888;
        ret = (mod != 0)
            ? drmModeAddFB2WithModifiers(fd, w, h, fourcc, handles, pitches, offsets, modifiers, &fb_id, DRM_MODE_FB_MODIFIERS)
            : drmModeAddFB2(fd, w, h, fourcc, handles, pitches, offsets, &fb_id, 0);
    }
    if (ret != 0) {
        ALOGE("drmModeAddFB2(%ux%u pitch=%u fourcc=0x%x mod=0x%llx) failed: %s",
              w, h, stride_b, fourcc, (unsigned long long)mod, strerror(errno));
        struct drm_gem_close creq { gem, 0 };
        drmIoctl(fd, DRM_IOCTL_GEM_CLOSE, &creq);
        close(dup_fd);
        return false;
    }

    *out_fb = DrmFb { fb_id, gem, w, h, stride_b, fourcc, dup_fd, mod };
    return true;
}

bool DrmDisplay::import_slot_unlocked(int32_t slot, const acomm::NativeHandle& nh) {
    if (slot < 0 || slot >= 64) return false;
    if ((size_t)slot >= slots.size()) slots.resize((size_t)slot + 1);
    DrmFb fb {};
    // 保留 clientTarget 的 Alpha 通道（ABGR8888），供混合合成叠加在底层硬件平面之上；
    // 单平面全客户端模式仍通过 blend_none 忽略 Alpha，不影响原画面表现。
    if (!create_fb_unlocked(nh, false, &fb)) {
        ALOGE("failed to import clientTarget slot=%d", slot);
        return false;
    }
    retire_or_destroy_fb_unlocked(slots[slot]);
    slots[slot] = fb;
    return true;
}

static void add_plane_props(drmModeAtomicReqPtr req, const DrmPlaneInfo& pinfo,
                            uint32_t crtc_id, const DrmPlaneLayer* layer, bool include_fence) {
    if (!layer) {
        drmModeAtomicAddProperty(req, pinfo.plane_id, pinfo.prop_fb_id, 0);
        drmModeAtomicAddProperty(req, pinfo.plane_id, pinfo.prop_crtc_id, 0);
        return;
    }
    drmModeAtomicAddProperty(req, pinfo.plane_id, pinfo.prop_fb_id, layer->fb_id);
    if (include_fence && pinfo.prop_in_fence) {
        drmModeAtomicAddProperty(req, pinfo.plane_id, pinfo.prop_in_fence,
                                 (uint64_t)(int64_t)layer->in_fence);
    }
    drmModeAtomicAddProperty(req, pinfo.plane_id, pinfo.prop_crtc_id, crtc_id);
    drmModeAtomicAddProperty(req, pinfo.plane_id, pinfo.prop_src_x, layer->src_x);
    drmModeAtomicAddProperty(req, pinfo.plane_id, pinfo.prop_src_y, layer->src_y);
    drmModeAtomicAddProperty(req, pinfo.plane_id, pinfo.prop_src_w, layer->src_w);
    drmModeAtomicAddProperty(req, pinfo.plane_id, pinfo.prop_src_h, layer->src_h);
    drmModeAtomicAddProperty(req, pinfo.plane_id, pinfo.prop_crtc_x, (uint64_t)(int64_t)layer->crtc_x);
    drmModeAtomicAddProperty(req, pinfo.plane_id, pinfo.prop_crtc_y, (uint64_t)(int64_t)layer->crtc_y);
    drmModeAtomicAddProperty(req, pinfo.plane_id, pinfo.prop_crtc_w, layer->crtc_w);
    drmModeAtomicAddProperty(req, pinfo.plane_id, pinfo.prop_crtc_h, layer->crtc_h);
    if (pinfo.has_zpos) {
        drmModeAtomicAddProperty(req, pinfo.plane_id, pinfo.prop_zpos, layer->zpos);
    }
    if (pinfo.has_alpha) {
        drmModeAtomicAddProperty(req, pinfo.plane_id, pinfo.prop_alpha, layer->alpha);
    }
    if (pinfo.has_blend_mode) {
        uint64_t bval = pinfo.blend_premulti;
        if (layer->blend_mode == 2) bval = pinfo.blend_none;
        else if (layer->blend_mode == 1) bval = pinfo.blend_coverage;
        drmModeAtomicAddProperty(req, pinfo.plane_id, pinfo.prop_blend_mode, bval);
    }
    if (pinfo.has_rotation) {
        drmModeAtomicAddProperty(req, pinfo.plane_id, pinfo.prop_rotation, layer->rotation);
    }
}

static bool assign_planes_for_layers(const std::vector<DrmPlaneInfo>& planes,
                                     size_t max_count,
                                     const std::vector<DrmPlaneLayer>& layers,
                                     std::vector<int>* plane_to_layer) {
    const size_t n = std::min(planes.size(), max_count);
    plane_to_layer->assign(n, -1);
    std::vector<bool> used(n, false);
    // 优先把需要 YUV 解码或硬件缩放的图层分配到 VIG 平面（has_yuv_scaler），其余图层优先使用 DMA 平面，避免浪费 VIG。
    for (size_t li = 0; li < layers.size(); li++) {
        if (!layers[li].needs_vig) continue;
        bool placed = false;
        for (size_t pi = 0; pi < n; pi++) {
            if (!used[pi] && planes[pi].has_yuv_scaler) {
                used[pi] = true;
                (*plane_to_layer)[pi] = (int)li;
                placed = true;
                break;
            }
        }
        if (!placed) return false;
    }
    for (size_t li = 0; li < layers.size(); li++) {
        if (layers[li].needs_vig) continue;
        bool placed = false;
        for (size_t pi = 0; pi < n; pi++) {
            if (!used[pi] && !planes[pi].has_yuv_scaler) {
                used[pi] = true;
                (*plane_to_layer)[pi] = (int)li;
                placed = true;
                break;
            }
        }
        if (!placed) {
            for (size_t pi = 0; pi < n; pi++) {
                if (!used[pi]) {
                    used[pi] = true;
                    (*plane_to_layer)[pi] = (int)li;
                    placed = true;
                    break;
                }
            }
        }
        if (!placed) return false;
    }
    return true;
}

bool DrmDisplay::test_planes_unlocked(const std::vector<DrmPlaneLayer>& plane_layers) {
    if (fd < 0 || !powered_on || !modeset_done || boot_splash_active_) return false;
    const size_t n = primary_plane_limit_unlocked();
    if (plane_layers.empty() || plane_layers.size() > n) return false;
    std::vector<int> map;
    if (!assign_planes_for_layers(planes, n, plane_layers, &map)) return false;

    drmModeAtomicReqPtr req = drmModeAtomicAlloc();
    if (!req) return false;
    for (size_t i = 0; i < n; i++) {
        const DrmPlaneLayer* layer = (map[i] >= 0) ? &plane_layers[map[i]] : nullptr;
        add_plane_props(req, planes[i], crtc_id, layer, false);
    }
    int ret = drmModeAtomicCommit(fd, req, DRM_MODE_ATOMIC_TEST_ONLY, nullptr);
    drmModeAtomicFree(req);
    return ret == 0;
}

int DrmDisplay::present_planes_unlocked(const std::vector<DrmPlaneLayer>& plane_layers, bool is_mixed) {
    const size_t n = primary_plane_limit_unlocked();
    if (fd < 0 || !powered_on || plane_layers.empty() || plane_layers.size() > n) {
        return -1;
    }
    // 唤醒首帧或启动动画过滤期走单平面 clientTarget 路径，不走多平面。
    if (!modeset_done || boot_splash_active_) return -1;
    std::vector<int> map;
    if (!assign_planes_for_layers(planes, n, plane_layers, &map)) return -1;

    auto build_multi_req = [&](int32_t* out_fence_ptr) -> drmModeAtomicReqPtr {
        drmModeAtomicReqPtr req = drmModeAtomicAlloc();
        if (!req) return nullptr;
        if (prop_crtc_out_fence && out_fence_ptr) {
            drmModeAtomicAddProperty(req, crtc_id, prop_crtc_out_fence,
                                     (uint64_t)(uintptr_t)out_fence_ptr);
        }
        if (ctm_dirty_) {
            if (prop_crtc_degamma_lut) {
                drmModeAtomicAddProperty(req, crtc_id, prop_crtc_degamma_lut, degamma_lut_blob_id);
            }
            if (prop_crtc_ctm) {
                drmModeAtomicAddProperty(req, crtc_id, prop_crtc_ctm, ctm_blob_id);
            }
            if (prop_crtc_gamma_lut) {
                drmModeAtomicAddProperty(req, crtc_id, prop_crtc_gamma_lut, gamma_lut_blob_id);
            }
        }
        for (size_t i = 0; i < n; i++) {
            const DrmPlaneLayer* layer = (map[i] >= 0) ? &plane_layers[map[i]] : nullptr;
            add_plane_props(req, planes[i], crtc_id, layer, true);
        }
        return req;
    };

    // 两帧流水线（earlyGl > 8.33 ms）下，若上一帧的 CRTC 翻转 fence 尚未完成，先等待其就绪再提交，
    // 避免明知内核仅允许单笔在途 NONBLOCK 提交仍盲发 ioctl 造成 CRTC 锁竞争与无效重建请求。
    auto drain_prev_out_fence = [&]() {
        if (prev_out_fence < 0) return;
        struct pollfd pfd { prev_out_fence, POLLIN, 0 };
        int pr = poll(&pfd, 1, 0);
        if (pr == 0) {
            if (wait_fence_fd_ms(prev_out_fence, 36)) {
                close(prev_out_fence);
                prev_out_fence = -1;
            }
        } else if (pr > 0) {
            close(prev_out_fence);
            prev_out_fence = -1;
        }
    };

    drain_prev_out_fence();

    int32_t out_fence = -1;
    int ret = -1;
    int commit_errno = 0;
    drmModeAtomicReqPtr req = build_multi_req(&out_fence);
    if (!req) return -1;
    ret = drmModeAtomicCommit(fd, req, DRM_MODE_ATOMIC_NONBLOCK, nullptr);
    commit_errno = errno;
    drmModeAtomicFree(req);

    if (ret != 0 && commit_errno == EBUSY) {
        const int64_t deadline = monotonic_ns() + 36000000LL;
        int retries = 0;
        if (prev_out_fence >= 0) {
            if (wait_fence_fd_ms(prev_out_fence, 36)) {
                close(prev_out_fence);
                prev_out_fence = -1;
            }
        }
        while (ret != 0 && commit_errno == EBUSY && monotonic_ns() < deadline) {
            // VBlank IRQ 置位 out_fence 与内核 commit_hw_done kworker 收尾间偶有 ~50-100 us 窗口。
            usleep(100);
            retries++;
            if (out_fence >= 0) close(out_fence);
            out_fence = -1;
            drmModeAtomicReqPtr nreq = build_multi_req(&out_fence);
            if (!nreq) break;
            ret = drmModeAtomicCommit(fd, nreq, DRM_MODE_ATOMIC_NONBLOCK, nullptr);
            commit_errno = errno;
            drmModeAtomicFree(nreq);
        }
        // 仅将超出正常 kworker 收尾窗口（>3 次 / >300 us）或最终失败的提交计入异常 EBUSY。
        if (ret != 0 || retries > 3) {
            ebusy_count++;
        }
    }

    if (ret != 0) {
        ALOGE("multi-plane drmModeAtomicCommit(planes=%zu) failed: %s",
              plane_layers.size(), strerror(commit_errno));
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
    ctm_dirty_ = false;

    active_fb_ids.clear();
    for (const auto& l : plane_layers) {
        active_fb_ids.push_back(l.fb_id);
    }
    active_fb_id = plane_layers[0].fb_id;
    frame_count++;
    if (is_mixed) {
        mixed_frame_count++;
    } else {
        device_frame_count++;
    }
    if ((frame_count % 2400) == 0) {
        ALOGI("presented frame #%" PRIu64 " (planes=%zu dev=%" PRIu64 " mix=%" PRIu64 " cli=%" PRIu64 " ebusy=%" PRIu64 ")",
              frame_count, plane_layers.size(), device_frame_count, mixed_frame_count, client_frame_count, ebusy_count);
    }
    flush_retired_unlocked();
    return out_fence;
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
        } else if (fb.modifier != 0) {
            // UBWC 压缩缓冲无法按线性 RGB 采样判黑，跳过首 2 帧后即放行启动动画
            if (boot_black_skipped_ < 2) {
                boot_black_skipped_++;
                return -1;
            }
            boot_splash_active_ = false;
        } else {
            if (acquire_fence >= 0) {
                // 启动动画首帧可能还在 GPU 上写入，此时不能检查像素或阻塞合成线程数秒。
                if (!wait_fence_fd_ms(acquire_fence, 100)) return -1;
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
        // 同步提交时内核会在 ioctl 内等待 GPU，亮屏首帧用有上限的等待。
        if (modeset_done && prop_plane_in_fence != 0) {
            plane_in_fence = acquire_fence;
        } else if (!wait_fence_fd_ms(acquire_fence, 100)) {
            ALOGW("clientTarget acquire fence timed out before presentation");
            return -1;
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
        if (allow_modeset || ctm_dirty_) {
            if (prop_crtc_degamma_lut) {
                drmModeAtomicAddProperty(r, crtc_id, prop_crtc_degamma_lut, degamma_lut_blob_id);
            }
            if (prop_crtc_ctm) {
                drmModeAtomicAddProperty(r, crtc_id, prop_crtc_ctm, ctm_blob_id);
            }
            if (prop_crtc_gamma_lut) {
                drmModeAtomicAddProperty(r, crtc_id, prop_crtc_gamma_lut, gamma_lut_blob_id);
            }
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
        if (!planes.empty()) {
            const DrmPlaneInfo& p0 = planes[0];
            if (p0.has_zpos) drmModeAtomicAddProperty(r, p0.plane_id, p0.prop_zpos, 0);
            if (p0.has_alpha) drmModeAtomicAddProperty(r, p0.plane_id, p0.prop_alpha, 0xffff);
            if (p0.has_blend_mode) drmModeAtomicAddProperty(r, p0.plane_id, p0.prop_blend_mode, p0.blend_none);
            if (p0.has_rotation) drmModeAtomicAddProperty(r, p0.plane_id, p0.prop_rotation, 1);
            // 切回单平面客户端合成时关闭其余主屏叠加平面（保留给 Writeback 的末位平面不触碰）。
            const size_t lim = primary_plane_limit_unlocked();
            for (size_t i = 1; i < lim; i++) {
                add_plane_props(r, planes[i], crtc_id, nullptr, false);
            }
        }
        return r;
    };

    int32_t out_fence = -1;
    int ret = -1;
    int commit_errno = 0;
    const bool need_modeset = !modeset_done.load();
    if (need_modeset) {
        // 唤醒首帧必须完成翻转，后续帧恢复非阻塞提交和 120 Hz 节奏。
        drmModeAtomicReqPtr req = build_atomic_req(need_modeset, &out_fence);
        if (!req) return -1;
        ret = drmModeAtomicCommit(fd, req, need_modeset ? DRM_MODE_ATOMIC_ALLOW_MODESET : 0, nullptr);
        commit_errno = errno;
        drmModeAtomicFree(req);
    } else {
        if (prev_out_fence >= 0) {
            struct pollfd pfd { prev_out_fence, POLLIN, 0 };
            int pr = poll(&pfd, 1, 0);
            if (pr == 0) {
                if (wait_fence_fd_ms(prev_out_fence, 36)) {
                    close(prev_out_fence);
                    prev_out_fence = -1;
                }
            } else if (pr > 0) {
                close(prev_out_fence);
                prev_out_fence = -1;
            }
        }
        drmModeAtomicReqPtr req = build_atomic_req(false, &out_fence);
        if (!req) return -1;
        ret = drmModeAtomicCommit(fd, req, DRM_MODE_ATOMIC_NONBLOCK, nullptr);
        commit_errno = errno;
        drmModeAtomicFree(req);
        if (ret != 0 && commit_errno == EBUSY) {
            const int64_t deadline = monotonic_ns() + 36000000LL;
            int retries = 0;
            if (prev_out_fence >= 0) {
                if (wait_fence_fd_ms(prev_out_fence, 36)) {
                    close(prev_out_fence);
                    prev_out_fence = -1;
                }
            }
            while (ret != 0 && commit_errno == EBUSY && monotonic_ns() < deadline) {
                usleep(100);
                retries++;
                if (out_fence >= 0) close(out_fence);
                out_fence = -1;
                drmModeAtomicReqPtr nreq = build_atomic_req(false, &out_fence);
                if (!nreq) break;
                ret = drmModeAtomicCommit(fd, nreq, DRM_MODE_ATOMIC_NONBLOCK, nullptr);
                commit_errno = errno;
                drmModeAtomicFree(nreq);
            }
            if (ret != 0 || retries > 3) {
                ebusy_count++;
            }
        }
        if (ret != 0 && commit_errno == EINVAL) {
            if (out_fence >= 0) close(out_fence);
            out_fence = -1;
            if (!wait_fence_fd_ms(plane_in_fence, 100)) {
                ALOGW("dropping unfinished frame before modeset retry");
                return -1;
            }
            plane_in_fence = -1;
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
    ctm_dirty_ = false;
    active_fb_ids.clear();
    active_fb_ids.push_back(fb.fb_id);
    active_fb_id = fb.fb_id;
    frame_count++;
    client_frame_count++;

    // 首帧提交使用同步 modeset，返回时当前用户的画面已经交给扫描引擎。
    if (need_modeset) {
        apply_brightness_unlocked();
        ALOGI("display first frame fb=%u", fb.fb_id);
    }
    if ((frame_count % 2400) == 0) {
        ALOGI("presented frame #%" PRIu64 " (client fb=%u dev=%" PRIu64 " mix=%" PRIu64 " cli=%" PRIu64 " ebusy=%" PRIu64 ")",
              frame_count, fb.fb_id, device_frame_count, mixed_frame_count, client_frame_count, ebusy_count);
    }
    flush_retired_unlocked();
    return out_fence;
}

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

bool DrmDisplay::set_power(bool on) {
    std::lock_guard<std::mutex> lk(drm_mtx);
    if (on == powered_on.load()) return true;

    // 唤醒只接受新提交的客户帧。第一次 present 同时启用 CRTC 和图层，
    // 不复用息屏前的应用画面，不提交额外的常驻黑帧。
    if (!on && modeset_done.load()) {
        // 先关闭背光再停 DSI 视频流与面板电源，避免 170ms modeset 拆链期间面板闪白。
        if (applied_brightness_ != 0) {
            write_sysfs_str("/sys/class/backlight/ktz8866-backlight/brightness", "0");
            applied_brightness_ = 0;
        }
        drmModeAtomicReqPtr req = drmModeAtomicAlloc();
        if (!req) return false;
        if (!planes.empty()) {
            for (const auto& p : planes) {
                drmModeAtomicAddProperty(req, p.plane_id, p.prop_fb_id, 0);
                drmModeAtomicAddProperty(req, p.plane_id, p.prop_crtc_id, 0);
            }
        } else {
            drmModeAtomicAddProperty(req, plane_id, prop_plane_fb_id, 0);
            drmModeAtomicAddProperty(req, plane_id, prop_plane_crtc_id, 0);
        }
        drmModeAtomicAddProperty(req, conn_id, prop_conn_crtc_id, 0);
        drmModeAtomicAddProperty(req, crtc_id, prop_crtc_active, 0);
        drmModeAtomicAddProperty(req, crtc_id, prop_crtc_mode_id, 0);
        int ret = drmModeAtomicCommit(fd, req, DRM_MODE_ATOMIC_ALLOW_MODESET, nullptr);
        drmModeAtomicFree(req);
        if (ret) {
            ALOGE("display power off: %s", strerror(errno));
            return false;
        }
        // DRM 已依次通知触控、关背光和停流。亮度归零保证下次只在首帧后点亮。
        write_sysfs_str("/sys/class/backlight/ktz8866-backlight/brightness", "0");
        applied_brightness_ = 0;
        modeset_done.store(false);
        boot_splash_active_ = false;
        active_fb_ids.clear();
        active_fb_id = 0;
        if (prev_out_fence >= 0) close(prev_out_fence);
        prev_out_fence = -1;
        flush_retired_unlocked();
    }
    apply_display_perf_floors(on);
    powered_on.store(on);
    return true;
}

void DrmDisplay::apply_brightness_unlocked() {
    if (applied_brightness_ == last_brightness_) return;
    char value[16];
    snprintf(value, sizeof(value), "%d", last_brightness_);
    if (write_sysfs_str("/sys/class/backlight/ktz8866-backlight/brightness", value)) {
        applied_brightness_ = last_brightness_;
    } else {
        ALOGE("backlight write: %s", strerror(errno));
    }
}

void DrmDisplay::set_brightness(float b) {
    std::lock_guard<std::mutex> lk(drm_mtx);
    if (!(b > 0.0f)) {
        // Android 熄屏/降到 0 亮度时立即熄灭背光，同时保留 last_brightness_ 供下次唤醒恢复。
        if (powered_on && modeset_done && applied_brightness_ != 0) {
            if (write_sysfs_str("/sys/class/backlight/ktz8866-backlight/brightness", "0")) {
                applied_brightness_ = 0;
            }
        }
        return;
    }
    b = std::min(b, 1.0f);
    // KTZ8866 在 BL_CFG1=0x33（硬件指数映射，I_out ∝ 1.003040572^code，500:1 动态范围）下的
    // 精确解析反函数，使 Android 线性亮度输入 b∈(0,1] 对应线性物理光输出，全程平滑无折点。
    static const float kInvLog500 = 1.0f / logf(500.0f);
    const float mapped = 2047.0f * logf(1.0f + 499.0f * b) * kInvLog500;
    last_brightness_ = std::clamp((int)lroundf(mapped), 1, 2047);
    if (powered_on && modeset_done) apply_brightness_unlocked();
}

void DrmDisplay::commit_ctm_only_unlocked() {
    if (fd < 0 || !powered_on || !modeset_done || !ctm_dirty_) return;
    if (prev_out_fence >= 0) {
        (void)wait_fence_fd_ms(prev_out_fence, 20);
    }
    drmModeAtomicReqPtr req = drmModeAtomicAlloc();
    if (!req) return;
    if (prop_crtc_degamma_lut) {
        drmModeAtomicAddProperty(req, crtc_id, prop_crtc_degamma_lut, degamma_lut_blob_id);
    }
    if (prop_crtc_ctm) {
        drmModeAtomicAddProperty(req, crtc_id, prop_crtc_ctm, ctm_blob_id);
    }
    if (prop_crtc_gamma_lut) {
        drmModeAtomicAddProperty(req, crtc_id, prop_crtc_gamma_lut, gamma_lut_blob_id);
    }
    int ret = drmModeAtomicCommit(fd, req, DRM_MODE_ATOMIC_NONBLOCK, nullptr);
    drmModeAtomicFree(req);
    if (ret == 0) {
        ctm_dirty_ = false;
    }
}

/* DPU6 Writeback (wb_2) 虚拟时序与尺寸上限（主线 dpu_6_0_sm8250.h maxlinewidth=4096） */
static constexpr int32_t  kWbMaxDimension     = 4096;
static constexpr uint32_t kWbDefaultRefreshHz = 60;
static constexpr uint16_t kWbHFrontPorch      = 16;
static constexpr uint16_t kWbHSyncWidth       = 16;
static constexpr uint16_t kWbHBackPorch       = 32;
static constexpr uint16_t kWbVFrontPorch      = 4;
static constexpr uint16_t kWbVSyncWidth       = 4;
static constexpr uint16_t kWbVBackPorch       = 8;
static constexpr int      kWbFenceTimeoutMs   = 50;

bool DrmDisplay::setup_writeback_unlocked(int32_t w, int32_t h) {
    if (!wb_supported || fd < 0 || w <= 0 || h <= 0 || w > kWbMaxDimension || h > kWbMaxDimension || planes.size() < 2) {
        return false;
    }
    if (wb_active) teardown_writeback_unlocked();

    /* 先将主屏末位平面从 crtc-0 腾出，避免与 Writeback crtc-1 产生平面争用 */
    if (powered_on && modeset_done) {
        const DrmPlaneInfo& wb_plane = planes.back();
        drmModeAtomicReqPtr detach = drmModeAtomicAlloc();
        if (detach) {
            add_plane_props(detach, wb_plane, crtc_id, nullptr, false);
            (void)drmModeAtomicCommit(fd, detach, 0, nullptr);
            drmModeAtomicFree(detach);
        }
    }

    drmModeModeInfo wb_mode {};
    wb_mode.hdisplay    = (uint16_t)w;
    wb_mode.hsync_start = (uint16_t)(w + kWbHFrontPorch);
    wb_mode.hsync_end   = (uint16_t)(wb_mode.hsync_start + kWbHSyncWidth);
    wb_mode.htotal      = (uint16_t)(wb_mode.hsync_end + kWbHBackPorch);
    wb_mode.vdisplay    = (uint16_t)h;
    wb_mode.vsync_start = (uint16_t)(h + kWbVFrontPorch);
    wb_mode.vsync_end   = (uint16_t)(wb_mode.vsync_start + kWbVSyncWidth);
    wb_mode.vtotal      = (uint16_t)(wb_mode.vsync_end + kWbVBackPorch);
    wb_mode.vrefresh    = kWbDefaultRefreshHz;
    wb_mode.clock       = (uint32_t)(((uint64_t)wb_mode.htotal * wb_mode.vtotal * kWbDefaultRefreshHz) / 1000ULL);
    snprintf(wb_mode.name, sizeof(wb_mode.name), "%dx%d_wb", w, h);

    uint32_t blob_id = 0;
    if (drmModeCreatePropertyBlob(fd, &wb_mode, sizeof(wb_mode), &blob_id) != 0 || blob_id == 0) {
        ALOGE("DPU Writeback mode blob(%dx%d) failed: %s", w, h, strerror(errno));
        return false;
    }

    wb_mode_blob_id = blob_id;
    wb_width = w;
    wb_height = h;
    wb_active = true;
    wb_modeset_done = false;
    ALOGI("DPU6 Writeback virtual display created (%dx%d conn=%u crtc=%u plane=%u)",
          w, h, wb_conn_id, wb_crtc_id, planes.back().plane_id);
    return true;
}

void DrmDisplay::teardown_writeback_unlocked() {
    if (!wb_active) return;
    if (wb_prev_out_fence >= 0) {
        (void)wait_fence_fd_ms(wb_prev_out_fence, 50);
        close(wb_prev_out_fence);
        wb_prev_out_fence = -1;
    }
    if (fd >= 0 && wb_modeset_done) {
        drmModeAtomicReqPtr req = drmModeAtomicAlloc();
        if (req) {
            add_plane_props(req, planes.back(), wb_crtc_id, nullptr, false);
            drmModeAtomicAddProperty(req, wb_conn_id, prop_wb_conn_crtc_id, 0);
            drmModeAtomicAddProperty(req, wb_conn_id, prop_wb_fb_id, 0);
            drmModeAtomicAddProperty(req, wb_crtc_id, prop_wb_crtc_active, 0);
            drmModeAtomicAddProperty(req, wb_crtc_id, prop_wb_crtc_mode_id, 0);
            (void)drmModeAtomicCommit(fd, req, DRM_MODE_ATOMIC_ALLOW_MODESET, nullptr);
            drmModeAtomicFree(req);
        }
    }
    if (wb_mode_blob_id && fd >= 0) {
        drmModeDestroyPropertyBlob(fd, wb_mode_blob_id);
        wb_mode_blob_id = 0;
    }
    destroy_fb_unlocked(wb_out_fb);
    for (auto& fb : wb_slots) destroy_fb_unlocked(fb);
    wb_active = false;
    wb_modeset_done = false;
    wb_width = 0;
    wb_height = 0;
    ALOGI("DPU6 Writeback virtual display destroyed");
}

int DrmDisplay::present_writeback_unlocked(const DrmFb& src_fb, int src_fence,
                                           const DrmFb& dst_fb, int dst_fence) {
    if (!wb_active || fd < 0 || src_fb.fb_id == 0 || dst_fb.fb_id == 0 || planes.size() < 2) {
        return -1;
    }
    if (dst_fence >= 0) {
        (void)wait_fence_fd_ms(dst_fence, kWbFenceTimeoutMs);
    }
    if (wb_prev_out_fence >= 0) {
        (void)wait_fence_fd_ms(wb_prev_out_fence, kWbFenceTimeoutMs);
        close(wb_prev_out_fence);
        wb_prev_out_fence = -1;
    }

    const DrmPlaneInfo& wb_plane = planes.back();
    DrmPlaneLayer pl {};
    pl.fb_id      = src_fb.fb_id;
    pl.in_fence   = src_fence;
    pl.src_x      = 0;
    pl.src_y      = 0;
    pl.src_w      = src_fb.width << 16;
    pl.src_h      = src_fb.height << 16;
    pl.crtc_x     = 0;
    pl.crtc_y     = 0;
    pl.crtc_w     = (uint32_t)wb_width;
    pl.crtc_h     = (uint32_t)wb_height;
    pl.zpos       = 0;
    pl.alpha      = 0xffff;
    pl.blend_mode = DRM_LAYER_BLEND_NONE;
    pl.rotation   = DRM_MODE_ROTATE_0;

    int32_t out_fence = -1;
    drmModeAtomicReqPtr req = drmModeAtomicAlloc();
    if (!req) return -1;
    drmModeAtomicAddProperty(req, wb_conn_id, prop_wb_conn_crtc_id, wb_crtc_id);
    drmModeAtomicAddProperty(req, wb_conn_id, prop_wb_fb_id, dst_fb.fb_id);
    if (prop_wb_out_fence) {
        drmModeAtomicAddProperty(req, wb_conn_id, prop_wb_out_fence,
                                 (uint64_t)(uintptr_t)&out_fence);
    }
    drmModeAtomicAddProperty(req, wb_crtc_id, prop_wb_crtc_active, 1);
    drmModeAtomicAddProperty(req, wb_crtc_id, prop_wb_crtc_mode_id, wb_mode_blob_id);
    add_plane_props(req, wb_plane, wb_crtc_id, &pl, true);

    uint32_t flags = wb_modeset_done ? DRM_MODE_ATOMIC_NONBLOCK : DRM_MODE_ATOMIC_ALLOW_MODESET;
    int ret = drmModeAtomicCommit(fd, req, flags, nullptr);
    drmModeAtomicFree(req);
    if (ret != 0 && wb_modeset_done) {
        /* 某些帧切分辨率或首帧后写回需重新带 ALLOW_MODESET */
        if (out_fence >= 0) close(out_fence);
        out_fence = -1;
        req = drmModeAtomicAlloc();
        if (!req) return -1;
        drmModeAtomicAddProperty(req, wb_conn_id, prop_wb_conn_crtc_id, wb_crtc_id);
        drmModeAtomicAddProperty(req, wb_conn_id, prop_wb_fb_id, dst_fb.fb_id);
        if (prop_wb_out_fence) {
            drmModeAtomicAddProperty(req, wb_conn_id, prop_wb_out_fence,
                                     (uint64_t)(uintptr_t)&out_fence);
        }
        drmModeAtomicAddProperty(req, wb_crtc_id, prop_wb_crtc_active, 1);
        drmModeAtomicAddProperty(req, wb_crtc_id, prop_wb_crtc_mode_id, wb_mode_blob_id);
        add_plane_props(req, wb_plane, wb_crtc_id, &pl, true);
        ret = drmModeAtomicCommit(fd, req, DRM_MODE_ATOMIC_ALLOW_MODESET, nullptr);
        drmModeAtomicFree(req);
    }
    if (ret != 0) {
        ALOGW("DPU6 Writeback commit(%dx%d) failed: %s", wb_width, wb_height, strerror(errno));
        if (out_fence >= 0) close(out_fence);
        return -1;
    }
    wb_modeset_done = true;
    if (out_fence >= 0) {
        wb_prev_out_fence = dup(out_fence);
    }
    return out_fence;
}
