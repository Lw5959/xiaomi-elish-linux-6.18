#include "drm_display.h"

#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>

static constexpr float kDfSaturateSCurve = 0.12f;
static constexpr float kDfGameSCurve     = 0.14f;
static constexpr float kDfSatToSCurveK   = 0.64f;

DrmDisplay g_drm;

uint32_t DrmDisplay::find_prop(uint32_t obj_id, uint32_t obj_type, const char* name) {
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

uint32_t DrmDisplay::find_prop_enum(uint32_t obj_id, uint32_t obj_type, const char* name,
                                    const char* enum_name, uint64_t* out_val) {
    drmModeObjectPropertiesPtr props = drmModeObjectGetProperties(fd, obj_id, obj_type);
    if (!props) return 0;
    uint32_t found = 0;
    for (uint32_t i = 0; i < props->count_props; i++) {
        drmModePropertyPtr p = drmModeGetProperty(fd, props->props[i]);
        if (!p) continue;
        if (strcmp(p->name, name) == 0) {
            found = p->prop_id;
            if (out_val && enum_name) {
                for (int e = 0; e < p->count_enums; e++) {
                    if (strcmp(p->enums[e].name, enum_name) == 0) {
                        *out_val = (uint64_t)p->enums[e].value;
                        break;
                    }
                }
            }
            drmModeFreeProperty(p);
            break;
        }
        drmModeFreeProperty(p);
    }
    drmModeFreeObjectProperties(props);
    return found;
}

bool DrmDisplay::init() {
    const char* paths[] = { "/dev/dri/card1", "/dev/dri/card0" };
    for (int wait_i = 0; wait_i < 60; wait_i++) {
        for (const char* path : paths) {
            int f = open(path, O_RDWR | O_CLOEXEC);
            if (f < 0) continue;
            /* 必须在 drmModeGetResources 之前开启 UNIVERSAL_PLANES / ATOMIC / WRITEBACK_CONNECTORS，
             * 否则内核会隐藏 DRM_MODE_CONNECTOR_WRITEBACK 连接器导致 wb_supported=0。 */
            drmSetMaster(f);
            drmSetClientCap(f, DRM_CLIENT_CAP_UNIVERSAL_PLANES, 1);
            drmSetClientCap(f, DRM_CLIENT_CAP_ATOMIC, 1);
            (void)drmSetClientCap(f, DRM_CLIENT_CAP_WRITEBACK_CONNECTORS, 1);
            drmModeResPtr res = drmModeGetResources(f);
            if (!res || res->count_connectors == 0) {
                if (res) drmModeFreeResources(res);
                close(f);
                continue;
            }
            fd = f;
            ALOGI("opened DRM KMS device %s (conns=%d crtcs=%d)", path,
                  res->count_connectors, res->count_crtcs);

            drmModeConnectorPtr chosen = nullptr;
            uint32_t found_wb_conn = 0;
            uint32_t found_wb_possible_crtcs = 0;
            for (int i = 0; i < res->count_connectors; i++) {
                drmModeConnectorPtr c = drmModeGetConnector(fd, res->connectors[i]);
                if (!c) continue;
                if (c->connector_type == DRM_MODE_CONNECTOR_WRITEBACK && found_wb_conn == 0) {
                    found_wb_conn = c->connector_id;
                    for (int ei = 0; ei < c->count_encoders; ei++) {
                        drmModeEncoderPtr enc = drmModeGetEncoder(fd, c->encoders[ei]);
                        if (enc) {
                            found_wb_possible_crtcs |= enc->possible_crtcs;
                            drmModeFreeEncoder(enc);
                        }
                    }
                    drmModeFreeConnector(c);
                    continue;
                }
                if (c->connection == DRM_MODE_CONNECTED && c->count_modes > 0) {
                    if (!chosen || c->connector_type == DRM_MODE_CONNECTOR_DSI) {
                        if (chosen) drmModeFreeConnector(chosen);
                        chosen = c;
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
            /* 为 DPU6 Writeback-1 分配与主屏 DSI-1 独立的第二条 CRTC (crtc-1) */
            if (found_wb_conn != 0) {
                for (int i = 0; i < res->count_crtcs; i++) {
                    if (res->crtcs[i] == crtc_id) continue;
                    if (found_wb_possible_crtcs == 0 || (found_wb_possible_crtcs & (1u << i))) {
                        wb_conn_id = found_wb_conn;
                        wb_crtc_id = res->crtcs[i];
                        break;
                    }
                }
            }
            drmModeFreeConnector(chosen);
            drmModeFreeResources(res);

            drmModePlaneResPtr pres = drmModeGetPlaneResources(fd);
            planes.clear();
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
                        DrmPlaneInfo pinfo {};
                        pinfo.plane_id       = pl->plane_id;
                        pinfo.type           = ptype;
                        pinfo.prop_fb_id     = find_prop(pl->plane_id, DRM_MODE_OBJECT_PLANE, "FB_ID");
                        pinfo.prop_in_fence  = find_prop(pl->plane_id, DRM_MODE_OBJECT_PLANE, "IN_FENCE_FD");
                        pinfo.prop_crtc_id   = find_prop(pl->plane_id, DRM_MODE_OBJECT_PLANE, "CRTC_ID");
                        pinfo.prop_src_x     = find_prop(pl->plane_id, DRM_MODE_OBJECT_PLANE, "SRC_X");
                        pinfo.prop_src_y     = find_prop(pl->plane_id, DRM_MODE_OBJECT_PLANE, "SRC_Y");
                        pinfo.prop_src_w     = find_prop(pl->plane_id, DRM_MODE_OBJECT_PLANE, "SRC_W");
                        pinfo.prop_src_h     = find_prop(pl->plane_id, DRM_MODE_OBJECT_PLANE, "SRC_H");
                        pinfo.prop_crtc_x    = find_prop(pl->plane_id, DRM_MODE_OBJECT_PLANE, "CRTC_X");
                        pinfo.prop_crtc_y    = find_prop(pl->plane_id, DRM_MODE_OBJECT_PLANE, "CRTC_Y");
                        pinfo.prop_crtc_w    = find_prop(pl->plane_id, DRM_MODE_OBJECT_PLANE, "CRTC_W");
                        pinfo.prop_crtc_h    = find_prop(pl->plane_id, DRM_MODE_OBJECT_PLANE, "CRTC_H");
                        pinfo.prop_zpos      = find_prop(pl->plane_id, DRM_MODE_OBJECT_PLANE, "zpos");
                        pinfo.prop_alpha     = find_prop(pl->plane_id, DRM_MODE_OBJECT_PLANE, "alpha");
                        pinfo.prop_rotation  = find_prop(pl->plane_id, DRM_MODE_OBJECT_PLANE, "rotation");
                        pinfo.prop_blend_mode = find_prop_enum(pl->plane_id, DRM_MODE_OBJECT_PLANE,
                                                               "pixel blend mode", "None", &pinfo.blend_none);
                        find_prop_enum(pl->plane_id, DRM_MODE_OBJECT_PLANE,
                                       "pixel blend mode", "Pre-multiplied", &pinfo.blend_premulti);
                        find_prop_enum(pl->plane_id, DRM_MODE_OBJECT_PLANE,
                                       "pixel blend mode", "Coverage", &pinfo.blend_coverage);
                        pinfo.has_zpos       = pinfo.prop_zpos != 0;
                        pinfo.has_alpha      = pinfo.prop_alpha != 0;
                        pinfo.has_blend_mode = pinfo.prop_blend_mode != 0;
                        pinfo.has_rotation   = pinfo.prop_rotation != 0;
                        // 支持 NV12 的平面为 VIG 管线，具备 QSEED3 硬件缩放与 YUV 色彩空间转换能力。
                        for (uint32_t f = 0; f < pl->count_formats; f++) {
                            if (pl->formats[f] == E6_DRM_FORMAT_NV12) {
                                pinfo.has_yuv_scaler = true;
                                break;
                            }
                        }
                        if (ptype == DRM_PLANE_TYPE_PRIMARY) {
                            plane_id = pl->plane_id;
                            planes.insert(planes.begin(), pinfo);
                        } else if (ptype == DRM_PLANE_TYPE_OVERLAY || ptype == DRM_PLANE_TYPE_CURSOR) {
                            planes.push_back(pinfo);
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
            prop_crtc_out_fence   = find_prop(crtc_id, DRM_MODE_OBJECT_CRTC, "OUT_FENCE_PTR");
            prop_crtc_degamma_lut = find_prop(crtc_id, DRM_MODE_OBJECT_CRTC, "DEGAMMA_LUT");
            prop_crtc_ctm         = find_prop(crtc_id, DRM_MODE_OBJECT_CRTC, "CTM");
            prop_crtc_gamma_lut   = find_prop(crtc_id, DRM_MODE_OBJECT_CRTC, "GAMMA_LUT");
            panel_is_boe_         = elish_qdcm::detect_boe_panel_from_cmdline();
            if (prop_crtc_degamma_lut && prop_crtc_gamma_lut) {
                std::vector<elish_qdcm::DrmColorLutEntry> igc(elish_qdcm::kDpuDegammaLutSize);
                std::vector<elish_qdcm::DrmColorLutEntry> gc(elish_qdcm::kDpuGammaLutSize);
                elish_qdcm::fill_srgb_degamma_lut(igc.data(), (uint32_t)igc.size());
                elish_qdcm::fill_srgb_gamma_lut(gc.data(), (uint32_t)gc.size());
                if (drmModeCreatePropertyBlob(fd, igc.data(),
                        igc.size() * sizeof(elish_qdcm::DrmColorLutEntry),
                        &srgb_degamma_blob_id_) != 0) {
                    srgb_degamma_blob_id_ = 0;
                }
                if (drmModeCreatePropertyBlob(fd, gc.data(),
                        gc.size() * sizeof(elish_qdcm::DrmColorLutEntry),
                        &srgb_gamma_blob_id_) != 0) {
                    srgb_gamma_blob_id_ = 0;
                }
            }
            if (prop_crtc_ctm) {
                char qdcm_prop[PROP_VALUE_MAX] = {};
                __system_property_get("persist.elish618.qdcm", qdcm_prop);
                qdcm_disabled_ = (strcmp(qdcm_prop, "off") == 0 || strcmp(qdcm_prop, "0") == 0);
                if (qdcm_disabled_) {
                    color_profile_ = elish_qdcm::PanelProfile::NATIVE;
                } else if (strcmp(qdcm_prop, "srgb") == 0) {
                    color_profile_ = elish_qdcm::PanelProfile::SRGB;
                } else if (strcmp(qdcm_prop, "p3") == 0) {
                    color_profile_ = elish_qdcm::PanelProfile::DISPLAY_P3;
                } else if (strcmp(qdcm_prop, "d65") == 0) {
                    color_profile_ = elish_qdcm::PanelProfile::D65_WHITE;
                } else {
                    color_profile_ = elish_qdcm::PanelProfile::NATIVE;
                }
                rebuild_ctm_blob_unlocked();
            }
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

            if (wb_conn_id != 0 && wb_crtc_id != 0 && planes.size() >= 2) {
                prop_wb_conn_crtc_id = find_prop(wb_conn_id, DRM_MODE_OBJECT_CONNECTOR, "CRTC_ID");
                prop_wb_fb_id        = find_prop(wb_conn_id, DRM_MODE_OBJECT_CONNECTOR, "WRITEBACK_FB_ID");
                prop_wb_out_fence    = find_prop(wb_conn_id, DRM_MODE_OBJECT_CONNECTOR, "WRITEBACK_OUT_FENCE_PTR");
                prop_wb_crtc_active  = find_prop(wb_crtc_id, DRM_MODE_OBJECT_CRTC, "ACTIVE");
                prop_wb_crtc_mode_id = find_prop(wb_crtc_id, DRM_MODE_OBJECT_CRTC, "MODE_ID");
                wb_supported = (prop_wb_conn_crtc_id && prop_wb_fb_id &&
                                prop_wb_crtc_active && prop_wb_crtc_mode_id);
            }

            ALOGI("DRM display ready: %dx%d@%dHz (vsync=%dns) conn=%u crtc=%u plane=%u total_planes=%zu panel=%s ctm=%u igc=%u gc=%u wb=%d(conn=%u crtc=%u)",
                  width, height, mode.vrefresh, vsync_period_ns, conn_id, crtc_id, plane_id, planes.size(),
                  panel_is_boe_ ? "boe_35_02_0b" : "csot_42_02_0a",
                  prop_crtc_ctm, prop_crtc_degamma_lut, prop_crtc_gamma_lut,
                  wb_supported ? 1 : 0, wb_conn_id, wb_crtc_id);

            slots.resize(16);
            wb_slots.resize(8);
            present_boot_splash_unlocked();
            start_df_ipc_listener();
            int rfd_ready = open("/dev/elish618_drm_ready", O_CREAT | O_WRONLY | O_CLOEXEC, 0644);
            if (rfd_ready >= 0) close(rfd_ready);
            return true;
        }
        usleep(100000);
    }
    ALOGE("no usable DRM KMS display found");
    return false;
}

void DrmDisplay::present_boot_splash_unlocked() {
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

    bool rle_loaded = false;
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
                        rle_loaded = (y > 0);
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
        if (allow_modeset || ctm_dirty_) {
            if (prop_crtc_degamma_lut) {
                drmModeAtomicAddProperty(req, crtc_id, prop_crtc_degamma_lut, degamma_lut_blob_id);
            }
            if (prop_crtc_ctm && (ctm_blob_id || ctm_dirty_)) {
                drmModeAtomicAddProperty(req, crtc_id, prop_crtc_ctm, ctm_blob_id);
            }
            if (prop_crtc_gamma_lut) {
                drmModeAtomicAddProperty(req, crtc_id, prop_crtc_gamma_lut, gamma_lut_blob_id);
            }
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

    // 延迟到 DMA-BUF 分配与 RLE 解码完成后再关闭背光，避免提前黑屏打断 UEFI 第一屏显示。
    int64_t t_mute = monotonic_ns();
    write_sysfs_str("/sys/class/backlight/ktz8866-backlight/brightness", "0");
    applied_brightness_ = 0;

    drmModeCrtcPtr cur_crtc = drmModeGetCrtc(fd, crtc_id);
    bool sw_active = (cur_crtc && cur_crtc->mode_valid);
    if (cur_crtc) drmModeFreeCrtc(cur_crtc);
    // 冷启动时由第一次原子提交接管 ABL 画面。触控随 DRM 的面板通知启动。
    bool first_boot_init = access("/dev/elish618_drm_ready", F_OK) != 0;
    int r = commit_splash(first_boot_init || !sw_active);
    int64_t t_commit = monotonic_ns();
    if (r == 0) apply_brightness_unlocked();
    int64_t t_unmute = monotonic_ns();

    auto read_sysfs_trim = [](const char* path, char* out, size_t cap) {
        out[0] = '?';
        out[1] = '\0';
        int sfd = open(path, O_RDONLY | O_CLOEXEC);
        if (sfd < 0) return;
        ssize_t n = read(sfd, out, cap - 1);
        close(sfd);
        if (n <= 0) return;
        out[n] = '\0';
        while (n > 0 && (out[n - 1] == '\n' || out[n - 1] == '\r' || out[n - 1] == ' ')) {
            out[--n] = '\0';
        }
    };
    char bl_act[16], bl_pwr[16];
    read_sysfs_trim("/sys/class/backlight/ktz8866-backlight/actual_brightness", bl_act, sizeof(bl_act));
    read_sysfs_trim("/sys/class/backlight/ktz8866-backlight/bl_power", bl_pwr, sizeof(bl_pwr));

    /* logd 在 early-init 尚未启动，同步记录一行到 /dev/kmsg 供冷启动验收核对开屏时序与背光状态 */
    int kfd = open("/dev/kmsg", O_WRONLY | O_CLOEXEC);
    if (kfd >= 0) {
        char kbuf[256];
        int kn = snprintf(kbuf, sizeof(kbuf),
                          "elish618_composer3: early splash fb=%u rle=%d first=%d sw_active=%d ret=%d commit_ms=%lld dark_ms=%lld bl=%s blp=%s\n",
                          fb_id, rle_loaded ? 1 : 0, first_boot_init ? 1 : 0,
                          sw_active ? 1 : 0, r,
                          (long long)((t_commit - t_mute) / 1000000LL),
                          (long long)((t_unmute - t_mute) / 1000000LL),
                          bl_act, bl_pwr);
        if (kn > 0) (void)write(kfd, kbuf, (size_t)kn);
        close(kfd);
    }
    if (r == 0) {
        modeset_done = true;
        ctm_dirty_ = false;
        active_fb_id = fb_id;
        boot_splash_active_ = true;
        boot_black_skipped_ = 0;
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

void DrmDisplay::destroy_fb_unlocked(DrmFb& fb) {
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

void DrmDisplay::flush_retired_unlocked() {
    for (auto it = retired_fbs.begin(); it != retired_fbs.end(); ) {
        if (it->fb_id != active_fb_id && !is_fb_active_unlocked(it->fb_id)) {
            destroy_fb_unlocked(*it);
            it = retired_fbs.erase(it);
        } else {
            ++it;
        }
    }
}

void DrmDisplay::start_df_ipc_listener() {
    df_ipc_thread_ = std::thread([this]() {
        unlink(ELISH_DF_SOCK_PATH);
        int sfd = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0);
        if (sfd < 0) {
            ALOGW("DisplayFeature IPC socket() failed: %s", strerror(errno));
            return;
        }
        struct sockaddr_un addr {};
        addr.sun_family = AF_UNIX;
        strncpy(addr.sun_path, ELISH_DF_SOCK_PATH, sizeof(addr.sun_path) - 1);
        if (bind(sfd, (struct sockaddr*)&addr, sizeof(addr)) != 0) {
            ALOGW("DisplayFeature IPC bind(%s) failed: %s", ELISH_DF_SOCK_PATH, strerror(errno));
            close(sfd);
            return;
        }
        chmod(ELISH_DF_SOCK_PATH, 0666);
        ALOGI("DisplayFeature IPC listening on %s", ELISH_DF_SOCK_PATH);
        for (;;) {
            ElishDfState st {};
            ssize_t n = recv(sfd, &st, sizeof(st), 0);
            if (n != (ssize_t)sizeof(st) || st.magic != ELISH_DF_MAGIC || st.version != ELISH_DF_VERSION) {
                continue;
            }
            {
                std::lock_guard<std::mutex> lk(drm_mtx);
                apply_df_state_unlocked(st);
                if (powered_on && modeset_done && ctm_dirty_) {
                    commit_ctm_only_unlocked();
                }
            }
            df_refresh_seq.fetch_add(1);
        }
    });
    df_ipc_thread_.detach();
}

void DrmDisplay::apply_df_state_unlocked(const ElishDfState& st) {
    df_state_ = st;
    has_df_state_ = true;
    rebuild_ctm_blob_unlocked();
    ALOGI("DPU6 DSPP updated from DisplayFeature (scheme=%d rgb=%.3f/%.3f/%.3f eye=%d paper=%d sat=%.2f gam=%.2f)",
          st.scheme, st.rgb_gain[0], st.rgb_gain[1], st.rgb_gain[2],
          st.eyecare_level, st.paper_mode, st.saturation, st.gamma_exp);
}

void DrmDisplay::rebuild_ctm_blob_unlocked() {
    if (fd < 0 || !prop_crtc_ctm) return;

    /* 决定基础色域配置：DisplayFeature 优先（相机原色直通切 sRGB），否则回落 SurfaceFlinger ColorMode */
    elish_qdcm::PanelProfile effective_profile = color_profile_;
    float s_curve = 0.0f;
    float gamma_exp = 1.0f;
    bool df_has_tuning = false;

    if (has_df_state_ && !qdcm_disabled_) {
        if (df_state_.camera_bypass) {
            effective_profile = elish_qdcm::PanelProfile::SRGB;
        } else {
            switch (df_state_.scheme) {
            case ELISH_DF_SCHEME_STANDARD:
                effective_profile = elish_qdcm::PanelProfile::SRGB;
                break;
            case ELISH_DF_SCHEME_P3:
                effective_profile = elish_qdcm::PanelProfile::DISPLAY_P3;
                break;
            case ELISH_DF_SCHEME_D65:
                effective_profile = elish_qdcm::PanelProfile::D65_WHITE;
                break;
            case ELISH_DF_SCHEME_SATURATE:
                effective_profile = elish_qdcm::PanelProfile::NATIVE;
                s_curve = kDfSaturateSCurve;
                break;
            case ELISH_DF_SCHEME_VIVID:
            default:
                effective_profile = elish_qdcm::PanelProfile::NATIVE;
                break;
            }
        }
        if (df_state_.game_enhance) s_curve = std::max(s_curve, kDfGameSCurve);
        if (df_state_.saturation > 1.02f) {
            s_curve = std::max(s_curve,
                std::clamp((df_state_.saturation - 1.0f) * kDfSatToSCurveK, 0.0f, elish_qdcm::kDsppSCurveMax));
        }
        gamma_exp = std::clamp(df_state_.gamma_exp,
                               elish_qdcm::kExpertGammaMinExp, elish_qdcm::kExpertGammaMaxExp);
        df_has_tuning =
            fabsf(df_state_.rgb_gain[0] - 1.0f) > 1e-3f ||
            fabsf(df_state_.rgb_gain[1] - 1.0f) > 1e-3f ||
            fabsf(df_state_.rgb_gain[2] - 1.0f) > 1e-3f ||
            df_state_.eyecare_level > 0 ||
            df_state_.paper_mode != ELISH_DF_PAPER_OFF ||
            df_state_.saturation < 0.99f ||
            fabsf(gamma_exp - 1.0f) > 1e-3f ||
            s_curve > 1e-3f;
    }

    const bool need_custom_gc = (fabsf(gamma_exp - 1.0f) > 1e-3f || s_curve > 1e-3f);
    const bool use_linear_luts =
        (effective_profile == elish_qdcm::PanelProfile::SRGB ||
         effective_profile == elish_qdcm::PanelProfile::DISPLAY_P3 ||
         need_custom_gc) &&
        srgb_degamma_blob_id_ != 0 && srgb_gamma_blob_id_ != 0;

    if (use_linear_luts) {
        degamma_lut_blob_id = srgb_degamma_blob_id_;
        if (need_custom_gc) {
            std::vector<elish_qdcm::DrmColorLutEntry> gc(elish_qdcm::kDpuGammaLutSize);
            elish_qdcm::fill_srgb_gamma_lut(gc.data(), (uint32_t)gc.size(), gamma_exp, s_curve);
            uint32_t new_gc = 0;
            if (drmModeCreatePropertyBlob(fd, gc.data(),
                    gc.size() * sizeof(elish_qdcm::DrmColorLutEntry), &new_gc) == 0 && new_gc != 0) {
                if (custom_gamma_blob_id_) drmModeDestroyPropertyBlob(fd, custom_gamma_blob_id_);
                custom_gamma_blob_id_ = new_gc;
                gamma_lut_blob_id = custom_gamma_blob_id_;
            } else {
                gamma_lut_blob_id = srgb_gamma_blob_id_;
            }
        } else {
            gamma_lut_blob_id = srgb_gamma_blob_id_;
        }
    } else {
        degamma_lut_blob_id = 0;
        gamma_lut_blob_id   = 0;
    }

    /* 原生直通且无任何 Android 或 DisplayFeature 调色时置 0 全硬件旁路 */
    if (effective_profile == elish_qdcm::PanelProfile::NATIVE && !has_android_ctm_ && !df_has_tuning) {
        if (ctm_blob_id != 0) {
            drmModeDestroyPropertyBlob(fd, ctm_blob_id);
            ctm_blob_id = 0;
        }
        ctm_dirty_ = true;
        return;
    }

    float panel_m[9] = {};
    elish_qdcm::get_panel_qdcm_matrix(panel_is_boe_, effective_profile, panel_m);
    if (has_df_state_ && !qdcm_disabled_ && !df_state_.camera_bypass) {
        elish_qdcm::apply_df_tuning_to_matrix(panel_m, df_state_.rgb_gain,
                                              df_state_.eyecare_level,
                                              df_state_.paper_mode,
                                              df_state_.saturation);
    }

    elish_qdcm::DrmColorCtmBlob blob {};
    if (!elish_qdcm::compose_dpu_ctm(panel_m, has_android_ctm_ ? android_ctm16_ : nullptr, &blob)) {
        elish_qdcm::compose_dpu_ctm(panel_m, nullptr, &blob);
    }
    uint32_t new_blob = 0;
    if (drmModeCreatePropertyBlob(fd, &blob, sizeof(blob), &new_blob) == 0 && new_blob != 0) {
        if (ctm_blob_id) {
            drmModeDestroyPropertyBlob(fd, ctm_blob_id);
        }
        ctm_blob_id = new_blob;
        ctm_dirty_ = true;
    }
}

void DrmDisplay::set_color_profile_unlocked(elish_qdcm::PanelProfile profile) {
    if (qdcm_disabled_) profile = elish_qdcm::PanelProfile::NATIVE;
    if (color_profile_ == profile) return;
    color_profile_ = profile;
    rebuild_ctm_blob_unlocked();
    ALOGI("DPU1 QDCM color profile switched -> %d (panel=%s blob=%u)",
          (int)profile, panel_is_boe_ ? "boe" : "csot", ctm_blob_id);
}

bool DrmDisplay::set_android_color_transform_unlocked(const float* m16, bool is_identity) {
    if (!prop_crtc_ctm || !m16) return false;
    if (is_identity) {
        if (has_android_ctm_) {
            has_android_ctm_ = false;
            rebuild_ctm_blob_unlocked();
        }
        return true;
    }
    float panel_m[9] = {};
    elish_qdcm::get_panel_qdcm_matrix(panel_is_boe_, color_profile_, panel_m);
    elish_qdcm::DrmColorCtmBlob test_blob {};
    if (!elish_qdcm::compose_dpu_ctm(panel_m, m16, &test_blob)) {
        /* 含负系数或平移（例如反色），硬件矩阵置回纯面板校色并让上层回退 CLIENT_ONLY */
        if (has_android_ctm_) {
            has_android_ctm_ = false;
            rebuild_ctm_blob_unlocked();
        }
        return false;
    }
    bool changed = !has_android_ctm_ || memcmp(android_ctm16_, m16, sizeof(android_ctm16_)) != 0;
    memcpy(android_ctm16_, m16, sizeof(android_ctm16_));
    has_android_ctm_ = true;
    if (changed) rebuild_ctm_blob_unlocked();
    return true;
}
