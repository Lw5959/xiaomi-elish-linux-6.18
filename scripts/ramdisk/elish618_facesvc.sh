#!/system/bin/sh
case "$(uname -r)" in
  6.*) ;;
  *) exit 0 ;;
esac

w=0
while [ $w -lt 120 ]; do
  if [ "$(getprop sys.boot_completed 2>/dev/null)" = "1" ] && [ -s /data/system/environ/classpath ]; then
    break
  fi
  sleep 0.5
  w=$((w + 1))
done

if [ -s /data/system/environ/classpath ]; then
  eval "$(sed -nE 's/^[[:space:]]*export[[:space:]]+([^[:space:]]+)[[:space:]]+(.*)$/export \1="\2"/p' /data/system/environ/classpath)" 2>/dev/null || true
fi
export CLASSPATH=/dev/elish618_ov/elish618_facesvc.jar
exec /system/bin/app_process64 /system/bin --nice-name=elish618_facesvc com.elish618.facesvc.ElishFaceService
