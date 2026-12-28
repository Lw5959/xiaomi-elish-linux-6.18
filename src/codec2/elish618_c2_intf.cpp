#include "elish618_c2_intf.h"
#include "../graphics/elish618_gralloc.h"

#include <hardware/gralloc.h>

#include <algorithm>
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

// 将 V4L2 色彩属性转换为标准 C2ColorAspectsStruct（未知项保留 UNSPECIFIED 由合并逻辑回退）
void v4l2ToC2Color(const struct v4l2_pix_format_mplane& pixmp,
                   C2ColorAspectsStruct* out) {
    out->range = C2Color::RANGE_UNSPECIFIED;
    out->primaries = C2Color::PRIMARIES_UNSPECIFIED;
    out->transfer = C2Color::TRANSFER_UNSPECIFIED;
    out->matrix = C2Color::MATRIX_UNSPECIFIED;

    switch (pixmp.quantization) {
        case V4L2_QUANTIZATION_FULL_RANGE:
            out->range = C2Color::RANGE_FULL;
            break;
        case V4L2_QUANTIZATION_LIM_RANGE:
            out->range = C2Color::RANGE_LIMITED;
            break;
        default:
            break;
    }

    switch (pixmp.colorspace) {
        case V4L2_COLORSPACE_REC709:
            out->primaries = C2Color::PRIMARIES_BT709;
            out->transfer = C2Color::TRANSFER_170M;
            out->matrix = C2Color::MATRIX_BT709;
            break;
        case V4L2_COLORSPACE_SMPTE170M:
            out->primaries = C2Color::PRIMARIES_BT601_525;
            out->transfer = C2Color::TRANSFER_170M;
            out->matrix = C2Color::MATRIX_BT601;
            break;
        case V4L2_COLORSPACE_470_SYSTEM_BG:
            out->primaries = C2Color::PRIMARIES_BT601_625;
            out->transfer = C2Color::TRANSFER_170M;
            out->matrix = C2Color::MATRIX_BT601;
            break;
        case V4L2_COLORSPACE_BT2020:
            out->primaries = C2Color::PRIMARIES_BT2020;
            out->transfer = C2Color::TRANSFER_170M;
            out->matrix = C2Color::MATRIX_BT2020;
            break;
        case V4L2_COLORSPACE_SRGB:
            out->primaries = C2Color::PRIMARIES_BT709;
            out->transfer = C2Color::TRANSFER_SRGB;
            out->matrix = C2Color::MATRIX_BT709;
            break;
        default:
            break;
    }

    switch (pixmp.ycbcr_enc) {
        case V4L2_YCBCR_ENC_709:
            out->matrix = C2Color::MATRIX_BT709;
            break;
        case V4L2_YCBCR_ENC_601:
            out->matrix = C2Color::MATRIX_BT601;
            break;
        case V4L2_YCBCR_ENC_BT2020:
            out->matrix = C2Color::MATRIX_BT2020;
            break;
        case V4L2_YCBCR_ENC_BT2020_CONST_LUM:
            out->matrix = C2Color::MATRIX_BT2020_CONSTANT;
            break;
        default:
            break;
    }

    switch (pixmp.xfer_func) {
        case V4L2_XFER_FUNC_709:
            out->transfer = C2Color::TRANSFER_170M;
            break;
        case V4L2_XFER_FUNC_SRGB:
            out->transfer = C2Color::TRANSFER_SRGB;
            break;
        case V4L2_XFER_FUNC_SMPTE2084:
            out->transfer = C2Color::TRANSFER_ST2084;
            break;
        case V4L2_XFER_FUNC_NONE:
            out->transfer = C2Color::TRANSFER_LINEAR;
            break;
        default:
            break;
    }
}

}  // namespace

ElishV4L2Intf::ElishV4L2Intf(const ElishCodecDesc& desc,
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
                    .withConstValue(new C2ComponentKindSetting(C2Component::KIND_DECODER))
                    .build());

    addParameter(
            DefineParam(mInputMediaType, C2_PARAMKEY_INPUT_MEDIA_TYPE)
                    .withConstValue(
                            AllocSharedString<C2PortMediaTypeSetting::input>(mDesc.mediaType))
                    .build());

    addParameter(
            DefineParam(mOutputMediaType, C2_PARAMKEY_OUTPUT_MEDIA_TYPE)
                    .withConstValue(
                            AllocSharedString<C2PortMediaTypeSetting::output>("video/raw"))
                    .build());

    addParameter(
            DefineParam(mInputFormat, C2_PARAMKEY_INPUT_STREAM_BUFFER_TYPE)
                    .withConstValue(new C2StreamBufferTypeSetting::input(0u, C2BufferData::LINEAR))
                    .build());

    addParameter(
            DefineParam(mOutputFormat, C2_PARAMKEY_OUTPUT_STREAM_BUFFER_TYPE)
                    .withConstValue(new C2StreamBufferTypeSetting::output(0u, C2BufferData::GRAPHIC))
                    .build());

    const C2Allocator::id_t inputAllocs[] = { android::C2PlatformAllocatorStore::DMABUFHEAP };
    const C2Allocator::id_t outputAllocs[] = { android::C2PlatformAllocatorStore::GRALLOC };
    const C2BlockPool::local_id_t outputPools[] = { C2BlockPool::BASIC_GRAPHIC };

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

    // 显式声明 GRALLOC_USAGE_HW_VIDEO_DECODER，使 Surface/IGBA 分配的 NV12 缓冲区
    // 自动命中 elish618_allocator 的 SM8250 Venus 128x32 零拷贝对齐布局。
    addParameter(
            DefineParam(mOutputUsage, C2_PARAMKEY_OUTPUT_STREAM_USAGE)
                    .withDefault(new C2StreamUsageTuning::output(
                            0u, static_cast<uint64_t>(GRALLOC_USAGE_HW_VIDEO_DECODER)))
                    .withFields({ C2F(mOutputUsage, value).any() })
                    .withSetter(NonStrictNoDeps<C2StreamUsageTuning::output>)
                    .build());

    addParameter(
            DefineParam(mInputDelay, C2_PARAMKEY_INPUT_DELAY)
                    .withConstValue(new C2PortActualDelayTuning::input(0u))
                    .build());

    addParameter(
            DefineParam(mOutputDelay, C2_PARAMKEY_OUTPUT_DELAY)
                    .withDefault(new C2PortActualDelayTuning::output(mDesc.defaultOutputDelay))
                    .withFields({ C2F(mOutputDelay, value).inRange(0u, mDesc.maxOutputDelay) })
                    .withSetter(NonStrictNoDeps<C2PortActualDelayTuning::output>)
                    .build());

    addParameter(
            DefineParam(mPipelineDelay, C2_PARAMKEY_PIPELINE_DELAY)
                    .withConstValue(new C2ActualPipelineDelayTuning(0u))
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
                    .withDefault(new C2StreamPictureSizeInfo::output(0u, 320, 240))
                    .withFields({
                        C2F(mSize, width).inRange(mDesc.minWidth, mDesc.maxWidth, 2),
                        C2F(mSize, height).inRange(mDesc.minHeight, mDesc.maxHeight, 2),
                    })
                    .withSetter(SizeSetter)
                    .build());

    addParameter(
            DefineParam(mMaxSize, C2_PARAMKEY_MAX_PICTURE_SIZE)
                    .withDefault(new C2StreamMaxPictureSizeTuning::output(0u, 1920, 1080))
                    .withFields({
                        C2F(mMaxSize, width).inRange(mDesc.minWidth, mDesc.maxWidth, 2),
                        C2F(mMaxSize, height).inRange(mDesc.minHeight, mDesc.maxHeight, 2),
                    })
                    .withSetter(MaxPictureSizeSetter, mSize)
                    .build());

    addParameter(
            DefineParam(mCrop, C2_PARAMKEY_CROP_RECT)
                    .withDefault(new C2StreamCropRectInfo::output(0u, C2Rect(320, 240)))
                    .withFields({
                        C2F(mCrop, width).inRange(0, mDesc.maxWidth),
                        C2F(mCrop, height).inRange(0, mDesc.maxHeight),
                        C2F(mCrop, left).inRange(0, mDesc.maxWidth),
                        C2F(mCrop, top).inRange(0, mDesc.maxHeight),
                    })
                    .withSetter(CropSetter, mSize)
                    .build());

    addParameter(
            DefineParam(mMaxInputSize, C2_PARAMKEY_INPUT_MAX_BUFFER_SIZE)
                    .withDefault(new C2StreamMaxBufferSizeInfo::input(
                            0u, mDesc.defaultMaxInputSize))
                    .withFields({
                        C2F(mMaxInputSize, value).inRange(65536u, 8U * 1024U * 1024U),
                    })
                    .calculatedAs(MaxInputSizeSetter, mMaxSize)
                    .build());

    addParameter(
            DefineParam(mPixelFormat, C2_PARAMKEY_PIXEL_FORMAT)
                    .withDefault(new C2StreamPixelFormatInfo::output(0u, HAL_PF_YCBCR_420_888))
                    .withFields({
                        C2F(mPixelFormat, value).oneOf({
                            static_cast<uint32_t>(HAL_PF_YCBCR_420_888),
                            static_cast<uint32_t>(HAL_PF_IMPLEMENTATION_DEFINED),
                            static_cast<uint32_t>(HAL_PF_YV12),
                        }),
                    })
                    .withSetter(NonStrictNoDeps<C2StreamPixelFormatInfo::output>)
                    .build());

    addParameter(
            DefineParam(mProfileLevel, C2_PARAMKEY_PROFILE_LEVEL)
                    .withDefault(new C2StreamProfileLevelInfo::input(
                            0u, mDesc.defaultProfile, mDesc.defaultLevel))
                    .withFields({
                        C2F(mProfileLevel, profile).oneOf(mDesc.profiles),
                        C2F(mProfileLevel, level).oneOf(mDesc.levels),
                    })
                    .withSetter(ProfileLevelSetter, mSize)
                    .build());

    addParameter(
            DefineParam(mDefaultColorAspects, C2_PARAMKEY_DEFAULT_COLOR_ASPECTS)
                    .withDefault(new C2StreamColorAspectsTuning::output(
                            0u, C2Color::RANGE_UNSPECIFIED, C2Color::PRIMARIES_UNSPECIFIED,
                            C2Color::TRANSFER_UNSPECIFIED, C2Color::MATRIX_UNSPECIFIED))
                    .withFields({
                        C2F(mDefaultColorAspects, range).inRange(
                                C2Color::RANGE_UNSPECIFIED, C2Color::RANGE_OTHER),
                        C2F(mDefaultColorAspects, primaries).inRange(
                                C2Color::PRIMARIES_UNSPECIFIED, C2Color::PRIMARIES_OTHER),
                        C2F(mDefaultColorAspects, transfer).inRange(
                                C2Color::TRANSFER_UNSPECIFIED, C2Color::TRANSFER_OTHER),
                        C2F(mDefaultColorAspects, matrix).inRange(
                                C2Color::MATRIX_UNSPECIFIED, C2Color::MATRIX_OTHER),
                    })
                    .withSetter(DefaultColorAspectsSetter)
                    .build());

    addParameter(
            DefineParam(mCodedColorAspects, C2_PARAMKEY_VUI_COLOR_ASPECTS)
                    .withDefault(new C2StreamColorAspectsInfo::input(
                            0u, C2Color::RANGE_UNSPECIFIED, C2Color::PRIMARIES_UNSPECIFIED,
                            C2Color::TRANSFER_UNSPECIFIED, C2Color::MATRIX_UNSPECIFIED))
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
                    .withSetter(NonStrictNoDeps<C2StreamColorAspectsInfo::input>)
                    .build());

    addParameter(
            DefineParam(mColorAspects, C2_PARAMKEY_COLOR_ASPECTS)
                    .withDefault(new C2StreamColorAspectsInfo::output(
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
                    .withSetter(MergedColorAspectsSetter, mCodedColorAspects, mDefaultColorAspects)
                    .build());

    addParameter(
            DefineParam(mHdrStaticInfo, C2_PARAMKEY_HDR_STATIC_INFO)
                    .withDefault(new C2StreamHdrStaticMetadataInfo::output(0u))
                    .withFields({
                        C2F(mHdrStaticInfo, mastering.red.x).any(),
                        C2F(mHdrStaticInfo, mastering.red.y).any(),
                        C2F(mHdrStaticInfo, mastering.green.x).any(),
                        C2F(mHdrStaticInfo, mastering.green.y).any(),
                        C2F(mHdrStaticInfo, mastering.blue.x).any(),
                        C2F(mHdrStaticInfo, mastering.blue.y).any(),
                        C2F(mHdrStaticInfo, mastering.white.x).any(),
                        C2F(mHdrStaticInfo, mastering.white.y).any(),
                        C2F(mHdrStaticInfo, mastering.maxLuminance).any(),
                        C2F(mHdrStaticInfo, mastering.minLuminance).any(),
                        C2F(mHdrStaticInfo, maxCll).any(),
                        C2F(mHdrStaticInfo, maxFall).any(),
                    })
                    .withSetter(NonStrictNoDeps<C2StreamHdrStaticMetadataInfo::output>)
                    .build());
}

C2R ElishV4L2Intf::SizeSetter(bool /*mayBlock*/,
                              const C2P<C2StreamPictureSizeInfo::output>& oldMe,
                              C2P<C2StreamPictureSizeInfo::output>& me) {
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

C2R ElishV4L2Intf::MaxPictureSizeSetter(bool /*mayBlock*/,
                                        C2P<C2StreamMaxPictureSizeTuning::output>& me,
                                        const C2P<C2StreamPictureSizeInfo::output>& size) {
    me.set().width = std::max(me.v.width, size.v.width);
    me.set().height = std::max(me.v.height, size.v.height);
    return C2R::Ok();
}

C2R ElishV4L2Intf::MaxInputSizeSetter(bool /*mayBlock*/,
                                      C2P<C2StreamMaxBufferSizeInfo::input>& me,
                                      const C2P<C2StreamMaxPictureSizeTuning::output>& maxSize) {
    uint64_t pixels = static_cast<uint64_t>(maxSize.v.width) * maxSize.v.height;
    uint32_t computed = static_cast<uint32_t>(std::min<uint64_t>(
            std::max<uint64_t>(pixels, 2U * 1024U * 1024U), 8U * 1024U * 1024U));
    me.set().value = computed;
    return C2R::Ok();
}

C2R ElishV4L2Intf::ProfileLevelSetter(bool /*mayBlock*/,
                                      C2P<C2StreamProfileLevelInfo::input>& me,
                                      const C2P<C2StreamPictureSizeInfo::output>& /*size*/) {
    if (!me.F(me.v.profile).supportsAtAll(me.v.profile)) {
        me.set().profile = me.v.profile;
    }
    return C2R::Ok();
}

C2R ElishV4L2Intf::DefaultColorAspectsSetter(bool /*mayBlock*/,
                                             C2P<C2StreamColorAspectsTuning::output>& me) {
    if (me.v.range > C2Color::RANGE_OTHER) me.set().range = C2Color::RANGE_OTHER;
    if (me.v.primaries > C2Color::PRIMARIES_OTHER) me.set().primaries = C2Color::PRIMARIES_OTHER;
    if (me.v.transfer > C2Color::TRANSFER_OTHER) me.set().transfer = C2Color::TRANSFER_OTHER;
    if (me.v.matrix > C2Color::MATRIX_OTHER) me.set().matrix = C2Color::MATRIX_OTHER;
    return C2R::Ok();
}

C2R ElishV4L2Intf::MergedColorAspectsSetter(bool /*mayBlock*/,
                                            C2P<C2StreamColorAspectsInfo::output>& me,
                                            const C2P<C2StreamColorAspectsInfo::input>& coded,
                                            const C2P<C2StreamColorAspectsTuning::output>& def) {
    me.set().range = coded.v.range != C2Color::RANGE_UNSPECIFIED ? coded.v.range : def.v.range;
    me.set().primaries = coded.v.primaries != C2Color::PRIMARIES_UNSPECIFIED
            ? coded.v.primaries : def.v.primaries;
    me.set().transfer = coded.v.transfer != C2Color::TRANSFER_UNSPECIFIED
            ? coded.v.transfer : def.v.transfer;
    me.set().matrix = coded.v.matrix != C2Color::MATRIX_UNSPECIFIED ? coded.v.matrix : def.v.matrix;
    return C2R::Ok();
}

C2R ElishV4L2Intf::CropSetter(bool /*mayBlock*/,
                              const C2P<C2StreamCropRectInfo::output>& oldMe,
                              C2P<C2StreamCropRectInfo::output>& me,
                              const C2P<C2StreamPictureSizeInfo::output>& size) {
    // 当尺寸变更而调用方未显式设置新裁剪区时，同步将裁剪区扩展为完整画面
    if (me.v.width == oldMe.v.width && me.v.height == oldMe.v.height &&
        me.v.left == oldMe.v.left && me.v.top == oldMe.v.top &&
        (me.v.width != size.v.width || me.v.height != size.v.height)) {
        me.set().left = 0;
        me.set().top = 0;
        me.set().width = size.v.width;
        me.set().height = size.v.height;
    }
    return C2R::Ok();
}

C2BlockPool::local_id_t ElishV4L2Intf::getOutputBlockPoolId() const {
    auto lk = lock();
    if (mOutputBlockPools && mOutputBlockPools->flexCount() > 0) {
        return mOutputBlockPools->m.values[0];
    }
    return C2BlockPool::BASIC_GRAPHIC;
}

uint32_t ElishV4L2Intf::getPixelFormat() const {
    auto lk = lock();
    return mPixelFormat ? mPixelFormat->value : HAL_PF_YCBCR_420_888;
}

uint32_t ElishV4L2Intf::getOutputWidth() const {
    auto lk = lock();
    return mSize ? mSize->width : 320;
}

uint32_t ElishV4L2Intf::getOutputHeight() const {
    auto lk = lock();
    return mSize ? mSize->height : 240;
}

uint32_t ElishV4L2Intf::getMaxInputBufferSize() const {
    auto lk = lock();
    return mMaxInputSize ? mMaxInputSize->value : mDesc.defaultMaxInputSize;
}

uint64_t ElishV4L2Intf::getOutputUsage() const {
    auto lk = lock();
    uint64_t u = mOutputUsage ? mOutputUsage->value : 0ULL;
    return u | static_cast<uint64_t>(GRALLOC_USAGE_HW_VIDEO_DECODER);
}

std::vector<std::unique_ptr<C2Param>> ElishV4L2Intf::updateFromV4l2Format(
        uint32_t codedW, uint32_t codedH,
        const C2Rect& crop,
        uint32_t minCaptureBufs,
        const struct v4l2_pix_format_mplane& pixmp) {
    std::vector<std::unique_ptr<C2Param>> updates;
    const uint32_t visW = crop.width > 0 ? crop.width : codedW;
    const uint32_t visH = crop.height > 0 ? crop.height : codedH;

    C2StreamPictureSizeInfo::output newSize(0u, visW, visH);
    C2StreamCropRectInfo::output newCrop(0u, crop);
    C2ColorAspectsStruct v4l2Color;
    v4l2ToC2Color(pixmp, &v4l2Color);

    std::vector<C2Param*> params;
    params.push_back(&newSize);
    params.push_back(&newCrop);

    C2StreamColorAspectsInfo::input codedColor(0u, v4l2Color.range, v4l2Color.primaries,
                                              v4l2Color.transfer, v4l2Color.matrix);
    if (v4l2Color.primaries != C2Color::PRIMARIES_UNSPECIFIED ||
        v4l2Color.matrix != C2Color::MATRIX_UNSPECIFIED ||
        v4l2Color.transfer != C2Color::TRANSFER_UNSPECIFIED ||
        v4l2Color.range != C2Color::RANGE_UNSPECIFIED) {
        params.push_back(&codedColor);
    }

    uint32_t clampedDelay = std::min(minCaptureBufs, mDesc.maxOutputDelay);
    C2PortActualDelayTuning::output newDelay(clampedDelay);
    if (clampedDelay > 0) {
        params.push_back(&newDelay);
    }

    std::vector<std::unique_ptr<C2SettingResult>> failures;
    config(params, C2_MAY_BLOCK, &failures);

    auto lk = lock();
    if (mSize) updates.push_back(C2Param::Copy(*mSize));
    if (mCrop) updates.push_back(C2Param::Copy(*mCrop));
    if (mColorAspects) updates.push_back(C2Param::Copy(*mColorAspects));
    if (mOutputDelay) updates.push_back(C2Param::Copy(*mOutputDelay));
    return updates;
}

android_dataspace_t ElishV4L2Intf::getAndroidDataspace() const {
    auto lk = lock();
    uint32_t w = mSize ? mSize->width : 0;
    uint32_t h = mSize ? mSize->height : 0;
    C2Color::range_t range = mColorAspects ? mColorAspects->range : C2Color::RANGE_UNSPECIFIED;
    C2Color::primaries_t prim = mColorAspects ? mColorAspects->primaries : C2Color::PRIMARIES_UNSPECIFIED;
    C2Color::transfer_t xfer = mColorAspects ? mColorAspects->transfer : C2Color::TRANSFER_UNSPECIFIED;
    C2Color::matrix_t mat = mColorAspects ? mColorAspects->matrix : C2Color::MATRIX_UNSPECIFIED;

    // 默认色彩空间：720p 及以上按 BT.709 Limited，标清按 BT.601 Limited
    const bool isHd = (w >= 1280 || h >= 720);
    if (prim == C2Color::PRIMARIES_BT2020 || mat == C2Color::MATRIX_BT2020) {
        uint32_t ds = (1u << 16) /* STANDARD_BT2020=6<<16 */;
        ds = (6u << 16);
        if (xfer == C2Color::TRANSFER_ST2084) {
            ds |= (7u << 22);  // TRANSFER_ST2084
        } else if (xfer == C2Color::TRANSFER_HLG) {
            ds |= (8u << 22);  // TRANSFER_HLG
        } else {
            ds |= (3u << 22);  // TRANSFER_SMPTE_170M
        }
        ds |= (range == C2Color::RANGE_FULL) ? (1u << 27) : (2u << 27);
        return static_cast<android_dataspace_t>(ds);
    }

    uint32_t standard = isHd ? (1u << 16) /* BT709 */ : (4u << 16) /* BT601_525 */;
    if (prim == C2Color::PRIMARIES_BT709 || mat == C2Color::MATRIX_BT709) {
        standard = (1u << 16);
    } else if (prim == C2Color::PRIMARIES_BT601_625) {
        standard = (2u << 16);
    } else if (prim == C2Color::PRIMARIES_BT601_525 || mat == C2Color::MATRIX_BT601) {
        standard = (4u << 16);
    }

    uint32_t transfer = (3u << 22);  // TRANSFER_SMPTE_170M
    if (xfer == C2Color::TRANSFER_SRGB) {
        transfer = (2u << 22);
    } else if (xfer == C2Color::TRANSFER_LINEAR) {
        transfer = (1u << 22);
    }
    uint32_t rangeBits = (range == C2Color::RANGE_FULL) ? (1u << 27) : (2u << 27);
    return static_cast<android_dataspace_t>(standard | transfer | rangeBits);
}

std::shared_ptr<const C2StreamHdrStaticMetadataInfo::output>
ElishV4L2Intf::getHdrStaticInfo() const {
    auto lk = lock();
    return mHdrStaticInfo;
}

ElishV4L2ComponentInterface::ElishV4L2ComponentInterface(
        c2_node_id_t id, std::shared_ptr<ElishV4L2Intf> intf)
    : mId(id), mIntf(std::move(intf)) {}

}  // namespace elish618
