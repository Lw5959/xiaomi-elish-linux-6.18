/*
 * This file is auto-generated.  DO NOT MODIFY.
 * Using: $ANDROID_HOME/build-tools/35.0.0/aidl --lang=ndk --structured --stability=vintf --version=3 --hash=d24fcd9648b8b2e7287f9238eee9180244612c10 -I /var/folders/xf/dzq0xwz90_lcjfccz5xd0lsc0000gn/T//elish-aidl/src -h /var/folders/xf/dzq0xwz90_lcjfccz5xd0lsc0000gn/T//elish-aidl/gen/include -o /var/folders/xf/dzq0xwz90_lcjfccz5xd0lsc0000gn/T//elish-aidl/gen/cpp /var/folders/xf/dzq0xwz90_lcjfccz5xd0lsc0000gn/T//elish-aidl/src/android/hardware/graphics/composer3/OverlayProperties.aidl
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
#include <aidl/android/hardware/graphics/common/Dataspace.h>
#include <aidl/android/hardware/graphics/common/PixelFormat.h>
#include <aidl/android/hardware/graphics/composer3/OverlayProperties.h>
#ifdef BINDER_STABILITY_SUPPORT
#include <android/binder_stability.h>
#endif  // BINDER_STABILITY_SUPPORT

namespace aidl {
namespace android {
namespace hardware {
namespace graphics {
namespace composer3 {
class OverlayProperties {
public:
  typedef std::false_type fixed_size;
  static const char* descriptor;

  class SupportedBufferCombinations {
  public:
    typedef std::false_type fixed_size;
    static const char* descriptor;

    std::vector<::aidl::android::hardware::graphics::common::PixelFormat> pixelFormats;
    std::vector<::aidl::android::hardware::graphics::common::Dataspace> standards;
    std::vector<::aidl::android::hardware::graphics::common::Dataspace> transfers;
    std::vector<::aidl::android::hardware::graphics::common::Dataspace> ranges;

    binder_status_t readFromParcel(const AParcel* parcel);
    binder_status_t writeToParcel(AParcel* parcel) const;

    inline bool operator==(const SupportedBufferCombinations& _rhs) const {
      return std::tie(pixelFormats, standards, transfers, ranges) == std::tie(_rhs.pixelFormats, _rhs.standards, _rhs.transfers, _rhs.ranges);
    }
    inline bool operator<(const SupportedBufferCombinations& _rhs) const {
      return std::tie(pixelFormats, standards, transfers, ranges) < std::tie(_rhs.pixelFormats, _rhs.standards, _rhs.transfers, _rhs.ranges);
    }
    inline bool operator!=(const SupportedBufferCombinations& _rhs) const {
      return !(*this == _rhs);
    }
    inline bool operator>(const SupportedBufferCombinations& _rhs) const {
      return _rhs < *this;
    }
    inline bool operator>=(const SupportedBufferCombinations& _rhs) const {
      return !(*this < _rhs);
    }
    inline bool operator<=(const SupportedBufferCombinations& _rhs) const {
      return !(_rhs < *this);
    }

    static const ::ndk::parcelable_stability_t _aidl_stability = ::ndk::STABILITY_VINTF;
    inline std::string toString() const {
      std::ostringstream _aidl_os;
      _aidl_os << "SupportedBufferCombinations{";
      _aidl_os << "pixelFormats: " << ::android::internal::ToString(pixelFormats);
      _aidl_os << ", standards: " << ::android::internal::ToString(standards);
      _aidl_os << ", transfers: " << ::android::internal::ToString(transfers);
      _aidl_os << ", ranges: " << ::android::internal::ToString(ranges);
      _aidl_os << "}";
      return _aidl_os.str();
    }
  };
  std::vector<::aidl::android::hardware::graphics::composer3::OverlayProperties::SupportedBufferCombinations> combinations;
  bool supportMixedColorSpaces = false;

  binder_status_t readFromParcel(const AParcel* parcel);
  binder_status_t writeToParcel(AParcel* parcel) const;

  inline bool operator==(const OverlayProperties& _rhs) const {
    return std::tie(combinations, supportMixedColorSpaces) == std::tie(_rhs.combinations, _rhs.supportMixedColorSpaces);
  }
  inline bool operator<(const OverlayProperties& _rhs) const {
    return std::tie(combinations, supportMixedColorSpaces) < std::tie(_rhs.combinations, _rhs.supportMixedColorSpaces);
  }
  inline bool operator!=(const OverlayProperties& _rhs) const {
    return !(*this == _rhs);
  }
  inline bool operator>(const OverlayProperties& _rhs) const {
    return _rhs < *this;
  }
  inline bool operator>=(const OverlayProperties& _rhs) const {
    return !(*this < _rhs);
  }
  inline bool operator<=(const OverlayProperties& _rhs) const {
    return !(_rhs < *this);
  }

  static const ::ndk::parcelable_stability_t _aidl_stability = ::ndk::STABILITY_VINTF;
  inline std::string toString() const {
    std::ostringstream _aidl_os;
    _aidl_os << "OverlayProperties{";
    _aidl_os << "combinations: " << ::android::internal::ToString(combinations);
    _aidl_os << ", supportMixedColorSpaces: " << ::android::internal::ToString(supportMixedColorSpaces);
    _aidl_os << "}";
    return _aidl_os.str();
  }
};
}  // namespace composer3
}  // namespace graphics
}  // namespace hardware
}  // namespace android
}  // namespace aidl
