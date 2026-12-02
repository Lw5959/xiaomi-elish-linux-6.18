/*
 * This file is auto-generated.  DO NOT MODIFY.
 * Using: $ANDROID_HOME/build-tools/35.0.0/aidl --lang=ndk --structured --stability=vintf --version=3 --hash=d24fcd9648b8b2e7287f9238eee9180244612c10 -I /var/folders/xf/dzq0xwz90_lcjfccz5xd0lsc0000gn/T//elish-aidl/src -h /var/folders/xf/dzq0xwz90_lcjfccz5xd0lsc0000gn/T//elish-aidl/gen/include -o /var/folders/xf/dzq0xwz90_lcjfccz5xd0lsc0000gn/T//elish-aidl/gen/cpp /var/folders/xf/dzq0xwz90_lcjfccz5xd0lsc0000gn/T//elish-aidl/src/android/hardware/graphics/composer3/Capability.aidl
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
enum class Capability : int32_t {
  INVALID = 0,
  SIDEBAND_STREAM = 1,
  SKIP_CLIENT_COLOR_TRANSFORM = 2,
  PRESENT_FENCE_IS_NOT_RELIABLE = 3,
  SKIP_VALIDATE __attribute__((deprecated("- enabled by default."))) = 4,
  BOOT_DISPLAY_CONFIG = 5,
  HDR_OUTPUT_CONVERSION_CONFIG = 6,
  REFRESH_RATE_CHANGED_CALLBACK_DEBUG = 7,
  LAYER_LIFECYCLE_BATCH_COMMAND = 8,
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
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
[[nodiscard]] static inline std::string toString(Capability val) {
  switch(val) {
  case Capability::INVALID:
    return "INVALID";
  case Capability::SIDEBAND_STREAM:
    return "SIDEBAND_STREAM";
  case Capability::SKIP_CLIENT_COLOR_TRANSFORM:
    return "SKIP_CLIENT_COLOR_TRANSFORM";
  case Capability::PRESENT_FENCE_IS_NOT_RELIABLE:
    return "PRESENT_FENCE_IS_NOT_RELIABLE";
  case Capability::SKIP_VALIDATE:
    return "SKIP_VALIDATE";
  case Capability::BOOT_DISPLAY_CONFIG:
    return "BOOT_DISPLAY_CONFIG";
  case Capability::HDR_OUTPUT_CONVERSION_CONFIG:
    return "HDR_OUTPUT_CONVERSION_CONFIG";
  case Capability::REFRESH_RATE_CHANGED_CALLBACK_DEBUG:
    return "REFRESH_RATE_CHANGED_CALLBACK_DEBUG";
  case Capability::LAYER_LIFECYCLE_BATCH_COMMAND:
    return "LAYER_LIFECYCLE_BATCH_COMMAND";
  default:
    return std::to_string(static_cast<int32_t>(val));
  }
}
#pragma clang diagnostic pop
}  // namespace composer3
}  // namespace graphics
}  // namespace hardware
}  // namespace android
}  // namespace aidl
namespace ndk {
namespace internal {
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wc++17-extensions"
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
template <>
constexpr inline std::array<aidl::android::hardware::graphics::composer3::Capability, 9> enum_values<aidl::android::hardware::graphics::composer3::Capability> = {
  aidl::android::hardware::graphics::composer3::Capability::INVALID,
  aidl::android::hardware::graphics::composer3::Capability::SIDEBAND_STREAM,
  aidl::android::hardware::graphics::composer3::Capability::SKIP_CLIENT_COLOR_TRANSFORM,
  aidl::android::hardware::graphics::composer3::Capability::PRESENT_FENCE_IS_NOT_RELIABLE,
  aidl::android::hardware::graphics::composer3::Capability::SKIP_VALIDATE,
  aidl::android::hardware::graphics::composer3::Capability::BOOT_DISPLAY_CONFIG,
  aidl::android::hardware::graphics::composer3::Capability::HDR_OUTPUT_CONVERSION_CONFIG,
  aidl::android::hardware::graphics::composer3::Capability::REFRESH_RATE_CHANGED_CALLBACK_DEBUG,
  aidl::android::hardware::graphics::composer3::Capability::LAYER_LIFECYCLE_BATCH_COMMAND,
};
#pragma clang diagnostic pop
}  // namespace internal
}  // namespace ndk
