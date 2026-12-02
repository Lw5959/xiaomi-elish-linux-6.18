#!/usr/bin/env bash
# 编译小米平板 5 Pro (elish) Linux 6.18.32 用户态 HAL 与 BPF 桥接组件（零外部临时目录依赖）
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "$0")/.." && pwd)"

resolve_ndk_dir() {
  if [ -n "${ANDROID_NDK_HOME:-}" ] && [ -d "${ANDROID_NDK_HOME}" ]; then
    echo "${ANDROID_NDK_HOME}"
    return 0
  fi
  local sdk_root
  for sdk_root in "${ANDROID_HOME:-}" "${ANDROID_SDK_ROOT:-}" "${HOME}/Library/Android/sdk" "${HOME}/Android/Sdk"; do
    if [ -n "${sdk_root}" ] && [ -d "${sdk_root}/ndk" ]; then
      local latest
      latest="$(ls -1d "${sdk_root}/ndk/"* 2>/dev/null | sort -V | tail -n 1 || true)"
      if [ -n "${latest}" ] && [ -d "${latest}" ]; then
        echo "${latest}"
        return 0
      fi
    fi
  done
  echo "错误: 未找到 Android NDK，请导出 ANDROID_NDK_HOME（需 r27/r28+ 支持 API 35）" >&2
  exit 1
}

NDK_DIR="$(resolve_ndk_dir)"
PREBUILT_DIR="$(ls -d "${NDK_DIR}/toolchains/llvm/prebuilt/"* | head -n 1)"
BIN_DIR="${PREBUILT_DIR}/bin"

CLANG64="${BIN_DIR}/aarch64-linux-android35-clang"
CLANGXX64="${BIN_DIR}/aarch64-linux-android35-clang++"
CLANG32="${BIN_DIR}/armv7a-linux-androideabi35-clang"
AR="${BIN_DIR}/llvm-ar"

SYSROOT_LIBS="${ROOT_DIR}/build/android-sysroot"
GFX_OUT="${ROOT_DIR}/build/graphics"
AIDL_BUILD="${ROOT_DIR}/build/aidl-objs"

mkdir -p "${GFX_OUT}/lib64" "${GFX_OUT}/lib32" "${AIDL_BUILD}"

echo "==> [1/6] 编译 AIDL C++ 静态支撑库 (Composer3 + Gatekeeper + Graphics Common)..."
if [ ! -f "${AIDL_BUILD}/libelish618_aidl.a" ] || [ "${FORCE_AIDL:-0}" = "1" ]; then
  AIDL_SRCS=()
  while IFS= read -r -d '' cpp_file; do
    AIDL_SRCS+=("${cpp_file}")
  done < <(find "${ROOT_DIR}/src/aidl/cpp" -name "*.cpp" -print0)

  rm -f "${AIDL_BUILD}"/*.o "${AIDL_BUILD}/libelish618_aidl.a"
  idx=0
  for src in "${AIDL_SRCS[@]}"; do
    idx=$((idx + 1))
    "${CLANGXX64}" -std=c++20 -O2 -fPIC \
      -I"${ROOT_DIR}/src/aidl/include" \
      -c "${src}" -o "${AIDL_BUILD}/aidl_${idx}.o"
  done
  "${AR}" rcs "${AIDL_BUILD}/libelish618_aidl.a" "${AIDL_BUILD}"/aidl_*.o
fi

echo "==> [2/6] 编译 AIMapper V5 (mapper.elish618.so 64-bit & 32-bit) 与 GLESv2/v3 属性兼容层..."
"${CLANG64}" -O2 -fPIC -shared \
  -Wl,-soname,mapper.elish618.so \
  "${ROOT_DIR}/src/elish618_mapper.c" \
  -llog -ldl -lc \
  -o "${GFX_OUT}/lib64/mapper.elish618.so"

"${CLANG32}" -O2 -fPIC -shared \
  -Wl,-soname,mapper.elish618.so \
  "${ROOT_DIR}/src/elish618_mapper.c" \
  -llog -ldl -lc \
  -o "${GFX_OUT}/lib32/mapper.elish618.so"

python3 "${ROOT_DIR}/scripts/gen-gles-trampolines.py" \
  "${ROOT_DIR}/src/gles2_exports.txt" \
  "${ROOT_DIR}/build/gles_trampolines.S" \
  "${ROOT_DIR}/build/gles_symtab.inc"

for soname in libGLESv2.so libGLESv3.so; do
  "${CLANG64}" -O2 -fPIC -shared -Wall -Wextra -Werror \
    -I"${ROOT_DIR}/build" \
    -Wl,-soname,"${soname}" \
    "${ROOT_DIR}/src/elish618_gles_shim.c" \
    "${ROOT_DIR}/build/gles_trampolines.S" \
    -llog -ldl -lc \
    -o "${GFX_OUT}/lib64/${soname}"
done

echo "==> [2.5/6] 编译主线 V4L2/MediaController Camera HAL3 (camera.qcom.so) 与系统相机兼容垫片 (libcameraopt_jni.so)..."
"${CLANGXX64}" -std=c++20 -O2 -fPIC -shared -static-libstdc++ -Wall -Wextra -Werror \
  -I"${ROOT_DIR}/src" \
  -I"${ROOT_DIR}/src/include" \
  -Wl,-soname,camera.qcom.so \
  "${ROOT_DIR}/src/elish618_camera_hal.cpp" \
  -L"${SYSROOT_LIBS}" \
  -lcamera_metadata -lcutils -llog -lm -ldl -lc \
  -o "${GFX_OUT}/lib64/camera.qcom.so"

"${CLANG64}" -O2 -fPIC -shared -Wall -Wextra -Werror \
  -Wl,-soname,libcameraopt_jni.so \
  "${ROOT_DIR}/src/elish618_cameraopt_shim.c" \
  -llog -ldl -lc \
  -o "${GFX_OUT}/lib64/libcameraopt_jni.so"

echo "==> [2.8/6] 编译主线 ALSA Audio Primary HAL (audio.primary.kona.so 64-bit & 32-bit)..."
"${CLANG64}" -O2 -fPIC -shared -Wall -Wextra -Werror \
  -Wl,-soname,audio.primary.kona.so \
  "${ROOT_DIR}/src/elish618_audio_hal.c" \
  -llog -lm -ldl -lc \
  -o "${GFX_OUT}/lib64/audio.primary.kona.so"

"${CLANG32}" -O2 -fPIC -shared -Wall -Wextra -Werror \
  -Wl,-soname,audio.primary.kona.so \
  "${ROOT_DIR}/src/elish618_audio_hal.c" \
  -llog -lm -ldl -lc \
  -o "${GFX_OUT}/lib32/audio.primary.kona.so"

echo "==> [3/6] 编译 AIDL IAllocator V2 (elish618_allocator)..."
"${CLANG64}" -O2 -fPIE -pie \
  "${ROOT_DIR}/src/elish618_allocator.c" \
  -L"${SYSROOT_LIBS}" -Wl,--allow-shlib-undefined \
  -lbinder_ndk -llog -ldl -lc \
  -o "${GFX_OUT}/elish618_allocator"

echo "==> [4/6] 编译 AIDL IComposer3 DRM/KMS 服务 (elish618_composer3)..."
"${CLANGXX64}" -std=c++20 -O2 -fPIE -pie -static-libstdc++ \
  -I"${ROOT_DIR}/src" \
  -I"${ROOT_DIR}/src/include" \
  -I"${ROOT_DIR}/src/include/libdrm" \
  -I"${ROOT_DIR}/src/aidl/include" \
  "${ROOT_DIR}/src/elish618_composer3.cpp" \
  "${AIDL_BUILD}/libelish618_aidl.a" \
  "${SYSROOT_LIBS}/libdrm.a" \
  -L"${SYSROOT_LIBS}" -Wl,--allow-shlib-undefined \
  -lbinder_ndk -llog -lm -ldl -lc \
  -o "${GFX_OUT}/elish618_composer3"

echo "==> [5/6] 编译纯软 AIDL IGatekeeper V1 与 BPF GPU 统计映射..."
"${CLANGXX64}" -std=c++20 -O2 -fPIE -pie -static-libstdc++ \
  -I"${ROOT_DIR}/src/aidl/include" \
  "${ROOT_DIR}/src/elish618_gatekeeper.cpp" \
  "${AIDL_BUILD}/libelish618_aidl.a" \
  -L"${SYSROOT_LIBS}" -Wl,--allow-shlib-undefined \
  -lbinder_ndk -llog -lm -ldl -lc \
  -o "${GFX_OUT}/elish618_gatekeeper"

python3 "${ROOT_DIR}/scripts/patch-libhwui-blur.py" \
  --emit-header-only "${ROOT_DIR}/build/hwui_blur_patch.inc"

"${CLANG64}" -O2 -fPIE -pie \
  -I"${ROOT_DIR}/build" \
  "${ROOT_DIR}/src/elish618_gpumem_bpf.c" \
  -ldl -lc \
  -o "${GFX_OUT}/elish618_gpumem_bpf"

echo "==> [5.5/6] 编译主线 AIDL IBluetoothHci V1 服务 (elish618_bluetooth) 与 SLPI FastRPC 桥接 (elish618_hexagonrpcd)..."
"${CLANG64}" -O2 -fPIE -pie \
  "${ROOT_DIR}/src/elish618_bluetooth.c" \
  -L"${SYSROOT_LIBS}" -Wl,--allow-shlib-undefined \
  -lbinder_ndk -llog -ldl -lc \
  -o "${GFX_OUT}/elish618_bluetooth"

"${CLANG64}" -O2 -fPIE -pie \
  -I"${ROOT_DIR}/src/hexagonrpc/include" \
  -I"${ROOT_DIR}/src/hexagonrpc/hexagonrpcd" \
  "${ROOT_DIR}/src/hexagonrpc/libhexagonrpc/"*.c \
  "${ROOT_DIR}/src/hexagonrpc/libhexagonrpc/interface/"*.c \
  "${ROOT_DIR}/src/hexagonrpc/hexagonrpcd/apps_mem.c" \
  "${ROOT_DIR}/src/hexagonrpc/hexagonrpcd/apps_std.c" \
  "${ROOT_DIR}/src/hexagonrpc/hexagonrpcd/hexagonfs.c" \
  "${ROOT_DIR}/src/hexagonrpc/hexagonrpcd/hexagonfs_mapped.c" \
  "${ROOT_DIR}/src/hexagonrpc/hexagonrpcd/hexagonfs_plat_subtype_name.c" \
  "${ROOT_DIR}/src/hexagonrpc/hexagonrpcd/hexagonfs_virt_dir.c" \
  "${ROOT_DIR}/src/hexagonrpc/hexagonrpcd/iobuffer.c" \
  "${ROOT_DIR}/src/hexagonrpc/hexagonrpcd/listener.c" \
  "${ROOT_DIR}/src/hexagonrpc/hexagonrpcd/localctl.c" \
  "${ROOT_DIR}/src/hexagonrpc/hexagonrpcd/rpcd.c" \
  "${ROOT_DIR}/src/hexagonrpc/hexagonrpcd/rpcd_builder.c" \
  "${ROOT_DIR}/src/hexagonrpc/hexagonrpcd/interface/"*.c \
  -lc \
  -o "${GFX_OUT}/elish618_hexagonrpcd"

echo "==> [6/6] 编译纯软 AIDL KeyMint V5 宿主 (elish618_keymint)..."
"${CLANG64}" -O2 -fPIE -nostartfiles \
  "${ROOT_DIR}/src/elish618_keymint.c" \
  "${SYSROOT_LIBS}/android.hardware.security.keymint-V5-ndk.so" \
  "${SYSROOT_LIBS}/android.hardware.security.rkp-V3-ndk.so" \
  "${SYSROOT_LIBS}/android.hardware.security.sharedsecret-V1-ndk.so" \
  "${SYSROOT_LIBS}/android.hardware.security.secureclock-V1-ndk.so" \
  -L"${SYSROOT_LIBS}" -Wl,--export-dynamic -Wl,--allow-shlib-undefined -Wl,-e,_start \
  -lkeymint_fake_latest -lbinder_ndk -lc++ -lc -ldl \
  -o "${ROOT_DIR}/build/elish618_keymint"

chmod +x "${GFX_OUT}/elish618_allocator" \
         "${GFX_OUT}/elish618_composer3" \
         "${GFX_OUT}/elish618_gatekeeper" \
         "${GFX_OUT}/elish618_gpumem_bpf" \
         "${GFX_OUT}/elish618_bluetooth" \
         "${GFX_OUT}/elish618_hexagonrpcd" \
         "${ROOT_DIR}/build/elish618_keymint"

echo "==> 全部用户态组件编译成功!"
