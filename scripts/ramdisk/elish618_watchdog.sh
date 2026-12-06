#!/system/bin/sh
logk() { echo "elish618_wdog: $*" > /dev/kmsg 2>/dev/null; }

case "$(uname -r)" in
  6.*) ;;
  *) exit 0 ;;
esac

trigger_fastboot() {
  logk "CRITICAL: $1 -> forcing reboot to bootloader!"
  sync
  /system/bin/reboot bootloader 2>/dev/null || setprop sys.powerctl reboot,bootloader 2>/dev/null || true
  sleep 3
  echo 1 > /proc/sys/kernel/sysrq 2>/dev/null || true
  echo b > /proc/sysrq-trigger 2>/dev/null || true
}

is_usb_configured() {
  for st in /sys/class/udc/*/state; do
    if [ -f "$st" ] && [ "$(cat "$st" 2>/dev/null)" = "configured" ]; then
      return 0
    fi
  done
  return 1
}

exit_if_boot_completed() {
  if [ "$(getprop sys.boot_completed 2>/dev/null)" = "1" ]; then
    if [ ! -s /system_ext/priv-app/MiuiSystemUI/oat/arm64/MiuiSystemUI.odex ]; then
      logk "compiling com.android.systemui (-m speed) into persistent oat overlay"
      /system/bin/cmd package compile -m speed com.android.systemui >/dev/null 2>&1 &
    fi
    logk "sys.boot_completed=1 confirmed; exiting boot-only USB failsafe watchdog so unplugged tablet use never reboots"
    exit 0
  fi
}

logk "started unattended USB failsafe watchdog"
waited=0
while [ $waited -lt 90 ]; do
  # 系统已经启动时，无论 USB 是否连接都结束看门狗。
  exit_if_boot_completed
  if is_usb_configured; then
    logk "USB configured confirmed at +${waited}s"
    break
  fi
  sleep 2
  waited=$((waited + 2))
done

exit_if_boot_completed
if ! is_usb_configured && [ ! -f /dev/elish618_wdog_pause ]; then
  trigger_fastboot "USB never reached configured state within 90s"
  exit 0
fi

lost=0
while true; do
  sleep 3
  exit_if_boot_completed
  if [ -f /dev/elish618_wdog_pause ]; then
    lost=0
    continue
  fi
  if is_usb_configured; then
    lost=0
  else
    lost=$((lost + 3))
    if [ $lost -ge 60 ]; then
      trigger_fastboot "USB stayed unconfigured for ${lost}s before boot completed"
      exit 0
    fi
  fi
done
