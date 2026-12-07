#!/usr/bin/env bash
# 在区分大小写的 Docker Linux 卷中编译小米平板 5 Pro (elish) 的 Linux 6.18.32 内核
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "$0")/.." && pwd)"
IMAGE_NAME="${IMAGE_NAME:-elish-kernel-builder:arm64}"
VOLUME_NAME="${VOLUME_NAME:-elish-6.18.32-work}"
JOBS="${JOBS:-$(sysctl -n hw.ncpu 2>/dev/null || nproc 2>/dev/null || echo 8)}"
KERNEL_VER="6.18.32"

mkdir -p "${ROOT_DIR}/dist" "${ROOT_DIR}/dist/dtbs" "${ROOT_DIR}/build"

if ! docker image inspect "${IMAGE_NAME}" >/dev/null 2>&1; then
  echo "==> 本地未找到构建容器镜像 ${IMAGE_NAME}，正在从 deploy/Dockerfile 构建..."
  docker build -t "${IMAGE_NAME}" "${ROOT_DIR}/deploy"
fi

if [ ! -d "${ROOT_DIR}/firmware/qcom" ] || [ ! -d "${ROOT_DIR}/firmware/novatek" ]; then
  echo "错误: 缺少 ${ROOT_DIR}/firmware/ 目录下的原机固件（Adreno / QCA6390 / NT36523），请先运行 ./scripts/extract-device-deps.sh 提取。" >&2
  exit 1
fi

docker run --rm \
  -v "${VOLUME_NAME}:/work" \
  -v "${ROOT_DIR}/build:/host-build" \
  -v "${ROOT_DIR}/config:/host-config:ro" \
  -v "${ROOT_DIR}/patches:/host-patches:ro" \
  -v "${ROOT_DIR}/firmware:/src/firmware:ro" \
  -v "${ROOT_DIR}/src/ashmem_elish:/src/ashmem_elish:ro" \
  -v "${ROOT_DIR}/dist:/host-dist" \
  "${IMAGE_NAME}" bash -c "
set -euo pipefail
SRC=/work/linux-${KERNEL_VER}
OUT=/work/out-${KERNEL_VER}
MOD_STAGE=/work/modules-stage
TARBALL=/host-build/linux-${KERNEL_VER}.tar.xz

mkdir -p \"\${OUT}\" \"\${MOD_STAGE}\"
if [ ! -d \"\${SRC}\" ]; then
  if [ ! -s \"\${TARBALL}\" ]; then
    echo '==> 正在从 kernel.org 下载 Linux ${KERNEL_VER} 源码包...'
    curl -fL \"https://cdn.kernel.org/pub/linux/kernel/v6.x/linux-${KERNEL_VER}.tar.xz\" -o \"\${TARBALL}\"
  fi
  echo '==> 正在解压 Linux ${KERNEL_VER} 到区分大小写的 Docker 卷...'
  tar -xf \"\${TARBALL}\" -C /work
fi
cd \"\${SRC}\"

echo '==> 检查并幂等应用 elish ${KERNEL_VER} 内核补丁...'
for pf in /host-patches/0001-*.patch /host-patches/0003-*.patch /host-patches/0004-*.patch /host-patches/0005-*.patch /host-patches/0006-*.patch /host-patches/0007-*.patch /host-patches/0008-*.patch /host-patches/0009-*.patch /host-patches/0010-*.patch /host-patches/0011-*.patch; do
  if [ -f \"\${pf}\" ]; then
    stamp=\".applied_\$(basename \"\${pf}\")\"
    if [ -f \"\${stamp}\" ] || patch -p1 -R --dry-run -s < \"\${pf}\" >/dev/null 2>&1; then
      touch \"\${stamp}\"
      echo \"  [已应用] \$(basename \"\${pf}\")\"
    else
      echo \"  [应用中] \$(basename \"\${pf}\")\"
      patch -p1 < \"\${pf}\"
      touch \"\${stamp}\"
    fi
  fi
done

echo '==> 生成基础 arm64 defconfig 并合并 elish 配置片段...'
make O=\"\${OUT}\" ARCH=arm64 defconfig
./scripts/kconfig/merge_config.sh -m -O \"\${OUT}\" \"\${OUT}/.config\" /host-config/elish-6.18.32-android.fragment
make O=\"\${OUT}\" ARCH=arm64 olddefconfig

echo '==> 校验关键配置项...'
grep -E '^(CONFIG_LOCALVERSION|CONFIG_ARM64_VA_BITS|CONFIG_QCOM_TZMEM_MODE_|CONFIG_QCOM_QSEECOM|CONFIG_DRM_MSM=|CONFIG_ANDROID_BINDER_IPC|CONFIG_LRU_GEN|CONFIG_DRM_PANEL_NOVATEK_NT36523|CONFIG_BACKLIGHT_KTZ8866|CONFIG_BATTERY_BQ27XXX_I2C|CONFIG_SCSI_UFS_QCOM|CONFIG_ATH11K_PCI|CONFIG_BT_HCIUART_QCA|CONFIG_ZRAM|CONFIG_EROFS_FS|CONFIG_F2FS_FS|CONFIG_DEFAULT_BBR|CONFIG_PSTORE_CONSOLE|CONFIG_MODULE_SIG|CONFIG_MODULE_SIG_FORCE|CONFIG_MODULE_SIG_SHA256)=' \"\${OUT}/.config\" | sort

if ! { grep -q '^CONFIG_MODULE_SIG=y$' \"\${OUT}/.config\" && grep -q '^CONFIG_MODULE_SIG_FORCE=y$' \"\${OUT}/.config\" &&
       grep -q '^CONFIG_MODULE_SIG_ALL=y$' \"\${OUT}/.config\" && grep -q '^CONFIG_MODULE_SIG_SHA256=y$' \"\${OUT}/.config\"; }; then
  echo '错误: 内核模块强制签名配置未生效。' >&2
  exit 1
fi

# 每次构建重新生成签名密钥，公钥证书随 Image 编译；构建退出时清理私钥。
wipe_signing_key() {
  shred -u \"\${OUT}/certs/signing_key.pem\" 2>/dev/null || rm -f \"\${OUT}/certs/signing_key.pem\"
}
trap wipe_signing_key EXIT
rm -f \"\${OUT}/certs/signing_key.pem\" \"\${OUT}/certs/signing_key.x509\" \"\${OUT}/certs/x509_certificate_list\"

echo '==> 开始编译 Image / Image.gz / elish DTB / modules (jobs=${JOBS})...'
make -j${JOBS} O=\"\${OUT}\" ARCH=arm64 Image Image.gz modules
make -j${JOBS} O=\"\${OUT}\" ARCH=arm64 DTC_FLAGS=\"-@\" qcom/sm8250-xiaomi-elish-boe.dtb qcom/sm8250-xiaomi-elish-csot.dtb

echo '==> 安装内核模块并打包...'
rm -rf \"\${MOD_STAGE}\"/*
make O=\"\${OUT}\" ARCH=arm64 INSTALL_MOD_PATH=\"\${MOD_STAGE}\" INSTALL_MOD_STRIP=1 modules_install

KREL=\$(make -s O=\"\${OUT}\" ARCH=arm64 kernelrelease)
echo \"KERNELRELEASE=\${KREL}\"

echo '==> 编译 Android /dev/ashmem 兼容模块 (ashmem_linux.ko)...'
rm -rf /work/ashmem-build && mkdir -p /work/ashmem-build
cp /src/ashmem_elish/Makefile /src/ashmem_elish/ashmem_linux.c /work/ashmem-build/
make -j${JOBS} -C \"\${SRC}\" O=\"\${OUT}\" ARCH=arm64 M=/work/ashmem-build modules
\${CROSS_COMPILE:-aarch64-linux-gnu-}strip --strip-debug /work/ashmem-build/ashmem_linux.ko 2>/dev/null || llvm-strip --strip-debug /work/ashmem-build/ashmem_linux.ko
# 外部模块必须在 strip 完成后签名，使用本次 Image 对应的密钥。
\"\${OUT}/scripts/sign-file\" sha256 \"\${OUT}/certs/signing_key.pem\" \"\${OUT}/certs/signing_key.x509\" /work/ashmem-build/ashmem_linux.ko
wipe_signing_key
trap - EXIT

echo '==> 校验待交付模块的签名尾标...'
staged_modules=(
  \"\${MOD_STAGE}/lib/modules/\${KREL}/kernel/drivers/input/touchscreen/nt36523/nt36523_ts.ko\"
  \"\${MOD_STAGE}/lib/modules/\${KREL}/kernel/drivers/media/v4l2-core/v4l2-mem2mem.ko\"
  \"\${MOD_STAGE}/lib/modules/\${KREL}/kernel/drivers/media/common/videobuf2/videobuf2-dma-contig.ko\"
  \"\${MOD_STAGE}/lib/modules/\${KREL}/kernel/drivers/media/platform/qcom/venus/venus-core.ko\"
  \"\${MOD_STAGE}/lib/modules/\${KREL}/kernel/drivers/media/platform/qcom/venus/venus-dec.ko\"
  \"\${MOD_STAGE}/lib/modules/\${KREL}/kernel/drivers/media/platform/qcom/venus/venus-enc.ko\"
  /work/ashmem-build/ashmem_linux.ko
)
for module in \"\${staged_modules[@]}\"; do
  if [ ! -f \"\${module}\" ] || ! tail -c 28 \"\${module}\" | cmp -s - <(printf '%s\n' '~Module signature appended~'); then
    echo \"错误: 模块缺失或没有签名尾标: \${module}\" >&2
    exit 1
  fi
done

cp \"\${OUT}/arch/arm64/boot/Image\" /host-dist/Image
cp \"\${OUT}/arch/arm64/boot/Image.gz\" /host-dist/Image.gz
# 保留已有 ABL 适配版 DTB，普通 DTB 重新构建后须通过 patch-elish-dtb-for-abl.py 生成适配版。
cp \"\${OUT}/arch/arm64/boot/dts/qcom/sm8250-xiaomi-elish-boe.dtb\" /host-dist/dtbs/
cp \"\${OUT}/arch/arm64/boot/dts/qcom/sm8250-xiaomi-elish-csot.dtb\" /host-dist/dtbs/
cp \"\${OUT}/.config\" /host-dist/config-6.18.32-elish
for module in \"\${staged_modules[@]}\"; do
  cp \"\${module}\" /host-dist/
done
cat \"\${OUT}/arch/arm64/boot/Image.gz\" \"\${OUT}/arch/arm64/boot/dts/qcom/sm8250-xiaomi-elish-csot.dtb\" > /host-dist/Image.gz-dtb-csot
cat \"\${OUT}/arch/arm64/boot/Image.gz\" \"\${OUT}/arch/arm64/boot/dts/qcom/sm8250-xiaomi-elish-boe.dtb\" > /host-dist/Image.gz-dtb-boe
tar -C \"\${MOD_STAGE}\" -czf /host-dist/modules-\${KREL}.tar.gz lib/modules
echo \"\${KREL}\" > /host-dist/kernelrelease.txt
echo '==> 内核编译完成!'
"
