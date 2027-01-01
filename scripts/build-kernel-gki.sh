#!/usr/bin/env bash
# 基于 Google ACK android17-6.18 (6.18.32) + Clang 22 构建小米平板 5 Pro (elish) GKI 内核
# 严格保持 GKI KMI ABI（struct module=1664, task_struct.pid=1816, KCFI/SCS/BTF/242 符号），
# 使官方 KernelSU Manager 内置的 android17-6.18_kernelsu.ko 免改代码直接修补加载。
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "$0")/.." && pwd)"
IMAGE_NAME="${IMAGE_NAME:-elish-gki-builder:arm64}"
VOLUME_NAME="${VOLUME_NAME:-elish-ack-android17-6.18}"
JOBS="${JOBS:-$(sysctl -n hw.ncpu 2>/dev/null || nproc 2>/dev/null || echo 8)}"
DIST_DIR="${ELISH_GKI_DIST_DIR:-${ROOT_DIR}/build/gki-android17-dist}"
KSU_OFFICIAL_KO="${KSU_OFFICIAL_KO:-}"
GATE_ONLY="${GATE_ONLY:-0}"

SIGNING_ARGS=()
if [ -n "${ELISH_MODULE_SIGNING_KEY:-}" ]; then
  KEY_PATH="$(cd "$(dirname "${ELISH_MODULE_SIGNING_KEY}")" && pwd -P)/$(basename "${ELISH_MODULE_SIGNING_KEY}")"
  SIGNING_ARGS=(--mount "type=bind,src=${KEY_PATH},dst=/run/elish-module-signing.pem,readonly"
                --env ELISH_SIGNING_KEY=/run/elish-module-signing.pem)
fi

KSU_KO_ARGS=()
if [ -n "${KSU_OFFICIAL_KO}" ] && [ -f "${KSU_OFFICIAL_KO}" ]; then
  KO_ABS="$(cd "$(dirname "${KSU_OFFICIAL_KO}")" && pwd -P)/$(basename "${KSU_OFFICIAL_KO}")"
  KSU_KO_ARGS=(--mount "type=bind,src=${KO_ABS},dst=/run/official_kernelsu.ko,readonly")
fi

mkdir -p "${DIST_DIR}/dtbs"

docker run --rm \
  ${SIGNING_ARGS[@]+"${SIGNING_ARGS[@]}"} \
  ${KSU_KO_ARGS[@]+"${KSU_KO_ARGS[@]}"} \
  -e GATE_ONLY="${GATE_ONLY}" \
  -e JOBS="${JOBS}" \
  -v "${VOLUME_NAME}:/work" \
  -v "${ROOT_DIR}/config:/host-config:ro" \
  -v "${ROOT_DIR}/src/kernel:/elish-kernel:ro" \
  -v "${ROOT_DIR}/patches:/host-patches:ro" \
  -v "${ROOT_DIR}/firmware:/src/firmware:ro" \
  -v "${ROOT_DIR}/src/ashmem_elish:/src/ashmem_elish:ro" \
  -v "${ROOT_DIR}/src/dual_fuel_gauge:/src/dual_fuel_gauge:ro" \
  -v "${ROOT_DIR}/src/qtee:/src/qtee:ro" \
  -v "${DIST_DIR}:/host-dist" \
  "${IMAGE_NAME}" bash -c '
set -euo pipefail
export KBUILD_BUILD_VERSION=release KBUILD_BUILD_USER=elish KBUILD_BUILD_HOST=release
MAKE_COMMON=(ARCH=arm64 LLVM=1 LLVM_IAS=1)

if [ "${GATE_ONLY}" = "1" ]; then
  SRC=/work/ack-src
  OUT=/work/out-gki-stock-gate
  mkdir -p "${OUT}"
  cd "${SRC}"
  echo "==> [GATE_ONLY] 生成纯净 ACK gki_defconfig 并编译 vmlinux 校验官方 KSU ABI..."
  make "${MAKE_COMMON[@]}" O="${OUT}" gki_defconfig
  ./scripts/config --file "${OUT}/.config" --set-str LOCALVERSION "-android17-6-elish" --disable LOCALVERSION_AUTO
  make "${MAKE_COMMON[@]}" O="${OUT}" olddefconfig
  make -j"${JOBS}" "${MAKE_COMMON[@]}" O="${OUT}" vmlinux
else
  SRC=/work/ack-elish
  OUT=/work/out-gki-elish
  MOD_STAGE=/work/modules-stage-gki
  mkdir -p "${OUT}" "${MOD_STAGE}"
  if [ ! -d "${SRC}" ]; then
    echo "==> 从干净 ACK 镜像树复制到 ${SRC}..."
    cp -a /work/ack-src "${SRC}"
  fi
  cd "${SRC}"

  echo "==> 幂等应用 elish 内核补丁与 ACK GKI 专属补丁到 android17-6.18..."
  for pf in /host-patches/0001-*.patch /host-patches/000[4-9]-*.patch /host-patches/001[01689]-*.patch /host-patches/00[2-7][0-9]-*.patch /host-patches/gki/*.patch; do
    if [ -f "${pf}" ]; then
      base=$(basename "${pf}")
      stamp=".applied_${base}"
      if [ -f "${stamp}" ] || patch -p1 -R --force --dry-run -s < "${pf}" >/dev/null 2>&1; then
        touch "${stamp}"
        echo "  [已应用] ${base}"
      else
        echo "  [应用中] ${base}"
        patch -p1 < "${pf}"
        touch "${stamp}"
      fi
    fi
  done

  cp -a /elish-kernel/. ./

  echo "==> 合并 gki_defconfig + elish-android17-6.18-gki.fragment..."
  make "${MAKE_COMMON[@]}" O="${OUT}" gki_defconfig
  ./scripts/kconfig/merge_config.sh -m -O "${OUT}" "${OUT}/.config" /host-config/elish-android17-6.18-gki.fragment
  ./scripts/config --file "${OUT}/.config" --set-str MODULE_SIG_KEY "${ELISH_SIGNING_KEY:-certs/signing_key.pem}"
  make "${MAKE_COMMON[@]}" O="${OUT}" olddefconfig

  SIGNING_KEY="${ELISH_SIGNING_KEY:-${OUT}/certs/signing_key.pem}"
  rm -f "${OUT}/certs/signing_key.x509" "${OUT}/certs/x509_certificate_list"

  BUILTIN_FIRMWARE=$(sed -n "s/^CONFIG_EXTRA_FIRMWARE=\"\(.*\)\"$/\1/p" "${OUT}/.config")
  for fw in ${BUILTIN_FIRMWARE}; do
    rm -f "${OUT}/drivers/base/firmware_loader/builtin/${fw}.gen.o"
  done

  echo "==> 编译 GKI Image / Image.gz / modules / elish DTBs (jobs=${JOBS})..."
  make -j"${JOBS}" "${MAKE_COMMON[@]}" O="${OUT}" Image Image.gz modules
  make -j"${JOBS}" "${MAKE_COMMON[@]}" O="${OUT}" \
    DTC_FLAGS_sm8250-xiaomi-elish-boe=-@ DTC_FLAGS_sm8250-xiaomi-elish-csot=-@ \
    qcom/sm8250-xiaomi-elish-boe.dtb qcom/sm8250-xiaomi-elish-csot.dtb
fi

echo "==> [ABI GATE] 校验 vmlinux 结构体布局、KCFI 哈希与官方 KSU 242 个符号..."
MOD_SZ=$(pahole -C module "${OUT}/vmlinux" | awk "/\/\* size:/ && !done {gsub(/,/, \"\", \$3); print \$3; done=1}")
PID_OFF=$(pahole -C task_struct "${OUT}/vmlinux" | awk "/pid_t[[:space:]]+pid;/ && !done {for(i=1;i<=NF;i++) if(\$i==\"/*\") {print \$(i+1); done=1}}")
KCFI_HITS=$(llvm-objdump -d --disassemble-symbols=do_one_initcall "${OUT}/vmlinux" | awk "/mov.*#0x3035|movk.*#0x6fbb/ {c++} END {print c+0}")
echo "  sizeof(struct module)        = ${MOD_SZ} (expected 1664)"
echo "  offsetof(task_struct, pid)   = ${PID_OFF} (expected 1816)"
echo "  KCFI 0x6fbb3035 hits         = ${KCFI_HITS} (expected >=2)"
if [ "${MOD_SZ}" != "1664" ] || [ "${PID_OFF}" != "1816" ] || [ "${KCFI_HITS}" -lt 2 ]; then
  echo "错误: GKI KMI 结构体布局或 KCFI 哈希漂移！中止交付。" >&2
  exit 1
fi

if [ -f /run/official_kernelsu.ko ]; then
  awk "{print \$3}" "${OUT}/System.map" | sed -E "s/\\..*$//" | sort -u > /tmp/vmlinux_syms.txt
  llvm-nm -u /run/official_kernelsu.ko | awk "{print \$NF}" | sort -u > /tmp/ksu_undef.txt
  MISSING=$(comm -23 /tmp/ksu_undef.txt /tmp/vmlinux_syms.txt || true)
  TOTAL=$(wc -l < /tmp/ksu_undef.txt)
  if [ -n "${MISSING}" ]; then
    echo "错误: 官方 android17-6.18_kernelsu.ko 缺失符号:" >&2
    echo "${MISSING}" >&2
    exit 1
  fi
  echo "  official KSU undef symbols   = ${TOTAL}/${TOTAL} MATCHED"
fi

if [ "${GATE_ONLY}" = "1" ]; then
  echo "==> [GATE_ONLY] 纯净 GKI ABI 门禁通过!"
  exit 0
fi

echo "==> 安装内核模块并编译外部模块..."
rm -rf "${MOD_STAGE}"/*
make "${MAKE_COMMON[@]}" O="${OUT}" INSTALL_MOD_PATH="${MOD_STAGE}" INSTALL_MOD_STRIP=1 modules_install
KREL=$(make -s "${MAKE_COMMON[@]}" O="${OUT}" kernelrelease)
echo "KERNELRELEASE=${KREL}"

build_external_module() {
  local dir=/work/$1-gki-build
  local module=$dir/$2.ko
  rm -rf "$dir"
  mkdir -p "$dir"
  cp /src/$1/Makefile /src/$1/$2.c "$dir/"
  make -j"${JOBS}" -C "${SRC}" O="${OUT}" "${MAKE_COMMON[@]}" M="$dir" KCFLAGS=-Werror modules
  llvm-strip --strip-debug "$module"
  "${OUT}/scripts/sign-file" sha256 "${SIGNING_KEY}" "${OUT}/certs/signing_key.x509" "$module"
}
build_external_module ashmem_elish ashmem_linux
build_external_module dual_fuel_gauge elish_dual_fg
LLVM=1 LLVM_IAS=1 bash /src/qtee/build.sh "${SRC}" "${OUT}" "${SIGNING_KEY}" /work

# 编译原厂认证链外部模块 elish_qseecom.ko 与 elish_fpc.ko（含 elish-fpc.dtbo）
for qmod in qseecom fpc; do
  qdir="/work/elish_${qmod}-gki-build"
  rm -rf "$qdir"
  cp -R "/src/qtee/${qmod}" "$qdir"
  if [ "$qmod" = "fpc" ]; then
    dtc -I dts -O dtb -o "$qdir/elish-fpc.dtbo" "$qdir/elish-fpc.dtso"
  fi
  make -j"${JOBS}" -C "${SRC}" O="${OUT}" "${MAKE_COMMON[@]}" M="$qdir" KCFLAGS=-Werror modules
  llvm-strip --strip-debug "$qdir/elish_${qmod}.ko"
  "${OUT}/scripts/sign-file" sha256 "${SIGNING_KEY}" "${OUT}/certs/signing_key.x509" "$qdir/elish_${qmod}.ko"
done

cp "${OUT}/arch/arm64/boot/Image" /host-dist/Image
cp "${OUT}/arch/arm64/boot/Image.gz" /host-dist/Image.gz
cp "${OUT}/arch/arm64/boot/dts/qcom/sm8250-xiaomi-elish-boe.dtb" /host-dist/dtbs/
cp "${OUT}/arch/arm64/boot/dts/qcom/sm8250-xiaomi-elish-csot.dtb" /host-dist/dtbs/
cp "${OUT}/.config" /host-dist/config-android17-6.18-gki
for m in \
  "${MOD_STAGE}/lib/modules/${KREL}/kernel/drivers/input/touchscreen/nt36523/nt36523_ts.ko" \
  "${MOD_STAGE}/lib/modules/${KREL}/kernel/drivers/media/platform/qcom/venus/venus-core.ko" \
  "${MOD_STAGE}/lib/modules/${KREL}/kernel/drivers/media/platform/qcom/venus/venus-dec.ko" \
  "${MOD_STAGE}/lib/modules/${KREL}/kernel/drivers/media/platform/qcom/venus/venus-enc.ko" \
  "${MOD_STAGE}/lib/modules/${KREL}/kernel/drivers/media/platform/qcom/camss/qcom-camss-icp.ko" \
  "${MOD_STAGE}/lib/modules/${KREL}/kernel/drivers/media/platform/qcom/camss/qcom-camss-bps.ko" \
  "${MOD_STAGE}/lib/modules/${KREL}/kernel/drivers/media/platform/qcom/camss/qcom-camss-ipe.ko" \
  /work/ashmem_elish-gki-build/ashmem_linux.ko \
  /work/dual_fuel_gauge-gki-build/elish_dual_fg.ko \
  /work/elish_qseecom-gki-build/elish_qseecom.ko \
  /work/elish_fpc-gki-build/elish_fpc.ko \
  /work/qcomtee.ko; do
  [ -f "$m" ] && cp "$m" /host-dist/
done
for opt_m in \
  "${MOD_STAGE}/lib/modules/${KREL}/kernel/drivers/media/v4l2-core/v4l2-mem2mem.ko" \
  "${MOD_STAGE}/lib/modules/${KREL}/kernel/drivers/media/common/videobuf2/videobuf2-dma-contig.ko"; do
  [ -f "$opt_m" ] && cp "$opt_m" /host-dist/ || true
done
echo "${KREL}" > /host-dist/kernelrelease.txt
echo "==> GKI 内核构建与 ABI 门禁全部通过!"
'
