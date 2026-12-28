#!/usr/bin/env bash
# 从已连接的小米平板 5 Pro (elish, 澎湃 OS 4 / Android 17) 提取本地构建所需的原机备份、专有微码固件与系统动态库桩
# 注：为遵守开源许可与版权边界，专有固件与原机系统二进制不随 Git 仓库分发，需由用户从本人设备提取。
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "$0")/.." && pwd)"

resolve_adb_serial() {
  if [[ -n "${1:-}" ]]; then
    echo "$1"
    return 0
  fi
  if [[ -n "${ANDROID_SERIAL:-}" ]]; then
    echo "${ANDROID_SERIAL}"
    return 0
  fi
  local devs
  devs="$(adb devices | awk 'NR>1 && $2=="device" {print $1}')"
  local count
  count="$(printf '%s\n' "${devs}" | sed '/^$/d' | wc -l | tr -d ' ')"
  if [[ "${count}" -eq 1 ]]; then
    printf '%s\n' "${devs}" | head -n 1
    return 0
  fi
  echo "错误: 检测到 ${count} 台在线 ADB 设备，请通过参数或 ANDROID_SERIAL=<序列号> 显式指定目标平板。" >&2
  exit 1
}

SERIAL="$(resolve_adb_serial "${1:-}")"
echo "==> 目标设备序列号: ${SERIAL}"

echo "==> [1/4] 备份原厂启动分区 (boot / dtbo / vendor_boot)..."
"${ROOT_DIR}/scripts/backup-device.sh" "${SERIAL}"

echo "==> [2/4] 提取内核内置加载所需的 GPU / 蓝牙 / 触控微码固件 -> firmware/..."
mkdir -p "${ROOT_DIR}/firmware/qcom" "${ROOT_DIR}/firmware/qca" "${ROOT_DIR}/firmware/novatek"
for fw in a650_sqe.fw a650_gmu.bin; do
  adb -s "${SERIAL}" pull "/vendor/firmware/${fw}" "${ROOT_DIR}/firmware/qcom/${fw}"
done
for fw in htbtfw20.tlv htnv20.bin; do
  adb -s "${SERIAL}" pull "/vendor/bt_firmware/image/${fw}" "${ROOT_DIR}/firmware/qca/${fw}" 2>/dev/null || \
  adb -s "${SERIAL}" pull "/vendor/firmware/${fw}" "${ROOT_DIR}/firmware/qca/${fw}"
done
adb -s "${SERIAL}" shell 'ls /vendor/firmware/novatek* /vendor/firmware/nt36523* 2>/dev/null' | tr -d '\r' | while read -r rpath; do
  [ -n "${rpath}" ] && adb -s "${SERIAL}" pull "${rpath}" "${ROOT_DIR}/firmware/novatek/$(basename "${rpath}")"
done

echo "==> [3/4] 提取 Vendor VINTF 清单与早期 ADB 运行时组件 -> build/..."
mkdir -p "${ROOT_DIR}/build/adbd-apex/bin" "${ROOT_DIR}/build/adbd-apex/lib64" "${ROOT_DIR}/build/android-sysroot"
adb -s "${SERIAL}" pull /vendor/etc/vintf/manifest.xml "${ROOT_DIR}/build/vendor-manifest-orig.xml"
adb -s "${SERIAL}" pull /apex/com.android.adbd/bin/adbd "${ROOT_DIR}/build/adbd-apex/bin/adbd"
adb -s "${SERIAL}" shell 'ls /apex/com.android.adbd/lib64/*.so 2>/dev/null' | tr -d '\r' | while read -r rso; do
  [ -n "${rso}" ] && adb -s "${SERIAL}" pull "${rso}" "${ROOT_DIR}/build/adbd-apex/lib64/$(basename "${rso}")"
done
for extra_so in libc++.so libbase.so libcutils.so libcrypto.so libcrypto_utils.so libprocessgroup.so; do
  if [ ! -f "${ROOT_DIR}/build/adbd-apex/lib64/${extra_so}" ]; then
    adb -s "${SERIAL}" pull "/system/lib64/${extra_so}" "${ROOT_DIR}/build/adbd-apex/lib64/${extra_so}" 2>/dev/null || true
  fi
done

echo "==> [4/4] 提取用户态 HAL 交叉链接所需的系统共享库 -> build/android-sysroot/..."
SYS_LIBS=(
  /system/lib64/libbinder_ndk.so
  /system/lib64/libc++.so
  /system/lib64/libc.so
  /system/lib64/libcamera_metadata.so
  /system/lib64/libcutils.so
  /system/lib64/libdl.so
  /system/lib64/libdrm.so
  /system/lib64/libgralloctypes.so
  /system/lib64/libjpeg.so
  /system/lib64/liblog.so
  /system/lib64/libm.so
  /system/lib64/libui.so
  /system/lib64/android.hardware.common-V2-ndk.so
  /system/lib64/android.hardware.graphics.allocator-V2-ndk.so
  /system/lib64/android.hardware.graphics.common-V7-ndk.so
  /system/lib64/android.hardware.graphics.composer3-V5-ndk.so
  /system/lib64/android.hardware.security.keymint-V5-ndk.so
  /system/lib64/android.hardware.security.rkp-V3-ndk.so
  /system/lib64/android.hardware.security.secureclock-V1-ndk.so
  /system/lib64/android.hardware.security.sharedsecret-V1-ndk.so
  /system/lib64/libkeymaster_portable.so
  /system/lib64/libkeymint_fake_latest.so
  /system/lib64/libpuresoftkeymasterdevice.so
)
for slib in "${SYS_LIBS[@]}"; do
  adb -s "${SERIAL}" pull "${slib}" "${ROOT_DIR}/build/android-sysroot/$(basename "${slib}")" 2>/dev/null || \
  adb -s "${SERIAL}" pull "${slib/\/system\//\/vendor\/}" "${ROOT_DIR}/build/android-sysroot/$(basename "${slib}")" 2>/dev/null || true
done

mkdir -p "${ROOT_DIR}/build/android-sysroot/swcodec"
for c2lib in libcodec2.so libcodec2_vndk.so libcodec2_aidl_noisurface.so libcodec2_hal_common.so android.hardware.media.c2-V2-ndk.so libc++.so; do
  adb -s "${SERIAL}" pull "/apex/com.android.media.swcodec/lib64/${c2lib}" "${ROOT_DIR}/build/android-sysroot/swcodec/${c2lib}" 2>/dev/null || true
done

echo "==> 设备依赖提取完成！接下来可依次运行 ./scripts/build-userspace.sh 与 ./scripts/build-kernel.sh。"
