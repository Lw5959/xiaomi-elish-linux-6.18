#!/system/bin/sh
logk() { echo "elish618_props: $*" > /dev/kmsg 2>/dev/null; }

case "$(uname -r)" in
  6.*) ;;
  *) exit 0 ;;
esac

echo 0 > /sys/fs/selinux/enforce 2>/dev/null || setenforce 0 2>/dev/null || true

# 0. 阻断 flags_health_check 因 4.19 残余服务退出卸载非 bootstrap APEX 或触发回滚重启
if [ -f /system/bin/flags_health_check ] && [ -x /dev/elish618_ov/noop.sh ] && ! mount | grep -q " /system/bin/flags_health_check "; then
  mount -o bind /dev/elish618_ov/noop.sh /system/bin/flags_health_check 2>/dev/kmsg && \
    logk "bind-mounted noop.sh onto /system/bin/flags_health_check"
fi

# 在 on fs 完成 overlay 挂载之后、zygote/bootanim 启动之前：
# 1) 屏蔽纯 Wi-Fi 平板上因缺少蜂窝调制解调器而以 2Hz 崩溃重启抢占锁的 TeleService / HyperPhone；
# 2) 将全部澎湃横屏开机动画等比缩放为 1600x2400 内存副本并覆盖挂载。
if [ "$1" = "--post-fs" ]; then
  mkdir -p /dev/elish618_ov/empty_dir
  chmod 0755 /dev/elish618_ov/empty_dir
  for td in /system/priv-app/TeleService /system_ext/priv-app/HyperPhone /product/app/AICR /product/priv-app/AICR /system_ext/app/AICR /system_ext/priv-app/AICR; do
    if [ -d "$td" ] && ! mount | grep -q " $td "; then
      mount -o bind /dev/elish618_ov/empty_dir "$td" 2>/dev/kmsg && \
        logk "masked Wi-Fi-only crash-loop telephony dir $td" || true
    fi
  done
  if [ -x /debug_ramdisk/elish618_gpumem_bpf ]; then
    mkdir -p /dev/elish618_ov/ba
    chmod 0755 /dev/elish618_ov/ba
    idx_ba=0
    for zf in /product/media/bootanimation*.zip /system/media/bootanimation*.zip; do
      if [ -f "$zf" ]; then
        idx_ba=$((idx_ba + 1))
        out_zf="/dev/elish618_ov/ba/ba_${idx_ba}.zip"
        if /debug_ramdisk/elish618_gpumem_bpf --patch-bootanim "$zf" "$out_zf" 2>/dev/null; then
          mount -o bind "$out_zf" "$zf" 2>/dev/kmsg || true
        fi
      fi
    done
    logk "patched and bind-mounted 1600x2400 bootanimation zips on post-fs (count=$idx_ba)"
    if [ -f /system_ext/framework/miui-wifi-service.jar ] && \
       /debug_ramdisk/elish618_gpumem_bpf --patch-wifi-jar /system_ext/framework/miui-wifi-service.jar /dev/elish618_ov/miui-wifi-service.jar 2>/dev/kmsg; then
      chmod 0644 /dev/elish618_ov/miui-wifi-service.jar
      chcon u:object_r:system_file:s0 /dev/elish618_ov/miui-wifi-service.jar 2>/dev/null || true
      mount -o bind /dev/elish618_ov/miui-wifi-service.jar /system_ext/framework/miui-wifi-service.jar 2>/dev/kmsg || true
      if [ -d /system_ext/framework/oat/arm64 ]; then
        mkdir -p /dev/elish618_ov/wifi_oat_u /dev/elish618_ov/wifi_oat_w
        chmod 0755 /dev/elish618_ov/wifi_oat_u /dev/elish618_ov/wifi_oat_w
        if mount -t overlay overlay -o lowerdir=/system_ext/framework/oat/arm64,upperdir=/dev/elish618_ov/wifi_oat_u,workdir=/dev/elish618_ov/wifi_oat_w /system_ext/framework/oat/arm64 2>/dev/kmsg; then
          chmod 0755 /system_ext/framework/oat/arm64
          rm -f /system_ext/framework/oat/arm64/miui-wifi-service* 2>/dev/null || true
        fi
      fi
      logk "patched and bind-mounted miui-wifi-service.jar (P2P GO null-mac fix)"
    fi
  fi
fi

# 1) 一次性按授权标记，或检测到线刷 fastboot erase userdata 后全零未格式化的 userdata 分区时，
#    直接在 early-fs（mount_all 之前）原位创建无加密 f2fs，避免 init 挂载失败触发 reboot,factory_reset 二次重启闪现小米 Logo
if [ "$1" != "--post-fs" ]; then
  UDEV=$(readlink -f /dev/block/by-name/userdata 2>/dev/null)
  [ -z "$UDEV" ] && UDEV="/dev/block/sda34"
  NEED_FMT=0
  if [ -f /metadata/.elish618_wipe_userdata_once ]; then
    rm -f /metadata/.elish618_wipe_userdata_once
    NEED_FMT=1
  elif [ -b "$UDEV" ] && [ -x /system/bin/make_f2fs ]; then
    # 两处 superblock 都完整读取 64 字节后才检查全零，避免把读错或短读误判为已擦除。
    if sb_dir=$(mktemp -d /dev/elish618_userdata.XXXXXX); then
      if dd if="$UDEV" of="$sb_dir/primary" bs=1 skip=1024 count=64 2>/dev/null &&
         dd if="$UDEV" of="$sb_dir/backup" bs=1 skip=5120 count=64 2>/dev/null &&
         [ "$(wc -c < "$sb_dir/primary")" -eq 64 ] &&
         [ "$(wc -c < "$sb_dir/backup")" -eq 64 ] &&
         { tr -d '\000' < "$sb_dir/primary" && tr -d '\000' < "$sb_dir/backup"; } > "$sb_dir/nonzero" &&
         [ ! -s "$sb_dir/nonzero" ]; then
        NEED_FMT=1
        logk "detected raw erased userdata ($UDEV superblocks all-zero); formatting in early-fs to prevent reboot loop"
      fi
      rm -rf "$sb_dir"
    fi
  fi
  if [ "$NEED_FMT" -eq 1 ]; then
    rm -rf /metadata/password_slots/* /metadata/apex/* /metadata/staged-install/* /metadata/watchdog/* 2>/dev/null || true
    sync
    logk "formatting $UDEV with clean unencrypted f2fs..."
    if /system/bin/make_f2fs -f -t 0 -g android -O encrypt -O quota -O verity -w 4096 "$UDEV" >/dev/kmsg 2>&1; then
      sync
      logk "userdata format complete"
    else
      logk "ERROR: make_f2fs failed for $UDEV (exit code $?)"
    fi
  fi
fi

# 保持启动阶段恒定舒适背光 (1350)，且仅在 composer3 完成早期亮屏后再写入，避免复位前闪屏
if [ "$(getprop sys.boot_completed 2>/dev/null)" != "1" ] && [ -f /dev/elish618_drm_ready ]; then
  for bl in /sys/class/backlight/*; do
    [ -f "$bl/bl_power" ] && echo 0 > "$bl/bl_power" 2>/dev/null || true
    [ -f "$bl/brightness" ] && echo 1350 > "$bl/brightness" 2>/dev/null || true
  done
fi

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
  /debug_ramdisk/resetprop service.sf.prime_shader_cache 0 2>/dev/null || true
  /debug_ramdisk/resetprop debug.sf.prime_shader_cache 0 2>/dev/null || true
  if [ -f /debug_ramdisk/ashmem_linux.ko ] && [ ! -e /dev/ashmem ]; then
    insmod /debug_ramdisk/ashmem_linux.ko 2>/dev/kmsg && logk "loaded ashmem_linux.ko (/dev/ashmem)" || logk "insmod ashmem_linux.ko failed"
    chmod 0666 /dev/ashmem 2>/dev/null || true
  fi
  if [ -e /dev/ashmem ]; then
    /debug_ramdisk/resetprop sys.use_memfd false 2>/dev/null || true
    /debug_ramdisk/resetprop persist.sys.use_memfd false 2>/dev/null || true
  else
    /debug_ramdisk/resetprop sys.use_memfd 1 2>/dev/null || true
    /debug_ramdisk/resetprop persist.sys.use_memfd true 2>/dev/null || true
  fi
  /debug_ramdisk/resetprop persist.sys.enable_rescue false 2>/dev/null || true
  /debug_ramdisk/resetprop persist.device_config.configuration.disable_rescue_party true 2>/dev/null || true
  /debug_ramdisk/resetprop persist.sys.usb.config adb 2>/dev/null || true
  /debug_ramdisk/resetprop sys.usb.config adb 2>/dev/null || true
  /debug_ramdisk/resetprop sys.usb.state adb 2>/dev/null || true
  # 蓝牙音频强制走 AOSP 软件编码 (android.hardware.bluetooth.audio@2.0)，避免调用已剥离的高通 4.19 offload HAL
  /debug_ramdisk/resetprop persist.bluetooth.a2dp_offload.disabled true 2>/dev/null || true
  /debug_ramdisk/resetprop ro.bluetooth.a2dp_offload.supported false 2>/dev/null || true
  logk "early-fs resetprop done (egl=$(getprop ro.hardware.egl) re=$(getprop debug.renderengine.backend) usb=$(getprop persist.sys.usb.config))"
fi
