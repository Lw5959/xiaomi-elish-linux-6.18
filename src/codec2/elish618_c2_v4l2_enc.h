#pragma once

#include "elish618_c2_enc_intf.h"

#include <C2Component.h>
#include <C2Work.h>
#include <linux/videodev2.h>

#include <condition_variable>
#include <cstdint>
#include <deque>
#include <list>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace elish618 {

class ElishV4L2Encoder : public C2Component,
                         public std::enable_shared_from_this<ElishV4L2Encoder> {
public:
    ElishV4L2Encoder(c2_node_id_t id, std::shared_ptr<ElishV4L2EncIntf> intf);
    ~ElishV4L2Encoder() override;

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

    struct BufSlot {
        void* addr = nullptr;
        size_t length = 0;
        bool queued = false;
    };

    struct PendingWork {
        std::unique_ptr<C2Work> work;
        bool isEos = false;
    };

    void wakeWorker();
    void drainEventFd();
    void workerLoop();

    static std::string findVenusEncoderNode();
    bool openAndSetupV4l2();
    void closeV4l2Device();
    bool applyDynamicControls();
    bool ensureBlockPool();

    void handleV4l2Events();
    void dequeueOutputBuffers();
    void enqueueInputWorks();
    void dequeueCaptureBuffers();
    bool sendStopCmdIfNeeded();
    void finishDrain(bool emitEos);
    void handleFlushOnWorker();
    void handleStopOnWorker();

    bool copyGraphicBlockToNv12(const C2ConstGraphicBlock& block, uint8_t* dstNv12);
    void deliverEncodedPacket(uint64_t tag, const uint8_t* data, size_t len,
                              uint32_t v4l2Flags, bool isLast);
    void completeWorkEmpty(std::unique_ptr<C2Work> work, c2_status_t result, uint32_t outFlags);
    void reportError(c2_status_t err);

    std::shared_ptr<ElishV4L2EncIntf> mIntf;
    std::shared_ptr<ElishV4L2EncComponentInterface> mIntfAdapter;

    std::mutex mStateMutex;
    std::condition_variable mStateCv;
    State mState = State::STOPPED;
    std::shared_ptr<Listener> mListener;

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
    bool mStreaming = false;
    bool mDrainInProgress = false;
    bool mDrainCmdSent = false;
    bool mSawFirstFrame = false;
    bool mCsdEmitted = false;

    uint32_t mVisibleW = 1280;
    uint32_t mVisibleH = 720;
    uint32_t mOutAlignedW = 1280;
    uint32_t mOutAlignedH = 736;
    uint32_t mOutBytesPerLine = 1280;
    uint32_t mOutSizeImage = 0;
    uint32_t mAppliedBitrate = 0;
    uint32_t mFps = 30;
    bool mUseBt709 = true;

    std::vector<BufSlot> mOutSlots;
    std::vector<BufSlot> mCapSlots;

    uint64_t mLastEncTsUs = 0;
    std::unordered_map<uint64_t, PendingWork> mPendingWorks;
    std::deque<uint64_t> mPendingOrder;
    std::unique_ptr<C2Work> mEosWork;
    std::vector<uint8_t> mCachedCsd;

    std::shared_ptr<C2BlockPool> mBlockPool;
    C2BlockPool::local_id_t mBlockPoolId = C2BlockPool::BASIC_LINEAR;
};

}  // namespace elish618
