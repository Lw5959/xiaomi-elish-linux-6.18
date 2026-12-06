#!/system/bin/sh
logk() { echo "elish618_early: $*" > /dev/kmsg 2>/dev/null; }

case "$(uname -r)" in
  6.*) ;;
  *) exit 0 ;;
esac

echo 0 > /sys/fs/selinux/enforce 2>/dev/null || setenforce 0 2>/dev/null || true

# 挂载 tracefs 供 SurfaceFlinger / libhwui / SystemUI 帧调度无锁打点，消除打开失败的系统调用开销
mkdir -p /sys/kernel/tracing 2>/dev/null || true
if ! mount | grep -q " /sys/kernel/tracing "; then
  mount -t tracefs tracefs /sys/kernel/tracing 2>/dev/null || true
fi
chmod 0755 /sys/kernel/tracing 2>/dev/null || true
chmod 0666 /sys/kernel/tracing/trace_marker 2>/dev/null || true

# 0a. 在 early-init 第 2 秒即刻拉起 ConfigFS USB ADB，确保早于 mount_all / fsck.f2fs / 图形栈就绪
/debug_ramdisk/resetprop ro.adb.secure 0 2>/dev/null || true
/debug_ramdisk/resetprop ro.debuggable 1 2>/dev/null || true
/debug_ramdisk/resetprop service.adb.root 1 2>/dev/null || true
mkdir -p /config /dev/usb-ffs /dev/usb-ffs/adb /dev/usb-ffs/mtp 2>/dev/null || true
mount -t configfs none /config 2>/dev/null || true
G_EARLY=/config/usb_gadget/g1
if [ -d /config/usb_gadget ] && [ -x /debug_ramdisk/adbd_elish ]; then
  mkdir -p "$G_EARLY/strings/0x409" "$G_EARLY/configs/b.1/strings/0x409" "$G_EARLY/functions/ffs.adb" "$G_EARLY/functions/ffs.mtp" 2>/dev/null || true
  echo 0x18d1 > "$G_EARLY/idVendor" 2>/dev/null || true
  echo 0x4ee7 > "$G_EARLY/idProduct" 2>/dev/null || true
  echo 0x0200 > "$G_EARLY/bcdUSB" 2>/dev/null || true
  dev_sn=$(sed -n 's/.*androidboot\.serialno=\([^ ]*\).*/\1/p' /proc/cmdline 2>/dev/null | head -n 1)
  [ -z "$dev_sn" ] && dev_sn="elish618000"
  echo "$dev_sn" > "$G_EARLY/strings/0x409/serialnumber" 2>/dev/null || true
  echo "Xiaomi" > "$G_EARLY/strings/0x409/manufacturer" 2>/dev/null || true
  echo "Pad5Pro-Linux-6.18.32" > "$G_EARLY/strings/0x409/product" 2>/dev/null || true
  echo "adb" > "$G_EARLY/configs/b.1/strings/0x409/configuration" 2>/dev/null || true
  echo 500 > "$G_EARLY/configs/b.1/MaxPower" 2>/dev/null || true
  [ -L "$G_EARLY/configs/b.1/f1" ] || ln -s "$G_EARLY/functions/ffs.adb" "$G_EARLY/configs/b.1/f1" 2>/dev/null || true
  mount -t functionfs adb /dev/usb-ffs/adb -o uid=2000,gid=2000 2>/dev/null || true
  if [ -z "$(pidof adbd_elish 2>/dev/null)" ]; then
    LD_LIBRARY_PATH=/debug_ramdisk:/system/lib64 /debug_ramdisk/adbd_elish --root_seclabel=u:r:magisk:s0 >/dev/kmsg 2>&1 &
  fi
  UDC_EARLY=$(ls /sys/class/udc 2>/dev/null | head -n 1)
  ew=0
  while [ $ew -lt 25 ]; do
    if [ -e /dev/usb-ffs/adb/ep1 ] && [ -n "$UDC_EARLY" ]; then
      echo "$UDC_EARLY" > "$G_EARLY/UDC" 2>/dev/null || true
      [ "$(cat "$G_EARLY/UDC" 2>/dev/null)" = "$UDC_EARLY" ] && break
    fi
    sleep 0.1
    ew=$((ew + 1))
  done
  logk "early-init USB ADB online on UDC=$(cat "$G_EARLY/UDC" 2>/dev/null)"
fi

# 0. 在 early-init 即刻加载主线 /dev/ashmem 模块，确保 zygote / Chromium / WebView 渲染器启动前原生共享内存就绪
if [ -f /debug_ramdisk/ashmem_linux.ko ] && [ ! -e /dev/ashmem ]; then
  insmod /debug_ramdisk/ashmem_linux.ko 2>/dev/kmsg && logk "loaded ashmem_linux.ko (/dev/ashmem)" || logk "insmod ashmem_linux.ko failed"
  chmod 0666 /dev/ashmem 2>/dev/null || true
fi

# 1. KeyMint V5 + Gatekeeper V1 主 manifest 覆盖
if [ -f /debug_ramdisk/vendor_manifest_618.xml ] && [ -f /vendor/etc/vintf/manifest.xml ]; then
  if mount -o bind /debug_ramdisk/vendor_manifest_618.xml /vendor/etc/vintf/manifest.xml 2>/dev/kmsg; then
    logk "bind-mounted AIDL KeyMint V5 + Gatekeeper V1 manifest"
  fi
fi

# 2. 图形栈 VINTF 清单覆盖（声明原生 AIMapper V5 + AIDL IAllocator V2 + AIDL IComposer3 V3）
if [ -f /debug_ramdisk/vintf_mapper5_618.xml ] && [ -f /vendor/etc/vintf/manifest/android.hardware.graphics.mapper-impl-qti-display.xml ]; then
  mount -o bind /debug_ramdisk/vintf_mapper5_618.xml /vendor/etc/vintf/manifest/android.hardware.graphics.mapper-impl-qti-display.xml 2>/dev/kmsg && \
    logk "bind-mounted native AIMapper V5 (elish618) manifest"
fi
if [ -f /debug_ramdisk/vintf_allocator_618.xml ] && [ -f /vendor/etc/vintf/manifest/vendor.qti.hardware.display.allocator-service.xml ]; then
  mount -o bind /debug_ramdisk/vintf_allocator_618.xml /vendor/etc/vintf/manifest/vendor.qti.hardware.display.allocator-service.xml 2>/dev/kmsg && \
    logk "bind-mounted AIDL IAllocator V2 manifest"
fi
if [ -f /debug_ramdisk/vintf_composer3_618.xml ] && [ -f /vendor/etc/vintf/manifest/vendor.qti.hardware.display.composer-service.xml ]; then
  mount -o bind /debug_ramdisk/vintf_composer3_618.xml /vendor/etc/vintf/manifest/vendor.qti.hardware.display.composer-service.xml 2>/dev/kmsg && \
    logk "bind-mounted AIDL IComposer3 V3 manifest"
fi

# 3. 图形 HAL 二进制覆盖（兼容任何按原厂路径拉起的触发器）
if [ -x /debug_ramdisk/elish618_allocator ] && [ -f /vendor/bin/hw/vendor.qti.hardware.display.allocator-service ]; then
  mount -o bind /debug_ramdisk/elish618_allocator /vendor/bin/hw/vendor.qti.hardware.display.allocator-service 2>/dev/kmsg && \
    logk "bind-mounted elish618_allocator"
fi
if [ -x /debug_ramdisk/elish618_composer3 ] && [ -f /vendor/bin/hw/vendor.qti.hardware.display.composer-service ]; then
  mount -o bind /debug_ramdisk/elish618_composer3 /vendor/bin/hw/vendor.qti.hardware.display.composer-service 2>/dev/kmsg && \
    logk "bind-mounted elish618_composer3"
fi

# 4. 通过内存 overlayfs 将 Turnip Vulkan 与 32/64 位 mapper.elish618.so 注入 /vendor/lib[64]/hw
# 注意：early-init 下 umask=0077，必须显式 chmod 0755 否则非 root 进程 (uid=1000) 无法遍历目录
umask 022
mkdir -p /dev/elish618_ov
mount -t tmpfs -o mode=0755 tmpfs /dev/elish618_ov 2>/dev/kmsg || true
mkdir -p /dev/elish618_ov/hw64_u /dev/elish618_ov/hw64_w /dev/elish618_ov/hw32_u /dev/elish618_ov/hw32_w
chmod 0755 /dev/elish618_ov /dev/elish618_ov/hw64_u /dev/elish618_ov/hw64_w /dev/elish618_ov/hw32_u /dev/elish618_ov/hw32_w

# 屏蔽已停用 4.19 专有 HAL 的独立 VINTF 片段，防止 SystemServer / hwservicemanager 阻塞等待
echo '<manifest version="1.0" type="device"/>' > /dev/elish618_ov/empty_vintf.xml
chmod 0644 /dev/elish618_ov/empty_vintf.xml
echo '<permissions/>' > /dev/elish618_ov/empty_perms.xml
chmod 0644 /dev/elish618_ov/empty_perms.xml

# 屏蔽无主线驱动的指纹 feature XML，根除 SystemServer FingerprintService 500次/秒异常重试风暴 (207% CPU)
for pf in \
  /vendor/etc/permissions/android.hardware.fingerprint.xml \
  /vendor/etc/permissions/com.fingerprints.extension.xml \
  /vendor/etc/permissions/qti_fingerprint_interface.xml; do
  [ -f "$pf" ] && mount -o bind /dev/elish618_ov/empty_perms.xml "$pf" 2>/dev/kmsg || true
done

# 提供独立退出码 0 的空脚本（避免绑定 toybox 符号链接 /system/bin/true 时因 argv[0]=flags_health_check 退出 127）
printf '#!/system/bin/sh\nexit 0\n' > /dev/elish618_ov/noop.sh
chmod 0755 /dev/elish618_ov/noop.sh
if [ -f /system/bin/flags_health_check ]; then
  mount -o bind /dev/elish618_ov/noop.sh /system/bin/flags_health_check 2>/dev/kmsg && \
    logk "bind-mounted noop.sh onto /system/bin/flags_health_check"
fi

for vf in \
  /vendor/etc/vintf/manifest/*fingerprint*.xml \
  /vendor/etc/vintf/manifest/*fpc*.xml \
  /vendor/etc/vintf/manifest/*neuralnetworks*.xml \
  /vendor/etc/vintf/manifest/*gnss*.xml \
  /vendor/etc/vintf/manifest/*usb*.xml \
  /vendor/etc/vintf/manifest/*c2*.xml \
  /vendor/etc/vintf/manifest/*dolby*.xml \
  /vendor/etc/vintf/manifest/android.hardware.wifi@1.0-service.xml \
  /vendor/etc/vintf/manifest/*cit*.xml \
  /vendor/etc/vintf/manifest/*mfidoca*.xml \
  /vendor/etc/vintf/manifest/*midevauth*.xml \
  /vendor/etc/vintf/manifest/*mlipay*.xml \
  /vendor/etc/vintf/manifest/*mtdservice*.xml \
  /vendor/etc/vintf/manifest/*otrpagent*.xml \
  /vendor/etc/vintf/manifest/*tidaservice*.xml \
  /vendor/etc/vintf/manifest/*eid*.xml \
  /vendor/etc/vintf/manifest/*antdtx*.xml \
  /vendor/etc/vintf/manifest/*vsimapp*.xml \
  /vendor/etc/vintf/manifest/*sensor.communicate*.xml \
  /vendor/etc/vintf/manifest/*tetheroffload*.xml; do
  [ -f "$vf" ] && mount -o bind /dev/elish618_ov/empty_vintf.xml "$vf" 2>/dev/kmsg || true
done

if [ -f /debug_ramdisk/vulkan.adreno.so ]; then
  cp /debug_ramdisk/vulkan.adreno.so /dev/elish618_ov/hw64_u/vulkan.adreno.so
  chmod 0644 /dev/elish618_ov/hw64_u/vulkan.adreno.so
fi
if [ -f /debug_ramdisk/mapper64.elish618.so ]; then
  cp /debug_ramdisk/mapper64.elish618.so /dev/elish618_ov/hw64_u/mapper.elish618.so
  chmod 0644 /dev/elish618_ov/hw64_u/mapper.elish618.so
fi
if [ -f /debug_ramdisk/mapper32.elish618.so ]; then
  cp /debug_ramdisk/mapper32.elish618.so /dev/elish618_ov/hw32_u/mapper.elish618.so
  chmod 0644 /dev/elish618_ov/hw32_u/mapper.elish618.so
fi
if [ -f /debug_ramdisk/elish618_facesvc.jar ]; then
  cp /debug_ramdisk/elish618_facesvc.jar /dev/elish618_ov/elish618_facesvc.jar
  chmod 0644 /dev/elish618_ov/elish618_facesvc.jar
  chcon u:object_r:system_file:s0 /dev/elish618_ov/elish618_facesvc.jar 2>/dev/null || true
fi
if [ -f /debug_ramdisk/camera.qcom.so ]; then
  cp /debug_ramdisk/camera.qcom.so /dev/elish618_ov/hw64_u/camera.qcom.so
  chmod 0644 /dev/elish618_ov/hw64_u/camera.qcom.so
  chcon u:object_r:vendor_file:s0 /dev/elish618_ov/hw64_u/camera.qcom.so 2>/dev/null || true
fi

# 部署主线 QDSP6 + 8x CS35L41 + VA-Macro DMIC 的 32/64 位 ALSA Audio Primary HAL (audio.primary.kona.so)
if [ -f /debug_ramdisk/audio32.primary.kona.so ]; then
  cp /debug_ramdisk/audio32.primary.kona.so /dev/elish618_ov/hw32_u/audio.primary.kona.so
  chmod 0644 /dev/elish618_ov/hw32_u/audio.primary.kona.so
  chcon u:object_r:vendor_file:s0 /dev/elish618_ov/hw32_u/audio.primary.kona.so 2>/dev/null || true
elif [ -f /vendor/lib/hw/audio.primary.default.so ]; then
  cp /vendor/lib/hw/audio.primary.default.so /dev/elish618_ov/hw32_u/audio.primary.kona.so
  chmod 0644 /dev/elish618_ov/hw32_u/audio.primary.kona.so
fi
if [ -f /debug_ramdisk/audio64.primary.kona.so ]; then
  cp /debug_ramdisk/audio64.primary.kona.so /dev/elish618_ov/hw64_u/audio.primary.kona.so
  chmod 0644 /dev/elish618_ov/hw64_u/audio.primary.kona.so
  chcon u:object_r:vendor_file:s0 /dev/elish618_ov/hw64_u/audio.primary.kona.so 2>/dev/null || true
elif [ -f /vendor/lib64/hw/audio.primary.default.so ]; then
  cp /vendor/lib64/hw/audio.primary.default.so /dev/elish618_ov/hw64_u/audio.primary.kona.so
  chmod 0644 /dev/elish618_ov/hw64_u/audio.primary.kona.so
fi

if mount -t overlay overlay -o lowerdir=/vendor/lib64/hw,upperdir=/dev/elish618_ov/hw64_u,workdir=/dev/elish618_ov/hw64_w /vendor/lib64/hw 2>/dev/kmsg; then
  chmod 0755 /vendor/lib64/hw
  logk "overlayfs mounted /vendor/lib64/hw (Turnip + mapper.elish618.so, mode 0755)"
else
  logk "overlayfs /vendor/lib64/hw failed, falling back to bind-mount"
  [ -f /debug_ramdisk/vulkan.adreno.so ] && mount -o bind /debug_ramdisk/vulkan.adreno.so /vendor/lib64/hw/vulkan.adreno.so 2>/dev/kmsg
fi

if mount -t overlay overlay -o lowerdir=/vendor/lib/hw,upperdir=/dev/elish618_ov/hw32_u,workdir=/dev/elish618_ov/hw32_w /vendor/lib/hw 2>/dev/kmsg; then
  chmod 0755 /vendor/lib/hw
  logk "overlayfs mounted /vendor/lib/hw (32-bit mapper.elish618.so, mode 0755)"
fi

# 4.5. 在 zygote64 启动前挂载 GLESv2/v3 着色器属性垫片（修正 MIUIWeather 未指定 layout(location) 的夜空 2x2 象限错位）
# 注意：/system/lib64/drm 是 Bionic default 命名空间首个允许路径，原厂 libGLESv2_orig.so 放入此处才对普通非 debuggable 应用可见
if [ -f /debug_ramdisk/libGLESv2.so ] && [ -f /debug_ramdisk/libGLESv3.so ] && [ -f /system/lib64/libGLESv2.so ]; then
  mkdir -p /dev/elish618_ov/drm64_u /dev/elish618_ov/drm64_w /dev/elish618_ov/gles64
  chmod 0755 /dev/elish618_ov/drm64_u /dev/elish618_ov/drm64_w /dev/elish618_ov/gles64
  cp /system/lib64/libGLESv2.so /dev/elish618_ov/drm64_u/libGLESv2_orig.so
  chmod 0644 /dev/elish618_ov/drm64_u/libGLESv2_orig.so
  chcon u:object_r:system_lib_file:s0 /dev/elish618_ov/drm64_u/libGLESv2_orig.so 2>/dev/null || true
  if [ -f /debug_ramdisk/libcameraopt_jni.so ] && [ -f /system_ext/lib64/libcameraopt_jni.so ]; then
    cp /system_ext/lib64/libcameraopt_jni.so /dev/elish618_ov/drm64_u/libcameraopt_jni_orig.so
    chmod 0644 /dev/elish618_ov/drm64_u/libcameraopt_jni_orig.so
    chcon u:object_r:system_lib_file:s0 /dev/elish618_ov/drm64_u/libcameraopt_jni_orig.so 2>/dev/null || true
  fi
  if mount -t overlay overlay -o lowerdir=/system/lib64/drm,upperdir=/dev/elish618_ov/drm64_u,workdir=/dev/elish618_ov/drm64_w /system/lib64/drm 2>/dev/kmsg; then
    chmod 0755 /system/lib64/drm
    cp /debug_ramdisk/libGLESv2.so /dev/elish618_ov/gles64/libGLESv2.so
    cp /debug_ramdisk/libGLESv3.so /dev/elish618_ov/gles64/libGLESv3.so
    chmod 0644 /dev/elish618_ov/gles64/libGLESv2.so /dev/elish618_ov/gles64/libGLESv3.so
    chcon u:object_r:system_lib_file:s0 /dev/elish618_ov/gles64/libGLESv2.so /dev/elish618_ov/gles64/libGLESv3.so 2>/dev/null || true
    mount -o bind /dev/elish618_ov/gles64/libGLESv2.so /system/lib64/libGLESv2.so 2>/dev/kmsg
    mount -o bind /dev/elish618_ov/gles64/libGLESv3.so /system/lib64/libGLESv3.so 2>/dev/kmsg
    if [ -f /debug_ramdisk/libcameraopt_jni.so ] && [ -f /system_ext/lib64/libcameraopt_jni.so ]; then
      cp /debug_ramdisk/libcameraopt_jni.so /dev/elish618_ov/gles64/libcameraopt_jni.so
      chmod 0644 /dev/elish618_ov/gles64/libcameraopt_jni.so
      chcon u:object_r:system_lib_file:s0 /dev/elish618_ov/gles64/libcameraopt_jni.so 2>/dev/null || true
      mount -o bind /dev/elish618_ov/gles64/libcameraopt_jni.so /system_ext/lib64/libcameraopt_jni.so 2>/dev/kmsg
    fi
    logk "mounted GLESv2/v3 attribute shim + cameraopt shim (/system/lib64/drm)"
  fi
fi

# 4.6. 在 zygote64/netd 启动前修补并挂载 libhwui.so 与 liboemnetdimpl.so 内存副本（恢复毛玻璃卡片背景并永久旁路 tc_limiter 后台丢包限速）
if [ -x /debug_ramdisk/elish618_gpumem_bpf ] && [ -f /system/lib64/libhwui.so ]; then
  if /debug_ramdisk/elish618_gpumem_bpf --patch-hwui /system/lib64/libhwui.so /dev/elish618_ov/libhwui.so 2>/dev/kmsg; then
    chmod 0644 /dev/elish618_ov/libhwui.so
    chcon u:object_r:system_lib_file:s0 /dev/elish618_ov/libhwui.so 2>/dev/null || true
    mount -o bind /dev/elish618_ov/libhwui.so /system/lib64/libhwui.so 2>/dev/kmsg && \
      logk "patched and bind-mounted /system/lib64/libhwui.so (blur card fallback)"
  else
    logk "skipped libhwui.so patch (signature mismatch)"
  fi
fi
if [ -x /debug_ramdisk/elish618_gpumem_bpf ] && [ -f /system_ext/lib64/liboemnetdimpl.so ]; then
  if /debug_ramdisk/elish618_gpumem_bpf --patch-oemnetd /system_ext/lib64/liboemnetdimpl.so /dev/elish618_ov/liboemnetdimpl.so 2>/dev/kmsg; then
    chmod 0644 /dev/elish618_ov/liboemnetdimpl.so
    chcon u:object_r:system_lib_file:s0 /dev/elish618_ov/liboemnetdimpl.so 2>/dev/null || true
    mount -o bind /dev/elish618_ov/liboemnetdimpl.so /system_ext/lib64/liboemnetdimpl.so 2>/dev/kmsg && \
      logk "patched and bind-mounted /system_ext/lib64/liboemnetdimpl.so (tc_limiter permanently disabled)"
  else
    logk "skipped liboemnetdimpl.so patch (signature mismatch)"
  fi
fi

# 提前抬高 kswapd 空闲页水位（64MB 基线 + 3% 异步回收窗口），根除 49MB 三缓冲 Gralloc 分配落入 3s 同步直接回收导致的返回卡顿
echo 0 > /proc/sys/vm/watermark_boost_factor 2>/dev/null || true
echo 65536 > /proc/sys/vm/min_free_kbytes 2>/dev/null || true
echo 300 > /proc/sys/vm/watermark_scale_factor 2>/dev/null || true
# 持有内核防深睡锁并关闭 USB 控制器自动挂起：息屏时由 composer3/nt36523 关闭屏幕 CRTC、背光与触控中断，防止 SoC 进入未适配的 mem 深睡导致睡死或 USB 断连
echo elish618_nosuspend > /sys/power/wake_lock 2>/dev/null || true
for udev in /sys/bus/platform/devices/*a600000*/power/control /sys/class/udc/*/device/power/control; do
  [ -f "$udev" ] && echo on > "$udev" 2>/dev/null || true
done
chmod 0666 /dev/media* /dev/video* /dev/v4l-subdev* /dev/snd/* /sys/class/leds/*/brightness /sys/class/leds/*/max_brightness 2>/dev/null || true

# 5. 设置主线 ANGLE + Turnip Vulkan 图形属性与 CCodec 录像输入平面兼容属性
if [ -x /debug_ramdisk/resetprop ]; then
  /debug_ramdisk/resetprop debug.stagefright.c2inputsurface -1 2>/dev/null || true
  /debug_ramdisk/resetprop ro.hardware.egl angle 2>/dev/null || true
  /debug_ramdisk/resetprop persist.graphics.egl angle 2>/dev/null || true
  /debug_ramdisk/resetprop ro.hardware.vulkan adreno 2>/dev/null || true
  /debug_ramdisk/resetprop debug.angle.feature_overrides_disabled supportsSwapchainMaintenance1 2>/dev/null || true
  /debug_ramdisk/resetprop debug.angle.feature_overrides_enabled forceInitShaderVariables 2>/dev/null || true
  /debug_ramdisk/resetprop debug.sf.nobootanimation 0 2>/dev/null || true
  /debug_ramdisk/resetprop persist.sys.boot_audio.enabled 0 2>/dev/null || true
  /debug_ramdisk/resetprop persist.sys.bootanim.play_sound 0 2>/dev/null || true
  /debug_ramdisk/resetprop ro.config.PlayBootsound 0 2>/dev/null || true
  /debug_ramdisk/resetprop ro.sf.support_privacy_shield false 2>/dev/null || true
  /debug_ramdisk/resetprop ro.adb.secure 0 2>/dev/null || true
  /debug_ramdisk/resetprop ro.boot.verifiedbootstate green 2>/dev/null || true
  /debug_ramdisk/resetprop ro.boot.flash.locked 1 2>/dev/null || true
  /debug_ramdisk/resetprop ro.boot.vbmeta.device_state locked 2>/dev/null || true
  /debug_ramdisk/resetprop ro.secureboot.lockstate locked 2>/dev/null || true
  /debug_ramdisk/resetprop ro.boot.veritymode enforcing 2>/dev/null || true
  /debug_ramdisk/resetprop debug.renderengine.backend skiavkthreaded 2>/dev/null || true
  /debug_ramdisk/resetprop ro.hwui.use_vulkan true 2>/dev/null || true
  /debug_ramdisk/resetprop vendor.gralloc.disable_ubwc 1 2>/dev/null || true
  /debug_ramdisk/resetprop ro.surface_flinger.has_HDR_display false 2>/dev/null || true
  /debug_ramdisk/resetprop ro.surface_flinger.protected_contents false 2>/dev/null || true
  /debug_ramdisk/resetprop ro.surface_flinger.use_color_management false 2>/dev/null || true
  /debug_ramdisk/resetprop ro.surface_flinger.use_content_detection_for_refresh_rate false 2>/dev/null || true
  /debug_ramdisk/resetprop ro.surface_flinger.enable_frame_rate_override false 2>/dev/null || true
  /debug_ramdisk/resetprop ro.surface_flinger.set_touch_timer_ms 0 2>/dev/null || true
  /debug_ramdisk/resetprop ro.surface_flinger.set_idle_timer_ms 0 2>/dev/null || true
  /debug_ramdisk/resetprop vendor.display.enable_optimize_refresh 0 2>/dev/null || true
  /debug_ramdisk/resetprop persist.sys.smartpower.limit.normal.max.refresh.rate.enable false 2>/dev/null || true
  /debug_ramdisk/resetprop debug.sf.enable_advanced_sf_phase_offset 0 2>/dev/null || true
  /debug_ramdisk/resetprop debug.sf.enable_gl_backpressure 0 2>/dev/null || true
  /debug_ramdisk/resetprop debug.sf.disable_backpressure 1 2>/dev/null || true
  # 移除原厂 4.19 跨周期相位偏移；120Hz 周期为 8.333ms，SF 预算 6ms（上一 VBlank 后 2.333ms 唤醒），APP 预算 8ms。
  /debug_ramdisk/resetprop --delete debug.sf.high_fps_early_gl_phase_offset_ns 2>/dev/null || true
  /debug_ramdisk/resetprop --delete debug.sf.high_fps_early_phase_offset_ns 2>/dev/null || true
  /debug_ramdisk/resetprop --delete debug.sf.high_fps_late_app_phase_offset_ns 2>/dev/null || true
  /debug_ramdisk/resetprop --delete debug.sf.high_fps_late_sf_phase_offset_ns 2>/dev/null || true
  /debug_ramdisk/resetprop debug.sf.use_phase_offsets_as_durations 1 2>/dev/null || true
  /debug_ramdisk/resetprop debug.sf.late.sf.duration 6000000 2>/dev/null || true
  /debug_ramdisk/resetprop debug.sf.early.sf.duration 6000000 2>/dev/null || true
  /debug_ramdisk/resetprop debug.sf.earlyGl.sf.duration 6000000 2>/dev/null || true
  /debug_ramdisk/resetprop debug.sf.late.app.duration 8000000 2>/dev/null || true
  /debug_ramdisk/resetprop debug.sf.early.app.duration 8000000 2>/dev/null || true
  /debug_ramdisk/resetprop debug.sf.earlyGl.app.duration 8000000 2>/dev/null || true
  /debug_ramdisk/resetprop ro.vendor.display.default_fps 120 2>/dev/null || true
  /debug_ramdisk/resetprop ro.vendor.dfps.enable false 2>/dev/null || true
  /debug_ramdisk/resetprop ro.vendor.smart_dfps.enable false 2>/dev/null || true
  /debug_ramdisk/resetprop persist.vendor.dfps.level 120 2>/dev/null || true
  # 启用 SkiaVk Kawase 实时毛玻璃、柔光玻璃材质 (bionic_material + BloomStroke) 与澎湃桌面 SfAnim，仅关闭 4.19 专有 qcom_blur
  /debug_ramdisk/resetprop ro.surface_flinger.supports_background_blur 1 2>/dev/null || true
  /debug_ramdisk/resetprop debug.renderengine.blur_algorithm kawase2 2>/dev/null || true
  /debug_ramdisk/resetprop persist.sys.background_blur_supported true 2>/dev/null || true
  /debug_ramdisk/resetprop persist.sys.background_blur_status_default true 2>/dev/null || true
  /debug_ramdisk/resetprop persist.sys.background_blur_setting 1 2>/dev/null || true
  /debug_ramdisk/resetprop persist.sys.background_SFAnimation_refreshRate 120 2>/dev/null || true
  /debug_ramdisk/resetprop persist.sys.sf.hwblur.enable false 2>/dev/null || true
  /debug_ramdisk/resetprop persist.sys.background_qcom_blur false 2>/dev/null || true
  /debug_ramdisk/resetprop persist.sys.bionic_material_supported true 2>/dev/null || true
  /debug_ramdisk/resetprop persist.sys.add_blurnoise_supported false 2>/dev/null || true
  /debug_ramdisk/resetprop persist.sys.sf.dynamic.log 0 2>/dev/null || true
  /debug_ramdisk/resetprop persist.debug.dfx_blur_log false 2>/dev/null || true
  /debug_ramdisk/resetprop persist.wm.debug.sc.tx.log_match_call __elish_off__ 2>/dev/null || true
  /debug_ramdisk/resetprop persist.wm.debug.sc.tx.log_match_name __elish_off__ 2>/dev/null || true
  /debug_ramdisk/resetprop persist.sys.wm.debug.sc.tx.dog_fooding false 2>/dev/null || true
  # 启用原生实时容器毛玻璃 (移除 screenshot_blur 灰雾兜底)，配置 V1=6/V2=4 旗舰算力档位使 PreloadManager 预热控制中心磁贴图标并禁裁剪
  /debug_ramdisk/resetprop --delete debug.sysui.screenshot_blur 2>/dev/null || true
  /debug_ramdisk/resetprop ro.miui.support_prune false 2>/dev/null || true
  /debug_ramdisk/resetprop ro.display.mimotion true 2>/dev/null || true
  /debug_ramdisk/resetprop persist.sys.computility.version 2025 2>/dev/null || true
  /debug_ramdisk/resetprop persist.sys.computility.cpulevel 6 2>/dev/null || true
  /debug_ramdisk/resetprop persist.sys.computility.gpulevel 6 2>/dev/null || true
  /debug_ramdisk/resetprop persist.sys.computilityV2.version 2026 2>/dev/null || true
  /debug_ramdisk/resetprop persist.sys.computilityV2.cpulevel 4 2>/dev/null || true
  /debug_ramdisk/resetprop persist.sys.computilityV2.gpulevel 4 2>/dev/null || true
  /debug_ramdisk/resetprop persist.sys.computilityV2.devicelevel 4 2>/dev/null || true
  /debug_ramdisk/resetprop persist.sys.trim_rendernode.enable false 2>/dev/null || true
  /debug_ramdisk/resetprop persist.sys.trim_rendernode_check.enable false 2>/dev/null || true
  /debug_ramdisk/resetprop ro.hwui.texture_cache_flushrate 0.0 2>/dev/null || true
  /debug_ramdisk/resetprop ro.hwui.texture_cache_size 144 2>/dev/null || true
  /debug_ramdisk/resetprop ro.hwui.layer_cache_size 96 2>/dev/null || true
  /debug_ramdisk/resetprop persist.miui.home_sf_anim true 2>/dev/null || true
  /debug_ramdisk/resetprop ro.launcher.blur.appLaunch 0 2>/dev/null || true
  /debug_ramdisk/resetprop ro.vendor.qspm.enable false 2>/dev/null || true
  /debug_ramdisk/resetprop --delete ro.vendor.extension_library 2>/dev/null || true
  /debug_ramdisk/resetprop persist.sys.perfdebug.monitor.enable 0 2>/dev/null || true
  /debug_ramdisk/resetprop persist.sys.miui_scout_enable false 2>/dev/null || true
  /debug_ramdisk/resetprop persist.sys.stability.scout.enable false 2>/dev/null || true
  /debug_ramdisk/resetprop persist.sys.stability.litescout.enable false 2>/dev/null || true
  /debug_ramdisk/resetprop persist.sys.stability.scout.check_frozen false 2>/dev/null || true
  /debug_ramdisk/resetprop persist.sys.sysrqOnAnr_D_state false 2>/dev/null || true
  if [ -e /dev/ashmem ]; then
    /debug_ramdisk/resetprop sys.use_memfd false 2>/dev/null || true
    /debug_ramdisk/resetprop persist.sys.use_memfd false 2>/dev/null || true
  else
    /debug_ramdisk/resetprop sys.use_memfd 1 2>/dev/null || true
    /debug_ramdisk/resetprop persist.sys.use_memfd true 2>/dev/null || true
  fi
  logk "applied ANGLE + Turnip Vulkan 120Hz graphics properties"
fi
