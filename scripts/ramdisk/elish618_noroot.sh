#!/system/bin/sh
# 无 Root 版 (boot_noroot.img) 收尾脚本：
# 为不修改原厂 /system 与 /vendor，开机早期仍借用 magiskinit/resetprop 释放 overlay.d 并写入只读属性；
# 待系统启动完成 (sys.boot_completed=1) 后停止 magiskd 并移除 su/magisk 入口，保留主线 HAL 与 bind-mount。

logk() { echo "elish618_noroot: $*" > /dev/kmsg 2>/dev/null; }

# 避免误用 `magisk --stop`，以免卸载 elish618_early.sh 建立的 VINTF/HAL bind-mount。
for pid in $(pidof magiskd 2>/dev/null); do
  kill -TERM "$pid" 2>/dev/null || true
done
sleep 0.2
for pid in $(pidof magiskd 2>/dev/null); do
  kill -KILL "$pid" 2>/dev/null || true
done

rm -f \
  /debug_ramdisk/su \
  /debug_ramdisk/magisk \
  /debug_ramdisk/magisk32 \
  /debug_ramdisk/magisk64 \
  /debug_ramdisk/magiskinit \
  /debug_ramdisk/magiskpolicy \
  /debug_ramdisk/supolicy \
  /debug_ramdisk/resetprop \
  /debug_ramdisk/magisk.xz \
  /debug_ramdisk/init-ld.xz 2>/dev/null || true

if [ -d /debug_ramdisk/.magisk ]; then
  umount -l /debug_ramdisk/.magisk/pts 2>/dev/null || true
  umount -l /debug_ramdisk/.magisk/worker 2>/dev/null || true
  rm -rf /debug_ramdisk/.magisk 2>/dev/null || true
fi

logk "disabled Magisk daemon and removed su/magisk binaries (magiskd=$(pidof magiskd 2>/dev/null || echo none))"
exit 0
