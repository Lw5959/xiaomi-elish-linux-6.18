/*
 * media_topology.cpp — Media Controller `camss` 拓扑探测、V4L2 管道生命周期、VCM 对焦与闪光灯控制
 */

#include "camera_common.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <algorithm>

namespace elish_cam {
namespace {

static std::string find_subdev_by_keyword(const char *kw) {
    DIR *dir = opendir("/sys/class/video4linux");
    if (!dir) return "";
    std::string found;
    struct dirent *de = nullptr;
    while ((de = readdir(dir)) != nullptr) {
        if (strncmp(de->d_name, "v4l-subdev", 10) != 0) continue;
        char npath[256];
        snprintf(npath, sizeof(npath), "/sys/class/video4linux/%s/name", de->d_name);
        FILE *fp = fopen(npath, "r");
        if (!fp) continue;
        char buf[128] = {};
        if (fgets(buf, sizeof(buf), fp) && strstr(buf, kw) != nullptr) {
            found = std::string("/dev/") + de->d_name;
            fclose(fp);
            break;
        }
        fclose(fp);
    }
    closedir(dir);
    return found;
}

static std::string resolve_char_devnode(uint32_t major_num, uint32_t minor_num) {
    char uevent_path[128];
    snprintf(uevent_path, sizeof(uevent_path), "/sys/dev/char/%u:%u/uevent", major_num, minor_num);
    FILE *fp = fopen(uevent_path, "r");
    if (!fp) return "";
    char line[256];
    std::string devname;
    while (fgets(line, sizeof(line), fp)) {
        if (strncmp(line, "DEVNAME=", 8) == 0) {
            devname = line + 8;
            while (!devname.empty() && (devname.back() == '\n' || devname.back() == '\r')) {
                devname.pop_back();
            }
            break;
        }
    }
    fclose(fp);
    return devname.empty() ? "" : ("/dev/" + devname);
}

static bool setup_media_link(int mfd, uint32_t src_ent, uint16_t src_pad,
                             uint32_t sink_ent, uint16_t sink_pad, uint32_t flags) {
    /* 先查询当前拓扑：主线 6.18 下 sensor->csiphy 等链路带 IMMUTABLE|ENABLED (0x3)，
     * 已处于目标状态的链路直接放行，避免清除 IMMUTABLE 标志触发内核 -EINVAL */
    struct media_v2_topology topo {};
    if (ioctl(mfd, MEDIA_IOC_G_TOPOLOGY, &topo) == 0 &&
        topo.num_pads > 0 && topo.num_links > 0) {
        std::vector<media_v2_pad> pads(topo.num_pads);
        std::vector<media_v2_link> links(topo.num_links);
        topo.ptr_entities = 0;
        topo.ptr_interfaces = 0;
        topo.ptr_pads = (uintptr_t)pads.data();
        topo.ptr_links = (uintptr_t)links.data();
        if (ioctl(mfd, MEDIA_IOC_G_TOPOLOGY, &topo) == 0) {
            uint32_t src_pad_id = 0, sink_pad_id = 0;
            for (const auto &p : pads) {
                if (p.entity_id == src_ent && p.index == src_pad) src_pad_id = p.id;
                if (p.entity_id == sink_ent && p.index == sink_pad) sink_pad_id = p.id;
            }
            if (src_pad_id && sink_pad_id) {
                for (const auto &l : links) {
                    if ((l.flags & MEDIA_LNK_FL_LINK_TYPE) == MEDIA_LNK_FL_DATA_LINK &&
                        l.source_id == src_pad_id && l.sink_id == sink_pad_id) {
                        if ((l.flags & MEDIA_LNK_FL_ENABLED) == (flags & MEDIA_LNK_FL_ENABLED)) {
                            return true;
                        }
                        flags = (l.flags & ~MEDIA_LNK_FL_ENABLED) | (flags & MEDIA_LNK_FL_ENABLED);
                        break;
                    }
                }
            }
        }
    }

    struct media_link_desc lk {};
    lk.source.entity = src_ent;
    lk.source.index = src_pad;
    lk.source.flags = MEDIA_PAD_FL_SOURCE;
    lk.sink.entity = sink_ent;
    lk.sink.index = sink_pad;
    lk.sink.flags = MEDIA_PAD_FL_SINK;
    lk.flags = flags;
    if (ioctl(mfd, MEDIA_IOC_SETUP_LINK, &lk) < 0) {
        ALOGE("MEDIA_IOC_SETUP_LINK(%u:%u -> %u:%u, flags=0x%x) failed: %s",
              src_ent, src_pad, sink_ent, sink_pad, flags, strerror(errno));
        return false;
    }
    return true;
}

static bool set_subdev_pad_fmt(const std::string &devnode, uint32_t pad,
                               uint32_t width, uint32_t height, uint32_t code) {
    int fd = open(devnode.c_str(), O_RDWR | O_CLOEXEC);
    if (fd < 0) {
        ALOGE("open(%s) failed: %s", devnode.c_str(), strerror(errno));
        return false;
    }
    struct v4l2_subdev_format fmt {};
    fmt.which = V4L2_SUBDEV_FORMAT_ACTIVE;
    fmt.pad = pad;
    fmt.format.width = width;
    fmt.format.height = height;
    fmt.format.code = code;
    fmt.format.field = V4L2_FIELD_NONE;
    fmt.format.colorspace = V4L2_COLORSPACE_SRGB;
    int rc = ioctl(fd, VIDIOC_SUBDEV_S_FMT, &fmt);
    if (rc < 0) {
        ALOGE("VIDIOC_SUBDEV_S_FMT(%s pad=%u %ux%u code=0x%x) failed: %s",
              devnode.c_str(), pad, width, height, code, strerror(errno));
    }
    close(fd);
    return rc == 0;
}

} // namespace

std::string find_flash_led_brightness_path(int *out_torch_val) {
    static const char *const kCandidates[] = {
        "/sys/class/leds/white:flash",
        "/sys/class/leds/led:flash_0",
    };
    std::string led_dir;
    for (const char *c : kCandidates) {
        std::string bpath = std::string(c) + "/brightness";
        if (access(bpath.c_str(), F_OK) == 0) {
            led_dir = c;
            break;
        }
    }
    if (led_dir.empty()) {
        DIR *d = opendir("/sys/class/leds");
        if (d) {
            struct dirent *de = nullptr;
            while ((de = readdir(d)) != nullptr) {
                if (de->d_name[0] == '.') continue;
                if (strstr(de->d_name, "flash") != nullptr &&
                    strstr(de->d_name, "switch") == nullptr) {
                    led_dir = std::string("/sys/class/leds/") + de->d_name;
                    break;
                }
            }
            closedir(d);
        }
    }
    if (led_dir.empty()) return "";

    if (out_torch_val) {
        int max_b = 255;
        FILE *mfp = fopen((led_dir + "/max_brightness").c_str(), "r");
        if (mfp) {
            int v = 0;
            if (fscanf(mfp, "%d", &v) == 1 && v > 0) max_b = v;
            fclose(mfp);
        }
        *out_torch_val = std::clamp((max_b * 2) / 5, 1, max_b);
    }
    return led_dir + "/brightness";
}

bool write_flash_torch_hw(bool enabled) {
    int torch_val = 100;
    std::string bpath = find_flash_led_brightness_path(&torch_val);
    if (bpath.empty()) return false;
    int fd = open(bpath.c_str(), O_WRONLY | O_CLOEXEC);
    if (fd < 0) {
        ALOGW("open(%s) failed: %s", bpath.c_str(), strerror(errno));
        return false;
    }
    char buf[16];
    int n = snprintf(buf, sizeof(buf), "%d\n", enabled ? torch_val : 0);
    ssize_t wr = write(fd, buf, (size_t)n);
    close(fd);
    return wr > 0;
}

bool probe_camss_routes(MediaGraphRoute routes[2]) {
    for (int m = 0; m < 8; ++m) {
        char mpath[32];
        snprintf(mpath, sizeof(mpath), "/dev/media%d", m);
        int mfd = open(mpath, O_RDWR | O_CLOEXEC);
        if (mfd < 0) continue;

        struct media_device_info minfo {};
        if (ioctl(mfd, MEDIA_IOC_DEVICE_INFO, &minfo) < 0 ||
            strstr(minfo.driver, "camss") == nullptr) { close(mfd); continue; }
        struct media_v2_topology topo {};
        if (ioctl(mfd, MEDIA_IOC_G_TOPOLOGY, &topo) < 0 || topo.num_entities == 0) { close(mfd); continue; }

        std::vector<media_v2_entity> ents(topo.num_entities);
        std::vector<media_v2_interface> intfs(topo.num_interfaces);
        std::vector<media_v2_pad> pads(topo.num_pads);
        std::vector<media_v2_link> links(topo.num_links);
        topo.ptr_entities = (uintptr_t)ents.data();
        topo.ptr_interfaces = (uintptr_t)intfs.data();
        topo.ptr_pads = (uintptr_t)pads.data();
        topo.ptr_links = (uintptr_t)links.data();
        if (ioctl(mfd, MEDIA_IOC_G_TOPOLOGY, &topo) < 0) { close(mfd); continue; }

        auto find_ent_by_name = [&](const std::string &substr) -> const media_v2_entity * {
            for (const auto &e : ents) {
                if (strstr(e.name, substr.c_str()) != nullptr) return &e;
            }
            return nullptr;
        };
        auto find_ent_devnode = [&](uint32_t ent_id) -> std::string {
            for (const auto &lk : links) {
                if ((lk.flags & MEDIA_LNK_FL_LINK_TYPE) == MEDIA_LNK_FL_INTERFACE_LINK &&
                    lk.sink_id == ent_id) {
                    for (const auto &itf : intfs) {
                        if (itf.id == lk.source_id) {
                            return resolve_char_devnode(itf.devnode.major, itf.devnode.minor);
                        }
                    }
                }
            }
            return "";
        };
        auto pad_owner_ent = [&](uint32_t pad_id) -> uint32_t {
            for (const auto &p : pads) {
                if (p.id == pad_id) return p.entity_id;
            }
            return 0;
        };

        for (int cid = 0; cid < 2; ++cid) {
            const SensorSpec &spec = kSensorSpecs[cid];
            const media_v2_entity *sensor_ent = find_ent_by_name(spec.chip_match);
            if (!sensor_ent) continue;

            /* 从数据链路查找该传感器直连的 msm_csiphyX */
            uint32_t csiphy_ent_id = 0;
            for (const auto &lk : links) {
                if ((lk.flags & MEDIA_LNK_FL_LINK_TYPE) == MEDIA_LNK_FL_DATA_LINK &&
                    pad_owner_ent(lk.source_id) == sensor_ent->id) {
                    csiphy_ent_id = pad_owner_ent(lk.sink_id);
                    break;
                }
            }
            if (!csiphy_ent_id) continue;

            char csid_name[32], vfe_name[32], vid_name[32];
            snprintf(csid_name, sizeof(csid_name), "msm_csid%d", spec.csid_index);
            snprintf(vfe_name, sizeof(vfe_name), "msm_vfe%d_rdi0", spec.csid_index);
            snprintf(vid_name, sizeof(vid_name), "msm_vfe%d_video0", spec.csid_index);

            const media_v2_entity *csid_ent = find_ent_by_name(csid_name);
            const media_v2_entity *vfe_ent = find_ent_by_name(vfe_name);
            const media_v2_entity *vid_ent = find_ent_by_name(vid_name);
            if (!csid_ent || !vfe_ent || !vid_ent) continue;

            MediaGraphRoute &rt = routes[cid];
            rt.media_dev = mpath;
            rt.sensor_ent_id = sensor_ent->id;
            rt.csiphy_ent_id = csiphy_ent_id;
            rt.csid_ent_id = csid_ent->id;
            rt.vfe_ent_id = vfe_ent->id;
            rt.sensor_subdev = find_ent_devnode(sensor_ent->id);
            rt.csiphy_subdev = find_ent_devnode(csiphy_ent_id);
            rt.csid_subdev = find_ent_devnode(csid_ent->id);
            rt.vfe_subdev = find_ent_devnode(vfe_ent->id);
            rt.video_dev = find_ent_devnode(vid_ent->id);
            if (cid == 0) {
                const media_v2_entity *lens_ent = find_ent_by_name("dw9714");
                if (lens_ent) rt.lens_subdev = find_ent_devnode(lens_ent->id);
                if (rt.lens_subdev.empty()) rt.lens_subdev = find_subdev_by_keyword("dw9714");
            }
            rt.valid = !rt.sensor_subdev.empty() && !rt.csiphy_subdev.empty() &&
                       !rt.csid_subdev.empty() && !rt.vfe_subdev.empty() && !rt.video_dev.empty();
            if (rt.valid) {
                ALOGI("Camera %d (%s): %s -> %s -> %s -> %s -> %s (lens=%s)",
                      cid, spec.chip_match, rt.sensor_subdev.c_str(), rt.csiphy_subdev.c_str(),
                      rt.csid_subdev.c_str(), rt.vfe_subdev.c_str(), rt.video_dev.c_str(),
                      rt.lens_subdev.empty() ? "none" : rt.lens_subdev.c_str());
            }
        }
        close(mfd);
        return routes[0].valid || routes[1].valid;
    }
    return false;
}

static std::mutex g_cam_pipe_mtx;
static uint64_t g_last_pipe_stop_ns = 0;
static constexpr uint64_t kCameraSwitchSettleNs = 50000000ULL; /* 前后摄快切供电/CCI 稳定间隔 50ms */
static constexpr int kStartupDiscardFrames = 3;                /* 丢弃上电首 3 帧待 AE/增益生效，消除首帧白闪/残帧 */

static void disable_dynamic_media_links(const MediaGraphRoute &rt) {
    if (!rt.valid || rt.media_dev.empty()) return;
    int mfd = open(rt.media_dev.c_str(), O_RDWR | O_CLOEXEC);
    if (mfd < 0) return;
    /* sensor->csiphy 在主线 6.18 为 IMMUTABLE，只关闭动态链路 csiphy->csid 与 csid->vfe */
    (void)setup_media_link(mfd, rt.csid_ent_id, 1, rt.vfe_ent_id, 0, 0);
    (void)setup_media_link(mfd, rt.csiphy_ent_id, 1, rt.csid_ent_id, 0, 0);
    close(mfd);
}

static void stop_v4l2_pipeline_locked(ElishCameraDevice *dev) {
    /* 必须在 VIDIOC_STREAMOFF（会切断 ov13b10 与 CCI 共享电源/时钟）之前，
     * 趁 CCI 总线仍处于供电活跃态，先把 VCM 音圈柔和微步归零并关闭 lens_fd。
     * 否则归零 I2C 全部超时失败，随后 dw9714 直接断电会让音圈从对焦位硬砸回机械零点发出震响。
     */
    bool was_active = (dev->video_fd >= 0 || dev->lens_fd >= 0 || dev->sensor_fd >= 0 || dev->v4l2_streaming);
    if (dev->lens_fd >= 0) {
        set_vcm_focus_dac(dev, 0);
        uint64_t now = monotonic_ns();
        if (dev->af_vcm_busy_until_ns > now) {
            uint64_t rem_us = std::min<uint64_t>((dev->af_vcm_busy_until_ns - now) / 1000ULL, 150000ULL);
            usleep((useconds_t)rem_us);
        }
        close(dev->lens_fd);
        dev->lens_fd = -1;
    }
    if (dev->video_fd >= 0) {
        if (dev->v4l2_streaming) {
            int type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
            ioctl(dev->video_fd, VIDIOC_STREAMOFF, &type);
            dev->v4l2_streaming = false;
        }
        for (auto &b : dev->v4l2_bufs) {
            if (b.addr != MAP_FAILED && b.len > 0) munmap(b.addr, b.len);
        }
        dev->v4l2_bufs.clear();
        struct v4l2_requestbuffers req {};
        req.count = 0;
        req.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
        req.memory = V4L2_MEMORY_MMAP;
        ioctl(dev->video_fd, VIDIOC_REQBUFS, &req);
        close(dev->video_fd);
        dev->video_fd = -1;
    }
    if (dev->sensor_fd >= 0) { close(dev->sensor_fd); dev->sensor_fd = -1; }
    if (dev->cam_torch_on) {
        write_flash_torch_hw(false);
        dev->cam_torch_on = false;
    }
    if (was_active) {
        MediaGraphRoute rt;
        {
            std::lock_guard<std::mutex> lk(g_hal_mtx);
            rt = (dev->cam_id >= 0 && dev->cam_id < 2) ? g_routes[dev->cam_id] : MediaGraphRoute {};
        }
        disable_dynamic_media_links(rt);
        g_last_pipe_stop_ns = monotonic_ns();
    }
}

void stop_v4l2_pipeline(ElishCameraDevice *dev) {
    std::lock_guard<std::mutex> plk(g_cam_pipe_mtx);
    stop_v4l2_pipeline_locked(dev);
}

void set_vcm_focus_dac(ElishCameraDevice *dev, int32_t dac) {
    if (dev->lens_fd < 0) return;
    int32_t target = std::clamp(dac, dev->focus_min, dev->focus_max);
    /* 内核 dw9714 已开启硬件 LSC 阻尼 (S=0x5)；硬件斜坡执行期间芯片会静默忽略新 I2C 写入，
     * 因此禁止用户态高频微步轰炸，改用单次直写并在写入前等待上一次硬件斜坡完成。 */
    uint64_t now = monotonic_ns();
    if (dev->af_vcm_busy_until_ns > now) {
        uint64_t wait_us = std::min<uint64_t>((dev->af_vcm_busy_until_ns - now) / 1000ULL, 250000ULL);
        usleep((useconds_t)wait_us);
    }
    int32_t delta = abs(target - dev->focus_cur);
    struct v4l2_control ctrl { V4L2_CID_FOCUS_ABSOLUTE, target };
    if (ioctl(dev->lens_fd, VIDIOC_S_CTRL, &ctrl) == 0) {
        dev->focus_cur = target;
    }
    /* 按实测 DW9714/CN3927 LSC 速率 (~0.35ms/DAC + 15ms 机械阻尼余量) 推算硬件到位时刻 */
    uint64_t lsc_ns = (delta > 0)
        ? std::min<uint64_t>((uint64_t)delta * 400000ULL + 15000000ULL, 280000000ULL)
        : 0ULL;
    uint64_t done_ns = monotonic_ns() + lsc_ns;
    dev->af_vcm_busy_until_ns = done_ns;
    dev->af_move_done_ns = done_ns;
}

bool start_v4l2_pipeline(ElishCameraDevice *dev) {
    std::lock_guard<std::mutex> plk(g_cam_pipe_mtx);
    stop_v4l2_pipeline_locked(dev);

    /* 快速前后摄切换时确保 PM8008 供电轨、TITAN_TOP_GDSC 与 CCI 总线完成下电回落 */
    uint64_t now_ns = monotonic_ns();
    if (g_last_pipe_stop_ns != 0 && now_ns >= g_last_pipe_stop_ns) {
        uint64_t diff_ns = now_ns - g_last_pipe_stop_ns;
        if (diff_ns < kCameraSwitchSettleNs) {
            usleep((useconds_t)((kCameraSwitchSettleNs - diff_ns) / 1000ULL));
        }
    }

    MediaGraphRoute rt;
    {
        std::lock_guard<std::mutex> lk(g_hal_mtx);
        ensure_probed_locked();
        rt = g_routes[dev->cam_id];
    }
    if (!rt.valid) {
        ALOGE("Camera %d route is not available", dev->cam_id);
        return false;
    }

    const SensorSpec &spec = kSensorSpecs[dev->cam_id];

    auto try_open_and_stream = [&](uint32_t try_w, uint32_t try_h) -> bool {
        for (int attempt = 0; attempt < 2; ++attempt) {
            if (attempt > 0) {
                usleep(60000);
            }
            int mfd = open(rt.media_dev.c_str(), O_RDWR | O_CLOEXEC);
            if (mfd < 0) {
                ALOGE("open(%s) failed: %s", rt.media_dev.c_str(), strerror(errno));
                return false;
            }
            bool ok = setup_media_link(mfd, rt.sensor_ent_id, 0, rt.csiphy_ent_id, 0, MEDIA_LNK_FL_ENABLED) &&
                      setup_media_link(mfd, rt.csiphy_ent_id, 1, rt.csid_ent_id, 0, MEDIA_LNK_FL_ENABLED) &&
                      setup_media_link(mfd, rt.csid_ent_id, 1, rt.vfe_ent_id, 0, MEDIA_LNK_FL_ENABLED);
            close(mfd);
            if (!ok) continue;

            if (!set_subdev_pad_fmt(rt.sensor_subdev, 0, try_w, try_h, spec.mbus_code) ||
                !set_subdev_pad_fmt(rt.csiphy_subdev, 0, try_w, try_h, spec.mbus_code) ||
                !set_subdev_pad_fmt(rt.csiphy_subdev, 1, try_w, try_h, spec.mbus_code) ||
                !set_subdev_pad_fmt(rt.csid_subdev, 0, try_w, try_h, spec.mbus_code) ||
                !set_subdev_pad_fmt(rt.csid_subdev, 1, try_w, try_h, spec.mbus_code) ||
                !set_subdev_pad_fmt(rt.vfe_subdev, 0, try_w, try_h, spec.mbus_code) ||
                !set_subdev_pad_fmt(rt.vfe_subdev, 1, try_w, try_h, spec.mbus_code)) {
                disable_dynamic_media_links(rt);
                continue;
            }

            dev->video_fd = open(rt.video_dev.c_str(), O_RDWR | O_NONBLOCK | O_CLOEXEC);
            if (dev->video_fd < 0) {
                ALOGE("open(%s) failed: %s", rt.video_dev.c_str(), strerror(errno));
                disable_dynamic_media_links(rt);
                continue;
            }

            struct v4l2_format vfmt {};
            vfmt.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
            vfmt.fmt.pix_mp.width = try_w;
            vfmt.fmt.pix_mp.height = try_h;
            vfmt.fmt.pix_mp.pixelformat = spec.v4l2_pixfmt;
            vfmt.fmt.pix_mp.field = V4L2_FIELD_NONE;
            vfmt.fmt.pix_mp.num_planes = 1;
            if (ioctl(dev->video_fd, VIDIOC_S_FMT, &vfmt) < 0) {
                ALOGE("VIDIOC_S_FMT(%s %ux%u) failed: %s", rt.video_dev.c_str(), try_w, try_h, strerror(errno));
                stop_v4l2_pipeline_locked(dev);
                continue;
            }
            dev->active_raw_w = vfmt.fmt.pix_mp.width;
            dev->active_raw_h = vfmt.fmt.pix_mp.height;
            dev->raw_stride = vfmt.fmt.pix_mp.plane_fmt[0].bytesperline;
            dev->raw_pixfmt = vfmt.fmt.pix_mp.pixelformat;

            /* 使用 3 帧 V4L2 环形队列（较 4 帧减少 1 帧排队延迟，降低预览与 AF 扫焦相位滞后） */
            struct v4l2_requestbuffers req {};
            req.count = 3;
            req.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
            req.memory = V4L2_MEMORY_MMAP;
            if (ioctl(dev->video_fd, VIDIOC_REQBUFS, &req) < 0 || req.count < 2) {
                ALOGE("VIDIOC_REQBUFS failed: %s", strerror(errno));
                stop_v4l2_pipeline_locked(dev);
                continue;
            }

            dev->v4l2_bufs.resize(req.count);
            bool buf_ok = true;
            for (uint32_t i = 0; i < req.count; ++i) {
                struct v4l2_plane planes[1] {};
                struct v4l2_buffer vbuf {};
                vbuf.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
                vbuf.memory = V4L2_MEMORY_MMAP;
                vbuf.index = i;
                vbuf.length = 1;
                vbuf.m.planes = planes;
                if (ioctl(dev->video_fd, VIDIOC_QUERYBUF, &vbuf) < 0) {
                    buf_ok = false;
                    break;
                }
                void *ptr = mmap(nullptr, planes[0].length, PROT_READ | PROT_WRITE, MAP_SHARED,
                                 dev->video_fd, planes[0].m.mem_offset);
                if (ptr == MAP_FAILED) {
                    buf_ok = false;
                    break;
                }
                dev->v4l2_bufs[i] = {ptr, planes[0].length};
                if (ioctl(dev->video_fd, VIDIOC_QBUF, &vbuf) < 0) {
                    buf_ok = false;
                    break;
                }
            }
            if (!buf_ok) {
                stop_v4l2_pipeline_locked(dev);
                continue;
            }

            /* 在 VIDIOC_STREAMON 之前先写入缓存/保守曝光与模拟增益：主线传感器驱动在 start_streaming
             * 内调用 v4l2_ctrl_handler_setup() 将其直接写入寄存器，彻底消除开镜首帧默认最大曝光白闪。 */
            dev->sensor_fd = open(rt.sensor_subdev.c_str(), O_RDWR | O_CLOEXEC);
            init_sensor_ae_controls(dev->cam_id, dev->sensor_fd, dev->isp);

            int type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
            if (ioctl(dev->video_fd, VIDIOC_STREAMON, &type) < 0) {
                ALOGW("VIDIOC_STREAMON(%s %ux%u attempt=%d) failed: %s",
                      rt.video_dev.c_str(), try_w, try_h, attempt, strerror(errno));
                stop_v4l2_pipeline_locked(dev);
                continue;
            }
            dev->v4l2_streaming = true;

            /* 丢弃传感器上电冷启的首 2 帧残帧，消除快速前后切换时的首帧花屏/绿屏 */
            for (int drop = 0; drop < kStartupDiscardFrames; ++drop) {
                struct pollfd dpfd { dev->video_fd, POLLIN, 0 };
                if (poll(&dpfd, 1, 250) <= 0 || !(dpfd.revents & POLLIN)) break;
                struct v4l2_plane dplanes[1] {};
                struct v4l2_buffer dbuf {};
                dbuf.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
                dbuf.memory = V4L2_MEMORY_MMAP;
                dbuf.length = 1;
                dbuf.m.planes = dplanes;
                if (ioctl(dev->video_fd, VIDIOC_DQBUF, &dbuf) == 0) {
                    ioctl(dev->video_fd, VIDIOC_QBUF, &dbuf);
                }
            }
            return true;
        }
        return false;
    };

    if (!try_open_and_stream(spec.raw_width, spec.raw_height) &&
        !try_open_and_stream(spec.raw_width / 2, spec.raw_height / 2)) {
        return false;
    }

    if (dev->cam_id == 0 && !rt.lens_subdev.empty()) {
        dev->lens_fd = open(rt.lens_subdev.c_str(), O_RDWR | O_CLOEXEC);
        if (dev->lens_fd >= 0) {
            /* 物理音圈每次上电都位于 0 位，必须从 0 开始软件微步爬坡，避免开镜首帧硬跳发出震响 */
            dev->focus_cur = 0;
            dev->af_post_settle = 0;
            dev->af_blur_streak = 0;
            dev->af_local_only = false;
            dev->af_ref_sharpness = 0.0;
            dev->af_ref_luma = 0.0;
            dev->af_last_scan_frame = 0;
            dev->af_vcm_busy_until_ns = 0;
            dev->af_move_done_ns = 0;
            dev->af_wait_frames = 0;
            dev->af_roi_valid = false;
            struct v4l2_queryctrl qfoc {};
            qfoc.id = V4L2_CID_FOCUS_ABSOLUTE;
            if (ioctl(dev->lens_fd, VIDIOC_QUERYCTRL, &qfoc) == 0 && qfoc.maximum > qfoc.minimum) {
                dev->focus_min = qfoc.minimum;
                dev->focus_max = qfoc.maximum;
            }
            int manual_dac = get_prop_int("persist.elish618.cam0.focus", -1);
            if (manual_dac >= 0) {
                set_vcm_focus_dac(dev, manual_dac);
                dev->af_scanning = false;
                dev->af_locked = true;
            } else {
                set_vcm_focus_dac(dev, 340);
                dev->af_scanning = false;
                dev->af_locked = false;
            }
            ALOGI("Camera 0 VCM lens %s ready (range=%d..%d cur=%d)",
                  rt.lens_subdev.c_str(), dev->focus_min, dev->focus_max, dev->focus_cur);
        }
    }

    ALOGI("Camera %d streaming active (%ux%u stride=%u)",
          dev->cam_id, dev->active_raw_w, dev->active_raw_h, dev->raw_stride);
    return true;
}

} // namespace elish_cam
