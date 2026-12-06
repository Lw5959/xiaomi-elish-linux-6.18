#!/system/bin/sh
case "$(uname -r)" in
  6.*) ;;
  *) exit 0 ;;
esac
export LD_PRELOAD=/vendor/lib64/hw/camera.qcom.so
exec /vendor/bin/hw/android.hardware.camera.provider@2.4-service_64
