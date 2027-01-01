#!/system/bin/sh
logk() { echo "elish618_early: $*" > /dev/kmsg 2>/dev/null; }

case "$(uname -r)" in
  6.*) ;;
  *) exit 0 ;;
esac

if [ "$1" = "--mount-apex-codec2" ]; then
  # 在 APEX 挂载完成后、class hal 启动前，经 overlayfs 将 elish618_codec2 暴露到
  # /apex/com.android.media.swcodec/bin/，复用官方 com.android.media.swcodec linker 命名空间
  # （同时可加载 swcodec APEX 共享库与 sphal 中的 /vendor/lib64/hw/mapper.elish618.so）。
  if [ -x /debug_ramdisk/elish618_codec2 ] && [ -d /apex/com.android.media.swcodec/bin ] &&
     [ ! -x /apex/com.android.media.swcodec/bin/elish618_codec2 ]; then
    mkdir -p /dev/elish618_ov/c2bin_u /dev/elish618_ov/c2bin_w
    cp /debug_ramdisk/elish618_codec2 /dev/elish618_ov/c2bin_u/elish618_codec2
    chmod 0755 /dev/elish618_ov/c2bin_u /dev/elish618_ov/c2bin_w /dev/elish618_ov/c2bin_u/elish618_codec2
    chcon u:object_r:system_file:s0 /dev/elish618_ov/c2bin_u/elish618_codec2 2>/dev/null || true
    if mount -t overlay overlay \
         -o lowerdir=/apex/com.android.media.swcodec/bin,upperdir=/dev/elish618_ov/c2bin_u,workdir=/dev/elish618_ov/c2bin_w \
         /apex/com.android.media.swcodec/bin 2>/dev/kmsg; then
      chmod 0755 /apex/com.android.media.swcodec/bin 2>/dev/null || true
      logk "overlayfs mounted /apex/com.android.media.swcodec/bin (elish618_codec2)"
    else
      logk "overlayfs /apex/com.android.media.swcodec/bin failed"
    fi
  fi
  # 仅在 KGSL 模式下，于 APEX 挂载完成后同步将 DMA-BUF 后端 libion.so 绑定至 VNDK v30，
  # 使 vendor 命名空间下的闭源 libgsl/libOpenCL/libEGL_adreno/libGLESv2_adreno 零报错开箱工作。
  if [ -c /dev/kgsl-3d0 ] && [ -f /dev/elish618_ov/libion64.so ]; then
    for vndk_ion in /apex/com.android.vndk.v30/lib64/libion.so /apex/com.android.vndk.v30@1/lib64/libion.so; do
      if [ -f "$vndk_ion" ]; then
        mount -o bind /dev/elish618_ov/libion64.so "$vndk_ion" 2>/dev/kmsg && \
          logk "KGSL mode: bind-mounted DMA-BUF libion.so onto $vndk_ion"
      fi
    done
  fi
  exit 0
fi

echo 0 > /sys/fs/selinux/enforce 2>/dev/null || setenforce 0 2>/dev/null || true

# 统一将主线 DRM 渲染节点与 KGSL 节点标记为 gpu_device，消除应用/游戏访问时的 SELinux avc 拒绝
chcon u:object_r:gpu_device:s0 /dev/dri/renderD128 2>/dev/null || true
if [ -c /dev/kgsl-3d0 ]; then
  chmod 0666 /dev/kgsl-3d0 2>/dev/null || true
  chcon u:object_r:gpu_device:s0 /dev/kgsl-3d0 2>/dev/null || true
fi

# 挂载 tracefs 供 SurfaceFlinger / libhwui / SystemUI 帧调度无锁打点，消除打开失败的系统调用开销
mkdir -p /sys/kernel/tracing 2>/dev/null || true
if ! mount | grep -q " /sys/kernel/tracing "; then
  mount -t tracefs tracefs /sys/kernel/tracing 2>/dev/null || true
fi
chmod 0755 /sys/kernel/tracing 2>/dev/null || true
chmod 0666 /sys/kernel/tracing/trace_marker 2>/dev/null || true

boot_mode=$(getprop ro.bootmode)
# 非离线充电开机时提前拉升 CPU/UFS 最低频，避免 early-init/APEX/zygote 在默认低频下拖慢冷启动；
# 息屏后由 elish618_adb_guardian.sh 自动切回省电档位。
if [ "$boot_mode" != charger ]; then
  echo 1248000 > /sys/devices/system/cpu/cpufreq/policy0/scaling_min_freq 2>/dev/null || true
  echo 1958400 > /sys/devices/system/cpu/cpufreq/policy4/scaling_min_freq 2>/dev/null || true
  echo 2265600 > /sys/devices/system/cpu/cpufreq/policy7/scaling_min_freq 2>/dev/null || true
  for udf in /sys/class/devfreq/*ufshc*; do
    [ -d "$udf" ] && echo 300000000 > "$udf/min_freq" 2>/dev/null || true
  done
fi
# Android 17 的默认 PATH 未包含 Magisk 实际部署的目录，仅 Magisk Root 版在 zygote 启动前补齐。
if [ ! -f /debug_ramdisk/elish618_noroot.sh ] && [ ! -f /debug_ramdisk/elish618_ksu.sh ] && [ -x /debug_ramdisk/su ]; then
  setprop ro.elish618.magisk_base_path "$PATH" 2>/dev/kmsg || true
fi

# ADB、FunctionFS 和控制器由系统 init.usb.configfs.rc 与原厂 USB 脚本统一管理。

# 在 early-init 即刻加载主线 /dev/ashmem 模块，确保 zygote / Chromium / WebView 渲染器启动前原生共享内存就绪
if [ -f /debug_ramdisk/ashmem_linux.ko ] && [ ! -e /dev/ashmem ]; then
  insmod /debug_ramdisk/ashmem_linux.ko 2>/dev/kmsg && logk "loaded ashmem_linux.ko (/dev/ashmem)" || logk "insmod ashmem_linux.ko failed"
  chmod 0666 /dev/ashmem 2>/dev/null || true
fi

# 按启动镜像中实际选择的凭据服务覆盖主清单。
if [ -f /debug_ramdisk/vendor_manifest_618.xml ] && [ -f /vendor/etc/vintf/manifest.xml ]; then
  if mount -o bind /debug_ramdisk/vendor_manifest_618.xml /vendor/etc/vintf/manifest.xml 2>/dev/kmsg; then
    logk "bind-mounted vendor HAL manifest"
  fi
fi

# 图形栈 VINTF 清单覆盖（声明原生 AIMapper V5 + AIDL IAllocator V2 + AIDL IComposer3 V3）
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
if [ -f /debug_ramdisk/vintf_codec2_618.xml ] && [ -f /vendor/etc/vintf/manifest/c2_manifest_vendor.xml ]; then
  mount -o bind /debug_ramdisk/vintf_codec2_618.xml /vendor/etc/vintf/manifest/c2_manifest_vendor.xml 2>/dev/kmsg && \
    logk "bind-mounted AIDL Codec2 V2 (Venus V4L2) manifest"
fi
if [ -f /debug_ramdisk/vintf_bootctrl_618.xml ] && [ -f /vendor/etc/vintf/manifest/android.hardware.boot@1.1.xml ]; then
  mount -o bind /debug_ramdisk/vintf_bootctrl_618.xml /vendor/etc/vintf/manifest/android.hardware.boot@1.1.xml 2>/dev/kmsg && \
    logk "bind-mounted AIDL IBootControl V1 + HIDL 1.1 manifest"
fi
if [ -f /debug_ramdisk/vintf_wifi_618.xml ] && [ -f /vendor/etc/vintf/manifest/android.hardware.wifi@1.0-service.xml ]; then
  mount -o bind /debug_ramdisk/vintf_wifi_618.xml /vendor/etc/vintf/manifest/android.hardware.wifi@1.0-service.xml 2>/dev/kmsg && \
    logk "bind-mounted AIDL IWifi V1 (mainline ath11k) manifest"
fi
if [ -f /debug_ramdisk/vintf_power_618.xml ] && [ -f /vendor/etc/vintf/manifest/power.xml ]; then
  mount -o bind /debug_ramdisk/vintf_power_618.xml /vendor/etc/vintf/manifest/power.xml 2>/dev/kmsg && \
    logk "bind-mounted native 6.18 AIDL IPower V1 manifest"
fi

# 通过内存 overlayfs 将 Turnip Vulkan、32/64 位 mapper.elish618.so、原生 DisplayFeature HAL 与 hostapd 垫片注入 /vendor/lib[64]/hw
# 注意：early-init 下 umask=0077，必须显式 chmod 0755 否则非 root 进程 (uid=1000) 无法遍历目录
umask 022
mkdir -p /dev/elish618_ov
if /system/bin/sh /debug_ramdisk/elish618_mediadrm.sh 2>/dev/kmsg; then
  logk "MediaDrm: using declared factories and stock HIDL fallback"
else
  logk "MediaDrm: version or mount mismatch; retaining system libraries"
fi
mount -t tmpfs -o mode=0755 tmpfs /dev/elish618_ov 2>/dev/kmsg || true
mkdir -p /dev/elish618_ov/hw64_u /dev/elish618_ov/hw64_w /dev/elish618_ov/hw32_u /dev/elish618_ov/hw32_w
chmod 0755 /dev/elish618_ov /dev/elish618_ov/hw64_u /dev/elish618_ov/hw64_w /dev/elish618_ov/hw32_u /dev/elish618_ov/hw32_w

# 覆盖原厂 4.19 Wi-Fi P2P/WPA 配置：关闭 P2P GO 11ax HE 并禁用全部 DFS 信道，修复小米互传建组卡死
if [ -f /vendor/etc/wifi/p2p_supplicant_overlay.conf ]; then
  printf '%s\n' \
    'disable_scan_offload=1' \
    'p2p_no_group_iface=1' \
    'persistent_reconnect=1' \
    'bss_max_count=400' \
    'p2p_go_he=0' \
    'p2p_chan_list_dfs_disable=1' \
    'p2p_chan_list_only_sta_dfs_enable=0' \
    'p2p_pref_list_dfs_disable=1' \
    'p2p_go_dfs_disable=1' \
    > /dev/elish618_ov/p2p_supplicant_overlay.conf
  chmod 0644 /dev/elish618_ov/p2p_supplicant_overlay.conf
  chcon u:object_r:vendor_configs_file:s0 /dev/elish618_ov/p2p_supplicant_overlay.conf 2>/dev/null || true
  mount -o bind /dev/elish618_ov/p2p_supplicant_overlay.conf /vendor/etc/wifi/p2p_supplicant_overlay.conf 2>/dev/kmsg && \
    logk "bind-mounted 6.18 p2p_supplicant_overlay.conf (non-DFS / non-HE for MiShare)"
fi
if [ -f /vendor/etc/wifi/wpa_supplicant_overlay.conf ]; then
  printf '%s\n' \
    'disable_scan_offload=1' \
    'p2p_disabled=1' \
    'tdls_external_control=1' \
    'wowlan_triggers=magic_pkt' \
    'bss_max_count=400' \
    'interworking=1' \
    'config_methods=virtual_display virtual_push_button keypad' \
    'driver_param="no_rrm=1"' \
    'p2p_chan_list_dfs_disable=1' \
    'p2p_chan_list_only_sta_dfs_enable=0' \
    'p2p_pref_list_dfs_disable=1' \
    'p2p_go_dfs_disable=1' \
    > /dev/elish618_ov/wpa_supplicant_overlay.conf
  chmod 0644 /dev/elish618_ov/wpa_supplicant_overlay.conf
  chcon u:object_r:vendor_configs_file:s0 /dev/elish618_ov/wpa_supplicant_overlay.conf 2>/dev/null || true
  mount -o bind /dev/elish618_ov/wpa_supplicant_overlay.conf /vendor/etc/wifi/wpa_supplicant_overlay.conf 2>/dev/kmsg && \
    logk "bind-mounted 6.18 wpa_supplicant_overlay.conf (non-DFS)"
fi

# 经 /vendor/bin/hw overlayfs 暴露 elish618_bootctrl（复用 vendor linker 命名空间加载 libboot_control_qti.so），
# 图形 HAL bind-mount 必须在其后执行，避免被 /vendor/bin/hw 叠加层遮蔽。
if [ -x /debug_ramdisk/elish618_bootctrl ] && [ -d /vendor/bin/hw ]; then
  mkdir -p /dev/elish618_ov/vbinhw_u /dev/elish618_ov/vbinhw_w
  cp /debug_ramdisk/elish618_bootctrl /dev/elish618_ov/vbinhw_u/elish618_bootctrl
  chmod 0755 /dev/elish618_ov/vbinhw_u /dev/elish618_ov/vbinhw_w /dev/elish618_ov/vbinhw_u/elish618_bootctrl
  chcon u:object_r:vendor_file:s0 /dev/elish618_ov/vbinhw_u/elish618_bootctrl 2>/dev/null || true
  if mount -t overlay overlay \
       -o lowerdir=/vendor/bin/hw,upperdir=/dev/elish618_ov/vbinhw_u,workdir=/dev/elish618_ov/vbinhw_w \
       /vendor/bin/hw 2>/dev/kmsg; then
    chmod 0755 /vendor/bin/hw 2>/dev/null || true
    logk "overlayfs mounted /vendor/bin/hw (elish618_bootctrl)"
  else
    logk "overlayfs /vendor/bin/hw failed"
  fi
fi

# 图形 HAL 二进制覆盖（兼容任何按原厂路径拉起的触发器）
if [ -x /debug_ramdisk/elish618_allocator ] && [ -f /vendor/bin/hw/vendor.qti.hardware.display.allocator-service ]; then
  mount -o bind /debug_ramdisk/elish618_allocator /vendor/bin/hw/vendor.qti.hardware.display.allocator-service 2>/dev/kmsg && \
    logk "bind-mounted elish618_allocator"
fi
if [ -x /debug_ramdisk/elish618_composer3 ] && [ -f /vendor/bin/hw/vendor.qti.hardware.display.composer-service ]; then
  mount -o bind /debug_ramdisk/elish618_composer3 /vendor/bin/hw/vendor.qti.hardware.display.composer-service 2>/dev/kmsg && \
    logk "bind-mounted elish618_composer3"
fi

# 原厂 charger 直接打开 panel0-backlight/brightness。充电模式结束后撤销别名。
charger_class_alias() {
  class_dir=/sys/class/$1
  alias_dir=/dev/elish618_ov/charger-$1
  [ ! -e "$class_dir/$3" ] || return 0
  [ -e "$class_dir/$2/$4" ] || return 1
  mkdir -p "$alias_dir" || return 1
  for item in "$class_dir"/*; do
    real=$(readlink -f "$item") || return 1
    case "$real" in /sys/devices/*) ;; *) return 1 ;; esac
    ln -s "$real" "$alias_dir/${item##*/}" || return 1
  done
  ln -s "$2" "$alias_dir/$3" || return 1
  mount -o bind "$alias_dir" "$class_dir" || return 1
}

if [ "$boot_mode" = charger ]; then
  # 离线充电模式下不会触发 sys.boot_completed，立即解除 PON 故障安全快启锁存，防止拔电或低电掉电后误入 Fastboot。
  echo 0 > /sys/module/qcom_pon/parameters/boot_failsafe_armed 2>/dev/null || true
  # 本机从 s2idle 返回会丢失外设状态。由 charger 自己熄灭背光，按电源键再显示电量。
  /debug_ramdisk/resetprop ro.charger.enable_suspend 0
  /debug_ramdisk/resetprop ro.charger_mode_autoboot 0
  # 冷启动时背光可能晚于 early-init 注册。
  attempts=0
  while [ "$attempts" -lt 20 ]; do
    if [ -e /sys/class/backlight/ktz8866-backlight/brightness ]; then
      break
    fi
    sleep 0.1
    attempts=$((attempts + 1))
  done
  chown system:system /sys/class/backlight/ktz8866-backlight/brightness 2>/dev/null || true
  charger_class_alias backlight ktz8866-backlight panel0-backlight brightness || logk "charger backlight alias unavailable"
fi

# Health 和离线 charger 在首次扫描时确定电池路径。两颗电量计就绪后
# 注册原厂 battery 节点，保留 power_supply 的动态枚举和 USB 事件。
insmod /debug_ramdisk/elish_dual_fg.ko 2>/dev/kmsg || logk "dual fuel gauge registration failed"

# 在 audioserver 读取策略前，将 A2DP PCM 路由到 vendor 自带的 audio.bluetooth.default.so。
bt_policy=/vendor/etc/audio/audio_policy_configuration.xml
bt_policy_override=/dev/elish618_ov/audio_policy_configuration.xml
if [ -f "$bt_policy" ] && [ -f /vendor/lib64/hw/audio.bluetooth.default.so ]; then
  if /system/bin/sh /debug_ramdisk/elish618_bt_audio.sh "$bt_policy" "$bt_policy_override" &&
     chmod 0644 "$bt_policy_override" &&
     chcon u:object_r:vendor_configs_file:s0 "$bt_policy_override" &&
     mount -o bind "$bt_policy_override" "$bt_policy" 2>/dev/kmsg; then
    logk "routed Bluetooth A2DP to the software audio HAL"
  else
    logk "failed to install Bluetooth A2DP software audio policy"
  fi
fi

# 原厂 /vendor/etc/audio_effects.xml 保留原样（libhwdap.so 搭配已恢复的 dms-hal-2-0 可正常注册
# DAP_offload/DAP_game/VQE 与 MiSound，确保「音质音效」页面无崩溃打开）。

# 只允许电脑端显式清空安装初始化 userdata 和 metadata，避免第二阶段自动格式化。
# 同一份临时 fstab 也要保留主线 USB 磁盘路径，不改写 vendor 分区。
usb_fstab=/vendor/etc/fstab.qcom
usb_fstab_override=/dev/elish618_ov/fstab.qcom
if [ -f "$usb_fstab" ]; then
  if sed -E -e '/^\/dev\/[^[:space:]]+[[:space:]]+\/(data|metadata)[[:space:]]/s/,formattable(,|$)/\1/' \
      -e '/^\/devices\/platform\/soc\/.*[[:space:]]\/storage\/usbotg[[:space:]]/s|^[^[:space:]]+|/devices/platform/soc/a6f8800.usb/a600000.dwc3/xhci-hcd.*.auto*|' \
      "$usb_fstab" > "$usb_fstab_override" && chmod 0644 "$usb_fstab_override" &&
      chcon u:object_r:vendor_configs_file:s0 "$usb_fstab_override" &&
      mount -o bind "$usb_fstab_override" "$usb_fstab" 2>/dev/kmsg; then
    logk "registered non-formatting userdata, metadata and mainline OTG fstab"
  else
    logk "failed to install userdata and OTG fstab override"
  fi
fi

# 屏蔽已停用 4.19 专有 HAL 的独立 VINTF 片段，防止 SystemServer / hwservicemanager 阻塞等待
echo '<manifest version="1.0" type="device"/>' > /dev/elish618_ov/empty_vintf.xml
chmod 0644 /dev/elish618_ov/empty_vintf.xml
echo '<permissions/>' > /dev/elish618_ov/empty_perms.xml
chmod 0644 /dev/elish618_ov/empty_perms.xml

# 只有包含 FPC / Goodix 共用平台模块的镜像才声明指纹功能。
if [ ! -f /debug_ramdisk/elish_fpc.ko ]; then
  for pf in \
    /vendor/etc/permissions/android.hardware.fingerprint.xml \
    /vendor/etc/permissions/com.fingerprints.extension.xml \
    /vendor/etc/permissions/qti_fingerprint_interface.xml; do
    [ -f "$pf" ] && mount -o bind /dev/elish618_ov/empty_perms.xml "$pf" 2>/dev/kmsg || true
  done
fi

# 提供独立退出码 0 的空脚本（避免绑定 toybox 符号链接 /system/bin/true 时因 argv[0]=flags_health_check 退出 127）
printf '#!/system/bin/sh\nexit 0\n' > /dev/elish618_ov/noop.sh
chmod 0755 /dev/elish618_ov/noop.sh
chcon u:object_r:flags_health_check_exec:s0 /dev/elish618_ov/noop.sh 2>/dev/null || true
if [ -f /system/bin/flags_health_check ]; then
  mount -o bind /dev/elish618_ov/noop.sh /system/bin/flags_health_check 2>/dev/kmsg && \
    logk "bind-mounted noop.sh onto /system/bin/flags_health_check"
fi

for vf in \
  /vendor/etc/vintf/manifest/*fingerprint*.xml \
  /vendor/etc/vintf/manifest/*fpc*.xml \
  /vendor/etc/vintf/manifest/*neuralnetworks*.xml \
  /vendor/etc/vintf/manifest/*gnss*.xml \
  /vendor/etc/vintf/manifest/*c2*.xml \
  /vendor/etc/vintf/manifest/android.hardware.wifi@1.0-service.xml \
  /vendor/etc/vintf/manifest/*thermal@2.0*.xml \
  /vendor/etc/vintf/manifest/*limits*.xml \
  /vendor/etc/vintf/manifest/*servicetracker*.xml \
  /vendor/etc/vintf/manifest/*mimd*.xml \
  /vendor/etc/vintf/manifest/*mioob*.xml \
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
  # 与上面的 Android feature 同步保留原厂 HAL 与自研 AIDL Codec2 声明。
  case "$vf" in
    *fingerprint*.xml|*fpc*.xml|*mtdservice*.xml) [ ! -f /debug_ramdisk/elish_fpc.ko ] || continue ;;
    *c2*.xml) [ ! -f /debug_ramdisk/vintf_codec2_618.xml ] || continue ;;
    *android.hardware.wifi@1.0-service.xml) [ ! -f /debug_ramdisk/vintf_wifi_618.xml ] || continue ;;
  esac
  [ -f "$vf" ] && mount -o bind /dev/elish618_ov/empty_vintf.xml "$vf" 2>/dev/kmsg || true
done

if [ -f /debug_ramdisk/vulkan.adreno.so ]; then
  cp /debug_ramdisk/vulkan.adreno.so /dev/elish618_ov/hw64_u/vulkan.adreno.so
  chmod 0644 /dev/elish618_ov/hw64_u/vulkan.adreno.so
  chcon u:object_r:vendor_file:s0 /dev/elish618_ov/hw64_u/vulkan.adreno.so 2>/dev/null || true
fi
if [ -f /debug_ramdisk/vulkan32.adreno.so ]; then
  cp /debug_ramdisk/vulkan32.adreno.so /dev/elish618_ov/hw32_u/vulkan.adreno.so
  chmod 0644 /dev/elish618_ov/hw32_u/vulkan.adreno.so
  chcon u:object_r:vendor_file:s0 /dev/elish618_ov/hw32_u/vulkan.adreno.so 2>/dev/null || true
fi
if [ -f /debug_ramdisk/mapper64.elish618.so ]; then
  cp /debug_ramdisk/mapper64.elish618.so /dev/elish618_ov/hw64_u/mapper.elish618.so
  chmod 0644 /dev/elish618_ov/hw64_u/mapper.elish618.so
fi
if [ -f /debug_ramdisk/mapper32.elish618.so ]; then
  cp /debug_ramdisk/mapper32.elish618.so /dev/elish618_ov/hw32_u/mapper.elish618.so
  chmod 0644 /dev/elish618_ov/hw32_u/mapper.elish618.so
fi
# 软件人脸模型与本地库 (~60.7 MB) 仅在 sys.boot_completed=1 后由 elish618_facesvc 使用，
# 改为在 post-fs 的 elish618_adb.sh 中异步复制到 /dev/elish618_ov/face，避免阻塞 early-init。
if [ -f /debug_ramdisk/elish618_touch_settings.jar ]; then
  cp /debug_ramdisk/elish618_touch_settings.jar /dev/elish618_ov/elish618_touch_settings.jar
  chmod 0644 /dev/elish618_ov/elish618_touch_settings.jar
  chcon u:object_r:system_file:s0 /dev/elish618_ov/elish618_touch_settings.jar 2>/dev/null || true
fi
if [ -f /debug_ramdisk/camera.qcom.so ]; then
  cp /debug_ramdisk/camera.qcom.so /dev/elish618_ov/hw64_u/camera.qcom.so
  chmod 0644 /dev/elish618_ov/hw64_u/camera.qcom.so
  chcon u:object_r:vendor_file:s0 /dev/elish618_ov/hw64_u/camera.qcom.so 2>/dev/null || true
fi
if [ -f /debug_ramdisk/displayfeature.default.so ]; then
  cp /debug_ramdisk/displayfeature.default.so /dev/elish618_ov/hw64_u/displayfeature.default.so
  chmod 0644 /dev/elish618_ov/hw64_u/displayfeature.default.so
  chcon u:object_r:vendor_file:s0 /dev/elish618_ov/hw64_u/displayfeature.default.so 2>/dev/null || true
fi
if [ -f /debug_ramdisk/libelish618_hostapd_shim.so ]; then
  cp /debug_ramdisk/libelish618_hostapd_shim.so /dev/elish618_ov/hw64_u/libelish618_hostapd_shim.so
  chmod 0644 /dev/elish618_ov/hw64_u/libelish618_hostapd_shim.so
  chcon u:object_r:vendor_file:s0 /dev/elish618_ov/hw64_u/libelish618_hostapd_shim.so 2>/dev/null || true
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
  logk "overlayfs mounted /vendor/lib/hw (32-bit Turnip + mapper.elish618.so, mode 0755)"
else
  logk "overlayfs /vendor/lib/hw failed, falling back to bind-mount"
  [ -f /debug_ramdisk/vulkan32.adreno.so ] && mount -o bind /debug_ramdisk/vulkan32.adreno.so /vendor/lib/hw/vulkan.adreno.so 2>/dev/kmsg
fi

# 在 zygote64 启动前挂载 GLESv2/v3 着色器属性垫片（修正 MIUIWeather 未指定 layout(location) 的夜空 2x2 象限错位）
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

# 仅在显式启用 KGSL（/dev/kgsl-3d0 存在）时，用 DMA-BUF 后端 libion.so 替换 Android 17 的 -1 空桩
# /system/lib64/libion.so，使闭源 Adreno libgsl/libOpenCL/libEGL_adreno/libGLESv2_adreno 开箱可用。
if [ -c /dev/kgsl-3d0 ] && [ -f /debug_ramdisk/libion.so ] && [ -f /system/lib64/libion.so ]; then
  cp /debug_ramdisk/libion.so /dev/elish618_ov/libion64.so
  chmod 0644 /dev/elish618_ov/libion64.so
  chcon u:object_r:system_lib_file:s0 /dev/elish618_ov/libion64.so 2>/dev/null || true
  mount -o bind /dev/elish618_ov/libion64.so /system/lib64/libion.so 2>/dev/kmsg && \
    logk "KGSL mode: bind-mounted DMA-BUF libion.so onto /system/lib64/libion.so"
fi

# 在 zygote64/netd 启动前修补并挂载 libhwui.so 与 liboemnetdimpl.so 内存副本（恢复毛玻璃卡片背景并永久旁路 tc_limiter 后台丢包限速）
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

# 在 zygote 启动前关闭全局 THP 自动分配并配置平衡的 kswapd 水位与 MGLRU 换页策略，
# 避免 2MB 大页整理与 allocstall，并防止首次解锁 2GB 空闲时误把系统 UI/桌面压入 ZRAM。
echo madvise > /sys/kernel/mm/transparent_hugepage/enabled 2>/dev/null || true
echo never > /sys/kernel/mm/transparent_hugepage/defrag 2>/dev/null || true
echo 0 > /sys/kernel/mm/transparent_hugepage/khugepaged/defrag 2>/dev/null || true
echo 0 > /proc/sys/vm/watermark_boost_factor 2>/dev/null || true
echo 32768 > /proc/sys/vm/min_free_kbytes 2>/dev/null || true
echo 100 > /proc/sys/vm/watermark_scale_factor 2>/dev/null || true
echo 0 > /proc/sys/vm/page-cluster 2>/dev/null || true
echo 30 > /proc/sys/vm/swappiness 2>/dev/null || true
echo 1000 > /sys/kernel/mm/lru_gen/min_ttl_ms 2>/dev/null || true
# 正常开机时避免早期 USB 控制器自动挂起。
if [ "$boot_mode" != charger ]; then
  for udev in /sys/bus/platform/devices/*a600000*/power/control /sys/class/udc/*/device/power/control; do
    [ -f "$udev" ] && echo on > "$udev" 2>/dev/null || true
  done
fi
chmod 0666 /dev/media* /dev/video* /dev/v4l-subdev* /dev/snd/* /sys/class/leds/*/brightness /sys/class/leds/*/max_brightness 2>/dev/null || true

# 设置主线 ANGLE + Turnip Vulkan 图形属性与 CCodec 录像输入平面兼容属性
if [ -x /debug_ramdisk/resetprop ]; then
  . /debug_ramdisk/elish618_common.sh
  elish_memory_props
  elish_apply_vm_tuning
  logk "applied ANGLE + Turnip Vulkan 120Hz graphics properties"
fi
