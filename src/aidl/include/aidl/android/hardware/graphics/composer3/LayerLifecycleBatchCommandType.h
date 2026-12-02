/*
 * This file is auto-generated.  DO NOT MODIFY.
 * Using: $ANDROID_HOME/build-tools/35.0.0/aidl --lang=ndk --structured --stability=vintf --version=3 --hash=d24fcd9648b8b2e7287f9238eee9180244612c10 -I /var/folders/xf/dzq0xwz90_lcjfccz5xd0lsc0000gn/T//elish-aidl/src -h /var/folders/xf/dzq0xwz90_lcjfccz5xd0lsc0000gn/T//elish-aidl/gen/include -o /var/folders/xf/dzq0xwz90_lcjfccz5xd0lsc0000gn/T//elish-aidl/gen/cpp /var/folders/xf/dzq0xwz90_lcjfccz5xd0lsc0000gn/T//elish-aidl/src/android/hardware/graphics/composer3/LayerLifecycleBatchCommandType.aidl
 */
#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>
#include <android/binder_enums.h>
#ifdef BINDER_STABILITY_SUPPORT
#include <android/binder_stability.h>
#endif  // BINDER_STABILITY_SUPPORT

namespace aidl {
namespace android {
namespace hardware {
namespace graphics {
namespace composer3 {
enum class LayerLifecycleBatchCommandType : int32_t {
  MODIFY = 0,
  CREATE = 1,
  DESTROY = 2,
};

}  // namespace composer3
}  // namespace graphics
}  // namespace hardware
}  // namespace android
}  // namespace aidl
namespace aidl {
namespace android {
namespace hardware {
namespace graphics {
namespace composer3 {
[[nodiscard]] static inline std::string toString(LayerLifecycleBatchCommandType val) {
  switch(val) {
  case LayerLifecycleBatchCommandType::MODIFY:
    return "MODIFY";
  case LayerLifecycleBatchCommandType::CREATE:
    return "CREATE";
  case LayerLifecycleBatchCommandType::DESTROY:
    return "DESTROY";
  default:
    return std::to_string(static_cast<int32_t>(val));
  }
}
}  // namespace composer3
}  // namespace graphics
}  // namespace hardware
}  // namespace android
}  // namespace aidl
namespace ndk {
namespace internal {
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wc++17-extensions"
template <>
constexpr inline std::array<aidl::android::hardware::graphics::composer3::LayerLifecycleBatchCommandType, 3> enum_values<aidl::android::hardware::graphics::composer3::LayerLifecycleBatchCommandType> = {
  aidl::android::hardware::graphics::composer3::LayerLifecycleBatchCommandType::MODIFY,
  aidl::android::hardware::graphics::composer3::LayerLifecycleBatchCommandType::CREATE,
  aidl::android::hardware::graphics::composer3::LayerLifecycleBatchCommandType::DESTROY,
};
#pragma clang diagnostic pop
}  // namespace internal
}  // namespace ndk
