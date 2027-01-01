#pragma once

#include "elish618_c2_codecs.h"

#include <C2Component.h>
#include <C2Config.h>
#include <C2PlatformSupport.h>
#include <util/C2InterfaceHelper.h>
#include <linux/videodev2.h>

#include <atomic>
#include <cstdint>
#include <memory>
#include <vector>

namespace elish618 {

class ElishV4L2EncIntf : public C2InterfaceHelper {
public:
    ElishV4L2EncIntf(const ElishEncoderDesc& desc,
                     const std::shared_ptr<C2ReflectorHelper>& reflector);
    ~ElishV4L2EncIntf() override = default;

    const ElishEncoderDesc& desc() const { return mDesc; }

    C2BlockPool::local_id_t getOutputBlockPoolId() const;
    uint32_t getInputWidth() const;
    uint32_t getInputHeight() const;
    float getFrameRate() const;
    uint32_t getBitrate() const;
    C2Config::bitrate_mode_t getBitrateMode() const;
    int64_t getSyncFrameIntervalUs() const;
    C2Config::profile_t getProfile() const;
    C2Config::level_t getLevel() const;
    uint32_t getMaxOutputBufferSize() const;
    C2Config::prepend_header_mode_t getPrependHeaderMode() const;
    C2ColorAspectsStruct getColorAspects() const;

    // 消费一次动态关键帧请求（由 config_vb 或 work->input.configUpdate 触发）
    bool consumeSyncFrameRequest();

private:
    static C2R SizeSetter(bool mayBlock,
                          const C2P<C2StreamPictureSizeInfo::input>& oldMe,
                          C2P<C2StreamPictureSizeInfo::input>& me);
    static C2R MaxOutputSizeSetter(bool mayBlock,
                                   C2P<C2StreamMaxBufferSizeInfo::output>& me,
                                   const C2P<C2StreamPictureSizeInfo::input>& size);
    static C2R BitrateSetter(bool mayBlock,
                             C2P<C2StreamBitrateInfo::output>& me);
    static C2R FrameRateSetter(bool mayBlock,
                               C2P<C2StreamFrameRateInfo::output>& me);
    static C2R ProfileLevelSetter(bool mayBlock,
                                  C2P<C2StreamProfileLevelInfo::output>& me,
                                  const C2P<C2StreamPictureSizeInfo::input>& size);
    static C2R ColorAspectsSetter(bool mayBlock,
                                  C2P<C2StreamColorAspectsInfo::input>& me);
    static C2R CodedColorAspectsSetter(bool mayBlock,
                                       C2P<C2StreamColorAspectsInfo::output>& me,
                                       const C2P<C2StreamColorAspectsInfo::input>& coded);

    const ElishEncoderDesc& mDesc;

    std::shared_ptr<C2ApiFeaturesSetting> mApiFeatures;
    std::shared_ptr<C2ComponentNameSetting> mName;
    std::shared_ptr<C2ComponentAliasesSetting> mAliases;
    std::shared_ptr<C2ComponentDomainSetting> mDomain;
    std::shared_ptr<C2ComponentKindSetting> mKind;
    std::shared_ptr<C2PortMediaTypeSetting::input> mInputMediaType;
    std::shared_ptr<C2PortMediaTypeSetting::output> mOutputMediaType;
    std::shared_ptr<C2StreamBufferTypeSetting::input> mInputFormat;
    std::shared_ptr<C2StreamBufferTypeSetting::output> mOutputFormat;
    std::shared_ptr<C2PortAllocatorsTuning::input> mInputAllocators;
    std::shared_ptr<C2PortAllocatorsTuning::output> mOutputAllocators;
    std::shared_ptr<C2PortBlockPoolsTuning::output> mOutputBlockPools;
    std::shared_ptr<C2StreamUsageTuning::input> mInputUsage;
    std::shared_ptr<C2PortActualDelayTuning::input> mInputDelay;
    std::shared_ptr<C2PortActualDelayTuning::output> mOutputDelay;
    std::shared_ptr<C2ActualPipelineDelayTuning> mPipelineDelay;
    std::shared_ptr<C2SubscribedParamIndicesTuning> mSubscribedParamIndices;

    std::shared_ptr<C2StreamPictureSizeInfo::input> mSize;
    std::shared_ptr<C2StreamPixelFormatInfo::input> mPixelFormat;
    std::shared_ptr<C2StreamMaxBufferSizeInfo::output> mMaxOutputSize;
    std::shared_ptr<C2StreamFrameRateInfo::output> mFrameRate;
    std::shared_ptr<C2StreamBitrateInfo::output> mBitrate;
    std::shared_ptr<C2StreamBitrateModeTuning::output> mBitrateMode;
    std::shared_ptr<C2StreamSyncFrameIntervalTuning::output> mSyncFramePeriod;
    std::shared_ptr<C2StreamRequestSyncFrameTuning::output> mRequestSync;
    std::shared_ptr<C2StreamGopTuning::output> mGop;
    std::shared_ptr<C2StreamIntraRefreshTuning::output> mIntraRefresh;
    std::shared_ptr<C2StreamProfileLevelInfo::output> mProfileLevel;
    std::shared_ptr<C2StreamColorAspectsInfo::input> mColorAspects;
    std::shared_ptr<C2StreamColorAspectsInfo::output> mCodedColorAspects;
    std::shared_ptr<C2PrependHeaderModeSetting> mPrependHeader;
};

class ElishV4L2EncComponentInterface : public C2ComponentInterface {
public:
    ElishV4L2EncComponentInterface(c2_node_id_t id, std::shared_ptr<ElishV4L2EncIntf> intf);
    ~ElishV4L2EncComponentInterface() override = default;

    C2String getName() const override { return mIntf->desc().name; }
    c2_node_id_t getId() const override { return mId; }

    c2_status_t query_vb(
            const std::vector<C2Param*>& stackParams,
            const std::vector<C2Param::Index>& heapParamIndices,
            c2_blocking_t mayBlock,
            std::vector<std::unique_ptr<C2Param>>* const heapParams) const override {
        return mIntf->query(stackParams, heapParamIndices, mayBlock, heapParams);
    }

    c2_status_t config_vb(
            const std::vector<C2Param*>& params,
            c2_blocking_t mayBlock,
            std::vector<std::unique_ptr<C2SettingResult>>* const failures) override {
        return mIntf->config(params, mayBlock, failures);
    }

    c2_status_t createTunnel_sm(c2_node_id_t) override { return C2_OMITTED; }
    c2_status_t releaseTunnel_sm(c2_node_id_t) override { return C2_OMITTED; }

    c2_status_t querySupportedParams_nb(
            std::vector<std::shared_ptr<C2ParamDescriptor>>* const params) const override {
        return mIntf->querySupportedParams(params);
    }

    c2_status_t querySupportedValues_vb(
            std::vector<C2FieldSupportedValuesQuery>& fields,
            c2_blocking_t mayBlock) const override {
        return mIntf->querySupportedValues(fields, mayBlock);
    }

    std::shared_ptr<ElishV4L2EncIntf> intf() const { return mIntf; }

private:
    c2_node_id_t mId;
    std::shared_ptr<ElishV4L2EncIntf> mIntf;
};

}  // namespace elish618
