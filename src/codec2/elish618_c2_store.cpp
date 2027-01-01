#include "elish618_c2_codecs.h"
#include "elish618_c2_enc_intf.h"
#include "elish618_c2_intf.h"
#include "elish618_c2_v4l2_dec.h"
#include "elish618_c2_v4l2_enc.h"

#include <C2Component.h>
#include <C2PlatformSupport.h>
#include <android/binder_auto_utils.h>
#include <android/binder_ibinder.h>
#include <android/binder_interface_utils.h>
#include <android/log.h>
#include <sys/system_properties.h>
#include <unistd.h>

#include <atomic>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#define LOG_TAG "elish618_codec2"
#define ALOGI(...) __android_log_print(ANDROID_LOG_INFO, LOG_TAG, __VA_ARGS__)
#define ALOGW(...) __android_log_print(ANDROID_LOG_WARN, LOG_TAG, __VA_ARGS__)
#define ALOGE(...) __android_log_print(ANDROID_LOG_ERROR, LOG_TAG, __VA_ARGS__)

extern "C" {
bool ABinderProcess_setThreadPoolMaxThreadCount(uint32_t numThreads);
void ABinderProcess_startThreadPool(void);
void ABinderProcess_joinThreadPool(void);
binder_status_t AServiceManager_addService(AIBinder* binder, const char* instance);
}

// 复用 /apex/com.android.media.swcodec/lib64/libcodec2_aidl_noisurface.so 的 AIDL V2 封装。
// 对象尺寸 0x160 (352 B) 已对照真机 libmedia_codecserviceregistrant.so 实测核验。
namespace aidl::android::hardware::media::c2::utils {
struct ComponentStore : public ::ndk::ICInterface {
    ComponentStore(const std::shared_ptr<C2ComponentStore>& store);
    virtual ~ComponentStore();
    ::ndk::SpAIBinder asBinder() override;
    bool isRemote() override;
    c2_status_t status() const;
    unsigned char _opaque_pad[0x160 - sizeof(::ndk::ICInterface)];
};
}  // namespace aidl::android::hardware::media::c2::utils

static_assert(sizeof(aidl::android::hardware::media::c2::utils::ComponentStore) == 0x160,
              "aidl::ComponentStore size mismatch");

namespace elish618 {

class ElishV4L2ComponentStore : public C2ComponentStore {
public:
    ElishV4L2ComponentStore()
        : mReflector(std::make_shared<C2ReflectorHelper>()),
          mPlatformStore(android::GetCodec2PlatformComponentStore()) {
        // 预先注册嵌套结构体描述符与全部解码器/编码器的参数描述符，消除 CCodec describe 告警
        mReflector->addStructDescriptors<
                C2ColorXyStruct,
                C2MasteringDisplayColorVolumeStruct,
                C2GopLayerStruct,
                C2IntraRefreshStruct>();
        for (const auto& d : getSupportedDecoders()) {
            (void)std::make_shared<ElishV4L2Intf>(d, mReflector);
        }
        for (const auto& e : getSupportedEncoders()) {
            (void)std::make_shared<ElishV4L2EncIntf>(e, mReflector);
        }
    }

    ~ElishV4L2ComponentStore() override = default;

    C2String getName() const override { return "default"; }

    c2_status_t createComponent(
            C2String name,
            std::shared_ptr<C2Component>* const component) override {
        if (!component) return C2_BAD_VALUE;
        *component = nullptr;
        if (const ElishCodecDesc* desc = findDecoderByName(name)) {
            auto intf = std::make_shared<ElishV4L2Intf>(*desc, mReflector);
            c2_node_id_t nodeId = mNextNodeId.fetch_add(1);
            *component = std::make_shared<ElishV4L2Decoder>(nodeId, std::move(intf));
            ALOGI("created hardware decoder component %s (node=%u)", desc->name, nodeId);
            return C2_OK;
        }
        if (const ElishEncoderDesc* edesc = findEncoderByName(name)) {
            auto intf = std::make_shared<ElishV4L2EncIntf>(*edesc, mReflector);
            c2_node_id_t nodeId = mNextNodeId.fetch_add(1);
            *component = std::make_shared<ElishV4L2Encoder>(nodeId, std::move(intf));
            ALOGI("created hardware encoder component %s (node=%u)", edesc->name, nodeId);
            return C2_OK;
        }
        return C2_NOT_FOUND;
    }

    c2_status_t createInterface(
            C2String name,
            std::shared_ptr<C2ComponentInterface>* const interface) override {
        if (!interface) return C2_BAD_VALUE;
        *interface = nullptr;
        if (const ElishCodecDesc* desc = findDecoderByName(name)) {
            auto intf = std::make_shared<ElishV4L2Intf>(*desc, mReflector);
            c2_node_id_t nodeId = mNextNodeId.fetch_add(1);
            *interface = std::make_shared<ElishV4L2ComponentInterface>(nodeId, std::move(intf));
            return C2_OK;
        }
        if (const ElishEncoderDesc* edesc = findEncoderByName(name)) {
            auto intf = std::make_shared<ElishV4L2EncIntf>(*edesc, mReflector);
            c2_node_id_t nodeId = mNextNodeId.fetch_add(1);
            *interface = std::make_shared<ElishV4L2EncComponentInterface>(nodeId, std::move(intf));
            return C2_OK;
        }
        return C2_NOT_FOUND;
    }

    std::vector<std::shared_ptr<const C2Component::Traits>> listComponents() override {
        std::vector<std::shared_ptr<const C2Component::Traits>> list;
        for (const auto& d : getSupportedDecoders()) {
            auto t = std::make_shared<C2Component::Traits>();
            t->name = d.name;
            t->domain = C2Component::DOMAIN_VIDEO;
            t->kind = C2Component::KIND_DECODER;
            t->rank = d.rank;
            t->mediaType = d.mediaType;
            t->owner = "default";
            if (d.alias && d.alias[0] != '\0') {
                t->aliases.push_back(d.alias);
            }
            list.push_back(std::move(t));
        }
        for (const auto& e : getSupportedEncoders()) {
            auto t = std::make_shared<C2Component::Traits>();
            t->name = e.name;
            t->domain = C2Component::DOMAIN_VIDEO;
            t->kind = C2Component::KIND_ENCODER;
            t->rank = e.rank;
            t->mediaType = e.mediaType;
            t->owner = "default";
            if (e.alias && e.alias[0] != '\0') {
                t->aliases.push_back(e.alias);
            }
            list.push_back(std::move(t));
        }
        return list;
    }

    c2_status_t copyBuffer(
            std::shared_ptr<C2GraphicBuffer> src,
            std::shared_ptr<C2GraphicBuffer> dst) override {
        if (mPlatformStore) return mPlatformStore->copyBuffer(std::move(src), std::move(dst));
        return C2_OMITTED;
    }

    c2_status_t query_sm(
            const std::vector<C2Param*>& stackParams,
            const std::vector<C2Param::Index>& heapParamIndices,
            std::vector<std::unique_ptr<C2Param>>* const heapParams) const override {
        if (mPlatformStore) {
            return mPlatformStore->query_sm(stackParams, heapParamIndices, heapParams);
        }
        return C2_OK;
    }

    c2_status_t config_sm(
            const std::vector<C2Param*>& params,
            std::vector<std::unique_ptr<C2SettingResult>>* const failures) override {
        if (mPlatformStore) {
            return mPlatformStore->config_sm(params, failures);
        }
        return C2_OK;
    }

    std::shared_ptr<C2ParamReflector> getParamReflector() const override {
        return mReflector;
    }

    c2_status_t querySupportedParams_nb(
            std::vector<std::shared_ptr<C2ParamDescriptor>>* const params) const override {
        if (mPlatformStore) {
            return mPlatformStore->querySupportedParams_nb(params);
        }
        return C2_OK;
    }

    c2_status_t querySupportedValues_sm(
            std::vector<C2FieldSupportedValuesQuery>& fields) const override {
        if (mPlatformStore) {
            return mPlatformStore->querySupportedValues_sm(fields);
        }
        return C2_OK;
    }

private:
    std::shared_ptr<C2ReflectorHelper> mReflector;
    std::shared_ptr<C2ComponentStore> mPlatformStore;
    std::atomic<c2_node_id_t> mNextNodeId{1};
};

}  // namespace elish618

int main() {
    ALOGI("starting elish618 Venus V4L2 Codec2 AIDL V2 hardware decoder/encoder service");

    for (int w = 0; w < 150; ++w) {
        char smSt[PROP_VALUE_MAX] = {0};
        __system_property_get("init.svc.servicemanager", smSt);
        if (access("/dev/binderfs/binder", R_OK | W_OK) == 0 && strcmp(smSt, "running") == 0) {
            break;
        }
        usleep(100000);
    }

    ABinderProcess_setThreadPoolMaxThreadCount(16);
    ABinderProcess_startThreadPool();

    std::shared_ptr<C2ComponentStore> store = std::make_shared<elish618::ElishV4L2ComponentStore>();
    android::SetPreferredCodec2ComponentStore(store);

    auto aidlStore = ::ndk::SharedRefBase::make<
            aidl::android::hardware::media::c2::utils::ComponentStore>(store);
    if (!aidlStore || aidlStore->status() != C2_OK) {
        ALOGE("failed to initialize AIDL ComponentStore wrapper (status=%d)",
              aidlStore ? static_cast<int>(aidlStore->status()) : -1);
        return 1;
    }

    static constexpr const char* kInstance =
            "android.hardware.media.c2.IComponentStore/default";
    ::ndk::SpAIBinder binder = aidlStore->asBinder();
    binder_status_t st = STATUS_FAILED_TRANSACTION;
    for (int retry = 0; retry < 100; ++retry) {
        st = AServiceManager_addService(binder.get(), kInstance);
        if (st == STATUS_OK) break;
        usleep(100000);
    }
    ALOGI("AServiceManager_addService(%s) = %d", kInstance, static_cast<int>(st));
    if (st != STATUS_OK) {
        return 2;
    }

    ABinderProcess_joinThreadPool();
    return 0;
}
