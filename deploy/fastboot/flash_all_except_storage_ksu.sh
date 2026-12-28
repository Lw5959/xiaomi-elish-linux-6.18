#!/usr/bin/env bash
# 小米平板 5 Pro (elish) 线刷脚本：保留用户数据（KernelSU v3.3.2 版）
# 用法：./flash_all_except_storage_ksu.sh --keep-data [-s <serial>]
set -euo pipefail
BASE_DIR="$(cd "$(dirname "$0")" && pwd)"
exec env ELISH_KSU=1 "${BASE_DIR}/flash_all_except_storage.sh" "$@"
