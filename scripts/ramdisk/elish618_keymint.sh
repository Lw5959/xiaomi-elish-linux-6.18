#!/system/bin/sh
logk() { echo "elish618_km: $*" > /dev/kmsg 2>/dev/null; }

case "$(uname -r)" in
  6.*) ;;
  *) exit 0 ;;
esac

echo 0 > /sys/fs/selinux/enforce 2>/dev/null || true

i=0
while [ $i -lt 50 ]; do
  [ -e /dev/binderfs/binder ] && [ "$(getprop servicemanager.ready 2>/dev/null)" != "false" ] && break
  sleep 0.1
  i=$((i + 1))
done
sleep 0.3

logk "starting elish618_keymint (AIDL KeyMint V5 software HAL)"
exec /debug_ramdisk/elish618_keymint >/dev/kmsg 2>&1
