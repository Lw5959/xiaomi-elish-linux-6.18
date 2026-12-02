#!/usr/bin/env bash
# 只读备份已获取 root 权限的小米平板 5 Pro (elish) 当前活动槽位启动分区及内核配置
set -euo pipefail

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
OUT_DIR="${2:-backups/${SERIAL}}"

mkdir -p "${OUT_DIR}"

SLOT="$(adb -s "${SERIAL}" shell getprop ro.boot.slot_suffix | tr -d '\r\n')"
if [[ -z "${SLOT}" ]]; then
  SLOT="_a"
fi

echo "设备: ${SERIAL}，当前槽位: ${SLOT}，备份目录: ${OUT_DIR}"

for PART in boot dtbo vendor_boot; do
  TARGET="${PART}${SLOT}"
  echo "正在备份 ${TARGET}..."
  adb -s "${SERIAL}" shell "su -c 'dd if=/dev/block/by-name/${TARGET} bs=4M 2>/dev/null'" > "${OUT_DIR}/${TARGET}.img"
done

adb -s "${SERIAL}" shell "su -c 'zcat /proc/config.gz'" > "${OUT_DIR}/running.config"
adb -s "${SERIAL}" shell "su -c 'cat /proc/cmdline'" > "${OUT_DIR}/cmdline.txt"

echo "正在校验 SHA-256..."
for PART in boot dtbo vendor_boot; do
  TARGET="${PART}${SLOT}"
  LOCAL_HASH="$(shasum -a 256 "${OUT_DIR}/${TARGET}.img" | awk '{print $1}')"
  DEV_HASH="$(adb -s "${SERIAL}" shell "su -c 'sha256sum /dev/block/by-name/${TARGET}'" | awk '{print $1}')"
  if [[ "${LOCAL_HASH}" != "${DEV_HASH}" ]]; then
    echo "错误: ${TARGET} 哈希不一致! local=${LOCAL_HASH} device=${DEV_HASH}" >&2
    exit 1
  fi
  echo "校验通过 ${TARGET}: ${LOCAL_HASH}"
done
