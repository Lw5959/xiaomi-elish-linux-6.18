#!/system/bin/sh
# Magisk service.d, elish OS4.0.6.0. The built-in USB bridge stays
# enumerated without the cover. Its interrupt is an edge, not a level.
PATH=/system/bin:/vendor/bin
export PATH
B=/data/adb/magisk/busybox
IRQ=/sys/bus/platform/devices/xiaomi-keyboard/irq_count
exec 9>>/data/adb/elish_pogo.lock || exit 1
"$B" flock -n 9 || exit 1
while [ "$(getprop sys.boot_completed)" != 1 ]; do sleep 3; done
[ "$(getprop ro.product.device)" = elish ] || exit 1
# Binder transaction IDs below were checked against this exact framework.
case "$(sha256sum /system/framework/framework.jar)" in
  bfe477943ca7c58ea151897b2498f705ec4e9470ae727b6aa7d18305d342f5b8' '*) ;;
  *) exit 1 ;;
esac
note() { log -t ElishPogo "$*"; }
find_keyboard() {
  for e in /sys/class/input/event*; do
    [ "$(cat "$e/device/name" 2>/dev/null)" = 'Xiaomi Pad Keyboard' ] || continue
    path=$(readlink -f "$e/device") || continue
    case "$path" in
      */a800000.usb/*/1-1:1.0/0003:3206:3FFC.*/input/input*)
        root=${path%/input/*}
        ev=/dev/input/${e##*/}
        [ -c "$ev" ] && return 0 ;;
    esac
  done
  return 1
}
set_keyboard() {
  [ "$(readlink -f "$e/device")" = "$path" ] || return 1
  id=$(dumpsys input | "$B" awk -v root="$root" '
    $1=="Device" {id=""}
    /^  Device [0-9]+: Xiaomi Pad (Mouse|Keyboard)$/ {id=$2;sub(/:$/,"",id)}
    $1=="SysfsRootPath:" && $2==root && id!="" {print id}
  ')
  case "$id" in ''|0|*[!0-9]*) return 1;; esac
  service call input "$1" i32 "$id" | grep -q 'Parcel(.*00000000' || return 1
  note "device=$id $2"
}
isolate_pointer() {
  count=0
  for p in /sys/class/input/event*/device; do
    case "$(readlink -f "$p")" in
      "$root"/input/input*|*/a800000.usb/*/1-1:1.1/0003:3206:3FFC.*/input/input*) ;;
      *) continue ;;
    esac
    case "$(cat "$p/name")" in
      'Xiaomi Pad Mouse'|'Xiaomi Pad')
        echo 1 > "$p/inhibited" || return 1
        [ "$(cat "$p/inhibited")" = 1 ] || return 1
        count=$((count+1)) ;;
    esac
  done
  [ "$count" = 2 ]
}
ime() {
  settings --user 0 put secure show_ime_with_hard_keyboard "$1"
}
trap 'ime 1' EXIT
trap 'exit 0' TERM INT HUP
while [ -r "$IRQ" ]; do
  ime 1
  if ! find_keyboard || ! isolate_pointer || ! set_keyboard 5 idle; then sleep 5; continue; fi
  # This USB HID sends MSC_SCAN then EV_KEY. Only a down event wakes it.
  # Do not retain key codes or keep reading once active.
  while :; do
    kind=$(getevent -q -c 2 "$ev" 2>/dev/null | "$B" awk '
      $1=="0001" && $3=="00000001" {down=1}
      END {if (NR) print down ? "down" : "other"}')
    case "$kind" in down) break;; '') sleep 2; continue 2;; esac
  done
  sf=$(pidof surfaceflinger)
  [ -n "$sf" ] || continue
  read -r before < "$IRQ" || exit 1
  set_keyboard 4 active || { sleep 2; continue; }
  ime 0
  while [ -c "$ev" ] && [ -d "/proc/$sf" ]; do
    sleep 1
    read -r now < "$IRQ" || exit 1
    [ "$now" = "$before" ] || break
  done
  sleep 0.2
done
