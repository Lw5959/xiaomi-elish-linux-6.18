#!/system/bin/sh
# 在原厂 4.19 正常模式（含锁屏未解锁状态）下保持 USB ConfigFS ADB 常驻在线
case "$(uname -r)" in
  4.19.*) ;;
  *) exit 0 ;;
esac

i=0
while [ $i -lt 10 ]; do
  [ -f /data/misc/adb/adb_keys ] && break
  sleep 1
  i=$((i + 1))
done

/debug_ramdisk/resetprop ro.adb.secure 0 2>/dev/null || true
/debug_ramdisk/resetprop ro.debuggable 1 2>/dev/null || true
/debug_ramdisk/resetprop service.adb.root 1 2>/dev/null || true
/debug_ramdisk/resetprop persist.sys.usb.config adb 2>/dev/null || true
/debug_ramdisk/resetprop sys.usb.config adb 2>/dev/null || true
/debug_ramdisk/resetprop sys.usb.state adb 2>/dev/null || true
setprop ctl.stop adbd 2>/dev/null || true

mkdir -p /config /dev/usb-ffs /dev/usb-ffs/adb
mount -t configfs none /config 2>/dev/null || true
G=/config/usb_gadget/g1

bind_419_adb() {
  mkdir -p "$G/strings/0x409" "$G/configs/b.1/strings/0x409" "$G/functions/ffs.adb" 2>/dev/null || true
  echo 0x18d1 > "$G/idVendor" 2>/dev/null || true
  echo 0x4ee7 > "$G/idProduct" 2>/dev/null || true
  echo 0x0200 > "$G/bcdUSB" 2>/dev/null || true
  dev_serial=$(sed -n 's/.*androidboot\.serialno=\([^ ]*\).*/\1/p' /proc/cmdline 2>/dev/null | head -n 1)
  [ -z "$dev_serial" ] && dev_serial=$(getprop ro.boot.serialno 2>/dev/null)
  [ -z "$dev_serial" ] && dev_serial="elish-618"
  echo "$dev_serial" > "$G/strings/0x409/serialnumber" 2>/dev/null || true
  echo "Xiaomi" > "$G/strings/0x409/manufacturer" 2>/dev/null || true
  echo "Pad5Pro-4.19-ADB" > "$G/strings/0x409/product" 2>/dev/null || true
  echo "adb" > "$G/configs/b.1/strings/0x409/configuration" 2>/dev/null || true
  echo "" > "$G/UDC" 2>/dev/null || true
  for entry in "$G/configs/b.1/"*; do
    [ -L "$entry" ] && rm -f "$entry" 2>/dev/null || true
  done
  ln -s "$G/functions/ffs.adb" "$G/configs/b.1/f1" 2>/dev/null || true
}

bind_419_adb
mount -t functionfs adb /dev/usb-ffs/adb -o uid=2000,gid=2000 2>/dev/null || true
unset LD_LIBRARY_PATH
/debug_ramdisk/adbd_elish --root_seclabel=u:r:magisk:s0 >/dev/kmsg 2>&1 &
ADBD_PID=$!

UDC=$(ls /sys/class/udc 2>/dev/null | head -n 1)
i=0
while [ $i -lt 50 ]; do
  if [ -e /dev/usb-ffs/adb/ep1 ] && [ -n "$UDC" ]; then
    echo "$UDC" > "$G/UDC" 2>/dev/null || true
    [ "$(cat "$G/UDC" 2>/dev/null)" = "$UDC" ] && break
  fi
  sleep 0.1
  i=$((i + 1))
done

while true; do
  sleep 2
  setprop ctl.stop adbd 2>/dev/null || true
  if ! kill -0 "$ADBD_PID" 2>/dev/null; then
    unset LD_LIBRARY_PATH
    /debug_ramdisk/adbd_elish --root_seclabel=u:r:magisk:s0 >/dev/kmsg 2>&1 &
    ADBD_PID=$!
    sleep 0.3
  fi
  cur=$(cat "$G/UDC" 2>/dev/null)
  if [ -z "$cur" ] || [ "$cur" = "none" ]; then
    bind_419_adb
    [ -n "$UDC" ] && [ -e /dev/usb-ffs/adb/ep1 ] && echo "$UDC" > "$G/UDC" 2>/dev/null || true
  fi
done
