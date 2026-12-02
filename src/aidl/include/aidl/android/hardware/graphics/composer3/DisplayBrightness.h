/*
 * This file is auto-generated.  DO NOT MODIFY.
 * Using: $ANDROID_HOME/build-tools/35.0.0/aidl --lang=ndk --structured --stability=vintf --version=3 --hash=d24fcd9648b8b2e7287f9238eee9180244612c10 -I /var/folders/xf/dzq0xwz90_lcjfccz5xd0lsc0000gn/T//elish-aidl/src -h /var/folders/xf/dzq0xwz90_lcjfccz5xd0lsc0000gn/T//elish-aidl/gen/include -o /var/folders/xf/dzq0xwz90_lcjfccz5xd0lsc0000gn/T//elish-aidl/gen/cpp /var/folders/xf/dzq0xwz90_lcjfccz5xd0lsc0000gn/T//elish-aidl/src/android/hardware/graphics/composer3/DisplayBrightness.aidl
 */
#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>
#include <android/binder_interface_utils.h>
#include <android/binder_parcelable_utils.h>
#include <android/binder_to_string.h>
#ifdef BINDER_STABILITY_SUPPORT
#include <android/binder_stability.h>
#endif  // BINDER_STABILITY_SUPPORT

namespace aidl {
namespace android {
namespace hardware {
namespace graphics {
namespace composer3 {
class DisplayBrightness {
public:
  typedef std::false_type fixed_size;
  static const char* descriptor;

  float brightness = 0.000000f;
  float brightnessNits = 0.000000f;

  binder_status_t readFromParcel(const AParcel* parcel);
  binder_status_t writeToParcel(AParcel* parcel) const;

  inline bool operator==(const DisplayBrightness& _rhs) const {
    return std::tie(brightness, brightnessNits) == std::tie(_rhs.brightness, _rhs.brightnessNits);
  }
  inline bool operator<(const DisplayBrightness& _rhs) const {
    return std::tie(brightness, brightnessNits) < std::tie(_rhs.brightness, _rhs.brightnessNits);
  }
  inline bool operator!=(const DisplayBrightness& _rhs) const {
    return !(*this == _rhs);
  }
  inline bool operator>(const DisplayBrightness& _rhs) const {
    return _rhs < *this;
  }
  inline bool operator>=(const DisplayBrightness& _rhs) const {
    return !(*this < _rhs);
  }
  inline bool operator<=(const DisplayBrightness& _rhs) const {
    return !(_rhs < *this);
  }

  static const ::ndk::parcelable_stability_t _aidl_stability = ::ndk::STABILITY_VINTF;
  inline std::string toString() const {
    std::ostringstream _aidl_os;
    _aidl_os << "DisplayBrightness{";
    _aidl_os << "brightness: " << ::android::internal::ToString(brightness);
    _aidl_os << ", brightnessNits: " << ::android::internal::ToString(brightnessNits);
    _aidl_os << "}";
    return _aidl_os.str();
  }
};
}  // namespace composer3
}  // namespace graphics
}  // namespace hardware
}  // namespace android
}  // namespace aidl
