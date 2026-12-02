#!/usr/bin/env bash
# 一键恢复小米平板 5 Pro (elish) 原厂 4.19 澎湃 OS 4 分区备份
# 用法：
#   ./scripts/restore-stock.sh              # 逐字节恢复原厂备份分区
#   ./scripts/restore-stock.sh --early-adb  # 恢复原厂 4.19 正常模式并附带锁屏早期 USB ADB
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "$0")/.." && pwd)"

resolve_fastboot_serial() {
  if [[ -n "${ANDROID_SERIAL:-}" ]]; then
    echo "${ANDROID_SERIAL}"
    return 0
  fi
  local fb_devs
  fb_devs="$(fastboot devices | awk 'NF>=2 {print $1}')"
  local count
  count="$(printf '%s\n' "${fb_devs}" | sed '/^$/d' | wc -l | tr -d ' ')"
  if [[ "${count}" -eq 1 ]]; then
    printf '%s\n' "${fb_devs}" | head -n 1
    return 0
  fi
  echo "错误: 检测到 ${count} 台 Fastboot 设备，请通过 ANDROID_SERIAL=<序列号> 显式指定目标平板。" >&2
  exit 1
}

SERIAL="$(resolve_fastboot_serial)"
BACKUP_DIR="${ROOT_DIR}/backups/${SERIAL}"
BOOT_TARGET="${BACKUP_DIR}/boot_a.img"

for f in boot_a.img vendor_boot_a.img dtbo_a.img; do
  if [ ! -s "${BACKUP_DIR}/${f}" ]; then
    echo "错误: 缺少备份文件 ${BACKUP_DIR}/${f}" >&2
    exit 1
  fi
done

if [ "${1:-}" = "--early-adb" ]; then
  BOOT_419_ADB="${ROOT_DIR}/dist/boot-4.19-stock-early-adb.img"
  if [ ! -s "${BOOT_419_ADB}" ]; then
    python3 "${ROOT_DIR}/scripts/pack-early-adb-boot.py" \
      --base "${BACKUP_DIR}/boot_a.img" \
      --stock-419-adb-only \
      --out "${BOOT_419_ADB}"
  fi
  BOOT_TARGET="${BOOT_419_ADB}"
  echo "==> 已启用 --early-adb：使用带锁屏持久 USB ADB 的原厂 4.19 镜像 ${BOOT_TARGET}"
fi

echo "==> 正在向设备 ${SERIAL} 复位槽位 a 并恢复 4.19 启动分区..."
fastboot -s "${SERIAL}" set_active a
fastboot -s "${SERIAL}" flash boot_a "${BOOT_TARGET}"
fastboot -s "${SERIAL}" flash vendor_boot_a "${BACKUP_DIR}/vendor_boot_a.img"
fastboot -s "${SERIAL}" flash dtbo_a "${BACKUP_DIR}/dtbo_a.img"
fastboot -s "${SERIAL}" reboot
echo "==> 已恢复 4.19 分区并触发重启。"
