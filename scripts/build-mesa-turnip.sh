#!/usr/bin/env bash
# 从上游 Mesa 26.3.3 源码交叉编译 Android 17 (API 35) 64 位与 32 位 Turnip Vulkan 驱动。
set -euo pipefail

cd "$(dirname "$0")/.."

MESA_VER="26.3.3"
MESA_TARBALL="build/mesa/mesa-${MESA_VER}.tar.xz"
MESA_SHA256="36d5dd6f96244ceb3ab27e93cd20da63c8c57800151d032955d4d7adc81df025"
LIBDRM_VER="2.4.133"
LIBDRM_SHA256="fc68f9d0ba2ea63c9432a299e14fea09fad7a8a66e8039fcd7802ca59f77b4f5"

MESA_ROOT="build/mesa/src/mesa-${MESA_VER}"
MESA_PATCH="patches/mesa/0001-elish-turnip-26.3.3-android-fixes.patch"
MESA_VENV="${PWD}/build/mesa/.venv"
GFX_OUT="build/graphics"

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
  echo "错误: 未找到 Android NDK" >&2
  exit 1
}

NDK_DIR="$(resolve_ndk_dir)"
PREBUILT_DIR="$(ls -d "${NDK_DIR}/toolchains/llvm/prebuilt/"* | head -n 1)"
NDK_BIN="${PREBUILT_DIR}/bin"
NDK_SYSROOT="${PREBUILT_DIR}/sysroot"

if [ ! -x "${MESA_VENV}/bin/meson" ]; then
  echo "错误: 缺少 ${MESA_VENV}/bin/meson（需安装 meson、mako、pyyaml）" >&2
  exit 1
fi
MESON="${MESA_VENV}/bin/meson"
export PATH="${MESA_VENV}/bin:/opt/homebrew/opt/bison/bin:/opt/homebrew/opt/flex/bin:/opt/homebrew/bin:/usr/local/bin:${PATH}"

mkdir -p build/mesa/src "${GFX_OUT}/lib64" "${GFX_OUT}/lib32"

if [ ! -f "${MESA_TARBALL}" ]; then
  echo "==> 下载 Mesa ${MESA_VER}"
  curl -fsSL -o "${MESA_TARBALL}" "https://archive.mesa3d.org/mesa-${MESA_VER}.tar.xz"
fi
echo "${MESA_SHA256}  ${MESA_TARBALL}" | shasum -a 256 -c -

if [ "${MESA_CLEAN_SRC:-0}" = "1" ]; then
  rm -rf "${MESA_ROOT}"
fi
if [ ! -d "${MESA_ROOT}" ]; then
  echo "==> 解压 Mesa ${MESA_VER}"
  tar -xf "${MESA_TARBALL}" -C build/mesa/src
fi

mkdir -p "${MESA_ROOT}/subprojects/packagecache"
LIBDRM_CACHE="${MESA_ROOT}/subprojects/packagecache/libdrm-${LIBDRM_VER}.tar.xz"
if [ ! -f "${LIBDRM_CACHE}" ]; then
  echo "==> 下载 libdrm ${LIBDRM_VER}"
  curl -fsSL -o "${LIBDRM_CACHE}" "https://dri.freedesktop.org/libdrm/libdrm-${LIBDRM_VER}.tar.xz"
fi
echo "${LIBDRM_SHA256}  ${LIBDRM_CACHE}" | shasum -a 256 -c -

if ! grep -q "ELISH618_HANDLE_MAGIC" "${MESA_ROOT}/src/util/u_gralloc/u_gralloc_fallback.c"; then
  echo "==> 应用 elish618 Mesa 源码补丁"
  patch --batch -N -d "${MESA_ROOT}" -p1 < "${MESA_PATCH}"
else
  echo "==> elish618 Mesa 源码补丁已应用"
fi

# 生成隔离的 pkg-config 目录，仅暴露指向 NDK sysroot 的 zlib.pc，防止误命中 macOS 宿主机库。
make_pkgconfig_dir() {
  local pcdir="$1"
  mkdir -p "${pcdir}"
  cat > "${pcdir}/zlib.pc" <<EOF
prefix=${NDK_SYSROOT}/usr
includedir=\${prefix}/include
libdir=\${prefix}/lib

Name: zlib
Description: Android NDK zlib
Version: 1.3.1
Libs: -lz
Cflags:
EOF
}

build_abi() {
  local abi="$1"       # arm64 | arm32
  local cpu_fam="$2"   # aarch64 | arm
  local cpu="$3"       # armv8 | armv7a
  local cc="$4"
  local cxx="$5"
  local out_so="$6"
  local expect_machine="$7"

  local bdir="build/mesa/build-${abi}"
  local pcdir="build/mesa/pc-${abi}"
  local cross="build/mesa/cross-${abi}.ini"
  local pcwrap="build/mesa/pkg-config-${abi}.sh"
  make_pkgconfig_dir "${pcdir}"

  cat > "${pcwrap}" <<EOF
#!/usr/bin/env bash
export PKG_CONFIG_LIBDIR="${PWD}/${pcdir}"
export PKG_CONFIG_PATH=""
exec pkg-config "\$@"
EOF
  chmod +x "${pcwrap}"

  # 使用 -static-libstdc++ 与 --as-needed，确保 sphal 命名空间下不依赖 libc++_shared.so 或 libhardware.so。
  local common_c_args="'-O2', '-Wno-#pragma-messages'"
  local common_link_args="'-static-libstdc++', '-Wl,--as-needed', '-Wl,--build-id=sha1'"
  if [ "${abi}" = "arm32" ]; then
    common_c_args="${common_c_args}, '-mfloat-abi=softfp', '-mfpu=neon'"
  fi

  cat > "${cross}" <<EOF
[binaries]
c = ['${NDK_BIN}/${cc}']
cpp = ['${NDK_BIN}/${cxx}']
ar = '${NDK_BIN}/llvm-ar'
strip = '${NDK_BIN}/llvm-strip'
pkg-config = '${PWD}/${pcwrap}'

[built-in options]
c_args = [${common_c_args}]
cpp_args = [${common_c_args}]
c_link_args = [${common_link_args}]
cpp_link_args = [${common_link_args}]

[host_machine]
system = 'android'
cpu_family = '${cpu_fam}'
cpu = '${cpu}'
endian = 'little'
EOF

  echo "==> 配置并编译 Turnip ${abi} (${cpu_fam})"
  local setup_args=(
    --cross-file "${cross}"
    --buildtype=release
    -Dstrip=true
    -Dplatforms=android
    -Dplatform-sdk-version=35
    -Dandroid-stub=true
    -Dandroid-libbacktrace=disabled
    -Dandroid-libperfetto=disabled
    -Dgallium-drivers=
    -Dvulkan-drivers=freedreno
    -Dfreedreno-kmds=kgsl,msm
    -Degl=disabled
    -Dgles1=disabled
    -Dgles2=disabled
    -Dglx=disabled
    -Dllvm=disabled
    -Dzstd=disabled
    -Dexpat=disabled
    -Dxmlconfig=disabled
    -Dglvnd=disabled
    -Dvalgrind=disabled
    -Dlibunwind=disabled
    -Dlmsensors=disabled
    -Dbuild-tests=false
    -Dallow-fallback-for=libdrm
    -Dlibdrm:default_library=static
    -Dlibdrm:freedreno=disabled
    -Dlibdrm:nouveau=disabled
    -Dlibdrm:radeon=disabled
    -Dlibdrm:amdgpu=disabled
    -Dlibdrm:intel=disabled
    -Dlibdrm:vmwgfx=disabled
    -Dlibdrm:etnaviv=disabled
    -Dlibdrm:exynos=disabled
    -Dlibdrm:omap=disabled
    -Dlibdrm:tegra=disabled
    -Dlibdrm:tests=false
    -Dlibdrm:install-test-programs=false
    -Dlibdrm:udev=false
    -Dlibdrm:cairo-tests=disabled
    -Dlibdrm:valgrind=disabled
    -Dlibdrm:man-pages=disabled
  )

  if [ -f "${bdir}/build.ninja" ] && [ "${MESA_RECONFIGURE:-0}" != "1" ]; then
    "${MESON}" configure "${bdir}" "${setup_args[@]:2}"
  else
    rm -rf "${bdir}"
    "${MESON}" setup "${bdir}" "${MESA_ROOT}" "${setup_args[@]}"
  fi

  ninja -C "${bdir}" src/freedreno/vulkan/libvulkan_freedreno.so

  local built="${bdir}/src/freedreno/vulkan/libvulkan_freedreno.so"
  cp "${built}" "${out_so}"
  "${NDK_BIN}/llvm-strip" --strip-unneeded "${out_so}"
  chmod 0644 "${out_so}"

  echo "==> 校验 ${out_so}"
  local hdr needed syms
  hdr="$("${NDK_BIN}/llvm-readelf" -h "${out_so}")"
  needed="$("${NDK_BIN}/llvm-readelf" -d "${out_so}" | grep -E "NEEDED|SONAME")"
  syms="$("${NDK_BIN}/llvm-nm" -D --defined-only "${out_so}")"
  echo "${hdr}" | grep -q "${expect_machine}" || { echo "架构校验失败: ${out_so}" >&2; exit 1; }
  echo "${needed}"
  if echo "${needed}" | grep -qE "libc\+\+_shared\.so|libhardware\.so|libdrm\.so"; then
    echo "错误: ${out_so} 包含不允许的运行依赖！" >&2
    exit 1
  fi
  echo "${syms}" | grep -qw "HMI" || { echo "错误: ${out_so} 未导出 HMI 符号！" >&2; exit 1; }
  ls -lh "${out_so}"
}

build_abi arm64 aarch64 armv8 \
  aarch64-linux-android35-clang aarch64-linux-android35-clang++ \
  "${GFX_OUT}/vulkan.adreno.so" "AArch64"
cp "${GFX_OUT}/vulkan.adreno.so" "${GFX_OUT}/lib64/vulkan.adreno.so"

build_abi arm32 arm armv7a \
  armv7a-linux-androideabi35-clang armv7a-linux-androideabi35-clang++ \
  "${GFX_OUT}/lib32/vulkan.adreno.so" "ARM"

echo "==> Mesa ${MESA_VER} Turnip 64/32 位驱动编译与校验完成"
