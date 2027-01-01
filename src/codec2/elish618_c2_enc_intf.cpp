#include "elish618_c2_enc_intf.h"
#include "../graphics/elish618_gralloc.h"

#include <hardware/gralloc.h>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace elish618 {

namespace {

template <typename T>
std::shared_ptr<T> AllocSharedString(const char* s) {
    size_t len = s ? strlen(s) : 0;
    std::shared_ptr<T> p = T::AllocShared(len + 1);
    if (p && len > 0) memcpy(p->m.value, s, len);
    if (p) p->m.value[len] = '\0';
    return p;
}

template <typename T>
C2R NonStrictNoDeps(bool /*mayBlock*/, C2InterfaceHelper::C2P<T>& /*me*/) {
    return C2R::Ok();
}

}  // namespace

ElishV4L2EncIntf::ElishV4L2EncIntf(const ElishEncoderDesc& desc,
                                   const std::shared_ptr<C2ReflectorHelper>& reflector)
    : C2InterfaceHelper(reflector), mDesc(desc) {
    setDerivedInstance(this);

    addParameter(
            DefineParam(mApiFeatures, C2_PARAMKEY_API_FEATURES)
                    .withConstValue(new C2ApiFeaturesSetting(static_cast<C2Config::api_feature_t>(
                            C2Config::API_REFLECTION | C2Config::API_VALUES |
                            C2Config::API_CURRENT_VALUES | C2Config::API_DEPENDENCY)))
                    .build());

    addParameter(
            DefineParam(mName, C2_PARAMKEY_COMPONENT_NAME)
                    .withConstValue(AllocSharedString<C2ComponentNameSetting>(mDesc.name))
                    .build());

    if (mDesc.alias && mDesc.alias[0] != '\0') {
        addParameter(
                DefineParam(mAliases, C2_PARAMKEY_COMPONENT_ALIASES)
                        .withConstValue(AllocSharedString<C2ComponentAliasesSetting>(mDesc.alias))
                        .build());
    }

    addParameter(
            DefineParam(mDomain, C2_PARAMKEY_COMPONENT_DOMAIN)
                    .withConstValue(new C2ComponentDomainSetting(C2Component::DOMAIN_VIDEO))
                    .build());

    addParameter(
            DefineParam(mKind, C2_PARAMKEY_COMPONENT_KIND)
                    .withConstValue(new C2ComponentKindSetting(C2Component::KIND_ENCODER))
                    .build());

    addParameter(
            DefineParam(mInputMediaType, C2_PARAMKEY_INPUT_MEDIA_TYPE)
                    .withConstValue(
                            AllocSharedString<C2PortMediaTypeSetting::input>("video/raw"))
                    .build());

    addParameter(
            DefineParam(mOutputMediaType, C2_PARAMKEY_OUTPUT_MEDIA_TYPE)
                    .withConstValue(
                            AllocSharedString<C2PortMediaTypeSetting::output>(mDesc.mediaType))
                    .build());

    addParameter(
            DefineParam(mInputFormat, C2_PARAMKEY_INPUT_STREAM_BUFFER_TYPE)
                    .withConstValue(new C2StreamBufferTypeSetting::input(0u, C2BufferData::GRAPHIC))
                    .build());

    addParameter(
            DefineParam(mOutputFormat, C2_PARAMKEY_OUTPUT_STREAM_BUFFER_TYPE)
                    .withConstValue(new C2StreamBufferTypeSetting::output(0u, C2BufferData::LINEAR))
                    .build());

    const C2Allocator::id_t inputAllocs[] = { android::C2PlatformAllocatorStore::GRALLOC };
    const C2Allocator::id_t outputAllocs[] = { android::C2PlatformAllocatorStore::DMABUFHEAP };
    const C2BlockPool::local_id_t outputPools[] = { C2BlockPool::BASIC_LINEAR };

    addParameter(
            DefineParam(mInputAllocators, C2_PARAMKEY_INPUT_ALLOCATORS)
                    .withDefault(C2PortAllocatorsTuning::input::AllocShared(inputAllocs))
                    .withFields({ C2F(mInputAllocators, m.values[0]).any(),
                                  C2F(mInputAllocators, m.values).inRange(0, 1) })
                    .withSetter(NonStrictNoDeps<C2PortAllocatorsTuning::input>)
                    .build());

    addParameter(
            DefineParam(mOutputAllocators, C2_PARAMKEY_OUTPUT_ALLOCATORS)
                    .withDefault(C2PortAllocatorsTuning::output::AllocShared(outputAllocs))
                    .withFields({ C2F(mOutputAllocators, m.values[0]).any(),
                                  C2F(mOutputAllocators, m.values).inRange(0, 1) })
                    .withSetter(NonStrictNoDeps<C2PortAllocatorsTuning::output>)
                    .build());

    addParameter(
            DefineParam(mOutputBlockPools, C2_PARAMKEY_OUTPUT_BLOCK_POOLS)
                    .withDefault(C2PortBlockPoolsTuning::output::AllocShared(outputPools))
                    .withFields({ C2F(mOutputBlockPools, m.values[0]).any(),
                                  C2F(mOutputBlockPools, m.values).inRange(0, 1) })
                    .withSetter(NonStrictNoDeps<C2PortBlockPoolsTuning::output>)
                    .build());

    // 声明 GRALLOC_USAGE_HW_VIDEO_ENCODER，使 elish618_allocator 禁用 UBWC 分配线性缓冲区
    addParameter(
            DefineParam(mInputUsage, C2_PARAMKEY_INPUT_STREAM_USAGE)
                    .withConstValue(new C2StreamUsageTuning::input(
                            0u, static_cast<uint64_t>(GRALLOC_USAGE_HW_VIDEO_ENCODER)))
                    .build());

    addParameter(
            DefineParam(mInputDelay, C2_PARAMKEY_INPUT_DELAY)
                    .withConstValue(new C2PortActualDelayTuning::input(0u))
                    .build());

    addParameter(
            DefineParam(mOutputDelay, C2_PARAMKEY_OUTPUT_DELAY)
                    .withConstValue(new C2PortActualDelayTuning::output(0u))
                    .build());

    addParameter(
            DefineParam(mPipelineDelay, C2_PARAMKEY_PIPELINE_DELAY)
                    .withConstValue(new C2ActualPipelineDelayTuning(2u))
                    .build());

    addParameter(
            DefineParam(mSubscribedParamIndices, C2_PARAMKEY_SUBSCRIBED_PARAM_INDICES)
                    .withDefault(C2SubscribedParamIndicesTuning::AllocShared(0u))
                    .withFields({ C2F(mSubscribedParamIndices, m.values[0]).any(),
                                  C2F(mSubscribedParamIndices, m.values).any() })
                    .withSetter(NonStrictNoDeps<C2SubscribedParamIndicesTuning>)
                    .build());

    addParameter(
            DefineParam(mSize, C2_PARAMKEY_PICTURE_SIZE)
                    .withDefault(new C2StreamPictureSizeInfo::input(0u, 1280, 720))
                    .withFields({
                        C2F(mSize, width).inRange(mDesc.minWidth, mDesc.maxWidth, 2),
                        C2F(mSize, height).inRange(mDesc.minHeight, mDesc.maxHeight, 2),
                    })
                    .withSetter(SizeSetter)
                    .build());

    addParameter(
            DefineParam(mPixelFormat, C2_PARAMKEY_PIXEL_FORMAT)
                    .withDefault(new C2StreamPixelFormatInfo::input(0u, HAL_PF_YCBCR_420_888))
                    .withFields({
                        C2F(mPixelFormat, value).oneOf({
                            static_cast<uint32_t>(HAL_PF_YCBCR_420_888),
                            static_cast<uint32_t>(HAL_PF_IMPLEMENTATION_DEFINED),
                            static_cast<uint32_t>(HAL_PF_RGBA_8888),
                            static_cast<uint32_t>(HAL_PF_RGBX_8888),
                            static_cast<uint32_t>(HAL_PF_YV12),
                        }),
                    })
                    .withSetter(NonStrictNoDeps<C2StreamPixelFormatInfo::input>)
                    .build());

    addParameter(
            DefineParam(mMaxOutputSize, C2_PARAMKEY_OUTPUT_MAX_BUFFER_SIZE)
                    .withDefault(new C2StreamMaxBufferSizeInfo::output(0u, 2U * 1024U * 1024U))
                    .withFields({
                        C2F(mMaxOutputSize, value).inRange(256U * 1024U, 8U * 1024U * 1024U),
                    })
                    .calculatedAs(MaxOutputSizeSetter, mSize)
                    .build());

    addParameter(
            DefineParam(mFrameRate, C2_PARAMKEY_FRAME_RATE)
                    .withDefault(new C2StreamFrameRateInfo::output(0u, 30.0f))
                    .withFields({ C2F(mFrameRate, value).inRange(1.0f, 480.0f) })
                    .withSetter(FrameRateSetter)
                    .build());

    addParameter(
            DefineParam(mBitrate, C2_PARAMKEY_BITRATE)
                    .withDefault(new C2StreamBitrateInfo::output(0u, 4000000u))
                    .withFields({ C2F(mBitrate, value).inRange(32000u, mDesc.maxBitrate) })
                    .withSetter(BitrateSetter)
                    .build());

    addParameter(
            DefineParam(mBitrateMode, C2_PARAMKEY_BITRATE_MODE)
                    .withDefault(new C2StreamBitrateModeTuning::output(
                            0u, C2Config::BITRATE_VARIABLE))
                    .withFields({
                        C2F(mBitrateMode, value).oneOf({
                            C2Config::BITRATE_VARIABLE,
                            C2Config::BITRATE_CONST,
                            C2Config::BITRATE_VARIABLE_SKIP_ALLOWED,
                            C2Config::BITRATE_CONST_SKIP_ALLOWED,
                        }),
                    })
                    .withSetter(NonStrictNoDeps<C2StreamBitrateModeTuning::output>)
                    .build());

    addParameter(
            DefineParam(mSyncFramePeriod, C2_PARAMKEY_SYNC_FRAME_INTERVAL)
                    .withDefault(new C2StreamSyncFrameIntervalTuning::output(0u, 1000000))
                    .withFields({ C2F(mSyncFramePeriod, value).any() })
                    .withSetter(NonStrictNoDeps<C2StreamSyncFrameIntervalTuning::output>)
                    .build());

    addParameter(
            DefineParam(mRequestSync, C2_PARAMKEY_REQUEST_SYNC_FRAME)
                    .withDefault(new C2StreamRequestSyncFrameTuning::output(0u, C2_FALSE))
                    .withFields({ C2F(mRequestSync, value).oneOf({ C2_FALSE, C2_TRUE }) })
                    .withSetter(NonStrictNoDeps<C2StreamRequestSyncFrameTuning::output>)
                    .build());

    addParameter(
            DefineParam(mGop, C2_PARAMKEY_GOP)
                    .withDefault(C2StreamGopTuning::output::AllocShared(
                            0 /* flexCount */, 0u /* stream */))
                    .withFields({ C2F(mGop, m.values[0].type_).any(),
                                  C2F(mGop, m.values[0].count).any() })
                    .withSetter(NonStrictNoDeps<C2StreamGopTuning::output>)
                    .build());

    addParameter(
            DefineParam(mIntraRefresh, C2_PARAMKEY_INTRA_REFRESH)
                    .withDefault(new C2StreamIntraRefreshTuning::output(
                            0u, C2Config::INTRA_REFRESH_DISABLED, 0.0f))
                    .withFields({
                        C2F(mIntraRefresh, mode).oneOf({
                            C2Config::INTRA_REFRESH_DISABLED,
                            C2Config::INTRA_REFRESH_ARBITRARY,
                        }),
                        C2F(mIntraRefresh, period).any(),
                    })
                    .withSetter(NonStrictNoDeps<C2StreamIntraRefreshTuning::output>)
                    .build());

    addParameter(
            DefineParam(mProfileLevel, C2_PARAMKEY_PROFILE_LEVEL)
                    .withDefault(new C2StreamProfileLevelInfo::output(
                            0u, mDesc.defaultProfile, mDesc.defaultLevel))
                    .withFields({
                        C2F(mProfileLevel, profile).oneOf(mDesc.profiles),
                        C2F(mProfileLevel, level).oneOf(mDesc.levels),
                    })
                    .withSetter(ProfileLevelSetter, mSize)
                    .build());

    addParameter(
            DefineParam(mColorAspects, C2_PARAMKEY_COLOR_ASPECTS)
                    .withDefault(new C2StreamColorAspectsInfo::input(
                            0u, C2Color::RANGE_UNSPECIFIED, C2Color::PRIMARIES_UNSPECIFIED,
                            C2Color::TRANSFER_UNSPECIFIED, C2Color::MATRIX_UNSPECIFIED))
                    .withFields({
                        C2F(mColorAspects, range).inRange(
                                C2Color::RANGE_UNSPECIFIED, C2Color::RANGE_OTHER),
                        C2F(mColorAspects, primaries).inRange(
                                C2Color::PRIMARIES_UNSPECIFIED, C2Color::PRIMARIES_OTHER),
                        C2F(mColorAspects, transfer).inRange(
                                C2Color::TRANSFER_UNSPECIFIED, C2Color::TRANSFER_OTHER),
                        C2F(mColorAspects, matrix).inRange(
                                C2Color::MATRIX_UNSPECIFIED, C2Color::MATRIX_OTHER),
                    })
                    .withSetter(ColorAspectsSetter)
                    .build());

    addParameter(
            DefineParam(mCodedColorAspects, C2_PARAMKEY_VUI_COLOR_ASPECTS)
                    .withDefault(new C2StreamColorAspectsInfo::output(
                            0u, C2Color::RANGE_LIMITED, C2Color::PRIMARIES_BT709,
                            C2Color::TRANSFER_170M, C2Color::MATRIX_BT709))
                    .withFields({
                        C2F(mCodedColorAspects, range).inRange(
                                C2Color::RANGE_UNSPECIFIED, C2Color::RANGE_OTHER),
                        C2F(mCodedColorAspects, primaries).inRange(
                                C2Color::PRIMARIES_UNSPECIFIED, C2Color::PRIMARIES_OTHER),
                        C2F(mCodedColorAspects, transfer).inRange(
                                C2Color::TRANSFER_UNSPECIFIED, C2Color::TRANSFER_OTHER),
                        C2F(mCodedColorAspects, matrix).inRange(
                                C2Color::MATRIX_UNSPECIFIED, C2Color::MATRIX_OTHER),
                    })
                    .withSetter(CodedColorAspectsSetter, mColorAspects)
                    .build());

    addParameter(
            DefineParam(mPrependHeader, C2_PARAMKEY_PREPEND_HEADER_MODE)
                    .withDefault(new C2PrependHeaderModeSetting(
                            C2Config::PREPEND_HEADER_TO_ALL_SYNC))
                    .withFields({
                        C2F(mPrependHeader, value).oneOf({
                            C2Config::PREPEND_HEADER_TO_NONE,
                            C2Config::PREPEND_HEADER_ON_CHANGE,
                            C2Config::PREPEND_HEADER_TO_ALL_SYNC,
                        }),
                    })
                    .withSetter(NonStrictNoDeps<C2PrependHeaderModeSetting>)
                    .build());
}

C2R ElishV4L2EncIntf::SizeSetter(bool /*mayBlock*/,
                                 const C2P<C2StreamPictureSizeInfo::input>& oldMe,
                                 C2P<C2StreamPictureSizeInfo::input>& me) {
    C2R res = C2R::Ok();
    if (!me.F(me.v.width).supportsAtAll(me.v.width)) {
        res = res.plus(C2SettingResultBuilder::BadValue(me.F(me.v.width)));
        me.set().width = oldMe.v.width;
    }
    if (!me.F(me.v.height).supportsAtAll(me.v.height)) {
        res = res.plus(C2SettingResultBuilder::BadValue(me.F(me.v.height)));
        me.set().height = oldMe.v.height;
    }
    return res;
}

C2R ElishV4L2EncIntf::MaxOutputSizeSetter(bool /*mayBlock*/,
                                          C2P<C2StreamMaxBufferSizeInfo::output>& me,
                                          const C2P<C2StreamPictureSizeInfo::input>& size) {
    uint64_t pixels = static_cast<uint64_t>(size.v.width) * size.v.height;
    uint64_t computed = std::clamp<uint64_t>(pixels * 3 / 2, 512U * 1024U, 8U * 1024U * 1024U);
    me.set().value = static_cast<uint32_t>(computed);
    return C2R::Ok();
}

C2R ElishV4L2EncIntf::BitrateSetter(bool /*mayBlock*/, C2P<C2StreamBitrateInfo::output>& me) {
    if (me.v.value < 32000u) me.set().value = 32000u;
    return C2R::Ok();
}

C2R ElishV4L2EncIntf::FrameRateSetter(bool /*mayBlock*/, C2P<C2StreamFrameRateInfo::output>& me) {
    if (!std::isfinite(me.v.value) || me.v.value < 1.0f) {
        me.set().value = 30.0f;
    } else if (me.v.value > 480.0f) {
        me.set().value = 480.0f;
    }
    return C2R::Ok();
}

C2R ElishV4L2EncIntf::ProfileLevelSetter(bool /*mayBlock*/,
                                         C2P<C2StreamProfileLevelInfo::output>& me,
                                         const C2P<C2StreamPictureSizeInfo::input>& /*size*/) {
    if (!me.F(me.v.profile).supportsAtAll(me.v.profile)) {
        me.set().profile = me.v.profile;
    }
    return C2R::Ok();
}

C2R ElishV4L2EncIntf::ColorAspectsSetter(bool /*mayBlock*/,
                                         C2P<C2StreamColorAspectsInfo::input>& me) {
    if (me.v.range > C2Color::RANGE_OTHER) me.set().range = C2Color::RANGE_OTHER;
    if (me.v.primaries > C2Color::PRIMARIES_OTHER) me.set().primaries = C2Color::PRIMARIES_OTHER;
    if (me.v.transfer > C2Color::TRANSFER_OTHER) me.set().transfer = C2Color::TRANSFER_OTHER;
    if (me.v.matrix > C2Color::MATRIX_OTHER) me.set().matrix = C2Color::MATRIX_OTHER;
    return C2R::Ok();
}

C2R ElishV4L2EncIntf::CodedColorAspectsSetter(
        bool /*mayBlock*/,
        C2P<C2StreamColorAspectsInfo::output>& me,
        const C2P<C2StreamColorAspectsInfo::input>& coded) {
    me.set().range = coded.v.range != C2Color::RANGE_UNSPECIFIED
            ? coded.v.range : C2Color::RANGE_LIMITED;
    me.set().primaries = coded.v.primaries != C2Color::PRIMARIES_UNSPECIFIED
            ? coded.v.primaries : C2Color::PRIMARIES_BT709;
    me.set().transfer = coded.v.transfer != C2Color::TRANSFER_UNSPECIFIED
            ? coded.v.transfer : C2Color::TRANSFER_170M;
    me.set().matrix = coded.v.matrix != C2Color::MATRIX_UNSPECIFIED
            ? coded.v.matrix : C2Color::MATRIX_BT709;
    return C2R::Ok();
}

C2BlockPool::local_id_t ElishV4L2EncIntf::getOutputBlockPoolId() const {
    auto lk = lock();
    if (mOutputBlockPools && mOutputBlockPools->flexCount() > 0) {
        return mOutputBlockPools->m.values[0];
    }
    return C2BlockPool::BASIC_LINEAR;
}

uint32_t ElishV4L2EncIntf::getInputWidth() const {
    auto lk = lock();
    return mSize ? mSize->width : 1280u;
}

uint32_t ElishV4L2EncIntf::getInputHeight() const {
    auto lk = lock();
    return mSize ? mSize->height : 720u;
}

float ElishV4L2EncIntf::getFrameRate() const {
    auto lk = lock();
    return mFrameRate ? mFrameRate->value : 30.0f;
}

uint32_t ElishV4L2EncIntf::getBitrate() const {
    auto lk = lock();
    return mBitrate ? mBitrate->value : 4000000u;
}

C2Config::bitrate_mode_t ElishV4L2EncIntf::getBitrateMode() const {
    auto lk = lock();
    return mBitrateMode ? mBitrateMode->value : C2Config::BITRATE_VARIABLE;
}

int64_t ElishV4L2EncIntf::getSyncFrameIntervalUs() const {
    auto lk = lock();
    return mSyncFramePeriod ? mSyncFramePeriod->value : 1000000;
}

C2Config::profile_t ElishV4L2EncIntf::getProfile() const {
    auto lk = lock();
    return mProfileLevel ? mProfileLevel->profile : mDesc.defaultProfile;
}

C2Config::level_t ElishV4L2EncIntf::getLevel() const {
    auto lk = lock();
    return mProfileLevel ? mProfileLevel->level : mDesc.defaultLevel;
}

uint32_t ElishV4L2EncIntf::getMaxOutputBufferSize() const {
    auto lk = lock();
    return mMaxOutputSize ? mMaxOutputSize->value : (2U * 1024U * 1024U);
}

C2Config::prepend_header_mode_t ElishV4L2EncIntf::getPrependHeaderMode() const {
    auto lk = lock();
    return mPrependHeader ? mPrependHeader->value : C2Config::PREPEND_HEADER_TO_ALL_SYNC;
}

C2ColorAspectsStruct ElishV4L2EncIntf::getColorAspects() const {
    auto lk = lock();
    if (mCodedColorAspects) {
        return *mCodedColorAspects;
    }
    return C2ColorAspectsStruct(C2Color::RANGE_LIMITED, C2Color::PRIMARIES_BT709,
                                C2Color::TRANSFER_170M, C2Color::MATRIX_BT709);
}

bool ElishV4L2EncIntf::consumeSyncFrameRequest() {
    auto lk = lock();
    if (mRequestSync && mRequestSync->value == C2_TRUE) {
        mRequestSync->value = C2_FALSE;
        return true;
    }
    return false;
}

ElishV4L2EncComponentInterface::ElishV4L2EncComponentInterface(
        c2_node_id_t id, std::shared_ptr<ElishV4L2EncIntf> intf)
    : mId(id), mIntf(std::move(intf)) {}

}  // namespace elish618
