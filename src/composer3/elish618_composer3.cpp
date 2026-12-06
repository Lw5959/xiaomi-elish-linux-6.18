#include "drm_display.h"

extern "C" {
void AIBinder_markVintfStability(AIBinder* binder);
bool ABinderProcess_setThreadPoolMaxThreadCount(uint32_t numThreads);
void ABinderProcess_startThreadPool(void);
void ABinderProcess_joinThreadPool(void);
binder_status_t AServiceManager_addService(AIBinder* binder, const char* instance);
}

static ndk::ScopedAStatus err_status(int32_t code) {
    return ndk::ScopedAStatus::fromServiceSpecificError(code);
}

class ElishComposerClient : public comp3::BnComposerClient {
public:
    ElishComposerClient() {
        vsync_running_ = true;
        vsync_thread_ = std::thread([this]() { vsync_loop(); });
    }

    ~ElishComposerClient() override {
        vsync_running_ = false;
        if (vsync_thread_.joinable()) vsync_thread_.join();
    }

    ndk::ScopedAStatus registerCallback(
            const std::shared_ptr<comp3::IComposerCallback>& cb) override {
        {
            std::lock_guard<std::mutex> lk(cb_mtx_);
            cb_ = cb;
        }
        if (cb) {
            ALOGI("registerCallback: firing hotplug connected for display 0");
            auto st = cb->onHotplugEvent(kPrimaryDisplayId, gcomm::DisplayHotplugEvent::CONNECTED);
            if (!st.isOk()) {
                #pragma clang diagnostic push
                #pragma clang diagnostic ignored "-Wdeprecated-declarations"
                cb->onHotplug(kPrimaryDisplayId, true);
                #pragma clang diagnostic pop
            }
        }
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus createLayer(int64_t display, int32_t, int64_t* out) override {
        if (display != kPrimaryDisplayId) return err_status(comp3::IComposerClient::EX_BAD_DISPLAY);
        std::lock_guard<std::mutex> lk(state_mtx_);
        int64_t id = next_layer_id_++;
        layers_[id] = comp3::Composition::INVALID;
        *out = id;
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus destroyLayer(int64_t display, int64_t layer) override {
        if (display != kPrimaryDisplayId) return err_status(comp3::IComposerClient::EX_BAD_DISPLAY);
        std::lock_guard<std::mutex> lk(state_mtx_);
        layers_.erase(layer);
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus createVirtualDisplay(int32_t, int32_t, gcomm::PixelFormat, int32_t,
                                            comp3::VirtualDisplay*) override {
        return err_status(comp3::IComposerClient::EX_UNSUPPORTED);
    }
    ndk::ScopedAStatus destroyVirtualDisplay(int64_t) override {
        return err_status(comp3::IComposerClient::EX_BAD_DISPLAY);
    }
    ndk::ScopedAStatus getMaxVirtualDisplayCount(int32_t* out) override {
        *out = 0;
        return ndk::ScopedAStatus::ok();
    }
    ndk::ScopedAStatus getDisplayName(int64_t display, std::string* out) override {
        if (display != kPrimaryDisplayId) return err_status(comp3::IComposerClient::EX_BAD_DISPLAY);
        *out = "elish-drm-dsi";
        return ndk::ScopedAStatus::ok();
    }
    ndk::ScopedAStatus getDisplayConnectionType(int64_t display,
                                                comp3::DisplayConnectionType* out) override {
        if (display != kPrimaryDisplayId) return err_status(comp3::IComposerClient::EX_BAD_DISPLAY);
        *out = comp3::DisplayConnectionType::INTERNAL;
        return ndk::ScopedAStatus::ok();
    }
    ndk::ScopedAStatus getDisplayConfigs(int64_t display, std::vector<int32_t>* out) override {
        if (display != kPrimaryDisplayId) return err_status(comp3::IComposerClient::EX_BAD_DISPLAY);
        *out = { kDefaultConfigId };
        return ndk::ScopedAStatus::ok();
    }
    ndk::ScopedAStatus getActiveConfig(int64_t display, int32_t* out) override {
        if (display != kPrimaryDisplayId) return err_status(comp3::IComposerClient::EX_BAD_DISPLAY);
        *out = kDefaultConfigId;
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus getDisplayAttribute(int64_t display, int32_t config,
                                           comp3::DisplayAttribute attr, int32_t* out) override {
        if (display != kPrimaryDisplayId) return err_status(comp3::IComposerClient::EX_BAD_DISPLAY);
        if (config != kDefaultConfigId) return err_status(comp3::IComposerClient::EX_BAD_CONFIG);
        switch (attr) {
        case comp3::DisplayAttribute::WIDTH:        *out = g_drm.width; break;
        case comp3::DisplayAttribute::HEIGHT:       *out = g_drm.height; break;
        case comp3::DisplayAttribute::VSYNC_PERIOD: *out = g_drm.vsync_period_ns; break;
        case comp3::DisplayAttribute::DPI_X:        *out = g_drm.dpi_x; break;
        case comp3::DisplayAttribute::DPI_Y:        *out = g_drm.dpi_y; break;
        case comp3::DisplayAttribute::CONFIG_GROUP: *out = 0; break;
        default: return err_status(comp3::IComposerClient::EX_BAD_PARAMETER);
        }
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus getDisplayConfigurations(
            int64_t display, int32_t, std::vector<comp3::DisplayConfiguration>* out) override {
        if (display != kPrimaryDisplayId) return err_status(comp3::IComposerClient::EX_BAD_DISPLAY);
        comp3::DisplayConfiguration cfg {};
        cfg.configId = kDefaultConfigId;
        cfg.width = g_drm.width;
        cfg.height = g_drm.height;
        cfg.dpi = comp3::DisplayConfiguration::Dpi {
            (float)g_drm.dpi_x / 1000.0f,
            (float)g_drm.dpi_y / 1000.0f,
        };
        cfg.configGroup = 0;
        cfg.vsyncPeriod = g_drm.vsync_period_ns;
        out->clear();
        out->push_back(cfg);
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus getDisplayVsyncPeriod(int64_t display, int32_t* out) override {
        if (display != kPrimaryDisplayId) return err_status(comp3::IComposerClient::EX_BAD_DISPLAY);
        *out = g_drm.vsync_period_ns;
        return ndk::ScopedAStatus::ok();
    }
    ndk::ScopedAStatus getDisplayCapabilities(
            int64_t display, std::vector<comp3::DisplayCapability>* out) override {
        if (display != kPrimaryDisplayId) return err_status(comp3::IComposerClient::EX_BAD_DISPLAY);
        *out = { comp3::DisplayCapability::BRIGHTNESS };
        return ndk::ScopedAStatus::ok();
    }
    ndk::ScopedAStatus getColorModes(int64_t display, std::vector<comp3::ColorMode>* out) override {
        if (display != kPrimaryDisplayId) return err_status(comp3::IComposerClient::EX_BAD_DISPLAY);
        *out = { comp3::ColorMode::NATIVE };
        return ndk::ScopedAStatus::ok();
    }
    ndk::ScopedAStatus getRenderIntents(int64_t display, comp3::ColorMode,
                                        std::vector<comp3::RenderIntent>* out) override {
        if (display != kPrimaryDisplayId) return err_status(comp3::IComposerClient::EX_BAD_DISPLAY);
        *out = { comp3::RenderIntent::COLORIMETRIC };
        return ndk::ScopedAStatus::ok();
    }
    ndk::ScopedAStatus setColorMode(int64_t display, comp3::ColorMode, comp3::RenderIntent) override {
        if (display != kPrimaryDisplayId) return err_status(comp3::IComposerClient::EX_BAD_DISPLAY);
        return ndk::ScopedAStatus::ok();
    }
    ndk::ScopedAStatus getHdrCapabilities(int64_t display, comp3::HdrCapabilities* out) override {
        if (display != kPrimaryDisplayId) return err_status(comp3::IComposerClient::EX_BAD_DISPLAY);
        out->types.clear();
        out->maxLuminance = 500.0f;
        out->maxAverageLuminance = 500.0f;
        out->minLuminance = 0.5f;
        return ndk::ScopedAStatus::ok();
    }
    ndk::ScopedAStatus getPerFrameMetadataKeys(
            int64_t display, std::vector<comp3::PerFrameMetadataKey>* out) override {
        if (display != kPrimaryDisplayId) return err_status(comp3::IComposerClient::EX_BAD_DISPLAY);
        out->clear();
        return ndk::ScopedAStatus::ok();
    }
    ndk::ScopedAStatus getDisplayPhysicalOrientation(int64_t display, gcomm::Transform* out) override {
        if (display != kPrimaryDisplayId) return err_status(comp3::IComposerClient::EX_BAD_DISPLAY);
        *out = gcomm::Transform::NONE;
        return ndk::ScopedAStatus::ok();
    }
    ndk::ScopedAStatus getDisplayIdentificationData(int64_t, comp3::DisplayIdentification*) override {
        return err_status(comp3::IComposerClient::EX_UNSUPPORTED);
    }
    ndk::ScopedAStatus getDataspaceSaturationMatrix(gcomm::Dataspace, std::vector<float>* out) override {
        *out = { 1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1 };
        return ndk::ScopedAStatus::ok();
    }
    ndk::ScopedAStatus getSupportedContentTypes(int64_t display,
                                                std::vector<comp3::ContentType>* out) override {
        if (display != kPrimaryDisplayId) return err_status(comp3::IComposerClient::EX_BAD_DISPLAY);
        out->clear();
        return ndk::ScopedAStatus::ok();
    }
    ndk::ScopedAStatus getDisplayDecorationSupport(
            int64_t display, std::optional<gcomm::DisplayDecorationSupport>* out) override {
        if (display != kPrimaryDisplayId) return err_status(comp3::IComposerClient::EX_BAD_DISPLAY);
        out->reset();
        return ndk::ScopedAStatus::ok();
    }
    ndk::ScopedAStatus setActiveConfig(int64_t display, int32_t config) override {
        if (display != kPrimaryDisplayId) return err_status(comp3::IComposerClient::EX_BAD_DISPLAY);
        if (config != kDefaultConfigId) return err_status(comp3::IComposerClient::EX_BAD_CONFIG);
        return ndk::ScopedAStatus::ok();
    }
    ndk::ScopedAStatus setActiveConfigWithConstraints(
            int64_t display, int32_t config,
            const comp3::VsyncPeriodChangeConstraints& constraints,
            comp3::VsyncPeriodChangeTimeline* out) override {
        if (display != kPrimaryDisplayId) return err_status(comp3::IComposerClient::EX_BAD_DISPLAY);
        if (config != kDefaultConfigId) return err_status(comp3::IComposerClient::EX_BAD_CONFIG);
        out->newVsyncAppliedTimeNanos = std::max(constraints.desiredTimeNanos, monotonic_ns());
        out->refreshRequired = false;
        out->refreshTimeNanos = 0;
        return ndk::ScopedAStatus::ok();
    }
    ndk::ScopedAStatus setBootDisplayConfig(int64_t, int32_t) override { return err_status(comp3::IComposerClient::EX_UNSUPPORTED); }
    ndk::ScopedAStatus clearBootDisplayConfig(int64_t) override { return err_status(comp3::IComposerClient::EX_UNSUPPORTED); }
    ndk::ScopedAStatus getPreferredBootDisplayConfig(int64_t, int32_t*) override { return err_status(comp3::IComposerClient::EX_UNSUPPORTED); }
    ndk::ScopedAStatus setAutoLowLatencyMode(int64_t, bool) override { return err_status(comp3::IComposerClient::EX_UNSUPPORTED); }

    ndk::ScopedAStatus setClientTargetSlotCount(int64_t display, int32_t count) override {
        if (display != kPrimaryDisplayId) return err_status(comp3::IComposerClient::EX_BAD_DISPLAY);
        std::lock_guard<std::mutex> lk(g_drm.drm_mtx);
        if (count > 0 && count <= 64 && (size_t)count > g_drm.slots.size()) {
            g_drm.slots.resize((size_t)count);
        }
        return ndk::ScopedAStatus::ok();
    }
    ndk::ScopedAStatus setContentType(int64_t display, comp3::ContentType) override {
        return (display == kPrimaryDisplayId) ? ndk::ScopedAStatus::ok() : err_status(comp3::IComposerClient::EX_BAD_DISPLAY);
    }
    ndk::ScopedAStatus setPowerMode(int64_t display, comp3::PowerMode mode) override {
        if (display != kPrimaryDisplayId) return err_status(comp3::IComposerClient::EX_BAD_DISPLAY);
        if (mode == comp3::PowerMode::ON) {
            g_drm.set_power(true);
            return ndk::ScopedAStatus::ok();
        }
        if (mode == comp3::PowerMode::OFF || mode == comp3::PowerMode::DOZE || mode == comp3::PowerMode::DOZE_SUSPEND) {
            g_drm.set_power(false);
            return ndk::ScopedAStatus::ok();
        }
        return err_status(comp3::IComposerClient::EX_UNSUPPORTED);
    }
    ndk::ScopedAStatus setVsyncEnabled(int64_t display, bool enabled) override {
        if (display != kPrimaryDisplayId) return err_status(comp3::IComposerClient::EX_BAD_DISPLAY);
        vsync_enabled_.store(enabled);
        return ndk::ScopedAStatus::ok();
    }
    ndk::ScopedAStatus setIdleTimerEnabled(int64_t, int32_t) override { return err_status(comp3::IComposerClient::EX_UNSUPPORTED); }
    ndk::ScopedAStatus getReadbackBufferAttributes(int64_t, comp3::ReadbackBufferAttributes*) override { return err_status(comp3::IComposerClient::EX_UNSUPPORTED); }
    ndk::ScopedAStatus setReadbackBuffer(int64_t, const acomm::NativeHandle&, const ndk::ScopedFileDescriptor&) override { return err_status(comp3::IComposerClient::EX_UNSUPPORTED); }
    ndk::ScopedAStatus getReadbackBufferFence(int64_t, ndk::ScopedFileDescriptor*) override { return err_status(comp3::IComposerClient::EX_UNSUPPORTED); }
    ndk::ScopedAStatus getDisplayedContentSamplingAttributes(int64_t, comp3::DisplayContentSamplingAttributes*) override { return err_status(comp3::IComposerClient::EX_UNSUPPORTED); }
    ndk::ScopedAStatus setDisplayedContentSamplingEnabled(int64_t, bool, comp3::FormatColorComponent, int64_t) override { return err_status(comp3::IComposerClient::EX_UNSUPPORTED); }
    ndk::ScopedAStatus getDisplayedContentSample(int64_t, int64_t, int64_t, comp3::DisplayContentSample*) override { return err_status(comp3::IComposerClient::EX_UNSUPPORTED); }
    ndk::ScopedAStatus getOverlaySupport(comp3::OverlayProperties* out) override {
        out->combinations.clear();
        out->supportMixedColorSpaces = false;
        return ndk::ScopedAStatus::ok();
    }
    ndk::ScopedAStatus getHdrConversionCapabilities(std::vector<gcomm::HdrConversionCapability>* out) override {
        out->clear();
        return ndk::ScopedAStatus::ok();
    }
    ndk::ScopedAStatus setHdrConversionStrategy(const gcomm::HdrConversionStrategy&, gcomm::Hdr* out) override {
        *out = gcomm::Hdr::INVALID;
        return ndk::ScopedAStatus::ok();
    }
    ndk::ScopedAStatus setRefreshRateChangedCallbackDebugEnabled(int64_t, bool) override { return ndk::ScopedAStatus::ok(); }
    ndk::ScopedAStatus notifyExpectedPresent(int64_t, const comp3::ClockMonotonicTimestamp&, int32_t) override { return ndk::ScopedAStatus::ok(); }

    ndk::ScopedAStatus executeCommands(
            const std::vector<comp3::DisplayCommand>& commands,
            std::vector<comp3::CommandResultPayload>* results) override {
        results->clear();
        std::lock_guard<std::mutex> slk(state_mtx_);

        for (size_t idx = 0; idx < commands.size(); idx++) {
            const auto& cmd = commands[idx];
            if (cmd.display != kPrimaryDisplayId) {
                comp3::CommandError err { (int32_t)idx, comp3::IComposerClient::EX_BAD_DISPLAY };
                results->push_back(comp3::CommandResultPayload::make<comp3::CommandResultPayload::error>(err));
                continue;
            }
            for (const auto& lcmd : cmd.layers) {
                if (lcmd.composition.has_value()) layers_[lcmd.layer] = lcmd.composition->composition;
            }
            if (cmd.brightness.has_value()) {
                g_drm.set_brightness(cmd.brightness->brightness);
            }
            if (cmd.clientTarget.has_value()) {
                const auto& ct = *cmd.clientTarget;
                std::lock_guard<std::mutex> dlk(g_drm.drm_mtx);
                if (ct.buffer.handle.has_value()) g_drm.import_slot_unlocked(ct.buffer.slot, *ct.buffer.handle);
                last_ct_slot_ = ct.buffer.slot;
                if (last_ct_fence_ >= 0) close(last_ct_fence_);
                last_ct_fence_ = (ct.buffer.fence.get() >= 0) ? dup(ct.buffer.fence.get()) : -1;
            }
            if (cmd.validateDisplay || cmd.presentOrValidateDisplay) {
                comp3::ChangedCompositionTypes changed {};
                changed.display = kPrimaryDisplayId;
                for (auto& kv : layers_) {
                    if (kv.second != comp3::Composition::CLIENT) {
                        changed.layers.push_back(comp3::ChangedCompositionLayer { kv.first, comp3::Composition::CLIENT });
                    }
                }
                if (cmd.presentOrValidateDisplay && changed.layers.empty() &&
                    cmd.clientTarget.has_value() && last_ct_slot_ >= 0) {
                    int out_fence = -1;
                    {
                        std::lock_guard<std::mutex> dlk(g_drm.drm_mtx);
                        out_fence = g_drm.present_slot_unlocked(last_ct_slot_, last_ct_fence_);
                    }
                    if (last_ct_fence_ >= 0) { close(last_ct_fence_); last_ct_fence_ = -1; }
                    comp3::PresentOrValidate pov { kPrimaryDisplayId, comp3::PresentOrValidate::Result::Presented };
                    results->push_back(comp3::CommandResultPayload::make<comp3::CommandResultPayload::presentOrValidateResult>(pov));
                    comp3::PresentFence pf {};
                    pf.display = kPrimaryDisplayId;
                    pf.fence.set(out_fence);
                    results->push_back(comp3::CommandResultPayload::make<comp3::CommandResultPayload::presentFence>(std::move(pf)));
                    continue;
                }
                if (cmd.presentOrValidateDisplay) {
                    comp3::PresentOrValidate pov { kPrimaryDisplayId, comp3::PresentOrValidate::Result::Validated };
                    results->push_back(comp3::CommandResultPayload::make<comp3::CommandResultPayload::presentOrValidateResult>(pov));
                }
                if (!changed.layers.empty()) {
                    results->push_back(comp3::CommandResultPayload::make<comp3::CommandResultPayload::changedCompositionTypes>(std::move(changed)));
                }
            }
            if (cmd.presentDisplay) {
                int out_fence = -1;
                if (last_ct_slot_ >= 0) {
                    std::lock_guard<std::mutex> dlk(g_drm.drm_mtx);
                    out_fence = g_drm.present_slot_unlocked(last_ct_slot_, last_ct_fence_);
                }
                if (last_ct_fence_ >= 0) { close(last_ct_fence_); last_ct_fence_ = -1; }
                comp3::PresentFence pf {};
                pf.display = kPrimaryDisplayId;
                pf.fence.set(out_fence);
                results->push_back(comp3::CommandResultPayload::make<comp3::CommandResultPayload::presentFence>(std::move(pf)));
            }
        }
        return ndk::ScopedAStatus::ok();
    }

private:
    void vsync_loop() {
        int64_t next_ts = monotonic_ns();
        while (vsync_running_) {
            g_drm.check_wake_backlight_timeout();
            int32_t period = g_drm.vsync_period_ns;
            if (period < 4000000 || period > 50000000) period = 8333333;

            if (vsync_enabled_.load() && g_drm.powered_on && g_drm.modeset_done && g_drm.fd >= 0) {
                drmVBlank vbl {};
                uint32_t crtc_mask = (g_drm.crtc_idx > 0)
                    ? ((uint32_t)(g_drm.crtc_idx << DRM_VBLANK_HIGH_CRTC_SHIFT) & DRM_VBLANK_HIGH_CRTC_MASK)
                    : 0u;
                vbl.request.type = (drmVBlankSeqType)(DRM_VBLANK_RELATIVE | crtc_mask);
                vbl.request.sequence = 1;
                if (drmWaitVBlank(g_drm.fd, &vbl) == 0) {
                    if (!vsync_running_) break;
                    int64_t hw_ts = (int64_t)vbl.reply.tval_sec * 1000000000LL +
                                    (int64_t)vbl.reply.tval_usec * 1000LL;
                    int64_t now = monotonic_ns();
                    if (hw_ts <= 0 || hw_ts > now + 20000000LL || hw_ts < now - 50000000LL) hw_ts = now;
                    next_ts = hw_ts;
                    std::shared_ptr<comp3::IComposerCallback> cb;
                    { std::lock_guard<std::mutex> lk(cb_mtx_); cb = cb_; }
                    if (cb && vsync_enabled_.load()) cb->onVsync(kPrimaryDisplayId, hw_ts, period);
                    continue;
                }
            }
            next_ts += period;
            int64_t now = monotonic_ns();
            if (next_ts < now) next_ts = now + period;
            struct timespec ts { next_ts / 1000000000LL, next_ts % 1000000000LL };
            clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, nullptr);
            if (!vsync_running_) break;
            if (vsync_enabled_.load()) {
                std::shared_ptr<comp3::IComposerCallback> cb;
                { std::lock_guard<std::mutex> lk(cb_mtx_); cb = cb_; }
                if (cb) cb->onVsync(kPrimaryDisplayId, monotonic_ns(), period);
            }
        }
    }

    std::mutex cb_mtx_;
    std::shared_ptr<comp3::IComposerCallback> cb_;
    std::mutex state_mtx_;
    int64_t next_layer_id_ = 1;
    std::map<int64_t, comp3::Composition> layers_;
    int32_t last_ct_slot_ = -1;
    int last_ct_fence_ = -1;
    std::atomic<bool> vsync_running_ { false };
    std::atomic<bool> vsync_enabled_ { false };
    std::thread vsync_thread_;
};

class ElishComposer : public comp3::BnComposer {
public:
    ndk::ScopedAStatus createClient(std::shared_ptr<comp3::IComposerClient>* out) override {
        std::lock_guard<std::mutex> lk(mtx_);
        auto client = ndk::SharedRefBase::make<ElishComposerClient>();
        client_ = client;
        *out = client;
        return ndk::ScopedAStatus::ok();
    }
    ndk::ScopedAStatus getCapabilities(std::vector<comp3::Capability>* out) override {
        out->clear();
        return ndk::ScopedAStatus::ok();
    }
private:
    std::mutex mtx_;
    std::weak_ptr<ElishComposerClient> client_;
};

int main() {
    ALOGI("starting elish618 AIDL IComposer3 V3 DRM/KMS service");
    if (!g_drm.init()) return 1;
    for (int w = 0; w < 400; w++) {
        char sm_st[PROP_VALUE_MAX] = {};
        __system_property_get("init.svc.servicemanager", sm_st);
        if (access("/dev/binderfs/binder", R_OK | W_OK) == 0 && strcmp(sm_st, "running") == 0) break;
        usleep(100000);
    }
    ABinderProcess_setThreadPoolMaxThreadCount(4);
    ABinderProcess_startThreadPool();
    auto service = ndk::SharedRefBase::make<ElishComposer>();
    auto binder = service->asBinder();
    AIBinder_markVintfStability(binder.get());
    const char* instance = "android.hardware.graphics.composer3.IComposer/default";
    binder_status_t st = STATUS_FAILED_TRANSACTION;
    for (int retry = 0; retry < 100; retry++) {
        st = AServiceManager_addService(binder.get(), instance);
        if (st == STATUS_OK) break;
        usleep(100000);
    }
    ALOGI("AServiceManager_addService(%s) = %d", instance, (int)st);
    if (st != STATUS_OK) return 2;
    ABinderProcess_joinThreadPool();
    return 0;
}
