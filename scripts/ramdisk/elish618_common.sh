#!/system/bin/sh
# early-init 和文件系统挂载后都要应用这组属性。阶段独有的设置留在调用方。
# 使用内置 printf（不依赖 mksh heredoc 所需的 /data/local/tmp）生成属性文件，
# 并通过 resetprop -f / -n -f 批量导入，避免逐条 fork+exec 数百次阻塞 init 启动链路。
elish_prop() {
  /debug_ramdisk/resetprop "$@" 2>/dev/null || true
}

if [ "${ELISH_COMMON_FUNCS_ONLY:-0}" != "1" ]; then
mkdir -p /dev/elish618_ov 2>/dev/null || true

if [ ! -s /dev/elish618_ov/elish_common.prop ]; then
  # Android 17 在 ro.vendor.api_level<=202403 时默认回落 hidl，显式切至 aidl 以发现 Venus 硬件解码与软件编解码；
  # 关闭 HyperOS 启动期合成着色器预热循环（Turnip Vulkan 下每次开机触发百余次未命中并阻塞 SF 4–7 秒），
  # 保留 /data/misc/surfaceflinger 真实磁盘 ShaderCache 与 EnhanceVkPipelineCache；
  # 解除 60fps 游戏帧率覆写与 MiMotion 动态降帧，保持 120Hz 与 kawase2 双滤波毛玻璃。
  printf '%s\n' \
    'debug.stagefright.ccodec=4' \
    'debug.stagefright.c2inputsurface=-1' \
    'media.c2.hal.selection=aidl' \
    'audio.deep_buffer.media=false' \
    'ro.hardware.egl=angle' \
    'persist.graphics.egl=angle' \
    'ro.hardware.vulkan=adreno' \
    'debug.angle.feature_overrides_disabled=supportsSwapchainMaintenance1' \
    'debug.angle.feature_overrides_enabled=forceInitShaderVariables' \
    'debug.sf.nobootanimation=0' \
    'persist.sys.boot_audio.enabled=0' \
    'persist.sys.bootanim.play_sound=0' \
    'ro.config.PlayBootsound=0' \
    'ro.sf.support_privacy_shield=false' \
    'ro.boot.verifiedbootstate=green' \
    'ro.boot.flash.locked=1' \
    'ro.boot.vbmeta.device_state=locked' \
    'ro.secureboot.lockstate=locked' \
    'ro.boot.veritymode=enforcing' \
    'debug.renderengine.backend=skiavkthreaded' \
    'service.sf.prime_shader_cache=false' \
    'ro.hwui.use_vulkan=true' \
    'vendor.gralloc.disable_ubwc=1' \
    'ro.surface_flinger.has_HDR_display=false' \
    'ro.surface_flinger.protected_contents=false' \
    'ro.surface_flinger.use_color_management=false' \
    'ro.surface_flinger.use_content_detection_for_refresh_rate=false' \
    'ro.surface_flinger.enable_frame_rate_override=false' \
    'ro.surface_flinger.refresh_rate_switching=false' \
    'ro.surface_flinger.game_default_frame_rate_override=120' \
    'debug.graphics.game_default_frame_rate.disabled=true' \
    'ro.surface_flinger.set_touch_timer_ms=0' \
    'ro.surface_flinger.set_idle_timer_ms=0' \
    'vendor.display.enable_optimize_refresh=0' \
    'vendor.display.disable_dynamic_sf_idle=1' \
    'ro.vendor.mi_sf.tp_idle_45hz=false' \
    'ro.vendor.mi_sf.new_dynamic_refresh_rate=false' \
    'debug.sf.enable_advanced_sf_phase_offset=0' \
    'debug.sf.enable_gl_backpressure=0' \
    'debug.sf.disable_backpressure=0' \
    'debug.sf.predict_hwc_composition_strategy=1' \
    'debug.sf.use_phase_offsets_as_durations=1' \
    'debug.sf.late.sf.duration=5500000' \
    'debug.sf.early.sf.duration=6500000' \
    'debug.sf.earlyGl.sf.duration=7500000' \
    'debug.sf.late.app.duration=12500000' \
    'debug.sf.early.app.duration=12500000' \
    'debug.sf.earlyGl.app.duration=12500000' \
    'ro.vendor.display.default_fps=120' \
    'ro.vendor.dfps.enable=false' \
    'ro.vendor.smart_dfps.enable=false' \
    'persist.vendor.dfps.level=120' \
    'ro.surface_flinger.supports_background_blur=1' \
    'debug.renderengine.blur_algorithm=kawase2' \
    'persist.sys.background_blur_supported=true' \
    'persist.sys.background_blur_status_default=true' \
    'persist.sys.background_blur_setting=1' \
    'persist.sys.background_SFAnimation_refreshRate=120' \
    'persist.sys.sf.hwblur.enable=false' \
    'persist.sys.background_qcom_blur=false' \
    'persist.sys.bionic_material_supported=true' \
    'persist.sys.add_blurnoise_supported=false' \
    'persist.sys.sf.dynamic.log=0' \
    'persist.debug.dfx_blur_log=false' \
    'persist.sys.wm.debug.sc.tx.dog_fooding=false' \
    'ro.miui.support_prune=false' \
    'ro.display.mimotion=false' \
    'ro.display.mimotion2=false' \
    'persist.sys.computility.version=2025' \
    'persist.sys.computility.cpulevel=6' \
    'persist.sys.computility.gpulevel=6' \
    'persist.sys.computilityV2.version=2026' \
    'persist.sys.computilityV2.cpulevel=4' \
    'persist.sys.computilityV2.gpulevel=4' \
    'persist.sys.computilityV2.devicelevel=4' \
    'persist.sys.trim_rendernode.enable=false' \
    'persist.sys.trim_rendernode_check.enable=false' \
    'ro.hwui.texture_cache_flushrate=0.0' \
    'ro.hwui.texture_cache_size=144' \
    'ro.hwui.layer_cache_size=96' \
    'persist.miui.home_sf_anim=true' \
    'ro.launcher.blur.appLaunch=0' \
    'ro.vendor.qspm.enable=false' \
    'persist.sys.perfdebug.monitor.enable=0' \
    'persist.sys.miui_scout_enable=false' \
    'persist.sys.stability.scout.enable=false' \
    'persist.sys.stability.litescout.enable=false' \
    'persist.sys.stability.scout.check_frozen=false' \
    'persist.sys.sysrqOnAnr_D_state=false' \
    'ro.lmk.use_minfree_levels=false' \
    'ro.lmk.psi_complete_stall_ms=700' \
    'ro.lmk.psi_partial_stall_ms=70' \
    'ro.lmk.swap_free_low_percentage=10' \
    'ro.lmk.thrashing_limit=100' \
    'ro.lmk.thrashing_limit_decay=10' \
    'ro.lmk.kill_timeout_ms=100' \
    > /dev/elish618_ov/elish_common.prop
fi

if [ ! -s /dev/elish618_ov/elish_common_n.prop ]; then
  # 仅在本次启动内存中覆写，不写入 /data/property，保留原机持久配置。
  printf '%s\n' \
    'persist.graphics.game_default_frame_rate.disabled=true' \
    'persist.sys.smartpower.display.enable=false' \
    'persist.sys.smartpower.limit.normal.max.refresh.rate.enable=false' \
    'persist.vendor.video.dfps=false' \
    'persist.vendor.video.dfps.level=120' \
    'persist.sys.mimd.reclaim.enable=false' \
    'persist.sys.use_boot_compact=false' \
    'persist.sys.perfdebug.monitor.enable=0' \
    'sys.mem.swappiness_on_launcher=30' \
    'sys.mem.swappiness_on_start=30' \
    > /dev/elish618_ov/elish_common_n.prop
fi

elish_prop -f /dev/elish618_ov/elish_common.prop
elish_prop -n -f /dev/elish618_ov/elish_common_n.prop

elish_prop --delete debug.sf.high_fps_early_gl_phase_offset_ns
elish_prop --delete debug.sf.high_fps_early_phase_offset_ns
elish_prop --delete debug.sf.high_fps_late_app_phase_offset_ns
elish_prop --delete debug.sf.high_fps_late_sf_phase_offset_ns
elish_prop --delete debug.sysui.screenshot_blur

# 任一非空过滤器都会开启事务栈调试。只在内存中清除旧版占位值，保留用户的调试条件。
for tx_filter in persist.wm.debug.sc.tx.log_match_call persist.wm.debug.sc.tx.log_match_name; do
  if [ "$(/debug_ramdisk/resetprop "$tx_filter" 2>/dev/null)" = "__elish_off__" ]; then
    elish_prop -n "$tx_filter" ""
  fi
done
fi

# 文件系统挂载阶段可能刚刚加载 ashmem，按当前节点选择实现。
elish_memory_props() {
  mkdir -p /dev/elish618_ov 2>/dev/null || true
  if [ -e /dev/ashmem ]; then
    printf 'sys.use_memfd=false\npersist.sys.use_memfd=false\n' > /dev/elish618_ov/elish_mem.prop
  else
    printf 'sys.use_memfd=1\npersist.sys.use_memfd=true\n' > /dev/elish618_ov/elish_mem.prop
  fi
  elish_prop -f /dev/elish618_ov/elish_mem.prop
}

# 平衡 6GB RAM 的透明大页、kswapd 水位与 MGLRU 换页策略：
# - THP 设为 madvise 且关闭 defrag，避免主线 CONFIG_TRANSPARENT_HUGEPAGE_ALWAYS=y 引发大量 2MB 大页分配与 allocstall；
# - swappiness=30 + min_ttl_ms=1000 允许重负载 Vulkan（如 GravityMark 占用 2GB+ 不可回收 GEM Shmem）时
#   及时将后台冷匿名页换出到 6GB ZRAM，避免挤压文件页触发 lmkd 误杀前台应用；
# - min_free_kbytes=49152 + watermark_scale_factor=150 + compaction_proactiveness=30 保留 ~200MB 异步空闲水位
#   并由 kcompactd 提前整理 order-2/3 连续页，大幅降低滚动与纹理分配触发的同步 allocstall / compact_stall。
elish_apply_vm_tuning() {
  echo madvise > /sys/kernel/mm/transparent_hugepage/enabled 2>/dev/null || true
  echo never > /sys/kernel/mm/transparent_hugepage/defrag 2>/dev/null || true
  echo 0 > /sys/kernel/mm/transparent_hugepage/khugepaged/defrag 2>/dev/null || true
  echo 0 > /proc/sys/vm/watermark_boost_factor 2>/dev/null || true
  echo 49152 > /proc/sys/vm/min_free_kbytes 2>/dev/null || true
  echo 150 > /proc/sys/vm/watermark_scale_factor 2>/dev/null || true
  echo 30 > /proc/sys/vm/compaction_proactiveness 2>/dev/null || true
  echo 0 > /proc/sys/vm/page-cluster 2>/dev/null || true
  echo 30 > /proc/sys/vm/swappiness 2>/dev/null || true
  echo 5 > /proc/sys/vm/dirty_background_ratio 2>/dev/null || true
  echo 15 > /proc/sys/vm/dirty_ratio 2>/dev/null || true
  echo 10 > /proc/sys/vm/stat_interval 2>/dev/null || true
  echo 1000 > /sys/kernel/mm/lru_gen/min_ttl_ms 2>/dev/null || true
  for mswp in /dev/memcg/memory.swappiness \
              /dev/memcg/system/memory.swappiness \
              /dev/memcg/apps/memory.swappiness \
              /dev/memcg/game/memory.swappiness \
              /dev/memcg/camera/memory.swappiness \
              /dev/memcg/protected-app/memory.swappiness \
              /dev/memcg/protect_memcg_*/memory.swappiness; do
    [ -f "$mswp" ] && echo 30 > "$mswp" 2>/dev/null || true
  done
}
