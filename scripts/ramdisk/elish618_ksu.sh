#!/system/bin/sh
# KernelSU 版 (boot_ksu.img) 隔离脚本：
# 复用 magiskinit 的 overlay.d 释放全部主线 HAL 与 init.elish618.rc，
# 在 on post-fs（早于 post-fs-data）将 /debug_ramdisk/resetprop 独立保留后屏蔽 magisk/su，
# 彻底避免 magiskd 启动并与 KernelSU (ksud) 争抢 /data/adb/modules 或 su 入口。

logk() { echo "elish618_ksu: $*" > /dev/kmsg 2>/dev/null; }

# 保留独立 resetprop 可执行副本，并通过同名软链维持 multi-call argv[0]=resetprop。
if [ ! -x /debug_ramdisk/.elish_rp ] && [ -x /debug_ramdisk/magisk ]; then
  if cp -L /debug_ramdisk/magisk /debug_ramdisk/.elish_rp 2>/dev/null; then
    chmod 0755 /debug_ramdisk/.elish_rp 2>/dev/null || true
    ln -sf .elish_rp /debug_ramdisk/resetprop 2>/dev/null || true
  fi
fi

# 停止可能已拉起的 magiskd，不调用 `magisk --stop` 以免误卸载主线 HAL bind-mount。
magisk_pids=$(pidof magiskd 2>/dev/null)
if [ -n "$magisk_pids" ]; then
  for pid in $magisk_pids; do
    kill -TERM "$pid" 2>/dev/null || true
  done
  sleep 0.1
  for pid in $(pidof magiskd 2>/dev/null); do
    kill -KILL "$pid" 2>/dev/null || true
  done
fi

# 用零退出占位脚本替换 /debug_ramdisk/magisk，使 magiskinit 注入的 post-fs-data /
# boot-complete 钩子静默空转，不启动守护进程也不挂载模块目录。
rm -f \
  /debug_ramdisk/su \
  /debug_ramdisk/magisk \
  /debug_ramdisk/magisk32 \
  /debug_ramdisk/magisk64 \
  /debug_ramdisk/magiskpolicy \
  /debug_ramdisk/supolicy \
  /debug_ramdisk/magisk.xz \
  /debug_ramdisk/init-ld.xz 2>/dev/null || true

printf '#!/system/bin/sh\nexit 0\n' > /debug_ramdisk/magisk 2>/dev/null || true
chmod 0755 /debug_ramdisk/magisk 2>/dev/null || true

if [ -d /debug_ramdisk/.magisk ]; then
  umount -l /debug_ramdisk/.magisk/pts 2>/dev/null || true
  umount -l /debug_ramdisk/.magisk/worker 2>/dev/null || true
  rm -rf /debug_ramdisk/.magisk 2>/dev/null || true
fi

logk "isolated magiskd/su for KernelSU (resetprop=$(readlink /debug_ramdisk/resetprop 2>/dev/null || echo missing), magiskd=$(pidof magiskd 2>/dev/null || echo none))"
exit 0
