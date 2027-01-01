#!/usr/bin/env bash
# 从 elish 真机（KernelSU root）拉取 SM8250 闭源用户态/固件资产，供离线逆向。
# 用法: scripts/extract-vendor-assets.sh [serial] [outdir]
# 输出保持真机绝对路径结构: <outdir>/vendor/... <outdir>/odm/...
set -euo pipefail

DEV="${1:-e7b9a941}"
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
OUT="${2:-$ROOT/reversed/sm8250-elish/vendor-root}"
mkdir -p "$OUT"

# tar 流式拉取：一次往返拉一组路径，避免 adb pull 逐文件握手
pull() {
  local paths=("$@")
  echo "[pull] ${paths[*]}"
  adb -s "$DEV" exec-out "su -c 'tar -cf - -C / ${paths[*]}'" | tar -xf - -C "$OUT"
}

# 1. 相机 / Spectra 480 ISP（IFE/IPE/BPS 由 CamX 经 V4L2 驱；ICP 固件是 HFI 对端）
pull vendor/firmware/CAMERA_ICP.elf
pull vendor/lib64/camera
pull vendor/etc/camera
pull vendor/lib64/libcamxexternalformatutils.so vendor/lib64/libcamxfacialfeatures.so \
     vendor/lib64/libcamxfdalgo.so vendor/lib64/libcamxfdengine.so vendor/lib64/libcamxifestriping.so \
     vendor/lib64/libcamximageformatutils.so vendor/lib64/libcamxncs.so vendor/lib64/libcamxstatscore.so \
     vendor/lib64/libcamxswprocessalgo.so vendor/lib64/libcamxtintlessalgo.so vendor/lib64/libchilog.so \
     vendor/lib64/libcom.qti.chinodeutils.so vendor/lib64/libcamera2ndk_vendor.so \
     vendor/lib64/libcamera_dirty.so vendor/lib64/libcamera_nn_stub.so vendor/lib64/libcamera_scene.so \
     vendor/lib64/libcamerapostproc.so vendor/lib64/libmmcamera_faceproc.so vendor/lib64/libmmcamera_faceproc2.so \
     vendor/lib64/libarcsoft_dualcam_refocus.so vendor/lib64/libarcsoft_dualcam_refocus_image.so \
     vendor/lib64/libarcsoft_dualcam_refocus_video.so vendor/lib64/libdualcam_optical_zoom_control.so \
     vendor/lib64/libdualcam_video_optical_zoom.so vendor/lib64/libmulticam_image_optical_zoom.so \
     vendor/lib64/libmulticam_optical_zoom_control.so vendor/lib64/libmulticam_video_optical_zoom.so \
     vendor/lib64/libtriplecam_optical_zoom_control.so vendor/lib64/libtriplecam_video_optical_zoom.so \
     vendor/lib64/vendor.qti.hardware.camera.device@1.0.so vendor/lib64/vendor.qti.hardware.camera.device@2.0.so \
     vendor/lib64/vendor.qti.hardware.camera.device@3.5.so vendor/lib64/vendor.qti.hardware.camera.postproc@1.0.so \
     vendor/lib64/vendor.qti.hardware.camera.postproc@1.0-service-impl.so

# 2. SLPI / SSC 传感器子系统
pull vendor/firmware_mnt/image/slpi.b00 vendor/firmware_mnt/image/slpi.b01 vendor/firmware_mnt/image/slpi.b02 \
     vendor/firmware_mnt/image/slpi.b03 vendor/firmware_mnt/image/slpi.b04 vendor/firmware_mnt/image/slpi.b05 \
     vendor/firmware_mnt/image/slpi.b06 vendor/firmware_mnt/image/slpi.b07 vendor/firmware_mnt/image/slpi.b08 \
     vendor/firmware_mnt/image/slpi.b09 vendor/firmware_mnt/image/slpi.b10 vendor/firmware_mnt/image/slpi.b11 \
     vendor/firmware_mnt/image/slpi.b12 vendor/firmware_mnt/image/slpi.b13 vendor/firmware_mnt/image/slpi.b14 \
     vendor/firmware_mnt/image/slpi.b15 vendor/firmware_mnt/image/slpi.b16 vendor/firmware_mnt/image/slpi.b17 \
     vendor/firmware_mnt/image/slpi.b18 vendor/firmware_mnt/image/slpi.b19 vendor/firmware_mnt/image/slpi.b20 \
     vendor/firmware_mnt/image/slpi.mdt vendor/firmware_mnt/image/slpir.jsn vendor/firmware_mnt/image/slpius.jsn
pull vendor/lib64/sensors.ssc.so vendor/lib64/libssc.so vendor/lib64/libssc_default_listener.so \
     vendor/lib64/libssccalapi.so vendor/lib64/libsensor_cal_for_citvendorservice.so vendor/lib64/libsensor_cal_v2.so \
     vendor/lib64/libsensorcal.so vendor/lib64/libsensorndkbridge.so vendor/lib64/libsensorslog.so \
     vendor/lib64/sensors.mius.proximity.so vendor/lib64/libclient2slpi.notifier.so \
     vendor/lib64/vendor.qti.hardware.sensorscalibrate@1.0.so \
     vendor/lib64/vendor.xiaomi.hardware.citsensorservice@1.0.so vendor/lib64/vendor.xiaomi.hardware.citsensorservice@1.0_vendor.so \
     vendor/lib64/vendor.xiaomi.hardware.citsensorservice@1.1.so vendor/lib64/vendor.xiaomi.hardware.citsensorservice@1.1_vendor.so \
     vendor/lib64/vendor.xiaomi.sensor.communicate@1.0.so
pull vendor/bin/sensors.qti vendor/bin/sscrpcd vendor/bin/init.qcom.sensors.sh
pull vendor/etc/sensors
pull vendor/lib64/libadsprpc.so vendor/lib64/libcdsprpc.so vendor/lib64/libcdsprpc_system.so \
     vendor/lib64/libsdsprpc.so vendor/lib64/libsns_fastRPC_util.so
pull vendor/lib64/libqmi.so vendor/lib64/libqmi_cci.so vendor/lib64/libqmi_client_helper.so \
     vendor/lib64/libqmi_client_qmux.so vendor/lib64/libqmi_common_so.so vendor/lib64/libqmi_csi.so \
     vendor/lib64/libqmi_encdec.so vendor/lib64/libqmi_legacy.so vendor/lib64/libqmiextservices.so \
     vendor/lib64/libqmiservices.so vendor/lib64/libqmi_common_so.so

# 3. 显示：SDE / DPU、QDCM 色彩
pull vendor/lib64/egl
pull vendor/lib64/hw/vulkan.adreno.so vendor/lib64/hw/gralloc.kona.so vendor/lib64/hw/displayfeature.default.so \
     vendor/lib64/hw/vendor.xiaomi.hardware.displayfeature@1.0-impl.so \
     vendor/lib64/hw/gralloc.default.so vendor/lib64/hw/vendor.xiaomi.hardware.displayfeature@1.0-impl.so
pull vendor/lib64/libgsl.so vendor/lib64/libOpenCL.so vendor/lib64/libGLESv2_adreno.so
pull vendor/lib64/libqseed3.so vendor/lib64/libdisplayconfig.qti.so vendor/lib64/libdisplaydebug.so \
     vendor/lib64/libdisplayfeature.so vendor/lib64/libdisplayfeatureservice.so vendor/lib64/libdisplayqos.so \
     vendor/lib64/libdisplayskuutils.so vendor/lib64/libsdedrm.so vendor/lib64/libdisp-aba.so \
     vendor/lib64/libhdr_tm.so vendor/lib64/libhdrdynamic.so vendor/lib64/libhdrdynamicootf.so \
     vendor/lib64/libgralloc.qti.so vendor/lib64/libgralloccore.so vendor/lib64/libgrallocutils.so
pull vendor/lib64/vendor.display.color@1.0.so vendor/lib64/vendor.display.color@1.1.so \
     vendor/lib64/vendor.display.color@1.2.so vendor/lib64/vendor.display.color@1.3.so \
     vendor/lib64/vendor.display.color@1.4.so vendor/lib64/vendor.display.color@1.5.so \
     vendor/lib64/vendor.display.config@1.0.so vendor/lib64/vendor.display.config@1.1.so \
     vendor/lib64/vendor.display.config@1.10.so vendor/lib64/vendor.display.config@1.11.so
pull vendor/etc/display
pull vendor/etc/qdcm_calib_data_Sharp_2k_cmd_mode_qsync_dsi_panel.xml \
     vendor/etc/qdcm_calib_data_Sharp_2k_video_mode_qsync_dsi_panel.xml \
     vendor/etc/qdcm_calib_data_Sharp_4k_cmd_mode_dsc_dsi_panel.xml \
     vendor/etc/qdcm_calib_data_Sharp_4k_video_mode_dsc_dsi_panel.xml \
     vendor/etc/qdcm_calib_data_Sharp_fhd_cmd_mode_qsync_dsi_panel.xml \
     vendor/etc/qdcm_calib_data_Sharp_fhd_video_mode_qsync_dsi_panel.xml

echo "[ok] 输出目录: $OUT"
du -sh "$OUT"
