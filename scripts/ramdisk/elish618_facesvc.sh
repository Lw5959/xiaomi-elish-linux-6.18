#!/system/bin/sh
# 由 init 在开机完成后启动。依赖仅对本进程生效。
w=0
while [ ! -f /dev/elish618_ov/face/.ready ] && [ "$w" -lt 100 ]; do
  sleep 0.1
  w=$((w + 1))
done
export CLASSPATH=/dev/elish618_ov/face/elish618_facesvc.jar
export LD_LIBRARY_PATH=/dev/elish618_ov/face
exec /system/bin/app_process64 /system/bin --nice-name=elish618_facesvc com.elish618.facesvc.ElishFaceService
