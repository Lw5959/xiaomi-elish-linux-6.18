#pragma once

#include "elish618_c2_intf.h"

#include <C2Component.h>
#include <C2Work.h>
#include <linux/videodev2.h>

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <list>
#include <memory>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <vector>

namespace elish618 {

class ElishV4L2Decoder : public C2Component,
                         public std::enable_shared_from_this<ElishV4L2Decoder> {
public:
    ElishV4L2Decoder(c2_node_id_t id, std::shared_ptr<ElishV4L2Intf> intf);
    ~ElishV4L2Decoder() override;

    // C2Component overrides
    c2_status_t setListener_vb(
            const std::shared_ptr<Listener>& listener,
            c2_blocking_t mayBlock) override;
    c2_status_t queue_nb(std::list<std::unique_ptr<C2Work>>* const items) override;
    c2_status_t announce_nb(const std::vector<C2WorkOutline>& items) override;
    c2_status_t flush_sm(
            flush_mode_t mode,
            std::list<std::unique_ptr<C2Work>>* const flushedWork) override;
    c2_status_t drain_nb(drain_mode_t mode) override;
    c2_status_t start() override;
    c2_status_t stop() override;
    c2_status_t reset() override;
    c2_status_t release() override;
    std::shared_ptr<C2ComponentInterface> intf() override;

private:
    enum class State {
        STOPPED,
        RUNNING,
        RELEASED,
    };

    struct OutSlot {
        void* addr = nullptr;
        size_t length = 0;
        bool queued = false;
    };

    struct CapSlot {
        void* addr = nullptr;     // 仅 MMAP 模式有效
        size_t length = 0;
        bool queued = false;
        std::shared_ptr<C2GraphicBlock> block;  // 仅 DMABUF 模式有效
        uint64_t lastBufferId = 0;              // 缓存 Gralloc buffer_id 复用同一 V4L2 槽位减少 SMMU 映射
    };

    struct PendingWork {
        std::unique_ptr<C2Work> work;
        bool isEos = false;
    };

    void wakeWorker();
    void drainEventFd();
    void workerLoop();

    // V4L2 设备初始化与销毁
    static std::string findVenusDecoderNode();
    bool openAndSetupOutput();
    void closeV4l2Device();
    bool setupCaptureQueue(bool isDrc);
    void teardownCaptureQueue();

    // 流处理与事件状态机
    void handleV4l2Events();
    void dequeueOutputBuffers();
    void enqueueInputWorks();
    void topUpCaptureDmabufs();
    void dequeueCaptureBuffers();
    bool sendStopCmdIfNeeded();
    void finishDrain(bool emitEos);
    void handleFlushOnWorker();
    void handleStopOnWorker();

    // 帧交付与像素转换辅助
    bool fillGraphicBlockFromMmap(const CapSlot& slot,
                                  uint32_t bytesUsed,
                                  std::shared_ptr<C2GraphicBlock>* outBlock);
    bool deliverFrame(uint64_t tag, std::shared_ptr<C2GraphicBlock> block, bool isLast);
    void completeWorkEmpty(std::unique_ptr<C2Work> work, c2_status_t result, uint32_t outFlags);
    void reportError(c2_status_t err);
    bool ensureBlockPool();

    std::shared_ptr<ElishV4L2Intf> mIntf;
    std::shared_ptr<ElishV4L2ComponentInterface> mIntfAdapter;

    std::mutex mStateMutex;
    std::condition_variable mStateCv;
    State mState = State::STOPPED;
    std::shared_ptr<Listener> mListener;

    // 主线程与解码工作线程之间的命令/输入队列
    std::mutex mQueueMutex;
    std::deque<std::unique_ptr<C2Work>> mInputQueue;
    bool mFlushRequested = false;
    bool mStopRequested = false;
    bool mDrainRequested = false;
    bool mFlushDone = false;
    std::list<std::unique_ptr<C2Work>> mFlushedWorks;

    int mEventFd = -1;
    std::thread mWorker;

    // 以下字段仅由 mWorker 线程访问
    int mV4l2Fd = -1;
    bool mOutStreaming = false;
    bool mCapStreaming = false;
    bool mCapUseDmabuf = false;
    bool mDrcPending = false;
    bool mCapSawLast = false;
    bool mDrainInProgress = false;
    bool mDrainCmdSent = false;
    bool mSawFirstFrame = false;

    std::vector<OutSlot> mOutSlots;
    std::vector<CapSlot> mCapSlots;

    // 当前 CAPTURE 格式与裁剪信息
    uint32_t mCapPixFmt = V4L2_PIX_FMT_NV12;
    uint32_t mCapCodedW = 0;
    uint32_t mCapCodedH = 0;
    uint32_t mCapBytesPerLine = 0;
    uint32_t mCapSizeImage = 0;
    C2Rect mCapCrop{0, 0};
    uint32_t mMinCapBufs = 8;
    std::vector<std::unique_ptr<C2Param>> mPendingConfigUpdates;

    // CSD (SPS/PPS/VPS) 缓存：Seek / Flush 后自动补发给首帧，避免参考头丢失
    std::vector<uint8_t> mCsdCache;
    bool mCsdCacheComplete = false;
    bool mNeedPrependCsd = false;

    // 帧标签 <-> C2Work 映射表（支持 B 帧重排与精确 PTS 还原）
    uint64_t mNextTag = 1;
    std::unordered_map<uint64_t, PendingWork> mPendingWorks;
    std::deque<uint64_t> mPendingOrder;
    std::unique_ptr<C2Work> mEosWork;

    // 输出缓冲池
    std::shared_ptr<C2BlockPool> mBlockPool;
    C2BlockPool::local_id_t mBlockPoolId = C2BlockPool::BASIC_GRAPHIC;
    bool mPoolFetchBackoff = false;
};

}  // namespace elish618
