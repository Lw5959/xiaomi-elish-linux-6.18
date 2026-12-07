#!/system/bin/sh
logk() { echo "elish618_adb: $*" > /dev/kmsg 2>/dev/null; }
logk "starting post-fs firmware/touch/ADB setup on $(uname -r)"

case "$(uname -r)" in
  6.*) ;;
  *) logk "non-6.x kernel, skipping"; exit 0 ;;
esac

echo 0 > /sys/fs/selinux/enforce 2>/dev/null || setenforce 0 2>/dev/null || true

# 0. 阻断 flags_health_check 因 4.19 残余服务退出卸载非 bootstrap APEX 或触发回滚重启
if [ -f /system/bin/flags_health_check ] && [ -x /dev/elish618_ov/noop.sh ] && ! mount | grep -q " /system/bin/flags_health_check "; then
  mount -o bind /dev/elish618_ov/noop.sh /system/bin/flags_health_check 2>/dev/kmsg && \
    logk "bind-mounted noop.sh onto /system/bin/flags_health_check"
fi
chmod 0666 /dev/dma_heap/system /dev/dri/card0 /dev/dri/card1 /dev/dri/renderD128 /dev/uinput /dev/uhid 2>/dev/null || true

# 1. 构建主线 Linux 6.18 固件映射目录 (/dev/elish618_fw)
umask 022
mkdir -p /dev/elish618_fw/novatek /dev/elish618_fw/qcom/sm8250/xiaomi/elish /dev/elish618_fw/ath11k/QCA6390/hw2.0 /dev/elish618_fw/qca
echo -n "/dev/elish618_fw" > /sys/module/firmware_class/parameters/path 2>/dev/null || true

# 映射 Novatek NT36523 触控 + 手写笔固件（优先使用从原厂 4.19 boot.img .builtin_fw 提取进 ramdisk 的固件）
if [ -f /debug_ramdisk/nt36523-csot.bin ]; then
  ln -sf /debug_ramdisk/nt36523-csot.bin /dev/elish618_fw/novatek/nt36523-csot.bin
  ln -sf /debug_ramdisk/nt36523-csot.bin /dev/elish618_fw/novatek/nt36523.bin
fi
if [ -f /debug_ramdisk/nt36523-boe.bin ]; then
  ln -sf /debug_ramdisk/nt36523-boe.bin /dev/elish618_fw/novatek/nt36523-boe.bin
fi
for fwdir in /vendor/firmware /vendor/etc/firmware; do
  if [ -f "$fwdir/novatek_nt36523_k81_fw01_pen.bin" ]; then
    ln -sf "$fwdir/novatek_nt36523_k81_fw01_pen.bin" /dev/elish618_fw/novatek/nt36523-csot.bin
    ln -sf "$fwdir/novatek_nt36523_k81_fw01_pen.bin" /dev/elish618_fw/novatek/nt36523.bin
  elif [ -f "$fwdir/novatek_nt36523_k81a_fw01_pen.bin" ] && [ ! -e /dev/elish618_fw/novatek/nt36523-csot.bin ]; then
    ln -sf "$fwdir/novatek_nt36523_k81a_fw01_pen.bin" /dev/elish618_fw/novatek/nt36523-csot.bin
    ln -sf "$fwdir/novatek_nt36523_k81a_fw01_pen.bin" /dev/elish618_fw/novatek/nt36523.bin
  fi
  if [ -f "$fwdir/novatek_nt36523_k81a_fw02_pen.bin" ] && [ ! -e /dev/elish618_fw/novatek/nt36523-boe.bin ]; then
    ln -sf "$fwdir/novatek_nt36523_k81a_fw02_pen.bin" /dev/elish618_fw/novatek/nt36523-boe.bin
  fi
done

# 映射高通 ADSP / CDSP / SLPI 分段固件并唤醒远程处理器（电池管理 / GLINK / 传感器）
if [ -d /vendor/firmware_mnt/image ]; then
  for dsp in adsp cdsp slpi venus; do
    if [ -f "/vendor/firmware_mnt/image/${dsp}.mdt" ]; then
      ln -sf "/vendor/firmware_mnt/image/${dsp}.mdt" "/dev/elish618_fw/qcom/sm8250/xiaomi/elish/${dsp}.mbn"
      for seg in /vendor/firmware_mnt/image/${dsp}.*; do
        [ -f "$seg" ] && ln -sf "$seg" "/dev/elish618_fw/qcom/sm8250/xiaomi/elish/$(basename "$seg")"
      done
    fi
  done
  if [ -d /vendor/firmware_mnt/image/qca6390 ]; then
    [ -f /vendor/firmware_mnt/image/qca6390/amss20.bin ] && \
      ln -sf /vendor/firmware_mnt/image/qca6390/amss20.bin /dev/elish618_fw/ath11k/QCA6390/hw2.0/amss.bin
    [ -f /vendor/firmware_mnt/image/qca6390/m3.bin ] && \
      ln -sf /vendor/firmware_mnt/image/qca6390/m3.bin /dev/elish618_fw/ath11k/QCA6390/hw2.0/m3.bin
    # elish 硬件认证型号为 M2105K81AC (代号 k81a)，必须优先使用 bd_k81a.elf 而非平板 5 标准版 bd_k81.elf
    if [ -f /vendor/firmware_mnt/image/qca6390/bd_k81a.elf ]; then
      ln -sf /vendor/firmware_mnt/image/qca6390/bd_k81a.elf /dev/elish618_fw/ath11k/QCA6390/hw2.0/board.bin
    elif [ -f /vendor/firmware_mnt/image/qca6390/bd_k81.elf ]; then
      ln -sf /vendor/firmware_mnt/image/qca6390/bd_k81.elf /dev/elish618_fw/ath11k/QCA6390/hw2.0/board.bin
    fi
    [ -f /vendor/firmware_mnt/image/qca6390/regdb.bin ] && \
      ln -sf /vendor/firmware_mnt/image/qca6390/regdb.bin /dev/elish618_fw/ath11k/QCA6390/hw2.0/regdb.bin
  fi
fi
if [ -d /vendor/bt_firmware/image ]; then
  for bf in /vendor/bt_firmware/image/*; do
    [ -f "$bf" ] && ln -sf "$bf" "/dev/elish618_fw/qca/$(basename "$bf")"
  done
fi

# 异步加载主线高通 Venus V4L2 硬件视频编解码模块 (/dev/video32 解码 + /dev/video33 编码)
(
  for vko in v4l2-mem2mem.ko videobuf2-dma-contig.ko venus-core.ko venus-dec.ko venus-enc.ko; do
    if [ -f "/debug_ramdisk/${vko}" ]; then
      insmod "/debug_ramdisk/${vko}" 2>/dev/kmsg && logk "loaded ${vko}" || logk "insmod ${vko} failed"
    fi
  done
  chmod 0666 /dev/video* /dev/media* /dev/v4l-subdev* 2>/dev/null || true
) &

# 关闭 QCA6390 主线 ath11k 损坏的硬件 TX 校验和卸载（避免带 SACK/Timestamp 选项的 TCP 头校验和错误导致下载跌至数十 KB/s），关闭省电并开启多核 RPS 分流
# 注意：/system/bin/iw 与 /system/bin/ethtool 均依赖 /apex/com.android.runtime，必须通过 nsenter -t 1 -m 进入运行时命名空间执行
run_iw() {
  /system/bin/nsenter -t 1 -m -- /system/bin/iw "$@" 2>/dev/null || /system/bin/iw "$@" 2>/dev/null
}

tune_wifi_netdev() {
  nd="$1"
  [ -d "/sys/class/net/$nd" ] || return 0
  run_iw dev "$nd" set power_save off || true
  if /system/bin/nsenter -t 1 -m -- /system/bin/ethtool -K "$nd" tx off >/dev/null 2>&1; then
    for rq in "/sys/class/net/$nd/queues/rx-"*/rps_cpus; do
      [ -f "$rq" ] && echo fe > "$rq" 2>/dev/null || true
    done
  fi
}

# 创建并保持固定 NVRAM MAC 的 Wi-Fi Direct 专用接口 p2p0（澎湃智联/跨屏协同绑定固定接口名与对端信任 MAC）
ensure_p2p0() {
  [ -d /sys/class/net/wlan0 ] || return 0
  nv_p2p=$(sed -n 's/^wlan0=\([0-9A-Fa-f]\{2\}\)\([0-9A-Fa-f]\{2\}\)\([0-9A-Fa-f]\{2\}\)\([0-9A-Fa-f]\{2\}\)\([0-9A-Fa-f]\{2\}\)\([0-9A-Fa-f]\{2\}\).*/\1:\2:\3:\4:\5:\6/p' /mnt/vendor/persist/wlan/wlan_mac.bin 2>/dev/null | tr 'A-F' 'a-f' | head -n 1)
  wmac="$nv_p2p"
  [ -z "$wmac" ] && wmac=$(cat /sys/class/net/wlan0/address 2>/dev/null)
  case "$wmac" in
    00:00:00:00:00:00|"") return 0 ;;
  esac
  b0=$(( (0x${wmac%%:*} ^ 0x02) | 0x02 ))
  [ "$b0" -eq "$((0x${wmac%%:*}))" ] && b0=$(( b0 ^ 0x04 ))
  pmac=$(printf "%02x:%s" "$b0" "${wmac#*:}")
  if [ -d /sys/class/net/p2p0 ]; then
    pmac_cur=$(cat /sys/class/net/p2p0/address 2>/dev/null)
    if [ "$pmac_cur" = "$pmac" ]; then
      return 0
    fi
    run_iw dev p2p0 del || true
  fi
  phy_name=$(basename "$(readlink /sys/class/net/wlan0/phy80211 2>/dev/null)" 2>/dev/null)
  [ -z "$phy_name" ] && phy_name=phy0
  if run_iw phy "$phy_name" interface add p2p0 type managed addr "$pmac"; then
    tune_wifi_netdev p2p0
    /debug_ramdisk/resetprop wifi.direct.interface p2p0 2>/dev/null || true
    logk "p2p0 ready on $phy_name (mac=$pmac)"
  fi
}

# 异步重绑内建 ath11k_pci (0000:01:00.0) 加载 QCA6390 Wi-Fi 固件、原厂 MAC 与 CN 频段，不阻塞早期 USB ADB
(
  echo "reno bbr cubic" > /proc/sys/net/ipv4/tcp_allowed_congestion_control 2>/dev/null || true
  echo cubic > /proc/sys/net/ipv4/tcp_congestion_control 2>/dev/null || true
  if [ ! -d /sys/class/net/wlan0 ] && [ -d /sys/bus/pci/devices/0000:01:00.0 ]; then
    [ -e /sys/bus/pci/drivers/ath11k_pci/0000:01:00.0 ] && \
      echo 0000:01:00.0 > /sys/bus/pci/drivers/ath11k_pci/unbind 2>/dev/null || true
    echo 0000:01:00.0 > /sys/bus/pci/drivers/ath11k_pci/bind 2>/dev/kmsg || true
  fi
  w=0
  while [ $w -lt 80 ] && [ ! -d /sys/class/net/wlan0 ]; do
    sleep 0.1
    w=$((w + 1))
  done
  if [ -d /sys/class/net/wlan0 ]; then
    pwait_w=0
    while [ $pwait_w -lt 40 ] && [ ! -f /mnt/vendor/persist/wlan/wlan_mac.bin ]; do
      sleep 0.1
      pwait_w=$((pwait_w + 1))
    done
    nv_mac=$(sed -n 's/^wlan0=\([0-9A-Fa-f]\{2\}\)\([0-9A-Fa-f]\{2\}\)\([0-9A-Fa-f]\{2\}\)\([0-9A-Fa-f]\{2\}\)\([0-9A-Fa-f]\{2\}\)\([0-9A-Fa-f]\{2\}\).*/\1:\2:\3:\4:\5:\6/p' /mnt/vendor/persist/wlan/wlan_mac.bin 2>/dev/null | tr 'A-F' 'a-f' | head -n 1)
    [ -z "$nv_mac" ] && nv_mac="02:00:63:90:00:01"
    cur_mac=$(cat /sys/class/net/wlan0/address 2>/dev/null)
    if [ "$cur_mac" != "$nv_mac" ]; then
      /system/bin/ip link set dev wlan0 down 2>/dev/null || true
      /system/bin/ip link set dev wlan0 address "$nv_mac" 2>/dev/null || true
    fi
    run_iw reg set CN || true
    tune_wifi_netdev wlan0
    ensure_p2p0
    touch /dev/wlan 2>/dev/null || true
    chmod 0666 /dev/wlan 2>/dev/null || true
    /debug_ramdisk/resetprop wifi.interface wlan0 2>/dev/null || true
    /debug_ramdisk/resetprop wifi.direct.interface p2p0 2>/dev/null || true
    /debug_ramdisk/resetprop wlan.driver.status ok 2>/dev/null || true
    logk "wlan0 ready (mac=$(cat /sys/class/net/wlan0/address 2>/dev/null), tx=off, rps=fe, cc=cubic)"
  fi
) &

# 挂载 SLPI HexagonFS 内存目录并拉起 elish618_hexagonrpcd，唤醒 SLPI 传感器协处理器 (LSM6DSO 加速度计/陀螺仪 + TCS3701 光感)
(
  setprop ctl.stop vendor.sensors-hal-1-0 2>/dev/null || true
  pwait=0
  while [ $pwait -lt 60 ] && [ ! -d /mnt/vendor/persist/sensors/registry ]; do
    sleep 0.1
    pwait=$((pwait + 1))
  done
  rm -rf /dev/elish618_hfs
  mkdir -p /dev/elish618_hfs
  mount -t tmpfs -o mode=0755 tmpfs /dev/elish618_hfs 2>/dev/null || true
  mkdir -p /dev/elish618_hfs/sensors/registry /dev/elish618_hfs/socinfo
  ln -sf /vendor/etc/acdbdata /dev/elish618_hfs/acdb
  ln -sf /vendor/dsp /dev/elish618_hfs/dsp
  ln -sf /vendor/etc/sensors/config /dev/elish618_hfs/sensors/config
  ln -sf /vendor/etc/sensors/sns_reg_config /dev/elish618_hfs/sensors/sns_reg.conf
  cp -r /mnt/vendor/persist/sensors/* /dev/elish618_hfs/sensors/registry/ 2>/dev/null || true
  chmod -R 0777 /dev/elish618_hfs/sensors/registry 2>/dev/null || true

  echo "ELISH" > /dev/elish618_hfs/socinfo/hw_platform
  echo "0" > /dev/elish618_hfs/socinfo/platform_subtype
  echo "0" > /dev/elish618_hfs/socinfo/platform_subtype_id
  echo "131072" > /dev/elish618_hfs/socinfo/platform_version
  cat /sys/devices/soc0/soc_id > /dev/elish618_hfs/socinfo/soc_id 2>/dev/null || echo "356" > /dev/elish618_hfs/socinfo/soc_id
  cat /sys/devices/soc0/revision > /dev/elish618_hfs/socinfo/revision 2>/dev/null || echo "2.1" > /dev/elish618_hfs/socinfo/revision

  # 用精简必选传感器列表覆盖 sensors_list.txt（不写磁盘），使 vendor.sensors-hal-1-0 在 0.2s 内完成全部 45 个传感器注册
  printf "accel\ngyro\n" > /dev/elish618_ov/min_sensors_list.txt
  chmod 0644 /dev/elish618_ov/min_sensors_list.txt
  if [ -f /mnt/vendor/persist/sensors/sensors_list.txt ]; then
    umount /mnt/vendor/persist/sensors/sensors_list.txt 2>/dev/null || true
    mount -o bind /dev/elish618_ov/min_sensors_list.txt /mnt/vendor/persist/sensors/sensors_list.txt 2>/dev/null || true
  fi

  # 启动 SDSP SENSORS_PD (-s) 常驻监听、ADSP ROOT_PD 常驻监听与 SDSP 启动窗口期 10 秒 ROOT_PD 监听
  (
    while true; do
      if [ -e /dev/fastrpc-sdsp ]; then
        chmod 0666 /dev/fastrpc-* 2>/dev/null || true
        /debug_ramdisk/elish618_hexagonrpcd -f /dev/fastrpc-sdsp -d sdsp -s -R /dev/elish618_hfs >/dev/null 2>&1
      fi
      sleep 0.05
    done
  ) &
  (
    while true; do
      if [ -e /dev/fastrpc-adsp ]; then
        chmod 0666 /dev/fastrpc-* 2>/dev/null || true
        /debug_ramdisk/elish618_hexagonrpcd -f /dev/fastrpc-adsp -d adsp -R /dev/elish618_hfs >/dev/null 2>&1
      fi
      sleep 0.2
    done
  ) &
  (
    r_iter=0
    while [ $r_iter -lt 250 ]; do
      if [ -e /dev/fastrpc-sdsp ]; then
        /debug_ramdisk/elish618_hexagonrpcd -f /dev/fastrpc-sdsp -d sdsp -R /dev/elish618_hfs >/dev/null 2>&1
      fi
      sleep 0.04
      r_iter=$((r_iter + 1))
    done
  ) &

  for rp in /sys/class/remoteproc/remoteproc*; do
    rp_name=$(cat "$rp/name" 2>/dev/null)
    rp_state=$(cat "$rp/state" 2>/dev/null)
    if [ "$rp_name" = "slpi" ]; then
      if [ "$rp_state" = "running" ]; then
        echo stop > "$rp/state" 2>/dev/null || true
        sleep 0.25
      fi
      echo start > "$rp/state" 2>/dev/null && logk "started slpi with elish618_hexagonrpcd attached" || true
    elif [ "$rp_state" = "offline" ]; then
      echo start > "$rp/state" 2>/dev/null && logk "started $(basename "$rp") ($rp_name)" || true
    fi
  done

  sleep 2.2
  chmod 0666 /dev/fastrpc-* /dev/snd/* /sys/class/leds/*/brightness /sys/class/leds/*/max_brightness 2>/dev/null || true
  setprop ctl.restart vendor.sensors-hal-1-0 2>/dev/null || setprop ctl.start vendor.sensors-hal-1-0 2>/dev/null || true
  logk "restarted vendor.sensors-hal-1-0 with SLPI registry ready"
  # 等待 ADSP APR 就绪后触发 lpass_tlmm (33c0000.pinctrl) 与 vamacro (3370000.codec) 绑定，拉起 RX/TX Macro、SoundWire 与 WCD938x 声卡
  swait=0
  while [ $swait -lt 60 ] && [ ! -e /dev/snd/controlC0 ]; do
    if [ ! -e /sys/devices/platform/soc/33c0000.pinctrl/driver ] &&
       [ "$(cat /sys/devices/platform/soc/33c0000.pinctrl/waiting_for_supplier 2>/dev/null)" = "0" ]; then
      echo 33c0000.pinctrl > /sys/bus/platform/drivers/qcom-sm8250-lpass-lpi-pinctrl/bind 2>/dev/null && \
        logk "bound 33c0000.pinctrl (lpass_tlmm) for WCD938x SoundWire audio" || true
    fi
    if [ ! -e /sys/devices/platform/soc/3370000.codec/driver ] &&
       [ "$(cat /sys/devices/platform/soc/3370000.codec/waiting_for_supplier 2>/dev/null)" = "0" ]; then
      echo 3370000.codec > /sys/bus/platform/drivers/lpass_va_macro/bind 2>/dev/null && \
        logk "bound 3370000.codec (vamacro) for RX/TX macro fsgen clock" || true
    fi
    sleep 0.2
    swait=$((swait + 1))
  done
  chmod 0666 /dev/snd/* /sys/class/leds/*/brightness /sys/class/leds/*/max_brightness 2>/dev/null || true
  setprop ctl.start micharge-hal-1-0 2>/dev/null || true
) &

# 优化主线 Adreno 650 GPU、UFS 与 Kryo 585 CPU schedutil 响应（亮屏保底消除侧滑返回延迟，息屏自动放宽省电）
apply_perf_floors() {
  if [ "$1" = "idle" ]; then
    echo 300000 > /sys/devices/system/cpu/cpufreq/policy0/scaling_min_freq 2>/dev/null || true
    echo 710400 > /sys/devices/system/cpu/cpufreq/policy4/scaling_min_freq 2>/dev/null || true
    echo 844800 > /sys/devices/system/cpu/cpufreq/policy7/scaling_min_freq 2>/dev/null || true
    for gdf in /sys/class/devfreq/*gpu*; do
      [ -d "$gdf" ] && echo 305000000 > "$gdf/min_freq" 2>/dev/null || true
    done
    for udf in /sys/class/devfreq/*ufshc*; do
      [ -d "$udf" ] && echo 37500000 > "$udf/min_freq" 2>/dev/null || true
    done
  else
    echo 1248000 > /sys/devices/system/cpu/cpufreq/policy0/scaling_min_freq 2>/dev/null || true
    echo 1958400 > /sys/devices/system/cpu/cpufreq/policy4/scaling_min_freq 2>/dev/null || true
    echo 2265600 > /sys/devices/system/cpu/cpufreq/policy7/scaling_min_freq 2>/dev/null || true
    for sg in /sys/devices/system/cpu/cpufreq/policy*/schedutil; do
      if [ -d "$sg" ]; then
        echo 0 > "$sg/rate_limit_us" 2>/dev/null || echo 0 > "$sg/up_rate_limit_us" 2>/dev/null || true
      fi
    done
    for gdf in /sys/class/devfreq/*gpu*; do
      if [ -d "$gdf" ]; then
        echo 10 > "$gdf/polling_interval" 2>/dev/null || true
        echo 670000000 > "$gdf/min_freq" 2>/dev/null || echo 587000000 > "$gdf/min_freq" 2>/dev/null || true
      fi
    done
    for udf in /sys/class/devfreq/*ufshc*; do
      [ -d "$udf" ] && echo 300000000 > "$udf/min_freq" 2>/dev/null || true
    done
  fi
}
apply_perf_floors active

# 加载 NT36523 SPI 电容触控模块（严格等待 elish618_composer3 完成 1->0->1 双通道 DSI 复位亮屏后再加载，防止冲掉 TDDI SRAM 固件）
if [ -f /debug_ramdisk/nt36523_ts.ko ]; then
  dwait=0
  while [ $dwait -lt 50 ] && [ ! -f /dev/elish618_drm_ready ]; do
    sleep 0.1
    dwait=$((dwait + 1))
  done
  sleep 0.3
  insmod /debug_ramdisk/nt36523_ts.ko 2>/dev/kmsg && logk "loaded nt36523_ts.ko touchscreen module" || logk "insmod nt36523_ts.ko failed"
fi

# 2. 等待 /data 挂载完成（通常在 late-fs ~10s）
i=0
while [ $i -lt 8 ]; do
  [ -d /data/system ] && break
  sleep 1
  i=$((i + 1))
done

/debug_ramdisk/resetprop ro.adb.secure 0 2>/dev/null || true
/debug_ramdisk/resetprop ro.debuggable 1 2>/dev/null || true
/debug_ramdisk/resetprop service.adb.root 1 2>/dev/null || true
/debug_ramdisk/resetprop persist.sys.usb.config adb 2>/dev/null || true
/debug_ramdisk/resetprop sys.usb.config adb 2>/dev/null || true
/debug_ramdisk/resetprop sys.usb.state adb 2>/dev/null || true
/debug_ramdisk/resetprop sys.usb.configfs 1 2>/dev/null || true
/debug_ramdisk/resetprop sys.usb.controller a600000.dwc3 2>/dev/null || true
setprop ctl.stop adbd 2>/dev/null || true

mkdir -p /config /dev/usb-ffs /dev/usb-ffs/adb /dev/usb-ffs/mtp
mount -t configfs none /config 2>/dev/null || true
G=/config/usb_gadget/g1

# 清理所有未就绪的非 ffs.adb 符号链接（仅当 MtpService 打开 /dev/usb-ffs/mtp/ep1 时放行 f2 -> ffs.mtp），确保 UDC 始终能成功绑定
clean_and_link_adb() {
  mkdir -p "$G/strings/0x409" "$G/configs/b.1/strings/0x409" "$G/functions/ffs.adb" "$G/functions/ffs.mtp" 2>/dev/null || true
  echo 0x18d1 > "$G/idVendor" 2>/dev/null || true
  echo 0x4ee7 > "$G/idProduct" 2>/dev/null || true
  echo 0x0200 > "$G/bcdUSB" 2>/dev/null || true
  dev_serial=$(sed -n 's/.*androidboot\.serialno=\([^ ]*\).*/\1/p' /proc/cmdline 2>/dev/null | head -n 1)
  [ -z "$dev_serial" ] && dev_serial=$(getprop ro.boot.serialno 2>/dev/null)
  [ -z "$dev_serial" ] && dev_serial="elish-618"
  echo "$dev_serial" > "$G/strings/0x409/serialnumber" 2>/dev/null || true
  echo "Xiaomi" > "$G/strings/0x409/manufacturer" 2>/dev/null || true
  echo "Pad5Pro-Linux-6.18.32" > "$G/strings/0x409/product" 2>/dev/null || true
  echo "adb" > "$G/configs/b.1/strings/0x409/configuration" 2>/dev/null || true
  echo 500 > "$G/configs/b.1/MaxPower" 2>/dev/null || true

  need_relink=0
  for entry in "$G/configs/b.1/"*; do
    if [ -L "$entry" ]; then
      bname=$(basename "$entry")
      if [ "$bname" = "f2" ] && [ -e /dev/usb-ffs/mtp/ep1 ]; then
        continue
      fi
      if [ "$bname" != "f1" ]; then
        rm -f "$entry" 2>/dev/null || true
        need_relink=1
      fi
    fi
  done
  if [ ! -L "$G/configs/b.1/f1" ] || [ "$need_relink" -eq 1 ]; then
    echo "" > "$G/UDC" 2>/dev/null || true
    for entry in "$G/configs/b.1/"*; do
      [ -L "$entry" ] && rm -f "$entry" 2>/dev/null || true
    done
    ln -s "$G/functions/ffs.adb" "$G/configs/b.1/f1" 2>/dev/kmsg || true
    if [ -e /dev/usb-ffs/mtp/ep1 ]; then
      ln -s "$G/functions/ffs.mtp" "$G/configs/b.1/f2" 2>/dev/kmsg || true
    fi
  fi
}

clean_and_link_adb
mount -t functionfs adb /dev/usb-ffs/adb -o uid=2000,gid=2000 2>/dev/null || true
mount -t functionfs mtp /dev/usb-ffs/mtp -o rmode=0770,fmode=0660,uid=1024,gid=1024,no_disconnect=1 2>/dev/null || true

. /debug_ramdisk/elish618_adb_guardian.sh
