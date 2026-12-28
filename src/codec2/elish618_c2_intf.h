#pragma once

#include "elish618_c2_codecs.h"

#include <C2Component.h>
#include <C2Config.h>
#include <C2PlatformSupport.h>
#include <util/C2InterfaceHelper.h>
#include <linux/videodev2.h>

#include <memory>
#include <mutex>
#include <vector>

namespace elish618 {

class ElishV4L2Intf : public C2InterfaceHelper {
public:
    ElishV4L2Intf(const ElishCodecDesc& desc,
                  const std::shared_ptr<C2ReflectorHelper>& reflector);
    ~ElishV4L2Intf() override = default;

    const ElishCodecDesc& desc() const { return mDesc; }

    C2BlockPool::local_id_t getOutputBlockPoolId() const;
    uint32_t getPixelFormat() const;
    uint32_t getOutputWidth() const;
    uint32_t getOutputHeight() const;
    uint32_t getMaxInputBufferSize() const;
    uint64_t getOutputUsage() const;

    // 当 Venus 上报 V4L2_EVENT_SOURCE_CHANGE 时同步更新尺寸、裁剪、色彩空间与输出延迟，
    // 返回需随首帧 configUpdate 通知给 CCodec 的参数变更副本。
    std::vector<std::unique_ptr<C2Param>> updateFromV4l2Format(
            uint32_t codedW, uint32_t codedH,
            const C2Rect& crop,
            uint32_t minCaptureBufs,
            const struct v4l2_pix_format_mplane& pixmp);

    android_dataspace_t getAndroidDataspace() const;
    std::shared_ptr<const C2StreamHdrStaticMetadataInfo::output> getHdrStaticInfo() const;

private:
    static C2R SizeSetter(bool mayBlock, const C2P<C2StreamPictureSizeInfo::output>& oldMe,
                          C2P<C2StreamPictureSizeInfo::output>& me);
    static C2R MaxPictureSizeSetter(bool mayBlock, C2P<C2StreamMaxPictureSizeTuning::output>& me,
                                    const C2P<C2StreamPictureSizeInfo::output>& size);
    static C2R MaxInputSizeSetter(bool mayBlock, C2P<C2StreamMaxBufferSizeInfo::input>& me,
                                  const C2P<C2StreamMaxPictureSizeTuning::output>& maxSize);
    static C2R ProfileLevelSetter(bool mayBlock, C2P<C2StreamProfileLevelInfo::input>& me,
                                  const C2P<C2StreamPictureSizeInfo::output>& size);
    static C2R DefaultColorAspectsSetter(bool mayBlock,
                                         C2P<C2StreamColorAspectsTuning::output>& me);
    static C2R MergedColorAspectsSetter(bool mayBlock, C2P<C2StreamColorAspectsInfo::output>& me,
                                        const C2P<C2StreamColorAspectsInfo::input>& coded,
                                        const C2P<C2StreamColorAspectsTuning::output>& def);
    static C2R CropSetter(bool mayBlock,
                          const C2P<C2StreamCropRectInfo::output>& oldMe,
                          C2P<C2StreamCropRectInfo::output>& me,
                          const C2P<C2StreamPictureSizeInfo::output>& size);

    const ElishCodecDesc& mDesc;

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
    std::shared_ptr<C2StreamUsageTuning::output> mOutputUsage;
    std::shared_ptr<C2PortActualDelayTuning::input> mInputDelay;
    std::shared_ptr<C2PortActualDelayTuning::output> mOutputDelay;
    std::shared_ptr<C2ActualPipelineDelayTuning> mPipelineDelay;
    std::shared_ptr<C2SubscribedParamIndicesTuning> mSubscribedParamIndices;

    std::shared_ptr<C2StreamPictureSizeInfo::output> mSize;
    std::shared_ptr<C2StreamMaxPictureSizeTuning::output> mMaxSize;
    std::shared_ptr<C2StreamCropRectInfo::output> mCrop;
    std::shared_ptr<C2StreamMaxBufferSizeInfo::input> mMaxInputSize;
    std::shared_ptr<C2StreamPixelFormatInfo::output> mPixelFormat;
    std::shared_ptr<C2StreamProfileLevelInfo::input> mProfileLevel;
    std::shared_ptr<C2StreamColorAspectsInfo::input> mCodedColorAspects;
    std::shared_ptr<C2StreamColorAspectsTuning::output> mDefaultColorAspects;
    std::shared_ptr<C2StreamColorAspectsInfo::output> mColorAspects;
    std::shared_ptr<C2StreamHdrStaticMetadataInfo::output> mHdrStaticInfo;
};

class ElishV4L2ComponentInterface : public C2ComponentInterface {
public:
    ElishV4L2ComponentInterface(c2_node_id_t id, std::shared_ptr<ElishV4L2Intf> intf);
    ~ElishV4L2ComponentInterface() override = default;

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

    std::shared_ptr<ElishV4L2Intf> intf() const { return mIntf; }

private:
    c2_node_id_t mId;
    std::shared_ptr<ElishV4L2Intf> mIntf;
};

}  // namespace elish618
