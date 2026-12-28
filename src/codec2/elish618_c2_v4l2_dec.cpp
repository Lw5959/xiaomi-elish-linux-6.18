#include "elish618_c2_v4l2_dec.h"
#include "../graphics/elish618_gralloc.h"

#include <C2AllocatorGralloc.h>
#include <C2PlatformSupport.h>
#include <android/log.h>
#include <arm_neon.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/eventfd.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>

#define LOG_TAG "elish618_codec2"
#define ALOGI(...) __android_log_print(ANDROID_LOG_INFO, LOG_TAG, __VA_ARGS__)
#define ALOGW(...) __android_log_print(ANDROID_LOG_WARN, LOG_TAG, __VA_ARGS__)
#define ALOGE(...) __android_log_print(ANDROID_LOG_ERROR, LOG_TAG, __VA_ARGS__)

namespace elish618 {

namespace {

static constexpr uint32_t kOutputBufCount = 8;

int xioctl(int fd, unsigned long req, void* arg) {
    int r;
    do {
        r = ioctl(fd, req, arg);
    } while (r < 0 && errno == EINTR);
    return r;
}

// 从 C2GraphicBlock 中解包底层 elish618_native_handle_t（仅借用，不关闭 fd）。
// 同时兼容 C2AllocatorGralloc 包装与直接透传 handle。
struct UnwrappedElishHandle {
    int fd = -1;
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t strideBytes = 0;
    uint32_t fourcc = 0;
    uint32_t uvOffset = 0;
    uint32_t uvStride = 0;
    uint64_t totalSize = 0;
    uint64_t bufferId = 0;
    bool valid = false;
};

UnwrappedElishHandle inspectElishHandle(const C2Handle* c2h) {
    UnwrappedElishHandle out;
    if (!c2h) return out;

    const native_handle_t* raw = nullptr;
    native_handle_t* unwrapped = nullptr;

    if (c2h->numFds == ELISH618_NUM_FDS && c2h->numInts == ELISH618_NUM_INTS &&
        static_cast<uint32_t>(c2h->data[EH_MAGIC]) == ELISH618_HANDLE_MAGIC) {
        raw = c2h;
    } else {
        unwrapped = android::UnwrapNativeCodec2GrallocHandle(c2h);
        if (unwrapped && unwrapped->numFds == ELISH618_NUM_FDS &&
            unwrapped->numInts == ELISH618_NUM_INTS &&
            static_cast<uint32_t>(unwrapped->data[EH_MAGIC]) == ELISH618_HANDLE_MAGIC) {
            raw = unwrapped;
        }
    }

    if (raw) {
        out.fd = raw->data[EH_FD];
        out.width = static_cast<uint32_t>(raw->data[EH_WIDTH]);
        out.height = static_cast<uint32_t>(raw->data[EH_HEIGHT]);
        out.strideBytes = static_cast<uint32_t>(raw->data[EH_STRIDE_BYTES]);
        out.fourcc = static_cast<uint32_t>(raw->data[EH_FOURCC]);
        out.uvOffset = static_cast<uint32_t>(raw->data[EH_UV_OFFSET]);
        out.uvStride = static_cast<uint32_t>(raw->data[EH_UV_STRIDE]);
        out.totalSize = e6_u64_from_pair(raw->data[EH_SIZE_LO], raw->data[EH_SIZE_HI]);
        out.bufferId = e6_u64_from_pair(raw->data[EH_ID_LO], raw->data[EH_ID_HI]);
        out.valid = (out.fd >= 0);
    }

    if (unwrapped) {
        native_handle_delete(unwrapped);
    }
    return out;
}

// ARM64 NEON 快速将 10-bit P010 (16-bit LE，高位有效) 单行右移 8 位转为 8-bit NV12。
void convertP010RowToNv12(const uint8_t* srcRow, uint8_t* dstRow, uint32_t byteCountDst) {
    const uint16_t* s = reinterpret_cast<const uint16_t*>(srcRow);
    uint32_t i = 0;
    for (; i + 16 <= byteCountDst; i += 16) {
        uint16x8_t v0 = vld1q_u16(s + i);
        uint16x8_t v1 = vld1q_u16(s + i + 8);
        uint8x8_t lo = vshrn_n_u16(v0, 8);
        uint8x8_t hi = vshrn_n_u16(v1, 8);
        vst1q_u8(dstRow + i, vcombine_u8(lo, hi));
    }
    for (; i < byteCountDst; ++i) {
        dstRow[i] = static_cast<uint8_t>(s[i] >> 8);
    }
}

// 检查 Annex-B 帧前 64 字节是否已包含 SPS/VPS，避免无谓重复拼接缓存 CSD
bool hasAnnexBConfigPrefix(ElishCodecId id, const uint8_t* data, size_t len) {
    size_t scan = std::min<size_t>(len, 96);
    for (size_t i = 0; i + 4 < scan; ++i) {
        size_t hdr = 0;
        if (data[i] == 0 && data[i + 1] == 0 && data[i + 2] == 1) {
            hdr = i + 3;
        } else if (data[i] == 0 && data[i + 1] == 0 && data[i + 2] == 0 && data[i + 3] == 1) {
            hdr = i + 4;
        } else {
            continue;
        }
        if (hdr >= len) break;
        if (id == ElishCodecId::Avc) {
            uint8_t nal = data[hdr] & 0x1f;
            if (nal == 7) return true;  // H.264 SPS
        } else if (id == ElishCodecId::Hevc) {
            uint8_t nal = (data[hdr] >> 1) & 0x3f;
            if (nal == 32 || nal == 33) return true;  // HEVC VPS/SPS
        } else if (id == ElishCodecId::Mpeg2) {
            if (data[hdr] == 0xB3) return true;  // MPEG-2 Sequence Header
        }
    }
    return false;
}

}  // namespace

ElishV4L2Decoder::ElishV4L2Decoder(c2_node_id_t id, std::shared_ptr<ElishV4L2Intf> intf)
    : mIntf(std::move(intf)),
      mIntfAdapter(std::make_shared<ElishV4L2ComponentInterface>(id, mIntf)) {
    mEventFd = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
}

ElishV4L2Decoder::~ElishV4L2Decoder() {
    release();
    if (mEventFd >= 0) {
        close(mEventFd);
        mEventFd = -1;
    }
}

std::shared_ptr<C2ComponentInterface> ElishV4L2Decoder::intf() {
    return mIntfAdapter;
}

void ElishV4L2Decoder::wakeWorker() {
    if (mEventFd >= 0) {
        uint64_t one = 1;
        ssize_t ignored = write(mEventFd, &one, sizeof(one));
        (void)ignored;
    }
}

void ElishV4L2Decoder::drainEventFd() {
    if (mEventFd >= 0) {
        uint64_t val = 0;
        while (read(mEventFd, &val, sizeof(val)) > 0) {}
    }
}

c2_status_t ElishV4L2Decoder::setListener_vb(
        const std::shared_ptr<Listener>& listener, c2_blocking_t /*mayBlock*/) {
    std::lock_guard<std::mutex> lk(mStateMutex);
    if (mState == State::RELEASED) return C2_BAD_STATE;
    mListener = listener;
    return C2_OK;
}

c2_status_t ElishV4L2Decoder::start() {
    std::lock_guard<std::mutex> lk(mStateMutex);
    if (mState == State::RELEASED) return C2_BAD_STATE;
    if (mState == State::RUNNING) return C2_DUPLICATE;

    {
        std::lock_guard<std::mutex> qlk(mQueueMutex);
        mFlushRequested = false;
        mStopRequested = false;
        mDrainRequested = false;
        mFlushDone = false;
        mInputQueue.clear();
        mFlushedWorks.clear();
    }

    mState = State::RUNNING;
    mWorker = std::thread(&ElishV4L2Decoder::workerLoop, this);
    return C2_OK;
}

c2_status_t ElishV4L2Decoder::stop() {
    std::thread workerToJoin;
    {
        std::lock_guard<std::mutex> lk(mStateMutex);
        if (mState == State::RELEASED) return C2_BAD_STATE;
        if (mState == State::STOPPED) return C2_OK;
        {
            std::lock_guard<std::mutex> qlk(mQueueMutex);
            mStopRequested = true;
        }
        wakeWorker();
        workerToJoin = std::move(mWorker);
        mState = State::STOPPED;
    }
    if (workerToJoin.joinable()) {
        workerToJoin.join();
    }
    return C2_OK;
}

c2_status_t ElishV4L2Decoder::reset() {
    c2_status_t st = stop();
    return (st == C2_BAD_STATE) ? C2_BAD_STATE : C2_OK;
}

c2_status_t ElishV4L2Decoder::release() {
    std::thread workerToJoin;
    {
        std::lock_guard<std::mutex> lk(mStateMutex);
        if (mState == State::RELEASED) return C2_OK;
        if (mState == State::RUNNING) {
            std::lock_guard<std::mutex> qlk(mQueueMutex);
            mStopRequested = true;
            wakeWorker();
            workerToJoin = std::move(mWorker);
        }
        mState = State::RELEASED;
        mListener.reset();
    }
    if (workerToJoin.joinable()) {
        workerToJoin.join();
    }
    return C2_OK;
}

c2_status_t ElishV4L2Decoder::queue_nb(std::list<std::unique_ptr<C2Work>>* const items) {
    if (!items) return C2_BAD_VALUE;
    {
        std::lock_guard<std::mutex> lk(mStateMutex);
        if (mState != State::RUNNING) return C2_BAD_STATE;
    }
    {
        std::lock_guard<std::mutex> qlk(mQueueMutex);
        for (auto& item : *items) {
            if (item) mInputQueue.push_back(std::move(item));
        }
        items->clear();
    }
    wakeWorker();
    return C2_OK;
}

c2_status_t ElishV4L2Decoder::announce_nb(const std::vector<C2WorkOutline>& /*items*/) {
    return C2_OMITTED;
}

c2_status_t ElishV4L2Decoder::flush_sm(
        flush_mode_t mode, std::list<std::unique_ptr<C2Work>>* const flushedWork) {
    if (mode != FLUSH_COMPONENT) return C2_OMITTED;
    {
        std::lock_guard<std::mutex> lk(mStateMutex);
        if (mState != State::RUNNING) return C2_BAD_STATE;
    }

    std::unique_lock<std::mutex> qlk(mQueueMutex);
    mFlushRequested = true;
    mFlushDone = false;
    mFlushedWorks.clear();
    wakeWorker();

    mStateCv.wait(qlk, [this] { return mFlushDone || mStopRequested; });
    if (flushedWork) {
        flushedWork->splice(flushedWork->end(), mFlushedWorks);
    } else {
        mFlushedWorks.clear();
    }
    mFlushDone = false;
    return C2_OK;
}

c2_status_t ElishV4L2Decoder::drain_nb(drain_mode_t mode) {
    if (mode == DRAIN_CHAIN) return C2_OMITTED;
    {
        std::lock_guard<std::mutex> lk(mStateMutex);
        if (mState != State::RUNNING) return C2_BAD_STATE;
    }
    {
        std::lock_guard<std::mutex> qlk(mQueueMutex);
        mDrainRequested = true;
    }
    wakeWorker();
    return C2_OK;
}

std::string ElishV4L2Decoder::findVenusDecoderNode() {
    // 扫描 /sys/class/video4linux/video*/name 定位主线 qcom-venus-decoder（不硬编码 /dev/video14）
    for (int attempt = 0; attempt < 30; ++attempt) {
        DIR* dir = opendir("/sys/class/video4linux");
        if (dir) {
            struct dirent* ent;
            while ((ent = readdir(dir)) != nullptr) {
                if (strncmp(ent->d_name, "video", 5) != 0) continue;
                std::string namePath = std::string("/sys/class/video4linux/") + ent->d_name + "/name";
                FILE* fp = fopen(namePath.c_str(), "r");
                if (!fp) continue;
                char buf[128] = {0};
                if (fgets(buf, sizeof(buf), fp)) {
                    if (strstr(buf, "qcom-venus-decoder") != nullptr) {
                        fclose(fp);
                        closedir(dir);
                        return std::string("/dev/") + ent->d_name;
                    }
                }
                fclose(fp);
            }
            closedir(dir);
        }
        usleep(100000);
    }
    return {};
}

bool ElishV4L2Decoder::openAndSetupOutput() {
    std::string node = findVenusDecoderNode();
    if (node.empty()) {
        ALOGE("%s: qcom-venus-decoder device node not found", mIntf->desc().name);
        return false;
    }

    mV4l2Fd = open(node.c_str(), O_RDWR | O_NONBLOCK | O_CLOEXEC);
    if (mV4l2Fd < 0) {
        ALOGE("%s: open(%s) failed: %s", mIntf->desc().name, node.c_str(), strerror(errno));
        return false;
    }

    // 订阅分辨率切换与 EOS 事件
    struct v4l2_event_subscription sub{};
    sub.type = V4L2_EVENT_SOURCE_CHANGE;
    if (xioctl(mV4l2Fd, VIDIOC_SUBSCRIBE_EVENT, &sub) < 0) {
        ALOGE("%s: SUBSCRIBE_EVENT(SOURCE_CHANGE) failed: %s", mIntf->desc().name, strerror(errno));
        return false;
    }
    memset(&sub, 0, sizeof(sub));
    sub.type = V4L2_EVENT_EOS;
    if (xioctl(mV4l2Fd, VIDIOC_SUBSCRIBE_EVENT, &sub) < 0) {
        ALOGW("%s: SUBSCRIBE_EVENT(EOS) failed: %s", mIntf->desc().name, strerror(errno));
    }

    uint32_t initW = std::clamp(mIntf->getOutputWidth(), mIntf->desc().minWidth, mIntf->desc().maxWidth);
    uint32_t initH = std::clamp(mIntf->getOutputHeight(), mIntf->desc().minHeight, mIntf->desc().maxHeight);
    uint32_t initBufSize = std::max(mIntf->getMaxInputBufferSize(), 2U * 1024U * 1024U);

    struct v4l2_format outFmt{};
    outFmt.type = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE;
    outFmt.fmt.pix_mp.pixelformat = mIntf->desc().v4l2Fourcc;
    outFmt.fmt.pix_mp.width = initW;
    outFmt.fmt.pix_mp.height = initH;
    outFmt.fmt.pix_mp.num_planes = 1;
    outFmt.fmt.pix_mp.plane_fmt[0].sizeimage = initBufSize;
    if (xioctl(mV4l2Fd, VIDIOC_S_FMT, &outFmt) < 0) {
        ALOGE("%s: S_FMT(OUTPUT, 0x%x) failed: %s",
              mIntf->desc().name, mIntf->desc().v4l2Fourcc, strerror(errno));
        return false;
    }

    // 默认预选 NV12（10-bit 流会在 SOURCE_CHANGE 时由驱动自动切到 P010）
    struct v4l2_format capFmt{};
    capFmt.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
    capFmt.fmt.pix_mp.pixelformat = V4L2_PIX_FMT_NV12;
    capFmt.fmt.pix_mp.width = initW;
    capFmt.fmt.pix_mp.height = initH;
    capFmt.fmt.pix_mp.num_planes = 1;
    (void)xioctl(mV4l2Fd, VIDIOC_S_FMT, &capFmt);

    struct v4l2_requestbuffers rb{};
    rb.count = kOutputBufCount;
    rb.type = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE;
    rb.memory = V4L2_MEMORY_MMAP;
    if (xioctl(mV4l2Fd, VIDIOC_REQBUFS, &rb) < 0 || rb.count == 0) {
        ALOGE("%s: REQBUFS(OUTPUT) failed: %s", mIntf->desc().name, strerror(errno));
        return false;
    }

    mOutSlots.assign(rb.count, OutSlot{});
    for (uint32_t i = 0; i < rb.count; ++i) {
        struct v4l2_buffer buf{};
        struct v4l2_plane pl{};
        buf.type = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE;
        buf.memory = V4L2_MEMORY_MMAP;
        buf.index = i;
        buf.length = 1;
        buf.m.planes = &pl;
        if (xioctl(mV4l2Fd, VIDIOC_QUERYBUF, &buf) < 0) {
            ALOGE("%s: QUERYBUF(OUTPUT %u) failed: %s", mIntf->desc().name, i, strerror(errno));
            return false;
        }
        void* p = mmap(nullptr, pl.length, PROT_READ | PROT_WRITE, MAP_SHARED,
                       mV4l2Fd, pl.m.mem_offset);
        if (p == MAP_FAILED) {
            ALOGE("%s: mmap(OUTPUT %u, len=%u) failed: %s",
                  mIntf->desc().name, i, pl.length, strerror(errno));
            return false;
        }
        mOutSlots[i].addr = p;
        mOutSlots[i].length = pl.length;
        mOutSlots[i].queued = false;
    }

    enum v4l2_buf_type type = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE;
    if (xioctl(mV4l2Fd, VIDIOC_STREAMON, &type) < 0) {
        ALOGE("%s: STREAMON(OUTPUT) failed: %s", mIntf->desc().name, strerror(errno));
        return false;
    }
    mOutStreaming = true;
    ALOGI("%s: opened %s (OUTPUT %u bufs x %zu B, fourcc=0x%x)",
          mIntf->desc().name, node.c_str(), rb.count,
          mOutSlots.empty() ? 0 : mOutSlots[0].length, mIntf->desc().v4l2Fourcc);
    return true;
}

void ElishV4L2Decoder::teardownCaptureQueue() {
    if (mV4l2Fd < 0) return;
    if (mCapStreaming) {
        enum v4l2_buf_type type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
        (void)xioctl(mV4l2Fd, VIDIOC_STREAMOFF, &type);
        mCapStreaming = false;
    }
    for (auto& s : mCapSlots) {
        if (s.addr && s.addr != MAP_FAILED) {
            munmap(s.addr, s.length);
        }
        s.addr = nullptr;
        s.length = 0;
        s.queued = false;
        s.block.reset();
        s.lastBufferId = 0;
    }
    mCapSlots.clear();

    struct v4l2_requestbuffers rb{};
    rb.count = 0;
    rb.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
    rb.memory = mCapUseDmabuf ? V4L2_MEMORY_DMABUF : V4L2_MEMORY_MMAP;
    (void)xioctl(mV4l2Fd, VIDIOC_REQBUFS, &rb);
    mCapUseDmabuf = false;
}

void ElishV4L2Decoder::closeV4l2Device() {
    teardownCaptureQueue();
    if (mV4l2Fd >= 0) {
        if (mOutStreaming) {
            enum v4l2_buf_type type = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE;
            (void)xioctl(mV4l2Fd, VIDIOC_STREAMOFF, &type);
            mOutStreaming = false;
        }
        for (auto& s : mOutSlots) {
            if (s.addr && s.addr != MAP_FAILED) {
                munmap(s.addr, s.length);
            }
        }
        mOutSlots.clear();
        close(mV4l2Fd);
        mV4l2Fd = -1;
    }
    mBlockPool.reset();
}

bool ElishV4L2Decoder::ensureBlockPool() {
    C2BlockPool::local_id_t wantedId = mIntf->getOutputBlockPoolId();
    if (mBlockPool && mBlockPoolId == wantedId) {
        return true;
    }
    std::shared_ptr<C2BlockPool> pool;
    c2_status_t err = android::GetCodec2BlockPool(wantedId, shared_from_this(), &pool);
    if (err != C2_OK || !pool) {
        // 退回基础图形缓冲池，保证 ByteBuffer / 单元测试模式也能分配 GraphicBlock
        err = android::GetCodec2BlockPool(C2BlockPool::BASIC_GRAPHIC, shared_from_this(), &pool);
        if (err != C2_OK || !pool) {
            ALOGE("%s: GetCodec2BlockPool(id=%llu) failed: %d",
                  mIntf->desc().name, static_cast<unsigned long long>(wantedId), err);
            return false;
        }
        wantedId = C2BlockPool::BASIC_GRAPHIC;
    }
    mBlockPool = std::move(pool);
    mBlockPoolId = wantedId;
    return true;
}

bool ElishV4L2Decoder::setupCaptureQueue(bool isDrc) {
    if (isDrc) {
        teardownCaptureQueue();
    }

    struct v4l2_format capFmt{};
    capFmt.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
    if (xioctl(mV4l2Fd, VIDIOC_G_FMT, &capFmt) < 0) {
        ALOGE("%s: G_FMT(CAPTURE) failed: %s", mIntf->desc().name, strerror(errno));
        return false;
    }

    // 主线 Venus 对 8-bit 流保持线性 NV12，10-bit 流保持线性 P010（不使用压缩 UBWC）
    uint32_t targetFmt = (capFmt.fmt.pix_mp.pixelformat == V4L2_PIX_FMT_P010 ||
                          capFmt.fmt.pix_mp.pixelformat == V4L2_PIX_FMT_QC10C)
            ? V4L2_PIX_FMT_P010
            : V4L2_PIX_FMT_NV12;
    if (capFmt.fmt.pix_mp.pixelformat != targetFmt) {
        capFmt.fmt.pix_mp.pixelformat = targetFmt;
        if (xioctl(mV4l2Fd, VIDIOC_S_FMT, &capFmt) < 0) {
            ALOGE("%s: S_FMT(CAPTURE, 0x%x) failed: %s",
                  mIntf->desc().name, targetFmt, strerror(errno));
            return false;
        }
    }

    mCapPixFmt = capFmt.fmt.pix_mp.pixelformat;
    mCapCodedW = capFmt.fmt.pix_mp.width;
    mCapCodedH = capFmt.fmt.pix_mp.height;
    mCapBytesPerLine = capFmt.fmt.pix_mp.plane_fmt[0].bytesperline;
    mCapSizeImage = capFmt.fmt.pix_mp.plane_fmt[0].sizeimage;

    struct v4l2_selection sel{};
    sel.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
    sel.target = V4L2_SEL_TGT_COMPOSE;
    if (xioctl(mV4l2Fd, VIDIOC_G_SELECTION, &sel) == 0 &&
        sel.r.width > 0 && sel.r.height > 0) {
        mCapCrop = C2Rect(sel.r.width, sel.r.height).at(sel.r.left, sel.r.top);
    } else {
        mCapCrop = C2Rect(mCapCodedW, mCapCodedH).at(0, 0);
    }

    struct v4l2_control ctrl{};
    ctrl.id = V4L2_CID_MIN_BUFFERS_FOR_CAPTURE;
    if (xioctl(mV4l2Fd, VIDIOC_G_CTRL, &ctrl) == 0 && ctrl.value > 0) {
        mMinCapBufs = static_cast<uint32_t>(ctrl.value);
    } else {
        mMinCapBufs = mIntf->desc().defaultOutputDelay;
    }

    // 同步更新 C2 参数并在下一帧通过 configUpdate 上报 CCodec
    mPendingConfigUpdates = mIntf->updateFromV4l2Format(
            mCapCodedW, mCapCodedH, mCapCrop, mMinCapBufs, capFmt.fmt.pix_mp);

    // 判定是否走零拷贝 V4L2_MEMORY_DMABUF：
    // 仅当 8-bit NV12 且 C2BlockPool 分配出的 elish618 Gralloc 缓冲布局与 Venus 逐字节一致时启用，
    // 10-bit P010 或非对齐池自动走 V4L2_MEMORY_MMAP + NEON 转换/平面拷贝。
    bool useDmabuf = false;
    std::shared_ptr<C2GraphicBlock> probeBlock;
    UnwrappedElishHandle probeInfo;
    if (mCapPixFmt == V4L2_PIX_FMT_NV12 && ensureBlockPool()) {
        uint32_t reqW = mCapCrop.width > 0 ? mCapCrop.width : mCapCodedW;
        uint32_t reqH = mCapCrop.height > 0 ? mCapCrop.height : mCapCodedH;
        uint32_t fmt = mIntf->getPixelFormat();
        if (fmt == HAL_PF_IMPLEMENTATION_DEFINED) fmt = HAL_PF_YCBCR_420_888;
        if (fmt == HAL_PF_YCBCR_420_888) {
            C2MemoryUsage usage(mIntf->getOutputUsage());
            C2Fence fence;
            c2_status_t ferr = mBlockPool->fetchGraphicBlock(reqW, reqH, fmt, usage, &probeBlock, &fence);
            if (ferr == C2_OK && probeBlock) {
                probeInfo = inspectElishHandle(probeBlock->handle());
                uint32_t expectedUvOff = mCapBytesPerLine * e6_align_up(mCapCodedH, 32);
                if (probeInfo.valid &&
                    probeInfo.fourcc == E6_DRM_FORMAT_NV12 &&
                    probeInfo.strideBytes == mCapBytesPerLine &&
                    probeInfo.uvStride == mCapBytesPerLine &&
                    probeInfo.uvOffset == expectedUvOff &&
                    probeInfo.totalSize >= mCapSizeImage) {
                    useDmabuf = true;
                } else {
                    ALOGI("%s: CAPTURE falling back to MMAP (valid=%d fourcc=0x%x stride=%u/%u uvOff=%u/%u sz=%llu/%u)",
                          mIntf->desc().name, probeInfo.valid ? 1 : 0, probeInfo.fourcc,
                          probeInfo.strideBytes, mCapBytesPerLine,
                          probeInfo.uvOffset, expectedUvOff,
                          static_cast<unsigned long long>(probeInfo.totalSize), mCapSizeImage);
                    probeBlock.reset();
                }
            } else {
                ALOGW("%s: probe fetchGraphicBlock(pool=%llu %ux%u fmt=0x%x usage=0x%llx) failed: err=%d",
                      mIntf->desc().name, static_cast<unsigned long long>(mBlockPoolId),
                      reqW, reqH, fmt, static_cast<unsigned long long>(usage.expected), ferr);
            }
        }
    }

    struct v4l2_requestbuffers rb{};
    rb.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
    rb.count = std::max(mMinCapBufs + 2U, 10U);
    if (useDmabuf) {
        rb.memory = V4L2_MEMORY_DMABUF;
        if (xioctl(mV4l2Fd, VIDIOC_REQBUFS, &rb) < 0 || rb.count == 0) {
            ALOGW("%s: REQBUFS(CAPTURE DMABUF) failed: %s, fallback to MMAP",
                  mIntf->desc().name, strerror(errno));
            useDmabuf = false;
            probeBlock.reset();
        }
    }

    if (!useDmabuf) {
        rb.count = std::max(mMinCapBufs + 2U, 8U);
        rb.memory = V4L2_MEMORY_MMAP;
        if (xioctl(mV4l2Fd, VIDIOC_REQBUFS, &rb) < 0 || rb.count == 0) {
            ALOGE("%s: REQBUFS(CAPTURE MMAP) failed: %s", mIntf->desc().name, strerror(errno));
            return false;
        }
    }

    mCapUseDmabuf = useDmabuf;
    mCapSlots.assign(rb.count, CapSlot{});

    if (mCapUseDmabuf) {
        // 先入队已取出的探测块，其余槽位由 topUpCaptureDmabufs 按需填满
        if (probeBlock && probeInfo.valid) {
            struct v4l2_buffer buf{};
            struct v4l2_plane pl{};
            buf.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
            buf.memory = V4L2_MEMORY_DMABUF;
            buf.index = 0;
            buf.length = 1;
            buf.m.planes = &pl;
            pl.m.fd = probeInfo.fd;
            pl.length = static_cast<uint32_t>(probeInfo.totalSize);
            if (xioctl(mV4l2Fd, VIDIOC_QBUF, &buf) == 0) {
                mCapSlots[0].block = std::move(probeBlock);
                mCapSlots[0].queued = true;
                mCapSlots[0].lastBufferId = probeInfo.bufferId;
            } else {
                ALOGW("%s: initial DMABUF QBUF failed: %s, switching to MMAP",
                      mIntf->desc().name, strerror(errno));
                teardownCaptureQueue();
                // 回退 MMAP
                rb.count = std::max(mMinCapBufs + 2U, 8U);
                rb.memory = V4L2_MEMORY_MMAP;
                if (xioctl(mV4l2Fd, VIDIOC_REQBUFS, &rb) < 0 || rb.count == 0) return false;
                mCapUseDmabuf = false;
                mCapSlots.assign(rb.count, CapSlot{});
            }
        }
        if (mCapUseDmabuf) {
            topUpCaptureDmabufs();
            // 若下游 Surface（如缩略图小容量 ImageReader）可出队缓冲不足以支撑硬件 DPB，
            // 则切回私有 MMAP 缓冲池 + 按帧拷贝，防止 Venus CAPTURE 队列饥饿卡死。
            uint32_t queuedNow = 0;
            for (const auto& s : mCapSlots) {
                if (s.queued) ++queuedNow;
            }
            const uint32_t minNeeded = std::min<uint32_t>(mMinCapBufs, 6U);
            if (queuedNow < minNeeded) {
                ALOGI("%s: surface pool only provided %u/%u DMABUFs, falling back to MMAP",
                      mIntf->desc().name, queuedNow, minNeeded);
                teardownCaptureQueue();
                rb.count = std::max(mMinCapBufs + 2U, 8U);
                rb.memory = V4L2_MEMORY_MMAP;
                if (xioctl(mV4l2Fd, VIDIOC_REQBUFS, &rb) < 0 || rb.count == 0) return false;
                mCapUseDmabuf = false;
                mCapSlots.assign(rb.count, CapSlot{});
            }
        }
    }

    if (!mCapUseDmabuf) {
        for (uint32_t i = 0; i < mCapSlots.size(); ++i) {
            struct v4l2_buffer buf{};
            struct v4l2_plane pl{};
            buf.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
            buf.memory = V4L2_MEMORY_MMAP;
            buf.index = i;
            buf.length = 1;
            buf.m.planes = &pl;
            if (xioctl(mV4l2Fd, VIDIOC_QUERYBUF, &buf) < 0) {
                ALOGE("%s: QUERYBUF(CAPTURE %u) failed: %s", mIntf->desc().name, i, strerror(errno));
                return false;
            }
            void* p = mmap(nullptr, pl.length, PROT_READ | PROT_WRITE, MAP_SHARED,
                           mV4l2Fd, pl.m.mem_offset);
            if (p == MAP_FAILED) {
                ALOGE("%s: mmap(CAPTURE %u) failed: %s", mIntf->desc().name, i, strerror(errno));
                return false;
            }
            mCapSlots[i].addr = p;
            mCapSlots[i].length = pl.length;
            if (xioctl(mV4l2Fd, VIDIOC_QBUF, &buf) < 0) {
                ALOGE("%s: QBUF(CAPTURE MMAP %u) failed: %s", mIntf->desc().name, i, strerror(errno));
                return false;
            }
            mCapSlots[i].queued = true;
        }
    }

    enum v4l2_buf_type type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
    if (xioctl(mV4l2Fd, VIDIOC_STREAMON, &type) < 0) {
        ALOGE("%s: STREAMON(CAPTURE) failed: %s", mIntf->desc().name, strerror(errno));
        return false;
    }
    mCapStreaming = true;
    mDrcPending = false;
    mCapSawLast = false;
    ALOGI("%s: CAPTURE active (%s) pixfmt=0x%x coded=%ux%u crop=%ux%u@(%d,%d) bpl=%u sz=%u bufs=%zu min=%u",
          mIntf->desc().name, mCapUseDmabuf ? "DMABUF-ZEROCOPY" : "MMAP",
          mCapPixFmt, mCapCodedW, mCapCodedH, mCapCrop.width, mCapCrop.height,
          mCapCrop.left, mCapCrop.top, mCapBytesPerLine, mCapSizeImage,
          mCapSlots.size(), mMinCapBufs);
    return true;
}

void ElishV4L2Decoder::topUpCaptureDmabufs() {
    if (!mCapUseDmabuf || mDrcPending || !ensureBlockPool()) return;

    uint32_t queuedCount = 0;
    for (const auto& s : mCapSlots) {
        if (s.queued) ++queuedCount;
    }
    // 保持最多 min(mCapSlots.size(), mMinCapBufs + 2) 个已入队槽位，既喂饱 Venus 又不耗尽 Surface 队列
    const uint32_t targetQueued = std::min<uint32_t>(
            static_cast<uint32_t>(mCapSlots.size()), mMinCapBufs + 2U);
    if (queuedCount >= targetQueued) return;

    uint32_t reqW = mCapCrop.width > 0 ? mCapCrop.width : mCapCodedW;
    uint32_t reqH = mCapCrop.height > 0 ? mCapCrop.height : mCapCodedH;
    uint32_t fmt = mIntf->getPixelFormat();
    if (fmt == HAL_PF_IMPLEMENTATION_DEFINED) fmt = HAL_PF_YCBCR_420_888;
    C2MemoryUsage usage(mIntf->getOutputUsage());

    mPoolFetchBackoff = false;
    while (queuedCount < targetQueued) {
        std::shared_ptr<C2GraphicBlock> block;
        C2Fence fence;
        c2_status_t err = mBlockPool->fetchGraphicBlock(reqW, reqH, fmt, usage, &block, &fence);
        if (err == C2_TIMED_OUT || err == C2_BLOCKING) {
            mPoolFetchBackoff = true;
            break;
        }
        if (err != C2_OK || !block) {
            ALOGW("%s: topUp fetchGraphicBlock err=%d queued=%u/%u",
                  mIntf->desc().name, err, queuedCount, targetQueued);
            mPoolFetchBackoff = true;
            break;
        }

        UnwrappedElishHandle info = inspectElishHandle(block->handle());
        if (!info.valid || info.totalSize < mCapSizeImage) {
            ALOGW("%s: fetched non-matching DMABUF block (valid=%d sz=%llu/%u)",
                  mIntf->desc().name, info.valid ? 1 : 0,
                  static_cast<unsigned long long>(info.totalSize), mCapSizeImage);
            break;
        }

        // 优先匹配相同 bufferId 的空闲槽位，避免 Linux vb2 重复 SMMU attach/detach
        int chosen = -1;
        int firstUnused = -1;
        int firstFree = -1;
        for (int i = 0; i < static_cast<int>(mCapSlots.size()); ++i) {
            if (mCapSlots[i].queued) continue;
            if (firstFree < 0) firstFree = i;
            if (mCapSlots[i].lastBufferId == 0 && firstUnused < 0) firstUnused = i;
            if (info.bufferId != 0 && mCapSlots[i].lastBufferId == info.bufferId) {
                chosen = i;
                break;
            }
        }
        if (chosen < 0) chosen = (firstUnused >= 0) ? firstUnused : firstFree;
        if (chosen < 0) break;

        struct v4l2_buffer buf{};
        struct v4l2_plane pl{};
        buf.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
        buf.memory = V4L2_MEMORY_DMABUF;
        buf.index = static_cast<uint32_t>(chosen);
        buf.length = 1;
        buf.m.planes = &pl;
        pl.m.fd = info.fd;
        pl.length = static_cast<uint32_t>(info.totalSize);
        if (xioctl(mV4l2Fd, VIDIOC_QBUF, &buf) < 0) {
            ALOGE("%s: QBUF(CAPTURE DMABUF slot=%d fd=%d) failed: %s",
                  mIntf->desc().name, chosen, info.fd, strerror(errno));
            break;
        }
        mCapSlots[chosen].block = std::move(block);
        mCapSlots[chosen].queued = true;
        mCapSlots[chosen].lastBufferId = info.bufferId;
        ++queuedCount;
    }
}

bool ElishV4L2Decoder::fillGraphicBlockFromMmap(
        const CapSlot& slot, uint32_t bytesUsed,
        std::shared_ptr<C2GraphicBlock>* outBlock) {
    if (!ensureBlockPool() || !slot.addr || bytesUsed == 0) return false;

    uint32_t dstW = mCapCrop.width > 0 ? mCapCrop.width : mCapCodedW;
    uint32_t dstH = mCapCrop.height > 0 ? mCapCrop.height : mCapCodedH;
    uint32_t fmt = mIntf->getPixelFormat();
    if (fmt == HAL_PF_IMPLEMENTATION_DEFINED) fmt = HAL_PF_YCBCR_420_888;
    C2MemoryUsage usage(C2MemoryUsage::CPU_READ | C2MemoryUsage::CPU_WRITE, mIntf->getOutputUsage());

    std::shared_ptr<C2GraphicBlock> block;
    c2_status_t err = C2_TIMED_OUT;
    for (int retry = 0; retry < 20; ++retry) {
        C2Fence fence;
        err = mBlockPool->fetchGraphicBlock(dstW, dstH, fmt, usage, &block, &fence);
        if (err == C2_OK && block) break;
        if (err != C2_TIMED_OUT && err != C2_BLOCKING) break;
        {
            std::lock_guard<std::mutex> qlk(mQueueMutex);
            if (mFlushRequested || mStopRequested) return false;
        }
        usleep(5000);
    }
    if (err != C2_OK || !block) {
        ALOGW("%s: MMAP fetchGraphicBlock(%ux%u fmt=%u) failed: %d",
              mIntf->desc().name, dstW, dstH, fmt, err);
        return false;
    }

    C2GraphicView view = block->map().get();
    if (view.error() != C2_OK) {
        ALOGE("%s: C2GraphicBlock::map() failed: %d", mIntf->desc().name, view.error());
        return false;
    }

    const C2PlanarLayout layout = view.layout();
    uint8_t* const* dstPlanes = view.data();
    const uint8_t* srcBase = static_cast<const uint8_t*>(slot.addr);
    const uint32_t ySclines = e6_align_up(mCapCodedH, 32);
    const uint32_t srcUvOff = mCapBytesPerLine * ySclines;
    const uint32_t cropLeft = static_cast<uint32_t>(std::max<int32_t>(0, mCapCrop.left));
    const uint32_t cropTop = static_cast<uint32_t>(std::max<int32_t>(0, mCapCrop.top));

    if (layout.type != C2PlanarLayout::TYPE_YUV ||
        !dstPlanes[C2PlanarLayout::PLANE_Y] ||
        !dstPlanes[C2PlanarLayout::PLANE_U] ||
        !dstPlanes[C2PlanarLayout::PLANE_V]) {
        ALOGE("%s: unexpected destination layout type=%u", mIntf->desc().name, layout.type);
        return false;
    }

    uint8_t* dstY = dstPlanes[C2PlanarLayout::PLANE_Y];
    uint8_t* dstU = dstPlanes[C2PlanarLayout::PLANE_U];
    uint8_t* dstV = dstPlanes[C2PlanarLayout::PLANE_V];
    const int32_t dstYStride = layout.planes[C2PlanarLayout::PLANE_Y].rowInc;
    const int32_t dstUStride = layout.planes[C2PlanarLayout::PLANE_U].rowInc;
    const int32_t dstVStride = layout.planes[C2PlanarLayout::PLANE_V].rowInc;
    const int32_t dstUColInc = layout.planes[C2PlanarLayout::PLANE_U].colInc;
    const int32_t dstVColInc = layout.planes[C2PlanarLayout::PLANE_V].colInc;

    const bool dstIsNv12 = (dstUColInc == 2 && dstVColInc == 2 && dstV == dstU + 1);
    const bool dstIsNv21 = (dstUColInc == 2 && dstVColInc == 2 && dstU == dstV + 1);

    if (mCapPixFmt == V4L2_PIX_FMT_P010) {
        // 10-bit HEVC Main 10 / VP9 Profile 2 -> ARM64 NEON 下转换至 8-bit YUV420
        const uint8_t* srcY = srcBase + cropTop * mCapBytesPerLine + cropLeft * 2;
        const uint8_t* srcUV = srcBase + srcUvOff + (cropTop / 2) * mCapBytesPerLine + (cropLeft & ~1U) * 2;
        for (uint32_t y = 0; y < dstH; ++y) {
            convertP010RowToNv12(srcY + y * mCapBytesPerLine, dstY + y * dstYStride, dstW);
        }
        const uint32_t chH = (dstH + 1) / 2;
        const uint32_t chW = (dstW + 1) / 2;
        if (dstIsNv12) {
            for (uint32_t y = 0; y < chH; ++y) {
                convertP010RowToNv12(srcUV + y * mCapBytesPerLine, dstU + y * dstUStride, chW * 2);
            }
        } else {
            for (uint32_t y = 0; y < chH; ++y) {
                const uint16_t* s = reinterpret_cast<const uint16_t*>(srcUV + y * mCapBytesPerLine);
                uint8_t* du = dstU + y * dstUStride;
                uint8_t* dv = dstV + y * dstVStride;
                for (uint32_t x = 0; x < chW; ++x) {
                    du[x * dstUColInc] = static_cast<uint8_t>(s[2 * x] >> 8);
                    dv[x * dstVColInc] = static_cast<uint8_t>(s[2 * x + 1] >> 8);
                }
            }
        }
    } else {
        // 8-bit NV12 -> 目标 NV12 / NV21 / I420 / YV12
        const uint8_t* srcY = srcBase + cropTop * mCapBytesPerLine + cropLeft;
        const uint8_t* srcUV = srcBase + srcUvOff + (cropTop / 2) * mCapBytesPerLine + (cropLeft & ~1U);
        for (uint32_t y = 0; y < dstH; ++y) {
            memcpy(dstY + y * dstYStride, srcY + y * mCapBytesPerLine, dstW);
        }
        const uint32_t chH = (dstH + 1) / 2;
        const uint32_t chW = (dstW + 1) / 2;
        if (dstIsNv12) {
            for (uint32_t y = 0; y < chH; ++y) {
                memcpy(dstU + y * dstUStride, srcUV + y * mCapBytesPerLine, chW * 2);
            }
        } else if (dstIsNv21) {
            for (uint32_t y = 0; y < chH; ++y) {
                const uint8_t* s = srcUV + y * mCapBytesPerLine;
                uint8_t* d = dstV + y * dstVStride;
                for (uint32_t x = 0; x < chW; ++x) {
                    d[2 * x] = s[2 * x + 1];
                    d[2 * x + 1] = s[2 * x];
                }
            }
        } else {
            for (uint32_t y = 0; y < chH; ++y) {
                const uint8_t* s = srcUV + y * mCapBytesPerLine;
                uint8_t* du = dstU + y * dstUStride;
                uint8_t* dv = dstV + y * dstVStride;
                for (uint32_t x = 0; x < chW; ++x) {
                    du[x * dstUColInc] = s[2 * x];
                    dv[x * dstVColInc] = s[2 * x + 1];
                }
            }
        }
    }

    *outBlock = std::move(block);
    return true;
}

void ElishV4L2Decoder::completeWorkEmpty(
        std::unique_ptr<C2Work> work, c2_status_t result, uint32_t outFlags) {
    if (!work) return;
    if (work->worklets.empty()) {
        work->worklets.emplace_back(new C2Worklet);
    }
    work->worklets.front()->output.flags = static_cast<C2FrameData::flags_t>(outFlags);
    work->worklets.front()->output.ordinal = work->input.ordinal;
    work->worklets.front()->output.buffers.clear();
    work->workletsProcessed = 1u;
    work->result = result;
    work->input.buffers.clear();

    std::shared_ptr<Listener> listener;
    {
        std::lock_guard<std::mutex> lk(mStateMutex);
        listener = mListener;
    }
    if (listener) {
        std::list<std::unique_ptr<C2Work>> done;
        done.push_back(std::move(work));
        listener->onWorkDone_nb(shared_from_this(), std::move(done));
    }
}

bool ElishV4L2Decoder::deliverFrame(
        uint64_t tag, std::shared_ptr<C2GraphicBlock> block, bool isLast) {
    std::unique_ptr<C2Work> work;
    bool workHadEos = false;
    auto it = mPendingWorks.find(tag);
    if (it != mPendingWorks.end()) {
        work = std::move(it->second.work);
        workHadEos = it->second.isEos;
        mPendingWorks.erase(it);
    } else if (!mPendingOrder.empty()) {
        while (!mPendingOrder.empty()) {
            uint64_t oldest = mPendingOrder.front();
            mPendingOrder.pop_front();
            auto oit = mPendingWorks.find(oldest);
            if (oit != mPendingWorks.end()) {
                work = std::move(oit->second.work);
                workHadEos = oit->second.isEos;
                mPendingWorks.erase(oit);
                break;
            }
        }
    }

    if (!work) {
        ALOGW("%s: decoded frame tag=%llu has no matching C2Work, dropping",
              mIntf->desc().name, static_cast<unsigned long long>(tag));
        return false;
    }

    C2Rect shareCrop = mCapUseDmabuf
            ? mCapCrop
            : C2Rect(mCapCrop.width > 0 ? mCapCrop.width : mCapCodedW,
                     mCapCrop.height > 0 ? mCapCrop.height : mCapCodedH).at(0, 0);
    C2ConstGraphicBlock constBlock = block->share(shareCrop, C2Fence());

    // 同步写入色彩空间元数据供 SurfaceFlinger / Turnip / DPU 使用
    android::SetMetadataToGralloc4Handle(
            mIntf->getAndroidDataspace(), mIntf->getHdrStaticInfo(), nullptr, constBlock.handle());

    std::shared_ptr<C2Buffer> c2buf = C2Buffer::CreateGraphicBuffer(constBlock);
    if (work->worklets.empty()) {
        work->worklets.emplace_back(new C2Worklet);
    }
    auto& worklet = work->worklets.front();
    worklet->output.ordinal = work->input.ordinal;
    worklet->output.buffers.clear();
    worklet->output.buffers.push_back(std::move(c2buf));
    const bool emitEosHere = (isLast && workHadEos);
    worklet->output.flags = emitEosHere
            ? C2FrameData::FLAG_END_OF_STREAM
            : static_cast<C2FrameData::flags_t>(0);

    if (!mPendingConfigUpdates.empty()) {
        for (auto& p : mPendingConfigUpdates) {
            worklet->output.configUpdate.push_back(std::move(p));
        }
        mPendingConfigUpdates.clear();
    }

    work->workletsProcessed = 1u;
    work->result = C2_OK;
    work->input.buffers.clear();

    std::shared_ptr<Listener> listener;
    {
        std::lock_guard<std::mutex> lk(mStateMutex);
        listener = mListener;
    }
    if (listener) {
        std::list<std::unique_ptr<C2Work>> done;
        done.push_back(std::move(work));
        listener->onWorkDone_nb(shared_from_this(), std::move(done));
    }
    return emitEosHere;
}

void ElishV4L2Decoder::reportError(c2_status_t err) {
    std::shared_ptr<Listener> listener;
    {
        std::lock_guard<std::mutex> lk(mStateMutex);
        listener = mListener;
    }
    if (listener) {
        listener->onError_nb(shared_from_this(), err);
    }
}

void ElishV4L2Decoder::handleV4l2Events() {
    for (;;) {
        struct v4l2_event ev{};
        if (xioctl(mV4l2Fd, VIDIOC_DQEVENT, &ev) < 0) {
            break;
        }
        if (ev.type == V4L2_EVENT_SOURCE_CHANGE) {
            if (ev.u.src_change.changes & V4L2_EVENT_SRC_CH_RESOLUTION) {
                if (!mCapStreaming) {
                    if (!setupCaptureQueue(false)) {
                        reportError(C2_CORRUPTED);
                        return;
                    }
                } else if (mCapSawLast) {
                    // FLAG_LAST 已先于 SOURCE_CHANGE 被消费，立即按新分辨率重建 CAPTURE 队列
                    if (!setupCaptureQueue(true)) {
                        reportError(C2_CORRUPTED);
                        return;
                    }
                } else {
                    // 流中动态分辨率切换 (DRC)：先排空旧分辨率 CAPTURE 帧至 FLAG_LAST 再重建
                    mDrcPending = true;
                    dequeueCaptureBuffers();
                }
            }
        } else if (ev.type == V4L2_EVENT_EOS) {
            // V4L2_EVENT_EOS 在硬件完成末帧解码时触发，此时 CAPTURE 队列中往往仍有未取出的尾部重排帧。
            // 必须由 dequeueCaptureBuffers() 排空至 V4L2_BUF_FLAG_LAST 或 EPIPE 后再完成 DRC / EOS。
            if (!mCapStreaming) {
                if (mDrainInProgress) {
                    finishDrain(true);
                }
            } else {
                dequeueCaptureBuffers();
            }
        }
    }
}

void ElishV4L2Decoder::dequeueOutputBuffers() {
    if (!mOutStreaming) return;
    for (;;) {
        struct v4l2_buffer buf{};
        struct v4l2_plane pl{};
        buf.type = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE;
        buf.memory = V4L2_MEMORY_MMAP;
        buf.length = 1;
        buf.m.planes = &pl;
        if (xioctl(mV4l2Fd, VIDIOC_DQBUF, &buf) < 0) {
            break;
        }
        if (buf.index < mOutSlots.size()) {
            mOutSlots[buf.index].queued = false;
        }
    }
}

bool ElishV4L2Decoder::sendStopCmdIfNeeded() {
    if (mDrainCmdSent) return true;
    if (!mSawFirstFrame) {
        // 空流 EOS：没有送过压缩帧，直接完成 EOS
        finishDrain(true);
        return true;
    }
    struct v4l2_decoder_cmd cmd{};
    cmd.cmd = V4L2_DEC_CMD_STOP;
    if (xioctl(mV4l2Fd, VIDIOC_DECODER_CMD, &cmd) < 0) {
        ALOGW("%s: DECODER_CMD(STOP) failed: %s, completing drain immediately",
              mIntf->desc().name, strerror(errno));
        finishDrain(true);
        return false;
    }
    mDrainCmdSent = true;
    return true;
}

void ElishV4L2Decoder::finishDrain(bool emitEos) {
    // 清理未产帧的残留 PendingWork（例如 VP9 show_frame=0 或损坏帧）
    while (!mPendingOrder.empty()) {
        uint64_t tag = mPendingOrder.front();
        mPendingOrder.pop_front();
        auto it = mPendingWorks.find(tag);
        if (it == mPendingWorks.end()) continue;
        uint32_t fl = (emitEos && it->second.isEos && !mEosWork)
                ? C2FrameData::FLAG_END_OF_STREAM : 0;
        if (fl) emitEos = false;
        completeWorkEmpty(std::move(it->second.work), C2_OK, fl);
        mPendingWorks.erase(it);
    }
    mPendingWorks.clear();

    if (mEosWork) {
        completeWorkEmpty(std::move(mEosWork), C2_OK,
                          emitEos ? C2FrameData::FLAG_END_OF_STREAM : 0);
    }

    mDrainInProgress = false;
    mDrainCmdSent = false;
    mCapSawLast = false;

    // 恢复解码器以便复用同一实例播放下一段流
    if (mCapStreaming) {
        struct v4l2_decoder_cmd cmd{};
        cmd.cmd = V4L2_DEC_CMD_START;
        (void)xioctl(mV4l2Fd, VIDIOC_DECODER_CMD, &cmd);
    }
}

void ElishV4L2Decoder::enqueueInputWorks() {
    if (!mOutStreaming || mDrainInProgress) return;

    for (;;) {
        // 找一个空闲的 V4L2 OUTPUT 槽位
        int freeIdx = -1;
        for (int i = 0; i < static_cast<int>(mOutSlots.size()); ++i) {
            if (!mOutSlots[i].queued) {
                freeIdx = i;
                break;
            }
        }
        if (freeIdx < 0) break;

        std::unique_ptr<C2Work> work;
        bool drainCmdOnly = false;
        {
            std::lock_guard<std::mutex> qlk(mQueueMutex);
            if (!mInputQueue.empty()) {
                work = std::move(mInputQueue.front());
                mInputQueue.pop_front();
            } else if (mDrainRequested) {
                mDrainRequested = false;
                drainCmdOnly = true;
            }
        }

        if (drainCmdOnly) {
            mDrainInProgress = true;
            sendStopCmdIfNeeded();
            break;
        }
        if (!work) break;

        const bool isCsd = (work->input.flags & C2FrameData::FLAG_CODEC_CONFIG) != 0;
        const bool isEos = (work->input.flags & C2FrameData::FLAG_END_OF_STREAM) != 0;

        // 提取线性输入缓冲字节
        std::vector<uint8_t> payload;
        if (!work->input.buffers.empty() && work->input.buffers[0]) {
            const auto& blocks = work->input.buffers[0]->data().linearBlocks();
            if (!blocks.empty()) {
                C2ReadView rview = blocks[0].map().get();
                if (rview.error() == C2_OK && rview.capacity() > 0) {
                    payload.assign(rview.data(), rview.data() + rview.capacity());
                }
            }
        }
        // 立即释放输入 linear buffer 避免 CCodec 输入池饥饿
        work->input.buffers.clear();

        // 处理配置更新（如果有随帧携带的 configUpdate）
        if (!work->input.configUpdate.empty()) {
            std::vector<C2Param*> cfgParams;
            cfgParams.reserve(work->input.configUpdate.size());
            for (const auto& p : work->input.configUpdate) {
                if (p) cfgParams.push_back(p.get());
            }
            std::vector<std::unique_ptr<C2SettingResult>> failures;
            mIntf->config(cfgParams, C2_DONT_BLOCK, &failures);
        }

        // 处理纯 CSD (SPS/PPS/VPS)：缓存并在首帧/Flush 后自动前置，立即返回空完成给 CCodec
        if (isCsd) {
            if (mIntf->desc().needsAnnexBCsd && !payload.empty()) {
                if (mCsdCacheComplete) {
                    mCsdCache.clear();
                    mCsdCacheComplete = false;
                }
                mCsdCache.insert(mCsdCache.end(), payload.begin(), payload.end());
                mNeedPrependCsd = true;
            }
            completeWorkEmpty(std::move(work), C2_OK,
                              isEos ? C2FrameData::FLAG_END_OF_STREAM : 0);
            if (isEos) {
                mDrainInProgress = true;
                sendStopCmdIfNeeded();
                break;
            }
            continue;
        }

        // 空数据帧（常见于单独发出的 EOS 哨兵工作项）
        if (payload.empty()) {
            if (isEos) {
                mEosWork = std::move(work);
                mDrainInProgress = true;
                sendStopCmdIfNeeded();
                break;
            }
            completeWorkEmpty(std::move(work), C2_OK, 0);
            continue;
        }

        // 正常压缩帧：如需前置 CSD（首次解码或 Seek/Flush 后）且帧首不含 SPS/VPS 则拼接
        mCsdCacheComplete = true;
        OutSlot& slot = mOutSlots[freeIdx];
        uint8_t* dst = static_cast<uint8_t*>(slot.addr);
        size_t totalBytes = 0;

        if (mIntf->desc().needsAnnexBCsd && mNeedPrependCsd && !mCsdCache.empty() &&
            !hasAnnexBConfigPrefix(mIntf->desc().id, payload.data(), payload.size())) {
            if (mCsdCache.size() + payload.size() <= slot.length) {
                memcpy(dst, mCsdCache.data(), mCsdCache.size());
                totalBytes += mCsdCache.size();
            }
        }
        mNeedPrependCsd = false;

        if (totalBytes + payload.size() > slot.length) {
            ALOGE("%s: compressed frame (%zu B) exceeds V4L2 OUTPUT buffer (%zu B)",
                  mIntf->desc().name, totalBytes + payload.size(), slot.length);
            completeWorkEmpty(std::move(work), C2_CORRUPTED,
                              isEos ? C2FrameData::FLAG_END_OF_STREAM : 0);
            continue;
        }
        memcpy(dst + totalBytes, payload.data(), payload.size());
        totalBytes += payload.size();

        uint64_t tag = ++mNextTag;
        struct v4l2_buffer buf{};
        struct v4l2_plane pl{};
        buf.type = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE;
        buf.memory = V4L2_MEMORY_MMAP;
        buf.index = static_cast<uint32_t>(freeIdx);
        buf.length = 1;
        buf.m.planes = &pl;
        buf.timestamp.tv_sec = static_cast<long>(tag / 1000000ULL);
        buf.timestamp.tv_usec = static_cast<long>(tag % 1000000ULL);
        pl.bytesused = static_cast<uint32_t>(totalBytes);
        pl.length = static_cast<uint32_t>(slot.length);

        if (xioctl(mV4l2Fd, VIDIOC_QBUF, &buf) < 0) {
            ALOGE("%s: QBUF(OUTPUT slot=%d len=%zu) failed: %s",
                  mIntf->desc().name, freeIdx, totalBytes, strerror(errno));
            completeWorkEmpty(std::move(work), C2_CORRUPTED,
                              isEos ? C2FrameData::FLAG_END_OF_STREAM : 0);
            continue;
        }

        slot.queued = true;
        mSawFirstFrame = true;
        mPendingWorks[tag] = PendingWork{ std::move(work), isEos };
        mPendingOrder.push_back(tag);

        if (isEos) {
            mDrainInProgress = true;
            sendStopCmdIfNeeded();
            break;
        }
    }
}

void ElishV4L2Decoder::dequeueCaptureBuffers() {
    if (!mCapStreaming) return;

    for (;;) {
        struct v4l2_buffer buf{};
        struct v4l2_plane pl{};
        buf.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
        buf.memory = mCapUseDmabuf ? V4L2_MEMORY_DMABUF : V4L2_MEMORY_MMAP;
        buf.length = 1;
        buf.m.planes = &pl;
        if (xioctl(mV4l2Fd, VIDIOC_DQBUF, &buf) < 0) {
            if (errno == EPIPE) {
                if (mDrcPending) {
                    if (!setupCaptureQueue(true)) {
                        reportError(C2_CORRUPTED);
                    }
                } else if (mDrainInProgress) {
                    finishDrain(true);
                }
            }
            break;
        }

        if (buf.index >= mCapSlots.size()) break;
        CapSlot& slot = mCapSlots[buf.index];
        slot.queued = false;

        const bool isLast = (buf.flags & V4L2_BUF_FLAG_LAST) != 0;
        const bool isErr = (buf.flags & V4L2_BUF_FLAG_ERROR) != 0;
        const uint32_t bytesUsed = pl.bytesused;
        const uint64_t tag = static_cast<uint64_t>(buf.timestamp.tv_sec) * 1000000ULL +
                             static_cast<uint64_t>(buf.timestamp.tv_usec);

        bool emittedEos = false;
        if (bytesUsed > 0 && !isErr) {
            std::shared_ptr<C2GraphicBlock> outBlock;
            if (mCapUseDmabuf) {
                outBlock = std::move(slot.block);
            } else {
                fillGraphicBlockFromMmap(slot, bytesUsed, &outBlock);
            }
            if (outBlock) {
                emittedEos = deliverFrame(tag, std::move(outBlock), isLast);
            }
        } else {
            slot.block.reset();
        }

        if (isLast) {
            if (mDrcPending) {
                if (!setupCaptureQueue(true)) {
                    reportError(C2_CORRUPTED);
                    return;
                }
            } else if (mDrainInProgress) {
                finishDrain(!emittedEos);
            } else {
                // 记录已收到末帧标记，防止与随后到达的 V4L2_EVENT_SOURCE_CHANGE 产生竞态
                mCapSawLast = true;
            }
            break;
        }

        // MMAP 模式下立即归还 CAPTURE 缓冲给 Venus 继续解码下一帧
        if (!mCapUseDmabuf) {
            struct v4l2_buffer qbuf{};
            struct v4l2_plane qpl{};
            qbuf.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
            qbuf.memory = V4L2_MEMORY_MMAP;
            qbuf.index = buf.index;
            qbuf.length = 1;
            qbuf.m.planes = &qpl;
            if (xioctl(mV4l2Fd, VIDIOC_QBUF, &qbuf) == 0) {
                slot.queued = true;
            }
        }
    }

    if (mCapUseDmabuf && mCapStreaming && !mDrcPending) {
        topUpCaptureDmabufs();
    }
}

void ElishV4L2Decoder::handleFlushOnWorker() {
    if (mV4l2Fd >= 0) {
        if (mOutStreaming) {
            enum v4l2_buf_type type = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE;
            (void)xioctl(mV4l2Fd, VIDIOC_STREAMOFF, &type);
            mOutStreaming = false;
            for (auto& s : mOutSlots) s.queued = false;
        }
        if (mCapStreaming) {
            enum v4l2_buf_type type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
            (void)xioctl(mV4l2Fd, VIDIOC_STREAMOFF, &type);
            mCapStreaming = false;
            for (auto& s : mCapSlots) {
                s.queued = false;
                s.block.reset();
            }
        }
    }

    std::list<std::unique_ptr<C2Work>> flushed;
    while (!mPendingOrder.empty()) {
        uint64_t tag = mPendingOrder.front();
        mPendingOrder.pop_front();
        auto it = mPendingWorks.find(tag);
        if (it != mPendingWorks.end()) {
            flushed.push_back(std::move(it->second.work));
            mPendingWorks.erase(it);
        }
    }
    mPendingWorks.clear();
    if (mEosWork) flushed.push_back(std::move(mEosWork));

    {
        std::lock_guard<std::mutex> qlk(mQueueMutex);
        while (!mInputQueue.empty()) {
            flushed.push_back(std::move(mInputQueue.front()));
            mInputQueue.pop_front();
        }
        mDrainRequested = false;
        mFlushRequested = false;
        mFlushedWorks.splice(mFlushedWorks.end(), flushed);
        mFlushDone = true;
    }
    mStateCv.notify_all();

    mDrainInProgress = false;
    mDrainCmdSent = false;
    mDrcPending = false;
    mCapSawLast = false;
    mSawFirstFrame = false;
    mNeedPrependCsd = !mCsdCache.empty();

    // 重新启动 OUTPUT 与 CAPTURE 流以无缝承接 Seek 后新帧
    if (mV4l2Fd >= 0) {
        enum v4l2_buf_type outType = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE;
        if (xioctl(mV4l2Fd, VIDIOC_STREAMON, &outType) == 0) {
            mOutStreaming = true;
        }
        if (!mCapSlots.empty()) {
            if (mCapUseDmabuf) {
                topUpCaptureDmabufs();
            } else {
                for (uint32_t i = 0; i < mCapSlots.size(); ++i) {
                    struct v4l2_buffer qbuf{};
                    struct v4l2_plane qpl{};
                    qbuf.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
                    qbuf.memory = V4L2_MEMORY_MMAP;
                    qbuf.index = i;
                    qbuf.length = 1;
                    qbuf.m.planes = &qpl;
                    if (xioctl(mV4l2Fd, VIDIOC_QBUF, &qbuf) == 0) {
                        mCapSlots[i].queued = true;
                    }
                }
            }
            enum v4l2_buf_type capType = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
            if (xioctl(mV4l2Fd, VIDIOC_STREAMON, &capType) == 0) {
                mCapStreaming = true;
            }
        }
    }
}

void ElishV4L2Decoder::handleStopOnWorker() {
    closeV4l2Device();
    mPendingWorks.clear();
    mPendingOrder.clear();
    mEosWork.reset();
    mCsdCache.clear();
    mCsdCacheComplete = false;
    mNeedPrependCsd = false;
    mDrainInProgress = false;
    mDrainCmdSent = false;
    mDrcPending = false;
    mCapSawLast = false;
    mSawFirstFrame = false;

    std::lock_guard<std::mutex> qlk(mQueueMutex);
    mInputQueue.clear();
    mDrainRequested = false;
    if (mFlushRequested) {
        mFlushRequested = false;
        mFlushDone = true;
    }
    mStateCv.notify_all();
}

void ElishV4L2Decoder::workerLoop() {
    if (!openAndSetupOutput()) {
        reportError(C2_CORRUPTED);
        handleStopOnWorker();
        return;
    }

    for (;;) {
        bool doStop = false;
        bool doFlush = false;
        {
            std::lock_guard<std::mutex> qlk(mQueueMutex);
            doStop = mStopRequested;
            doFlush = mFlushRequested;
        }
        if (doStop) {
            handleStopOnWorker();
            return;
        }
        if (doFlush) {
            handleFlushOnWorker();
            continue;
        }

        dequeueOutputBuffers();
        enqueueInputWorks();
        if (mCapStreaming && mCapUseDmabuf && !mDrcPending) {
            topUpCaptureDmabufs();
        }
        dequeueCaptureBuffers();

        struct pollfd pfds[2]{};
        pfds[0].fd = mEventFd;
        pfds[0].events = POLLIN;
        pfds[1].fd = mV4l2Fd;
        pfds[1].events = POLLPRI | (mCapStreaming ? POLLIN : 0);

        // 若存在待入队输入且当前无空闲 OUTPUT 槽，则同时监听 POLLOUT
        bool hasQueuedOut = false;
        bool hasFreeOut = false;
        for (const auto& s : mOutSlots) {
            if (s.queued) hasQueuedOut = true;
            else hasFreeOut = true;
        }
        bool hasPendingInput = false;
        {
            std::lock_guard<std::mutex> qlk(mQueueMutex);
            hasPendingInput = !mInputQueue.empty() || mDrainRequested;
        }
        if (hasQueuedOut && (!hasFreeOut || hasPendingInput)) {
            pfds[1].events |= POLLOUT;
        }

        // 若 Surface 缓冲池短暂满载，10 ms 后重试拉取，同时保持对 flush/stop 立即响应
        int timeoutMs = mPoolFetchBackoff ? 10 : 100;
        int ret = poll(pfds, 2, timeoutMs);
        if (ret < 0) {
            if (errno == EINTR) continue;
            ALOGE("%s: poll failed: %s", mIntf->desc().name, strerror(errno));
            break;
        }
        if (pfds[0].revents & POLLIN) {
            drainEventFd();
        }
        if (pfds[1].revents & POLLPRI) {
            handleV4l2Events();
        }
        if (pfds[1].revents & POLLIN) {
            dequeueCaptureBuffers();
        }
        if (pfds[1].revents & POLLOUT) {
            dequeueOutputBuffers();
        }
    }

    handleStopOnWorker();
}

}  // namespace elish618
