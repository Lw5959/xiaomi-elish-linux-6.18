#include "elish618_c2_v4l2_enc.h"
#include "../graphics/elish618_gralloc.h"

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
#include <cmath>
#include <cstdio>
#include <cstring>

#define LOG_TAG "elish618_codec2"
#define ALOGI(...) __android_log_print(ANDROID_LOG_INFO, LOG_TAG, __VA_ARGS__)
#define ALOGW(...) __android_log_print(ANDROID_LOG_WARN, LOG_TAG, __VA_ARGS__)
#define ALOGE(...) __android_log_print(ANDROID_LOG_ERROR, LOG_TAG, __VA_ARGS__)

namespace elish618 {

namespace {

static constexpr uint32_t kEncOutputBufCount = 6;
static constexpr uint32_t kEncCaptureBufCount = 6;

int xioctl(int fd, unsigned long req, void* arg) {
    int r;
    do {
        r = ioctl(fd, req, arg);
    } while (r < 0 && errno == EINTR);
    return r;
}

bool setV4l2Ctrl(int fd, uint32_t id, int32_t value) {
    struct v4l2_control ctrl{};
    ctrl.id = id;
    ctrl.value = value;
    if (xioctl(fd, VIDIOC_S_CTRL, &ctrl) < 0) {
        return false;
    }
    return true;
}

int32_t mapAvcProfileToV4l2(C2Config::profile_t p) {
    switch (p) {
        case C2Config::PROFILE_AVC_BASELINE:
            return V4L2_MPEG_VIDEO_H264_PROFILE_BASELINE;
        case C2Config::PROFILE_AVC_CONSTRAINED_BASELINE:
            return V4L2_MPEG_VIDEO_H264_PROFILE_CONSTRAINED_BASELINE;
        case C2Config::PROFILE_AVC_MAIN:
            return V4L2_MPEG_VIDEO_H264_PROFILE_MAIN;
        case C2Config::PROFILE_AVC_CONSTRAINED_HIGH:
            return V4L2_MPEG_VIDEO_H264_PROFILE_CONSTRAINED_HIGH;
        case C2Config::PROFILE_AVC_HIGH:
        default:
            return V4L2_MPEG_VIDEO_H264_PROFILE_HIGH;
    }
}

int32_t mapAvcLevelToV4l2(C2Config::level_t lv) {
    switch (lv) {
        case C2Config::LEVEL_AVC_1:   return V4L2_MPEG_VIDEO_H264_LEVEL_1_0;
        case C2Config::LEVEL_AVC_1B:  return V4L2_MPEG_VIDEO_H264_LEVEL_1B;
        case C2Config::LEVEL_AVC_1_1: return V4L2_MPEG_VIDEO_H264_LEVEL_1_1;
        case C2Config::LEVEL_AVC_1_2: return V4L2_MPEG_VIDEO_H264_LEVEL_1_2;
        case C2Config::LEVEL_AVC_1_3: return V4L2_MPEG_VIDEO_H264_LEVEL_1_3;
        case C2Config::LEVEL_AVC_2:   return V4L2_MPEG_VIDEO_H264_LEVEL_2_0;
        case C2Config::LEVEL_AVC_2_1: return V4L2_MPEG_VIDEO_H264_LEVEL_2_1;
        case C2Config::LEVEL_AVC_2_2: return V4L2_MPEG_VIDEO_H264_LEVEL_2_2;
        case C2Config::LEVEL_AVC_3:   return V4L2_MPEG_VIDEO_H264_LEVEL_3_0;
        case C2Config::LEVEL_AVC_3_1: return V4L2_MPEG_VIDEO_H264_LEVEL_3_1;
        case C2Config::LEVEL_AVC_3_2: return V4L2_MPEG_VIDEO_H264_LEVEL_3_2;
        case C2Config::LEVEL_AVC_4:   return V4L2_MPEG_VIDEO_H264_LEVEL_4_0;
        case C2Config::LEVEL_AVC_4_1: return V4L2_MPEG_VIDEO_H264_LEVEL_4_1;
        case C2Config::LEVEL_AVC_4_2: return V4L2_MPEG_VIDEO_H264_LEVEL_4_2;
        case C2Config::LEVEL_AVC_5:   return V4L2_MPEG_VIDEO_H264_LEVEL_5_0;
        case C2Config::LEVEL_AVC_5_1: return V4L2_MPEG_VIDEO_H264_LEVEL_5_1;
        case C2Config::LEVEL_AVC_5_2: return V4L2_MPEG_VIDEO_H264_LEVEL_5_2;
        default:                      return V4L2_MPEG_VIDEO_H264_LEVEL_4_1;
    }
}

int32_t mapHevcProfileToV4l2(C2Config::profile_t p) {
    switch (p) {
        case C2Config::PROFILE_HEVC_MAIN_STILL:
            return V4L2_MPEG_VIDEO_HEVC_PROFILE_MAIN_STILL_PICTURE;
        case C2Config::PROFILE_HEVC_MAIN:
        default:
            return V4L2_MPEG_VIDEO_HEVC_PROFILE_MAIN;
    }
}

int32_t mapHevcLevelToV4l2(C2Config::level_t lv) {
    switch (lv) {
        case C2Config::LEVEL_HEVC_MAIN_1:   return V4L2_MPEG_VIDEO_HEVC_LEVEL_1;
        case C2Config::LEVEL_HEVC_MAIN_2:   return V4L2_MPEG_VIDEO_HEVC_LEVEL_2;
        case C2Config::LEVEL_HEVC_MAIN_2_1: return V4L2_MPEG_VIDEO_HEVC_LEVEL_2_1;
        case C2Config::LEVEL_HEVC_MAIN_3:   return V4L2_MPEG_VIDEO_HEVC_LEVEL_3;
        case C2Config::LEVEL_HEVC_MAIN_3_1: return V4L2_MPEG_VIDEO_HEVC_LEVEL_3_1;
        case C2Config::LEVEL_HEVC_MAIN_4:
        case C2Config::LEVEL_HEVC_HIGH_4:   return V4L2_MPEG_VIDEO_HEVC_LEVEL_4;
        case C2Config::LEVEL_HEVC_MAIN_4_1:
        case C2Config::LEVEL_HEVC_HIGH_4_1: return V4L2_MPEG_VIDEO_HEVC_LEVEL_4_1;
        case C2Config::LEVEL_HEVC_MAIN_5:
        case C2Config::LEVEL_HEVC_HIGH_5:   return V4L2_MPEG_VIDEO_HEVC_LEVEL_5;
        case C2Config::LEVEL_HEVC_MAIN_5_1:
        case C2Config::LEVEL_HEVC_HIGH_5_1: return V4L2_MPEG_VIDEO_HEVC_LEVEL_5_1;
        case C2Config::LEVEL_HEVC_MAIN_5_2:
        case C2Config::LEVEL_HEVC_HIGH_5_2: return V4L2_MPEG_VIDEO_HEVC_LEVEL_5_2;
        default:                            return V4L2_MPEG_VIDEO_HEVC_LEVEL_4_1;
    }
}

// 从 Annex-B 码流中提取前导参数集 (H.264 SPS/PPS 或 HEVC VPS/SPS/PPS)，供 C2StreamInitDataInfo::output 使用。
// 若整个包仅含参数集不含图像分片，则 *outOnlyCsd 置 true。
size_t extractAnnexBCsdPrefix(ElishCodecId id, const uint8_t* data, size_t len, bool* outOnlyCsd) {
    *outOnlyCsd = false;
    if (!data || len < 5) return 0;

    auto findStartCode = [&](size_t from, size_t* scPos, size_t* hdrPos) -> bool {
        for (size_t i = from; i + 3 < len; ++i) {
            if (data[i] == 0 && data[i + 1] == 0) {
                if (data[i + 2] == 1) {
                    *scPos = i;
                    *hdrPos = i + 3;
                    return *hdrPos < len;
                }
                if (i + 4 < len && data[i + 2] == 0 && data[i + 3] == 1) {
                    *scPos = i;
                    *hdrPos = i + 4;
                    return *hdrPos < len;
                }
            }
        }
        return false;
    };

    auto isParamNal = [&](uint8_t b) -> bool {
        if (id == ElishCodecId::Avc) {
            uint8_t t = b & 0x1fu;
            return (t == 7 || t == 8);  // SPS / PPS
        }
        if (id == ElishCodecId::Hevc) {
            uint8_t t = (b >> 1) & 0x3fu;
            return (t == 32 || t == 33 || t == 34);  // VPS / SPS / PPS
        }
        return false;
    };

    size_t pos = 0;
    size_t sc = 0;
    size_t hdr = 0;
    size_t csdEnd = 0;
    bool sawParam = false;
    bool sawNonParam = false;

    while (findStartCode(pos, &sc, &hdr)) {
        size_t nextSc = len;
        size_t nextHdr = len;
        bool hasNext = findStartCode(hdr, &nextSc, &nextHdr);
        size_t nalEnd = hasNext ? nextSc : len;

        if (isParamNal(data[hdr])) {
            sawParam = true;
            csdEnd = nalEnd;
        } else {
            sawNonParam = true;
            break;
        }
        if (!hasNext) break;
        pos = nextSc;
    }

    if (sawParam && !sawNonParam) {
        *outOnlyCsd = true;
        return len;
    }
    return sawParam ? csdEnd : 0;
}

// ARM64 NEON 快速 RGBA/BGRA -> NV12 (BT.709 / BT.601 Limited Range) 转换，
// 使 VirtualDisplay / screenrecord / 游戏录屏可直接走 Venus 硬件编码。
void convertRgbaToNv12(const uint8_t* srcBase, int32_t srcStride,
                       uint32_t width, uint32_t height,
                       bool swapRb, bool bt709,
                       uint8_t* dstY, uint32_t dstYStride,
                       uint8_t* dstUV, uint32_t dstUVStride) {
    // 8-bit 定点系数（按 256 缩放）：
    // BT.709 Limited: Y = (47*R + 157*G + 16*B + 128)>>8 + 16
    //                 U = (-26*R - 87*G + 112*B + 128)>>8 + 128
    //                 V = (112*R - 102*G - 10*B + 128)>>8 + 128
    // BT.601 Limited: Y = (66*R + 129*G + 25*B + 128)>>8 + 16
    //                 U = (-38*R - 74*G + 112*B + 128)>>8 + 128
    //                 V = (112*R - 94*G - 18*B + 128)>>8 + 128
    const uint8_t cyR = bt709 ? 47 : 66;
    const uint8_t cyG = bt709 ? 157 : 129;
    const uint8_t cyB = bt709 ? 16 : 25;
    const int16_t cuR = bt709 ? -26 : -38;
    const int16_t cuG = bt709 ? -87 : -74;
    const int16_t cuB = 112;
    const int16_t cvR = 112;
    const int16_t cvG = bt709 ? -102 : -94;
    const int16_t cvB = bt709 ? -10 : -18;

    const uint8x8_t vCyR = vdup_n_u8(cyR);
    const uint8x8_t vCyG = vdup_n_u8(cyG);
    const uint8x8_t vCyB = vdup_n_u8(cyB);
    const uint16x8_t v128u = vdupq_n_u16(128);
    const uint8x8_t v16u = vdup_n_u8(16);

    const int16x8_t vCuR = vdupq_n_s16(cuR);
    const int16x8_t vCuG = vdupq_n_s16(cuG);
    const int16x8_t vCuB = vdupq_n_s16(cuB);
    const int16x8_t vCvR = vdupq_n_s16(cvR);
    const int16x8_t vCvG = vdupq_n_s16(cvG);
    const int16x8_t vCvB = vdupq_n_s16(cvB);
    const int16x8_t v128s = vdupq_n_s16(128);
    const int16x8_t vZeroS = vdupq_n_s16(0);
    const int16x8_t v255S = vdupq_n_s16(255);

    auto computeYRow = [&](const uint8_t* row, uint8_t* outY) {
        uint32_t x = 0;
        for (; x + 16 <= width; x += 16) {
            uint8x16x4_t p = vld4q_u8(row + x * 4);
            uint8x16_t r = swapRb ? p.val[2] : p.val[0];
            uint8x16_t g = p.val[1];
            uint8x16_t b = swapRb ? p.val[0] : p.val[2];

            uint16x8_t yLo = vmull_u8(vget_low_u8(r), vCyR);
            yLo = vmlal_u8(yLo, vget_low_u8(g), vCyG);
            yLo = vmlal_u8(yLo, vget_low_u8(b), vCyB);
            yLo = vaddq_u16(yLo, v128u);

            uint16x8_t yHi = vmull_u8(vget_high_u8(r), vCyR);
            yHi = vmlal_u8(yHi, vget_high_u8(g), vCyG);
            yHi = vmlal_u8(yHi, vget_high_u8(b), vCyB);
            yHi = vaddq_u16(yHi, v128u);

            uint8x8_t lo8 = vadd_u8(vshrn_n_u16(yLo, 8), v16u);
            uint8x8_t hi8 = vadd_u8(vshrn_n_u16(yHi, 8), v16u);
            vst1q_u8(outY + x, vcombine_u8(lo8, hi8));
        }
        for (; x < width; ++x) {
            const uint8_t* px = row + x * 4;
            uint32_t r = swapRb ? px[2] : px[0];
            uint32_t g = px[1];
            uint32_t b = swapRb ? px[0] : px[2];
            outY[x] = static_cast<uint8_t>(((cyR * r + cyG * g + cyB * b + 128u) >> 8) + 16u);
        }
    };

    for (uint32_t y = 0; y < height; y += 2) {
        const uint8_t* row0 = srcBase + static_cast<int64_t>(y) * srcStride;
        const uint8_t* row1 = (y + 1 < height)
                ? (srcBase + static_cast<int64_t>(y + 1) * srcStride)
                : row0;

        computeYRow(row0, dstY + y * dstYStride);
        if (y + 1 < height) {
            computeYRow(row1, dstY + (y + 1) * dstYStride);
        }

        uint8_t* uvRow = dstUV + (y / 2) * dstUVStride;
        uint32_t x = 0;
        for (; x + 16 <= width; x += 16) {
            uint8x16x4_t p0 = vld4q_u8(row0 + x * 4);
            uint8x16x4_t p1 = vld4q_u8(row1 + x * 4);
            uint8x16_t r0 = swapRb ? p0.val[2] : p0.val[0];
            uint8x16_t g0 = p0.val[1];
            uint8x16_t b0 = swapRb ? p0.val[0] : p0.val[2];
            uint8x16_t r1 = swapRb ? p1.val[2] : p1.val[0];
            uint8x16_t g1 = p1.val[1];
            uint8x16_t b1 = swapRb ? p1.val[0] : p1.val[2];

            // 2x2 盒式下采样求平均 R/G/B（8 组色度像素）
            uint16x8_t rSum = vpadalq_u8(vpaddlq_u8(r0), r1);
            uint16x8_t gSum = vpadalq_u8(vpaddlq_u8(g0), g1);
            uint16x8_t bSum = vpadalq_u8(vpaddlq_u8(b0), b1);
            int16x8_t rAvg = vreinterpretq_s16_u16(vrshrq_n_u16(rSum, 2));
            int16x8_t gAvg = vreinterpretq_s16_u16(vrshrq_n_u16(gSum, 2));
            int16x8_t bAvg = vreinterpretq_s16_u16(vrshrq_n_u16(bSum, 2));

            int16x8_t uVal = vmulq_s16(rAvg, vCuR);
            uVal = vmlaq_s16(uVal, gAvg, vCuG);
            uVal = vmlaq_s16(uVal, bAvg, vCuB);
            uVal = vaddq_s16(vshrq_n_s16(vaddq_s16(uVal, v128s), 8), v128s);
            uVal = vminq_s16(vmaxq_s16(uVal, vZeroS), v255S);

            int16x8_t vVal = vmulq_s16(rAvg, vCvR);
            vVal = vmlaq_s16(vVal, gAvg, vCvG);
            vVal = vmlaq_s16(vVal, bAvg, vCvB);
            vVal = vaddq_s16(vshrq_n_s16(vaddq_s16(vVal, v128s), 8), v128s);
            vVal = vminq_s16(vmaxq_s16(vVal, vZeroS), v255S);

            uint8x8x2_t uv;
            uv.val[0] = vqmovun_s16(uVal);
            uv.val[1] = vqmovun_s16(vVal);
            vst2_u8(uvRow + x, uv);
        }
        for (; x + 1 < width; x += 2) {
            const uint8_t* a0 = row0 + x * 4;
            const uint8_t* a1 = row0 + (x + 1) * 4;
            const uint8_t* b0 = row1 + x * 4;
            const uint8_t* b1 = row1 + (x + 1) * 4;
            int32_t r = ((swapRb ? (a0[2] + a1[2] + b0[2] + b1[2])
                                 : (a0[0] + a1[0] + b0[0] + b1[0])) + 2) >> 2;
            int32_t g = (a0[1] + a1[1] + b0[1] + b1[1] + 2) >> 2;
            int32_t b = ((swapRb ? (a0[0] + a1[0] + b0[0] + b1[0])
                                 : (a0[2] + a1[2] + b0[2] + b1[2])) + 2) >> 2;
            int32_t u = ((cuR * r + cuG * g + cuB * b + 128) >> 8) + 128;
            int32_t v = ((cvR * r + cvG * g + cvB * b + 128) >> 8) + 128;
            uvRow[x] = static_cast<uint8_t>(std::clamp(u, 0, 255));
            uvRow[x + 1] = static_cast<uint8_t>(std::clamp(v, 0, 255));
        }
    }
}

}  // namespace

ElishV4L2Encoder::ElishV4L2Encoder(c2_node_id_t id, std::shared_ptr<ElishV4L2EncIntf> intf)
    : mIntf(std::move(intf)),
      mIntfAdapter(std::make_shared<ElishV4L2EncComponentInterface>(id, mIntf)) {
    mEventFd = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
}

ElishV4L2Encoder::~ElishV4L2Encoder() {
    release();
    if (mEventFd >= 0) {
        close(mEventFd);
        mEventFd = -1;
    }
}

std::shared_ptr<C2ComponentInterface> ElishV4L2Encoder::intf() {
    return mIntfAdapter;
}

void ElishV4L2Encoder::wakeWorker() {
    if (mEventFd >= 0) {
        uint64_t one = 1;
        ssize_t ignored = write(mEventFd, &one, sizeof(one));
        (void)ignored;
    }
}

void ElishV4L2Encoder::drainEventFd() {
    if (mEventFd >= 0) {
        uint64_t val = 0;
        while (read(mEventFd, &val, sizeof(val)) > 0) {}
    }
}

c2_status_t ElishV4L2Encoder::setListener_vb(
        const std::shared_ptr<Listener>& listener, c2_blocking_t /*mayBlock*/) {
    std::lock_guard<std::mutex> lk(mStateMutex);
    if (mState == State::RELEASED) return C2_BAD_STATE;
    mListener = listener;
    return C2_OK;
}

c2_status_t ElishV4L2Encoder::start() {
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
    mWorker = std::thread(&ElishV4L2Encoder::workerLoop, this);
    return C2_OK;
}

c2_status_t ElishV4L2Encoder::stop() {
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

c2_status_t ElishV4L2Encoder::reset() {
    c2_status_t st = stop();
    return (st == C2_BAD_STATE) ? C2_BAD_STATE : C2_OK;
}

c2_status_t ElishV4L2Encoder::release() {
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

c2_status_t ElishV4L2Encoder::queue_nb(std::list<std::unique_ptr<C2Work>>* const items) {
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

c2_status_t ElishV4L2Encoder::announce_nb(const std::vector<C2WorkOutline>& /*items*/) {
    return C2_OMITTED;
}

c2_status_t ElishV4L2Encoder::flush_sm(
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

c2_status_t ElishV4L2Encoder::drain_nb(drain_mode_t mode) {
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

std::string ElishV4L2Encoder::findVenusEncoderNode() {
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
                    if (strstr(buf, "qcom-venus-encoder") != nullptr) {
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

bool ElishV4L2Encoder::ensureBlockPool() {
    C2BlockPool::local_id_t wantedId = mIntf->getOutputBlockPoolId();
    if (mBlockPool && mBlockPoolId == wantedId) {
        return true;
    }
    mBlockPool.reset();
    c2_status_t err = android::GetCodec2BlockPool(wantedId, shared_from_this(), &mBlockPool);
    if (err != C2_OK || !mBlockPool) {
        err = android::GetCodec2BlockPool(C2BlockPool::BASIC_LINEAR, shared_from_this(), &mBlockPool);
        if (err != C2_OK || !mBlockPool) {
            ALOGE("%s: GetCodec2BlockPool(BASIC_LINEAR) failed: %d", mIntf->desc().name, err);
            return false;
        }
        mBlockPoolId = C2BlockPool::BASIC_LINEAR;
    } else {
        mBlockPoolId = wantedId;
    }
    return true;
}

bool ElishV4L2Encoder::openAndSetupV4l2() {
    std::string node = findVenusEncoderNode();
    if (node.empty()) {
        ALOGE("%s: qcom-venus-encoder device node not found", mIntf->desc().name);
        return false;
    }

    mV4l2Fd = open(node.c_str(), O_RDWR | O_NONBLOCK | O_CLOEXEC);
    if (mV4l2Fd < 0) {
        ALOGE("%s: open(%s) failed: %s", mIntf->desc().name, node.c_str(), strerror(errno));
        return false;
    }

    struct v4l2_event_subscription sub{};
    sub.type = V4L2_EVENT_EOS;
    (void)xioctl(mV4l2Fd, VIDIOC_SUBSCRIBE_EVENT, &sub);

    const uint32_t visW = std::clamp(mIntf->getInputWidth(),
                                     mIntf->desc().minWidth, mIntf->desc().maxWidth) & ~1u;
    const uint32_t visH = std::clamp(mIntf->getInputHeight(),
                                     mIntf->desc().minHeight, mIntf->desc().maxHeight) & ~1u;
    const uint32_t maxOutBytes = std::max(mIntf->getMaxOutputBufferSize(), 1024U * 1024U);
    mVisibleW = visW;
    mVisibleH = visH;

    // 1) 配置 CAPTURE (码流输出) 格式
    struct v4l2_format capFmt{};
    capFmt.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
    capFmt.fmt.pix_mp.pixelformat = mIntf->desc().v4l2Fourcc;
    capFmt.fmt.pix_mp.width = visW;
    capFmt.fmt.pix_mp.height = visH;
    capFmt.fmt.pix_mp.num_planes = 1;
    capFmt.fmt.pix_mp.plane_fmt[0].sizeimage = maxOutBytes;
    if (xioctl(mV4l2Fd, VIDIOC_S_FMT, &capFmt) < 0) {
        ALOGE("%s: S_FMT(CAPTURE, 0x%x, %ux%u) failed: %s",
              mIntf->desc().name, mIntf->desc().v4l2Fourcc, visW, visH, strerror(errno));
        return false;
    }

    // 2) 配置 OUTPUT (NV12 原始帧输入) 格式及色彩属性
    C2ColorAspectsStruct ca = mIntf->getColorAspects();
    mUseBt709 = (ca.matrix == C2Color::MATRIX_BT709) ||
                (ca.matrix == C2Color::MATRIX_UNSPECIFIED && (visW >= 1280 || visH >= 720));

    struct v4l2_format outFmt{};
    outFmt.type = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE;
    outFmt.fmt.pix_mp.pixelformat = V4L2_PIX_FMT_NV12;
    outFmt.fmt.pix_mp.width = visW;
    outFmt.fmt.pix_mp.height = visH;
    outFmt.fmt.pix_mp.num_planes = 1;
    outFmt.fmt.pix_mp.colorspace = mUseBt709 ? V4L2_COLORSPACE_REC709 : V4L2_COLORSPACE_SMPTE170M;
    outFmt.fmt.pix_mp.ycbcr_enc = mUseBt709 ? V4L2_YCBCR_ENC_709 : V4L2_YCBCR_ENC_601;
    outFmt.fmt.pix_mp.quantization = (ca.range == C2Color::RANGE_FULL)
            ? V4L2_QUANTIZATION_FULL_RANGE : V4L2_QUANTIZATION_LIM_RANGE;
    outFmt.fmt.pix_mp.xfer_func = V4L2_XFER_FUNC_709;
    if (xioctl(mV4l2Fd, VIDIOC_S_FMT, &outFmt) < 0) {
        ALOGE("%s: S_FMT(OUTPUT, NV12, %ux%u) failed: %s",
              mIntf->desc().name, visW, visH, strerror(errno));
        return false;
    }

    mOutAlignedW = outFmt.fmt.pix_mp.width;
    mOutAlignedH = outFmt.fmt.pix_mp.height;
    mOutBytesPerLine = outFmt.fmt.pix_mp.plane_fmt[0].bytesperline;
    mOutSizeImage = outFmt.fmt.pix_mp.plane_fmt[0].sizeimage;
    if (mOutBytesPerLine < visW) mOutBytesPerLine = e6_align_up(visW, 128);
    if (mOutAlignedH < visH) mOutAlignedH = e6_align_up(visH, 32);

    // 3) 设置精确可见区域裁剪，避免 Venus 128x32 对齐导致码流底部绿边
    struct v4l2_selection sel{};
    sel.type = V4L2_BUF_TYPE_VIDEO_OUTPUT;
    sel.target = V4L2_SEL_TGT_CROP;
    sel.r.left = 0;
    sel.r.top = 0;
    sel.r.width = visW;
    sel.r.height = visH;
    if (xioctl(mV4l2Fd, VIDIOC_S_SELECTION, &sel) < 0) {
        ALOGW("%s: S_SELECTION(CROP %ux%u) failed: %s",
              mIntf->desc().name, visW, visH, strerror(errno));
    }

    // 4) 设置帧率 (VIDIOC_S_PARM)
    uint32_t fps = static_cast<uint32_t>(std::clamp(std::lround(mIntf->getFrameRate()), 1L, 120L));
    mFps = fps;
    struct v4l2_streamparm parm{};
    parm.type = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE;
    parm.parm.output.timeperframe.numerator = 1;
    parm.parm.output.timeperframe.denominator = fps;
    (void)xioctl(mV4l2Fd, VIDIOC_S_PARM, &parm);

    // 5) 在 REQBUFS 触发 venc_init_session 之前下发全部编码参数控件
    const uint32_t rawBr = std::clamp(mIntf->getBitrate(), 32000u, mIntf->desc().maxBitrate);
    const uint32_t br = (rawBr / 100u) * 100u;
    const auto brMode = mIntf->getBitrateMode();
    const bool isCbr = (brMode == C2Config::BITRATE_CONST ||
                        brMode == C2Config::BITRATE_CONST_SKIP_ALLOWED);
    const bool allowSkip = (brMode == C2Config::BITRATE_CONST_SKIP_ALLOWED ||
                            brMode == C2Config::BITRATE_VARIABLE_SKIP_ALLOWED);

    (void)setV4l2Ctrl(mV4l2Fd, V4L2_CID_MPEG_VIDEO_FRAME_RC_ENABLE, 1);
    (void)setV4l2Ctrl(mV4l2Fd, V4L2_CID_MPEG_VIDEO_FRAME_SKIP_MODE,
                      allowSkip ? V4L2_MPEG_VIDEO_FRAME_SKIP_MODE_LEVEL_LIMIT
                                : V4L2_MPEG_VIDEO_FRAME_SKIP_MODE_DISABLED);
    (void)setV4l2Ctrl(mV4l2Fd, V4L2_CID_MPEG_VIDEO_BITRATE_MODE,
                      isCbr ? V4L2_MPEG_VIDEO_BITRATE_MODE_CBR
                            : V4L2_MPEG_VIDEO_BITRATE_MODE_VBR);
    (void)setV4l2Ctrl(mV4l2Fd, V4L2_CID_MPEG_VIDEO_BITRATE, static_cast<int32_t>(br));
    mAppliedBitrate = br;
    if (!isCbr) {
        uint32_t peak = std::min<uint32_t>(br * 2u, 160000000u);
        (void)setV4l2Ctrl(mV4l2Fd, V4L2_CID_MPEG_VIDEO_BITRATE_PEAK, static_cast<int32_t>(peak));
    }

    (void)setV4l2Ctrl(mV4l2Fd, V4L2_CID_MPEG_VIDEO_B_FRAMES, 0);

    int64_t syncUs = mIntf->getSyncFrameIntervalUs();
    int32_t gopFrames = static_cast<int32_t>(fps);
    if (syncUs == 0) {
        gopFrames = 1;
    } else if (syncUs > 0 && syncUs < 30000000LL) {
        int64_t calc = (syncUs * static_cast<int64_t>(fps) + 500000LL) / 1000000LL;
        gopFrames = static_cast<int32_t>(std::clamp<int64_t>(calc, 1, 300));
    } else if (syncUs < 0 || syncUs >= 30000000LL) {
        gopFrames = 300;
    }
    (void)setV4l2Ctrl(mV4l2Fd, V4L2_CID_MPEG_VIDEO_GOP_SIZE, gopFrames);

    if (mIntf->desc().hasAnnexBCsd) {
        // 让 Venus 在每个 IDR 关键帧前附带 SPS/PPS(/VPS)，兼容 MediaMuxer、录屏与直播推流
        (void)setV4l2Ctrl(mV4l2Fd, V4L2_CID_MPEG_VIDEO_HEADER_MODE,
                          V4L2_MPEG_VIDEO_HEADER_MODE_JOINED_WITH_1ST_FRAME);
    }

    if (mIntf->desc().id == ElishCodecId::Avc) {
        int32_t vProf = mapAvcProfileToV4l2(mIntf->getProfile());
        int32_t vLvl = mapAvcLevelToV4l2(mIntf->getLevel());
        (void)setV4l2Ctrl(mV4l2Fd, V4L2_CID_MPEG_VIDEO_H264_PROFILE, vProf);
        (void)setV4l2Ctrl(mV4l2Fd, V4L2_CID_MPEG_VIDEO_H264_LEVEL, vLvl);
        if (vProf == V4L2_MPEG_VIDEO_H264_PROFILE_HIGH ||
            vProf == V4L2_MPEG_VIDEO_H264_PROFILE_CONSTRAINED_HIGH) {
            (void)setV4l2Ctrl(mV4l2Fd, V4L2_CID_MPEG_VIDEO_H264_ENTROPY_MODE,
                              V4L2_MPEG_VIDEO_H264_ENTROPY_MODE_CABAC);
            (void)setV4l2Ctrl(mV4l2Fd, V4L2_CID_MPEG_VIDEO_H264_8X8_TRANSFORM, 1);
        }
    } else if (mIntf->desc().id == ElishCodecId::Hevc) {
        (void)setV4l2Ctrl(mV4l2Fd, V4L2_CID_MPEG_VIDEO_HEVC_PROFILE,
                          mapHevcProfileToV4l2(mIntf->getProfile()));
        (void)setV4l2Ctrl(mV4l2Fd, V4L2_CID_MPEG_VIDEO_HEVC_LEVEL,
                          mapHevcLevelToV4l2(mIntf->getLevel()));
    } else if (mIntf->desc().id == ElishCodecId::Vp8) {
        (void)setV4l2Ctrl(mV4l2Fd, V4L2_CID_MPEG_VIDEO_VP8_PROFILE,
                          V4L2_MPEG_VIDEO_VP8_PROFILE_0);
    }

    // 6) 申请并映射 OUTPUT (NV12 输入) 与 CAPTURE (码流输出) 队列
    struct v4l2_requestbuffers rbOut{};
    rbOut.count = kEncOutputBufCount;
    rbOut.type = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE;
    rbOut.memory = V4L2_MEMORY_MMAP;
    if (xioctl(mV4l2Fd, VIDIOC_REQBUFS, &rbOut) < 0 || rbOut.count == 0) {
        ALOGE("%s: REQBUFS(OUTPUT) failed: %s", mIntf->desc().name, strerror(errno));
        return false;
    }

    mOutSlots.assign(rbOut.count, BufSlot{});
    for (uint32_t i = 0; i < rbOut.count; ++i) {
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
            ALOGE("%s: mmap(OUTPUT %u) failed: %s", mIntf->desc().name, i, strerror(errno));
            return false;
        }
        mOutSlots[i].addr = p;
        mOutSlots[i].length = pl.length;
        mOutSlots[i].queued = false;
    }

    struct v4l2_requestbuffers rbCap{};
    rbCap.count = kEncCaptureBufCount;
    rbCap.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
    rbCap.memory = V4L2_MEMORY_MMAP;
    if (xioctl(mV4l2Fd, VIDIOC_REQBUFS, &rbCap) < 0 || rbCap.count == 0) {
        ALOGE("%s: REQBUFS(CAPTURE) failed: %s", mIntf->desc().name, strerror(errno));
        return false;
    }

    mCapSlots.assign(rbCap.count, BufSlot{});
    for (uint32_t i = 0; i < rbCap.count; ++i) {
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
        mCapSlots[i].queued = false;
    }

    // 7) 入队全部 CAPTURE 缓冲并开启双向流
    for (uint32_t i = 0; i < mCapSlots.size(); ++i) {
        struct v4l2_buffer buf{};
        struct v4l2_plane pl{};
        buf.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
        buf.memory = V4L2_MEMORY_MMAP;
        buf.index = i;
        buf.length = 1;
        buf.m.planes = &pl;
        pl.length = static_cast<uint32_t>(mCapSlots[i].length);
        if (xioctl(mV4l2Fd, VIDIOC_QBUF, &buf) < 0) {
            ALOGE("%s: QBUF(CAPTURE %u) failed: %s", mIntf->desc().name, i, strerror(errno));
            return false;
        }
        mCapSlots[i].queued = true;
    }

    enum v4l2_buf_type capType = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
    enum v4l2_buf_type outType = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE;
    if (xioctl(mV4l2Fd, VIDIOC_STREAMON, &capType) < 0) {
        ALOGE("%s: STREAMON(CAPTURE) failed: %s", mIntf->desc().name, strerror(errno));
        return false;
    }
    if (xioctl(mV4l2Fd, VIDIOC_STREAMON, &outType) < 0) {
        ALOGE("%s: STREAMON(OUTPUT) failed: %s", mIntf->desc().name, strerror(errno));
        return false;
    }

    mStreaming = true;
    ALOGI("%s: opened %s (%ux%u aligned=%ux%u stride=%u fps=%u br=%u gop=%d %s)",
          mIntf->desc().name, node.c_str(), visW, visH, mOutAlignedW, mOutAlignedH,
          mOutBytesPerLine, fps, br, gopFrames, isCbr ? "CBR" : "VBR");
    return true;
}

void ElishV4L2Encoder::closeV4l2Device() {
    if (mV4l2Fd >= 0) {
        if (mStreaming) {
            enum v4l2_buf_type outType = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE;
            enum v4l2_buf_type capType = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
            (void)xioctl(mV4l2Fd, VIDIOC_STREAMOFF, &outType);
            (void)xioctl(mV4l2Fd, VIDIOC_STREAMOFF, &capType);
            mStreaming = false;
        }
        for (auto& s : mOutSlots) {
            if (s.addr && s.addr != MAP_FAILED) munmap(s.addr, s.length);
        }
        mOutSlots.clear();
        for (auto& s : mCapSlots) {
            if (s.addr && s.addr != MAP_FAILED) munmap(s.addr, s.length);
        }
        mCapSlots.clear();
        close(mV4l2Fd);
        mV4l2Fd = -1;
    }
    mBlockPool.reset();
}

bool ElishV4L2Encoder::applyDynamicControls() {
    if (mV4l2Fd < 0 || !mStreaming) return true;

    const uint32_t rawBr = std::clamp(mIntf->getBitrate(), 32000u, mIntf->desc().maxBitrate);
    const uint32_t br = (rawBr / 100u) * 100u;
    if (br != mAppliedBitrate) {
        if (setV4l2Ctrl(mV4l2Fd, V4L2_CID_MPEG_VIDEO_BITRATE, static_cast<int32_t>(br))) {
            mAppliedBitrate = br;
        }
    }

    if (mIntf->consumeSyncFrameRequest()) {
        (void)setV4l2Ctrl(mV4l2Fd, V4L2_CID_MPEG_VIDEO_FORCE_KEY_FRAME, 1);
    }
    return true;
}

bool ElishV4L2Encoder::copyGraphicBlockToNv12(const C2ConstGraphicBlock& block, uint8_t* dstNv12) {
    const C2GraphicView view = block.map().get();
    if (view.error() != C2_OK) {
        ALOGE("%s: input C2GraphicBlock::map() failed: %d", mIntf->desc().name, view.error());
        return false;
    }

    const C2PlanarLayout layout = view.layout();
    const uint8_t* const* srcPlanes = view.data();
    const uint32_t copyW = std::min(mVisibleW, view.width());
    const uint32_t copyH = std::min(mVisibleH, view.height());

    uint8_t* dstY = dstNv12;
    uint8_t* dstUV = dstNv12 + static_cast<size_t>(mOutBytesPerLine) * mOutAlignedH;

    // 若输入画面小于对齐缓冲区，补齐底部/右侧边缘避免编码器读取脏数据
    if (copyH < mOutAlignedH) {
        memset(dstY + static_cast<size_t>(copyH) * mOutBytesPerLine, 0x10,
               static_cast<size_t>(mOutAlignedH - copyH) * mOutBytesPerLine);
        uint32_t chCopyH = (copyH + 1) / 2;
        uint32_t chAlignedH = mOutAlignedH / 2;
        if (chCopyH < chAlignedH) {
            memset(dstUV + static_cast<size_t>(chCopyH) * mOutBytesPerLine, 0x80,
                   static_cast<size_t>(chAlignedH - chCopyH) * mOutBytesPerLine);
        }
    }

    if (layout.type == C2PlanarLayout::TYPE_YUV || layout.type == C2PlanarLayout::TYPE_YUVA) {
        const uint8_t* srcY = srcPlanes[C2PlanarLayout::PLANE_Y];
        const uint8_t* srcU = srcPlanes[C2PlanarLayout::PLANE_U];
        const uint8_t* srcV = srcPlanes[C2PlanarLayout::PLANE_V];
        if (!srcY || !srcU || !srcV) return false;

        const int32_t yRowInc = layout.planes[C2PlanarLayout::PLANE_Y].rowInc;
        const int32_t uRowInc = layout.planes[C2PlanarLayout::PLANE_U].rowInc;
        const int32_t vRowInc = layout.planes[C2PlanarLayout::PLANE_V].rowInc;
        const int32_t uColInc = layout.planes[C2PlanarLayout::PLANE_U].colInc;
        const int32_t vColInc = layout.planes[C2PlanarLayout::PLANE_V].colInc;

        for (uint32_t y = 0; y < copyH; ++y) {
            memcpy(dstY + static_cast<size_t>(y) * mOutBytesPerLine,
                   srcY + static_cast<int64_t>(y) * yRowInc, copyW);
        }

        const uint32_t chH = (copyH + 1) / 2;
        const uint32_t chW = (copyW + 1) / 2;
        const bool isNv12 = (uColInc == 2 && vColInc == 2 && srcV == srcU + 1);
        const bool isNv21 = (uColInc == 2 && vColInc == 2 && srcU == srcV + 1);
        const bool isPlanar = (uColInc == 1 && vColInc == 1);

        if (isNv12) {
            for (uint32_t y = 0; y < chH; ++y) {
                memcpy(dstUV + static_cast<size_t>(y) * mOutBytesPerLine,
                       srcU + static_cast<int64_t>(y) * uRowInc, chW * 2);
            }
        } else if (isPlanar) {
            for (uint32_t y = 0; y < chH; ++y) {
                const uint8_t* su = srcU + static_cast<int64_t>(y) * uRowInc;
                const uint8_t* sv = srcV + static_cast<int64_t>(y) * vRowInc;
                uint8_t* d = dstUV + static_cast<size_t>(y) * mOutBytesPerLine;
                uint32_t x = 0;
                for (; x + 16 <= chW; x += 16) {
                    uint8x16x2_t uv;
                    uv.val[0] = vld1q_u8(su + x);
                    uv.val[1] = vld1q_u8(sv + x);
                    vst2q_u8(d + x * 2, uv);
                }
                for (; x < chW; ++x) {
                    d[2 * x] = su[x];
                    d[2 * x + 1] = sv[x];
                }
            }
        } else if (isNv21) {
            for (uint32_t y = 0; y < chH; ++y) {
                const uint8_t* s = srcV + static_cast<int64_t>(y) * vRowInc;
                uint8_t* d = dstUV + static_cast<size_t>(y) * mOutBytesPerLine;
                uint32_t x = 0;
                for (; x + 16 <= chW; x += 16) {
                    uint8x16x2_t vu = vld2q_u8(s + x * 2);
                    uint8x16x2_t uv;
                    uv.val[0] = vu.val[1];
                    uv.val[1] = vu.val[0];
                    vst2q_u8(d + x * 2, uv);
                }
                for (; x < chW; ++x) {
                    d[2 * x] = s[2 * x + 1];
                    d[2 * x + 1] = s[2 * x];
                }
            }
        } else {
            for (uint32_t y = 0; y < chH; ++y) {
                const uint8_t* su = srcU + static_cast<int64_t>(y) * uRowInc;
                const uint8_t* sv = srcV + static_cast<int64_t>(y) * vRowInc;
                uint8_t* d = dstUV + static_cast<size_t>(y) * mOutBytesPerLine;
                for (uint32_t x = 0; x < chW; ++x) {
                    d[2 * x] = su[x * uColInc];
                    d[2 * x + 1] = sv[x * vColInc];
                }
            }
        }
        return true;
    }

    if (layout.type == C2PlanarLayout::TYPE_RGBA || layout.type == C2PlanarLayout::TYPE_RGB) {
        const uint8_t* srcR = srcPlanes[C2PlanarLayout::PLANE_R];
        const uint8_t* srcG = srcPlanes[C2PlanarLayout::PLANE_G];
        const uint8_t* srcB = srcPlanes[C2PlanarLayout::PLANE_B];
        if (!srcR || !srcG || !srcB) return false;

        const int32_t colInc = layout.planes[C2PlanarLayout::PLANE_R].colInc;
        const int32_t rowInc = layout.planes[C2PlanarLayout::PLANE_R].rowInc;
        if (colInc == 4 && (srcG == srcR + 1 || srcG == srcB + 1)) {
            const bool isBgra = (srcB < srcR);
            const uint8_t* base = isBgra ? srcB : srcR;
            convertRgbaToNv12(base, rowInc, copyW, copyH, isBgra, mUseBt709,
                              dstY, mOutBytesPerLine, dstUV, mOutBytesPerLine);
            return true;
        }
        // 通用非 4B 交错 RGB 回退
        const uint32_t cyR = mUseBt709 ? 47 : 66;
        const uint32_t cyG = mUseBt709 ? 157 : 129;
        const uint32_t cyB = mUseBt709 ? 16 : 25;
        const int32_t cuR = mUseBt709 ? -26 : -38;
        const int32_t cuG = mUseBt709 ? -87 : -74;
        const int32_t cvG = mUseBt709 ? -102 : -94;
        const int32_t cvB = mUseBt709 ? -10 : -18;
        for (uint32_t y = 0; y < copyH; ++y) {
            const uint8_t* rr = srcR + static_cast<int64_t>(y) * rowInc;
            const uint8_t* rg = srcG + static_cast<int64_t>(y) * rowInc;
            const uint8_t* rb = srcB + static_cast<int64_t>(y) * rowInc;
            uint8_t* dy = dstY + static_cast<size_t>(y) * mOutBytesPerLine;
            uint8_t* duv = dstUV + static_cast<size_t>(y / 2) * mOutBytesPerLine;
            for (uint32_t x = 0; x < copyW; ++x) {
                uint32_t r = rr[x * colInc];
                uint32_t g = rg[x * colInc];
                uint32_t b = rb[x * colInc];
                dy[x] = static_cast<uint8_t>(((cyR * r + cyG * g + cyB * b + 128u) >> 8) + 16u);
                if ((y & 1u) == 0 && (x & 1u) == 0) {
                    int32_t u = ((cuR * static_cast<int32_t>(r) + cuG * static_cast<int32_t>(g) +
                                  112 * static_cast<int32_t>(b) + 128) >> 8) + 128;
                    int32_t v = ((112 * static_cast<int32_t>(r) + cvG * static_cast<int32_t>(g) +
                                  cvB * static_cast<int32_t>(b) + 128) >> 8) + 128;
                    duv[x] = static_cast<uint8_t>(std::clamp(u, 0, 255));
                    duv[x + 1] = static_cast<uint8_t>(std::clamp(v, 0, 255));
                }
            }
        }
        return true;
    }

    ALOGE("%s: unsupported input graphic layout type=%u", mIntf->desc().name, layout.type);
    return false;
}

void ElishV4L2Encoder::completeWorkEmpty(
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

void ElishV4L2Encoder::deliverEncodedPacket(
        uint64_t tag, const uint8_t* data, size_t len, uint32_t v4l2Flags, bool isLast) {
    // 若 Venus 单独吐出纯参数集包（无图像分片），先缓存 CSD 待合并至首个 IDR 帧一起上报
    if (mIntf->desc().hasAnnexBCsd && len > 0) {
        bool onlyCsd = false;
        size_t csdLen = extractAnnexBCsdPrefix(mIntf->desc().id, data, len, &onlyCsd);
        if (onlyCsd) {
            mCachedCsd.assign(data, data + len);
            return;
        }
        if (csdLen > 0 && !mCsdEmitted) {
            mCachedCsd.assign(data, data + csdLen);
        }
    }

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
        if (isLast && mEosWork) {
            completeWorkEmpty(std::move(mEosWork), C2_OK, C2FrameData::FLAG_END_OF_STREAM);
        }
        return;
    }

    if (work->worklets.empty()) {
        work->worklets.emplace_back(new C2Worklet);
    }
    auto& worklet = work->worklets.front();
    worklet->output.ordinal = work->input.ordinal;
    worklet->output.buffers.clear();

    if (len > 0) {
        if (!ensureBlockPool()) {
            completeWorkEmpty(std::move(work), C2_NO_MEMORY, 0);
            reportError(C2_NO_MEMORY);
            return;
        }

        // 若此前收到独立 CSD 且当前首帧未包含前缀，则在首帧缓冲前拼接
        const bool prependCached = (!mCsdEmitted && !mCachedCsd.empty() &&
                                    mIntf->desc().hasAnnexBCsd &&
                                    (len < mCachedCsd.size() ||
                                     memcmp(data, mCachedCsd.data(), mCachedCsd.size()) != 0));
        const size_t totalBytes = len + (prependCached ? mCachedCsd.size() : 0);

        std::shared_ptr<C2LinearBlock> block;
        C2MemoryUsage usage(C2MemoryUsage::CPU_READ | C2MemoryUsage::CPU_WRITE);
        c2_status_t err = mBlockPool->fetchLinearBlock(
                static_cast<uint32_t>(totalBytes), usage, &block);
        if (err != C2_OK || !block) {
            ALOGE("%s: fetchLinearBlock(%zu) failed: %d", mIntf->desc().name, totalBytes, err);
            completeWorkEmpty(std::move(work), C2_NO_MEMORY, 0);
            return;
        }

        C2WriteView wv = block->map().get();
        if (wv.error() != C2_OK || wv.capacity() < totalBytes) {
            ALOGE("%s: C2LinearBlock::map() failed: %d", mIntf->desc().name, wv.error());
            completeWorkEmpty(std::move(work), C2_CORRUPTED, 0);
            return;
        }

        size_t off = 0;
        if (prependCached) {
            memcpy(wv.data(), mCachedCsd.data(), mCachedCsd.size());
            off = mCachedCsd.size();
        }
        memcpy(wv.data() + off, data, len);

        std::shared_ptr<C2Buffer> outBuf =
                C2Buffer::CreateLinearBuffer(block->share(0, totalBytes, C2Fence()));

        // 首帧同步通过 C2StreamInitDataInfo::output 上报 SPS/PPS(/VPS)，供 MediaMuxer 写 avcC/hvcC
        if (!mCsdEmitted && !mCachedCsd.empty()) {
            std::unique_ptr<C2StreamInitDataInfo::output> csdParam =
                    C2StreamInitDataInfo::output::AllocUnique(mCachedCsd.size(), 0u);
            if (csdParam) {
                memcpy(csdParam->m.value, mCachedCsd.data(), mCachedCsd.size());
                worklet->output.configUpdate.push_back(std::move(csdParam));
            }
            mCsdEmitted = true;
        }

        if (v4l2Flags & V4L2_BUF_FLAG_KEYFRAME) {
            outBuf->setInfo(std::make_shared<C2StreamPictureTypeMaskInfo::output>(
                    0u, C2Config::SYNC_FRAME));
        }
        worklet->output.buffers.push_back(std::move(outBuf));
    }

    uint32_t outFlags = 0;
    if (isLast && workHadEos) {
        outFlags |= C2FrameData::FLAG_END_OF_STREAM;
    }
    worklet->output.flags = static_cast<C2FrameData::flags_t>(outFlags);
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
}

void ElishV4L2Encoder::reportError(c2_status_t err) {
    std::shared_ptr<Listener> listener;
    {
        std::lock_guard<std::mutex> lk(mStateMutex);
        listener = mListener;
    }
    if (listener) {
        listener->onError_nb(shared_from_this(), err);
    }
}

void ElishV4L2Encoder::handleV4l2Events() {
    for (;;) {
        struct v4l2_event ev{};
        if (xioctl(mV4l2Fd, VIDIOC_DQEVENT, &ev) < 0) break;
        if (ev.type == V4L2_EVENT_EOS) {
            if (mDrainInProgress) {
                dequeueCaptureBuffers();
                finishDrain(true);
            }
        }
    }
}

void ElishV4L2Encoder::dequeueOutputBuffers() {
    if (!mStreaming) return;
    for (;;) {
        struct v4l2_buffer buf{};
        struct v4l2_plane pl{};
        buf.type = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE;
        buf.memory = V4L2_MEMORY_MMAP;
        buf.length = 1;
        buf.m.planes = &pl;
        if (xioctl(mV4l2Fd, VIDIOC_DQBUF, &buf) < 0) break;
        if (buf.index < mOutSlots.size()) {
            mOutSlots[buf.index].queued = false;
        }
    }
}

bool ElishV4L2Encoder::sendStopCmdIfNeeded() {
    if (mDrainCmdSent || mV4l2Fd < 0 || !mStreaming) return true;
    struct v4l2_encoder_cmd cmd{};
    cmd.cmd = V4L2_ENC_CMD_STOP;
    if (xioctl(mV4l2Fd, VIDIOC_ENCODER_CMD, &cmd) < 0) {
        ALOGW("%s: VIDIOC_ENCODER_CMD(STOP) failed: %s", mIntf->desc().name, strerror(errno));
        return false;
    }
    mDrainCmdSent = true;
    return true;
}

void ElishV4L2Encoder::finishDrain(bool emitEos) {
    while (!mPendingOrder.empty()) {
        uint64_t oldest = mPendingOrder.front();
        mPendingOrder.pop_front();
        auto it = mPendingWorks.find(oldest);
        if (it != mPendingWorks.end()) {
            bool eosFlag = emitEos && it->second.isEos;
            completeWorkEmpty(std::move(it->second.work), C2_OK,
                              eosFlag ? C2FrameData::FLAG_END_OF_STREAM : 0);
            mPendingWorks.erase(it);
        }
    }
    mPendingWorks.clear();

    if (mEosWork) {
        completeWorkEmpty(std::move(mEosWork), C2_OK,
                          emitEos ? C2FrameData::FLAG_END_OF_STREAM : 0);
    }

    mDrainInProgress = false;
    mDrainCmdSent = false;

    if (mV4l2Fd >= 0 && mStreaming) {
        struct v4l2_encoder_cmd cmd{};
        cmd.cmd = V4L2_ENC_CMD_START;
        (void)xioctl(mV4l2Fd, VIDIOC_ENCODER_CMD, &cmd);
    }
}

void ElishV4L2Encoder::enqueueInputWorks() {
    if (mDrainInProgress) return;

    for (;;) {
        std::unique_ptr<C2Work> work;
        {
            std::lock_guard<std::mutex> qlk(mQueueMutex);
            if (mInputQueue.empty()) break;
            // 若已打开流且当前无空闲 OUTPUT 槽位，先暂停取包，等硬件归还槽位
            if (mStreaming) {
                bool hasFree = false;
                for (const auto& s : mOutSlots) {
                    if (!s.queued) {
                        hasFree = true;
                        break;
                    }
                }
                if (!hasFree) break;
            }
            work = std::move(mInputQueue.front());
            mInputQueue.pop_front();
        }
        if (!work) continue;

        // 应用每帧携带的动态配置（如码率调整、立即请求 IDR 关键帧）
        if (!work->input.configUpdate.empty()) {
            std::vector<C2Param*> cfgParams;
            cfgParams.reserve(work->input.configUpdate.size());
            for (const auto& p : work->input.configUpdate) {
                if (p) cfgParams.push_back(p.get());
            }
            if (!cfgParams.empty()) {
                std::vector<std::unique_ptr<C2SettingResult>> failures;
                mIntf->config(cfgParams, C2_MAY_BLOCK, &failures);
            }
        }

        const bool isEos = (work->input.flags & C2FrameData::FLAG_END_OF_STREAM) != 0;
        const bool hasInput = !work->input.buffers.empty() && work->input.buffers.front() != nullptr &&
                              !work->input.buffers.front()->data().graphicBlocks().empty();

        if (!hasInput) {
            if (isEos) {
                if (!mSawFirstFrame || !mStreaming) {
                    completeWorkEmpty(std::move(work), C2_OK, C2FrameData::FLAG_END_OF_STREAM);
                } else {
                    mEosWork = std::move(work);
                    mDrainInProgress = true;
                    if (!sendStopCmdIfNeeded()) {
                        finishDrain(true);
                    }
                }
                break;
            }
            completeWorkEmpty(std::move(work), C2_OK, 0);
            continue;
        }

        if (!mStreaming) {
            if (!openAndSetupV4l2()) {
                completeWorkEmpty(std::move(work), C2_CORRUPTED,
                                  isEos ? C2FrameData::FLAG_END_OF_STREAM : 0);
                reportError(C2_CORRUPTED);
                break;
            }
        }

        applyDynamicControls();

        int freeIdx = -1;
        for (size_t i = 0; i < mOutSlots.size(); ++i) {
            if (!mOutSlots[i].queued) {
                freeIdx = static_cast<int>(i);
                break;
            }
        }
        if (freeIdx < 0) {
            std::lock_guard<std::mutex> qlk(mQueueMutex);
            mInputQueue.push_front(std::move(work));
            break;
        }

        auto& slot = mOutSlots[static_cast<size_t>(freeIdx)];
        auto gblocks = work->input.buffers.front()->data().graphicBlocks();
        if (gblocks.empty() ||
            !copyGraphicBlockToNv12(gblocks.front(), static_cast<uint8_t*>(slot.addr))) {
            completeWorkEmpty(std::move(work), C2_CORRUPTED,
                              isEos ? C2FrameData::FLAG_END_OF_STREAM : 0);
            continue;
        }

        // Venus 硬件码控依赖真实微秒级帧间隔计算瞬时码率，必须单调递增且避免 1us 假时间戳导致码控丢帧
        const uint64_t frameStepUs = std::max<uint64_t>(1000000ULL / std::max(mFps, 1u), 1000ULL);
        uint64_t encTsUs = work->input.ordinal.timestamp.peeku();
        if (encTsUs == 0 || (mLastEncTsUs > 0 && encTsUs <= mLastEncTsUs)) {
            encTsUs = (mLastEncTsUs > 0) ? (mLastEncTsUs + frameStepUs) : frameStepUs;
        }
        mLastEncTsUs = encTsUs;

        struct v4l2_buffer buf{};
        struct v4l2_plane pl{};
        buf.type = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE;
        buf.memory = V4L2_MEMORY_MMAP;
        buf.index = static_cast<uint32_t>(freeIdx);
        buf.length = 1;
        buf.m.planes = &pl;
        buf.timestamp.tv_sec = static_cast<long>(encTsUs / 1000000ULL);
        buf.timestamp.tv_usec = static_cast<long>(encTsUs % 1000000ULL);
        pl.bytesused = std::min<uint32_t>(
                mOutSizeImage > 0 ? mOutSizeImage : static_cast<uint32_t>(slot.length),
                static_cast<uint32_t>(slot.length));
        pl.length = static_cast<uint32_t>(slot.length);

        if (xioctl(mV4l2Fd, VIDIOC_QBUF, &buf) < 0) {
            ALOGE("%s: QBUF(OUTPUT slot=%d) failed: %s",
                  mIntf->desc().name, freeIdx, strerror(errno));
            completeWorkEmpty(std::move(work), C2_CORRUPTED,
                              isEos ? C2FrameData::FLAG_END_OF_STREAM : 0);
            continue;
        }

        slot.queued = true;
        mSawFirstFrame = true;
        mPendingWorks[encTsUs] = PendingWork{ std::move(work), isEos };
        mPendingOrder.push_back(encTsUs);

        if (isEos) {
            mDrainInProgress = true;
            if (!sendStopCmdIfNeeded()) {
                finishDrain(true);
            }
            break;
        }
    }
}

void ElishV4L2Encoder::dequeueCaptureBuffers() {
    if (!mStreaming) return;

    for (;;) {
        struct v4l2_buffer buf{};
        struct v4l2_plane pl{};
        buf.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
        buf.memory = V4L2_MEMORY_MMAP;
        buf.length = 1;
        buf.m.planes = &pl;

        if (xioctl(mV4l2Fd, VIDIOC_DQBUF, &buf) < 0) {
            if (errno == EPIPE && mDrainInProgress) {
                finishDrain(true);
            }
            break;
        }

        if (buf.index >= mCapSlots.size()) break;
        auto& slot = mCapSlots[buf.index];
        slot.queued = false;

        const bool isLast = (buf.flags & V4L2_BUF_FLAG_LAST) != 0;
        const uint64_t tag = static_cast<uint64_t>(buf.timestamp.tv_sec) * 1000000ULL +
                             static_cast<uint64_t>(buf.timestamp.tv_usec);
        const uint32_t dataOff = pl.data_offset;
        const size_t validBytes = (pl.bytesused > dataOff) ? (pl.bytesused - dataOff) : 0;

        if (validBytes > 0) {
            const uint8_t* ptr = static_cast<const uint8_t*>(slot.addr) + dataOff;
            deliverEncodedPacket(tag, ptr, validBytes, buf.flags, isLast);
        } else if (!isLast && !mPendingWorks.empty()) {
            // 若码控跳过帧导致 0 字节回包，立即完成对应 C2Work 以释放 Surface 输入槽位
            deliverEncodedPacket(tag, nullptr, 0, buf.flags, false);
        }

        if (!isLast) {
            struct v4l2_buffer qbuf{};
            struct v4l2_plane qpl{};
            qbuf.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
            qbuf.memory = V4L2_MEMORY_MMAP;
            qbuf.index = buf.index;
            qbuf.length = 1;
            qbuf.m.planes = &qpl;
            qpl.length = static_cast<uint32_t>(slot.length);
            if (xioctl(mV4l2Fd, VIDIOC_QBUF, &qbuf) == 0) {
                slot.queued = true;
            }
        } else if (mDrainInProgress) {
            finishDrain(true);
            break;
        }
    }
}

void ElishV4L2Encoder::handleFlushOnWorker() {
    std::list<std::unique_ptr<C2Work>> flushed;
    {
        std::lock_guard<std::mutex> qlk(mQueueMutex);
        while (!mInputQueue.empty()) {
            flushed.push_back(std::move(mInputQueue.front()));
            mInputQueue.pop_front();
        }
    }
    while (!mPendingOrder.empty()) {
        uint64_t oldest = mPendingOrder.front();
        mPendingOrder.pop_front();
        auto it = mPendingWorks.find(oldest);
        if (it != mPendingWorks.end()) {
            flushed.push_back(std::move(it->second.work));
            mPendingWorks.erase(it);
        }
    }
    mPendingWorks.clear();
    if (mEosWork) flushed.push_back(std::move(mEosWork));

    closeV4l2Device();
    mDrainInProgress = false;
    mDrainCmdSent = false;
    mSawFirstFrame = false;
    mCsdEmitted = false;
    mLastEncTsUs = 0;
    mCachedCsd.clear();

    {
        std::lock_guard<std::mutex> qlk(mQueueMutex);
        mFlushedWorks.splice(mFlushedWorks.end(), flushed);
        mFlushRequested = false;
        mFlushDone = true;
    }
    mStateCv.notify_all();
}

void ElishV4L2Encoder::handleStopOnWorker() {
    {
        std::lock_guard<std::mutex> qlk(mQueueMutex);
        mInputQueue.clear();
        mFlushedWorks.clear();
    }
    mPendingWorks.clear();
    mPendingOrder.clear();
    mEosWork.reset();
    closeV4l2Device();
    mDrainInProgress = false;
    mDrainCmdSent = false;
    mSawFirstFrame = false;
    mCsdEmitted = false;
    mLastEncTsUs = 0;
    mCachedCsd.clear();
    mStateCv.notify_all();
}

void ElishV4L2Encoder::workerLoop() {
    for (;;) {
        bool doStop = false;
        bool doFlush = false;
        bool doDrain = false;
        {
            std::lock_guard<std::mutex> qlk(mQueueMutex);
            doStop = mStopRequested;
            doFlush = mFlushRequested;
            doDrain = mDrainRequested;
            mDrainRequested = false;
        }

        if (doStop) {
            handleStopOnWorker();
            return;
        }
        if (doFlush) {
            handleFlushOnWorker();
            continue;
        }
        if (doDrain) {
            if (mSawFirstFrame && mStreaming && !mDrainInProgress) {
                mDrainInProgress = true;
                if (!sendStopCmdIfNeeded()) {
                    finishDrain(false);
                }
            }
        }

        dequeueOutputBuffers();
        dequeueCaptureBuffers();
        enqueueInputWorks();

        struct pollfd fds[2];
        nfds_t nfds = 1;
        fds[0].fd = mEventFd;
        fds[0].events = POLLIN;
        fds[0].revents = 0;

        if (mV4l2Fd >= 0 && mStreaming) {
            fds[1].fd = mV4l2Fd;
            fds[1].events = POLLPRI | POLLIN;
            bool hasFreeOut = false;
            bool hasPendingIn = false;
            for (const auto& s : mOutSlots) {
                if (!s.queued) {
                    hasFreeOut = true;
                    break;
                }
            }
            {
                std::lock_guard<std::mutex> qlk(mQueueMutex);
                hasPendingIn = !mInputQueue.empty();
            }
            if (hasPendingIn && !hasFreeOut) {
                fds[1].events |= POLLOUT;
            }
            fds[1].revents = 0;
            nfds = 2;
        }

        int pr = poll(fds, nfds, 100);
        if (pr < 0) {
            if (errno == EINTR) continue;
            ALOGE("%s: poll failed: %s", mIntf->desc().name, strerror(errno));
            continue;
        }

        if (fds[0].revents & POLLIN) {
            drainEventFd();
        }
        if (nfds == 2) {
            if (fds[1].revents & POLLPRI) handleV4l2Events();
            if (fds[1].revents & POLLOUT) dequeueOutputBuffers();
            if (fds[1].revents & POLLIN) dequeueCaptureBuffers();
        }
    }
}

}  // namespace elish618
