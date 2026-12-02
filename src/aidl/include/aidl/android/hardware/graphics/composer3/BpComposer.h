/*
 * This file is auto-generated.  DO NOT MODIFY.
 * Using: $ANDROID_HOME/build-tools/35.0.0/aidl --lang=ndk --structured --stability=vintf --version=3 --hash=d24fcd9648b8b2e7287f9238eee9180244612c10 -I /var/folders/xf/dzq0xwz90_lcjfccz5xd0lsc0000gn/T//elish-aidl/src -h /var/folders/xf/dzq0xwz90_lcjfccz5xd0lsc0000gn/T//elish-aidl/gen/include -o /var/folders/xf/dzq0xwz90_lcjfccz5xd0lsc0000gn/T//elish-aidl/gen/cpp /var/folders/xf/dzq0xwz90_lcjfccz5xd0lsc0000gn/T//elish-aidl/src/android/hardware/graphics/composer3/IComposer.aidl
 */
#pragma once

#include "aidl/android/hardware/graphics/composer3/IComposer.h"

#include <android/binder_ibinder.h>

namespace aidl {
namespace android {
namespace hardware {
namespace graphics {
namespace composer3 {
class BpComposer : public ::ndk::BpCInterface<IComposer> {
public:
  explicit BpComposer(const ::ndk::SpAIBinder& binder);
  virtual ~BpComposer();

  ::ndk::ScopedAStatus createClient(std::shared_ptr<::aidl::android::hardware::graphics::composer3::IComposerClient>* _aidl_return) override;
  ::ndk::ScopedAStatus getCapabilities(std::vector<::aidl::android::hardware::graphics::composer3::Capability>* _aidl_return) override;
  ::ndk::ScopedAStatus getInterfaceVersion(int32_t* _aidl_return) override;
  ::ndk::ScopedAStatus getInterfaceHash(std::string* _aidl_return) override;
  int32_t _aidl_cached_version = -1;
  std::string _aidl_cached_hash = "-1";
  std::mutex _aidl_cached_hash_mutex;
};
}  // namespace composer3
}  // namespace graphics
}  // namespace hardware
}  // namespace android
}  // namespace aidl
