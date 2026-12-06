#!/system/bin/sh
logk() { echo "elish618_pfd: $*" > /dev/kmsg 2>/dev/null; }
case "$(uname -r)" in
  6.*) ;;
  *) exit 0 ;;
esac
mkdir -p /data/vendor/images /data/vendor/images/mtd_kv
chown 1000:1000 /data/vendor/images /data/vendor/images/mtd_kv 2>/dev/null || true
chmod 0770 /data/vendor/images /data/vendor/images/mtd_kv 2>/dev/null || true

# 清理旧版针对 screenshot_blur=1 的 MiuiSystemUI 覆盖缓存，直接运行原厂 AOT speed 编译的原生 MiuiSystemUI
rm -rf /data/adb/elish618_cache/MiuiSystemUI*.apk /data/adb/elish618_cache/sysui_oat_u /data/adb/elish618_cache/sysui_oat_w 2>/dev/null || true

mkdir -p /data/server_configurable_flags
if ! mount | grep -q " /data/server_configurable_flags "; then
  mount -t tmpfs -o mode=0775,uid=1000,gid=1000 tmpfs /data/server_configurable_flags 2>/dev/kmsg
fi
logk "mounted RAM tmpfs for server_configurable_flags (native MiuiSystemUI active)"
