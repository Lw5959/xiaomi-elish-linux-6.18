# 小米平板 5 Pro Wi-Fi · 澎湃 OS 4（Android 17 GKI 6.18.32）v7 正式线刷包

仅适用于 **elish / K81A / M2105K81AC**，澎湃 OS 4（`OS4.0.6.0.XPYCNXM`），Google AOSP ACK `android17-6.18` GKI（`6.18.32-android17-6-elish+`，发行档案：`elish-OS4.0.6.0.XPYCNXM-6.18.32-release-v7`）。不是卡刷包，请勿用于 5G 版或其他机型。

**不必选择屏幕或指纹厂商。** 三个 boot 只区分 Root 方案（Magisk v31.1 / 纯净免 Root / 官方 KernelSU v3.3.2 原生 LKM），共用一个 `vendor_boot.img`。开机时根据 ABL 的面板 ID 自动匹配 CSOT / BOE 与对应触控固件，原厂指纹服务独立识别 FPC / Goodix。目前已在 CSOT + FPC 对照机上完成三种启动镜像（`boot.img` / `boot_noroot.img` / `boot_ksu.img`）RAM 引导与实机全链路验收；BOE 面板、Goodix 指纹仍建议在充分备份后实测。

本归档为 **v7 正式版线刷包**，在 v6 正式版基础上完成了内核基座迁移至 **AOSP ACK `android17-6.18` 官方 GKI + 官方 KernelSU v3.3.2 原生 LKM**、全面清理 4.19 残留 HAL/服务、Venus 硬件视频编码与 DisplayFeature 补齐、**相机点击对焦虚焦根治与 GPU ISP 提速**，以及**浏览器与全系统 120 Hz 深度调度流畅度优化**：
- **Google AOSP ACK `android17-6.18` GKI 内核基座与官方 KernelSU v3.3.2 原生 LKM 模式（`boot_noroot.img` / `boot_ksu.img`）**：
  - 内核升级至 AOSP `android17-6.18` GKI（`6.18.32-android17-6-elish+`），严格对齐官方 KMI ABI（`sizeof(struct module)=1664`、`offsetof(task_struct, pid)=1816`、`KCFI 0x6fbb3035`），直接加载未修改的官方 `android17-6.18_kernelsu.ko`（`242/242` 符号 0 警告匹配，`KSU_VER=32767`，`tainted=12288`）；
  - `boot_noroot.img` 采用完全去 Magisk 的纯净静态 `elish618_bootinit` + 独立 `elish618_resetprop` + 原厂 `u:r:init:s0` 方案，既可直接免 Root 启动，也能直接交由官方 KernelSU Manager 或 Magisk App 原生一键修补；
  - `boot_ksu.img` 由官方 `ksud boot-patch` 直接在纯净 `boot_noroot.img` 上原生修补 `android17-6.18_kernelsu.ko` 生成（安装随包 `KernelSU_v3.3.2_32767-release.apk` 即可管理授权）；同时保留 `boot.img`（Magisk v31.1）兼容既有用户。
- **Windows 线刷脚本全面修复（[deploy/fastboot/*.bat](../deploy/fastboot/)）**：移除此前 `.bat` 中无 BOM UTF-8 中文注释末尾字节 `0x82` 在中文 Windows `cmd.exe`（CP936 / GBK）下吞掉换行导致 `if (` 被合并、脚本直接报 `此时不应有 )。` 退出的致命缺陷；改用纯 7-bit ASCII + `chcp 65001`、用 `for /f` 精确解析 `fastboot getvar` 替代 `findstr /r ...$`（消除纯 LF 输出误判）、改用临时文件收集 `check-upgrade.sh` 结果以兼容空格/括号/中文/`!` 路径，并补齐所有失败路径的明确错误提示与 `--erase-data` 任意参数顺序支持。
- **全面替换 4.19 残留 HAL 与主线硬件驱动补齐**：
  - 原生 AIDL V1 `elish618_power`（`SCHED_FIFO` 实时调度）+ `elish618_memtrack` + `elish618_wifi` / `libelish618_hostapd_shim.so` 全面取代旧版 4.19 `perf-hal`/`memtrack@1.0`；
  - `elish618_codec2` 补齐主线 Venus V4L2 硬件视频编码（`c2.qti.avc.encoder`、`c2.qti.hevc.encoder`，全部 8/8 硬件编解码器在线），实机 1080p30 HEVC + 48 kHz 立体声 AAC 录屏/录像回放解码通过；
  - 新增原生 `displayfeature.default.so` 并合入 [0076](../patches/0076-drm-msm-dpu1-fix-pcc-ctm-transpose.patch)（DPU1 PCC/CTM 转置修复），接管系统色温/色彩风格调节；
  - 合入小米 `millet` 内核冻结监控机制（[0078](../patches/0078-millet-netlink-kconfig-makefile.patch) + [0079](../patches/0079-millet-binder-freezer-signal-hooks.patch)）、`DW9714` 硬件 LSC 阻尼（[0077](../patches/0077-media-i2c-dw9714-enable-lsc-damping.patch)）、可选闭源 `KGSL` 驱动骨架（[0075](../patches/0075-gpu-kgsl-hook-kconfig-makefile.patch)，默认关闭，不影响 Mesa Turnip）、Spectra 480 ICP/BPS/IPE 模块与 HI556 副摄/手写笔反向充板级运行时 DTBO 叠加。
- **相机点击对焦虚焦根治与 GPU ISP 提速（[src/camera/](../src/camera/)）**：
  - 实测查明 `DW9714/CN3927` 启用硬件 LSC 阻尼后在马达坡道运动期间静默丢弃新 I2C 写入的硬件根因（物理 VCM 零回差），改用单次 `VIDIOC_S_CTRL` + 精确 LSC 忙等待门控（`delta * 400 µs + 15 ms`），同步启用 `AF_REGIONS` 点击 ROI 映射、AF 扫描期冻结 AE/TNR 与 5 点抛物线亚步插值；将 GPU ISP Pass 2 双边降噪优化为 13-tap 5×5 菱形 + 硬件 `exp2()`，预览耗时由 `31–33 ms` 降至 `20.8–28.6 ms`。
  - 实机验收：远距/近距点击对焦精准锁定且 3 秒保持零漂移，13MP 后置拍照（`4208×3120`、`386 ms`）、8MP 前置拍照（`3280×2464`、`246 ms`）、1080p30 HEVC 录像及 4 次连续前后摄切换均零花屏、零超时。
- **浏览器与全系统 120 Hz 深度流畅度优化（[elish618_power.c](../src/power/elish618_power.c) + [elish618_allocator.c](../src/graphics/elish618_allocator.c) + [scripts/ramdisk/](../scripts/ramdisk/)）**：
  - 亮屏交互态将 `/dev/cpuset/top-app/cpus` 隔离至 `4-7` 中大核（息屏及省电模式自动切回 `0-7` 核承担待机），将 `foreground` 组 1,600+ 非前台服务线程静息 `uclamp.min` 降回 `0`，并将 `com.android.systemui` 与 `elish618_allocator`（`NI=-8`、6 Binder 线程）划入 `display` / `display-performance`（`4-7` 核、`uclamp 60~82`）；交互提频抬至桶 4（`uclamp=82`、`1000–1200 ms` 覆盖完整平板惯性滑动）并优化 `SurfaceFlinger` `app.duration=12.5 ms`；
  - 将三簇 `schedutil/rate_limit_us` 由 `0` 修正为 `2000`（息屏 `4000`），调频抖动降 77% 并消除 `sugov` 实时抢占；拆分高频硬件中断（`apps_rsc`/`990000.spi`→CPU4、`gpu-irq`→CPU5、`ufshcd`→CPU1）；优化 VM 水位与主动规整（`min_free_kbytes=49152`、`watermark_scale_factor=150`、`compaction_proactiveness=30`，`allocstall` 降 90%、`compact_stall` 降 89%）；守护脚本改用 mksh 零 fork `read` 内建读取，采样窗口脚本开销降至 `0.00 ms`。
  - 全新开机对照实测：小米浏览器首页 `87.3 → 110.9 FPS`（120 Hz `97.3%`、>25 ms 卡顿 `38 → 6` 次 `-84%`），真实网页（IT 之家）`102.7–116.3 FPS`（120 Hz `96.2–98.9%`），B 站重网页 5 个核心渲染线程小核误落率 `23–31% → 0.0%`（`DrawFrames` 峰值 `-73%`、`WebViewFunctor::drawVk` 峰值 `-84%`、`allocateHelper` p95 `-77%`）；控制中心实时模糊 `114.8–117.0 FPS`（120 Hz `98.5%`、`janky(legacy)` `4.10%`、`deq>2ms=0`）；系统桌面 `113.6 FPS`、应用商店 `114.6 FPS`、系统设置 `111.3 FPS`、3D 赛车 `SuperTuxKart` 实景赛道 `119.9 FPS`（1% Low `120.0 FPS`）；全流程 `0` 新增 tombstone。

以下保留 v6 正式版已包含并持续生效的全部核心升级（均已于 v7 回归确认）：
- **Mesa 26.3.3 Turnip（64/32 位源码构建）、全系统 UBWC 3.0 硬件压缩与 A650 GPU 崩溃根治（[0004](../patches/0004-drm-msm-a650-gmem-and-qcom-pon-bootloader-failsafe.patch) + [mesa/0001](../patches/mesa/0001-elish-turnip-26.3.3-android-fixes.patch) + [elish618_gralloc.h](../src/graphics/elish618_gralloc.h) + [drm_display_present.cpp](../src/composer3/drm_display_present.cpp)）**：
  - 升级 Adreno 650 Turnip Vulkan 1.3.363 驱动至 Mesa 26.3.3 并同时提供 64 位与 32 位 `vulkan.adreno.so`，补齐 `elish618` `gralloc`、`BGRA`、64/32 位 `ANGLE` 与 `mediaserver32` 渲染兼容，彻底消除 `mediaserver32` `no suitable EGLConfig` 连崩、`libGLESv2_angle.so GL_CopyImageSubData` 纹理拷贝崩溃及 `onVkDeviceFault` 设备丢失；
  - 移除 [0004](../patches/0004-drm-msm-a650-gmem-and-qcom-pon-bootloader-failsafe.patch) 中遗留的旧 Mesa 25.0 `GMEM_BASE=0x100000` 覆盖（恢复上游 Linux 6.18 A650 `GMEM_BASE=0`），在 Turnip 关闭与 Linux 6.18 `drm_gpuvm` 冲突的 `has_vm_bind` / `has_set_iova`，并修复上游 Mesa 26.3.3 `tu_image.cc` 在 A650 上对 `VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT` + `DRM_FORMAT_MOD_QCOM_COMPRESSED` 遗漏重置 `tile_mode = TILE6_3` 导致 `SystemUI` `VK_ERROR_DEVICE_LOST` 的缺陷；
  - 在 `elish618_allocator` 与 `elish618_composer3`（`drmModeAddFB2WithModifiers`）为纯 GPU/HWC RGBA/RGBX 图层启用高通 **UBWC 3.0（`modifier=0x500000000000001`）** 硬件压缩直出（附带 `persist.elish618.ubwc` 开关），同步将 `debug.sf.earlyGl.sf.duration` 收敛至 `7.5 ms` 并开启 `debug.sf.predict_hwc_composition_strategy=1`；同时在 `elish618_early.sh` 将 `/dev/dri/renderD128` 标记为 `u:object_r:gpu_device:s0`（`0` 条 AVC）并清理 `init.usb.configfs.rc` 启动期重复 symlink 报错。
  - 实机验收（`boot_ksu.img` 持久刷入）：`/sys/kernel/debug/dri/0/framebuffer` 确认主图层全部零报错走 UBWC 3.0 直出（`composer3` 2400 帧中 `98.8%` 走硬件多平面/混合合成）；应用上滑回桌面 RenderEngine 平均耗时由线性模式 `7.416 ms` 暴降至 **`2.924 ms`（-60.6%）**，`sfLongGpuJankyFrames` `33 → 3`、`sfSchedulingJankyFrames` `67 → 3`，`127/131` 帧（**97.0%**）锁定 `8 ms = 120 FPS`；控制中心冷启首次下拉仅 `3` 丢帧（`sfLongGpuJankyFrames=0`），二次下拉 `0` 丢帧；实测 3D 赛车游戏 `SuperTuxKart 1.5` 全程 **120.0 FPS**（`126/126 <=10 ms`），《水果忍者》120 Hz 掉帧率 `0.23%`，抖音 `101.9 FPS`；相机实时预览叠 3 次控制中心模糊压测 `0` `VK_ERROR_DEVICE_LOST`、`0` Fence 阻塞、`0` 新 tombstone、`mediaserver32` 零崩溃。
- **Adreno 650 Vulkan 1.3.363 Compute GPU ISP（[gpu_isp.cpp](../src/camera/gpu_isp.cpp) + [src/camera/shaders/](../src/camera/shaders/)）**：在 `camera.qcom.so` 中通过 `dlopen("libvulkan.so")` 接入 3 阶段 GLSL 450 计算着色器（MIPI RAW10 解包 + 预览 2×2 / 拍照 5×5 Malvar-He-Cutler 去马赛克 + LSC + 白平衡/CCM 后高光去饱和柔肩压缩 + 增益自适应轻亮度/强色度联合双边降噪 + 抗噪 2×2 GPU 并行 Tenengrad AF + 双线性缩放直出 NV12/RGBA8，含 `persist.elish618.cam.gpu_isp` 开关回退），并补齐国内 50 Hz 工频 10 ms 整数倍防频闪曝光量化、6 帧阻尼 3A 与 VCM 柔和分步对焦。实机验收：4208×3120 实时预览稳在 **`17.7–24.9 ms`**（满 30 fps），13MP 满分辨率拍照 **`418.75 ms`**，视觉巡检确认白高光无青绿镶边、近距 `best_dac=435` 编织线与键帽字符清晰锐利。
- **充电限流 10 W 恢复与 67W PPS 双电荷泵真闭环调压（[0071](../patches/0071-power-elish-smb5-icl-fcc-and-chargepump-fixes.patch) + [0074](../patches/0074-power-elish-pps-closed-loop-voltage-ramp.patch)）**：`0071` 恢复 SMB5 正常电流上限（`0x1061=0x3c` 3000 mA FCC、`0x1070=0x55` 4.45 V FV、`0x1370=0x38` 2800 mA ICL）；`0074` 根治此前原装 67W 充电头在固定 `2*vbat+260mV` 电压下因线阻压降电流跌至 `846 mA (~3.6 W)` 的问题，改为 500 ms 实测 `IBUS` + 最高单体 `VBAT` 闭环阶梯调压（严守单体 `<= 4.45 V` / 4425 mV 恒压回落、双泵独立过流/温控降流、退出 PPS 立即恢复 SMB5 并在异常低流时防僵尸自动回退）；内核符号与双电荷泵 `cp-bq2597x-m/s` / 双电量计 `bq27z561-0/1` 在线均已实机核验（67W 峰值功率曲线待接原装 67W 充电头在低电量下实测观察 `dmesg` `PPS loop` 日志）。
- **「音质音效」打不开与杜比/均衡器调节修复（`elish618_early.sh` + `disabled_419_services.txt`）**：恢复原厂 `vendor.dolby.hardware.dms@2.0-service` 及 VINTF 清单，完整保留原厂 `audio_effects.xml`（`libhwdap.so` + MiSound）。实机验收：「音质音效」直接正常打开，实时切换「小米音效 ↔ 杜比全景声」与「均衡器」预设/十段滑块（如「自定义」→「摇滚」）均生效，视觉与日志均无报错，`audioserver` / `dms@2.0` / `com.miui.misound` 稳定常驻。
- **小米激活锁 `cloudsp_fid 参数不能为空 (code: 10016)` 根治（[0072](../patches/0072-qcom-scm-elish-allow-all-stock-signed-tas.patch) + [src/qtee/qseecom/client.c](../src/qtee/qseecom/client.c)）**：取消对 `elish_qseecom` / `qcom_scm` 加载原厂签名 TA 时的固定 `mdt_len` 白名单限制，放行原厂签名 `cardapp`、`fpcenu`、`gfenu` 等 TA 正常加载与签名响应。实机验收：扫码登录小米账号并进入「查找我的平板」全程正常，`mtd@1.3 -> cardapp` 正常返回有效 `fid`（`Response OK, size: 32/64`），不再报 `10016`。
- **内存扩展 6 GB 无限重启根治（[0073](../patches/0073-mm-elish-zram-swap-tables-16m.patch)）**：将 `zram0` 交换表预留上限按 6 GB 内存扩展场景修正并安全封顶（16 MiB），避免开启 `persist.miui.extm.bdsize=6144` 后开机阶段内存分配失败导致反复重启。实机验收：开启 6 GB 内存扩展后连续两轮冷启动均正常进桌面（`extm=6144`、`zram0=6442450944`、`backing=/dev/block/loop46`，冷启 `38–39 s` 完成）。
- **全链路零编译警告构建（`scripts/build-kernel.sh` / `scripts/build-mesa-turnip.sh`）**：常规 Linux 6.18.32 内核、KernelSU v3.3.2 内核、FPC/QTEE 内核模块、全部用户态 HAL 及 64/32 位 Mesa 26.3.3 均以 `0 compiler warnings` 干净编过。

以下保留 v5 与 v4 正式版已包含并持续生效的全部基础修复（已于 v6 回归确认）：
- **主线 Venus 硬件视频解码补齐（`elish618_codec2` AIDL V2）**：基于主线 V4L2 stateful `qcom-venus-decoder` 实现原生 AIDL V2 Codec2 硬件解码服务，补齐 `c2.qti.avc.decoder`、`c2.qti.hevc.decoder`、`c2.qti.vp9.decoder`、`c2.qti.vp8.decoder`、`c2.qti.mpeg2.decoder` 五类高通硬件解码器并经 VINTF 清单正确注册，消除纯软解瓶颈；真机五类编码器硬解验证 5/5 全部通过。
- **低电量自动关机充电进 Fastboot 与多次重启掉 Fastboot 根治（Issue #5，`elish618_bootctrl` + [0069](../patches/0069-power-qcom-pon-disarm-failsafe-after-boot.patch)）**：
  - 新增原生 AIDL V1 `IBootControl/default`（`elish618_bootctrl`），使系统 `update_verifier` 在正常启动后将 GPT `boot_a` 槽位标记为 `successful=1`，彻底终止多次重启后 `slot-retry-count` 耗尽回落 Fastboot 的问题；
  - `0069` 在内核 `qcom-pon` 补齐正常开机完成及离线充电入口解除故障安全锁存（`boot_failsafe_armed=0`），防止低电自动关机后插电重启因锁存的 `mode-bootloader` 误入 Fastboot。
- **5 GHz Wi-Fi 扫描结果缺少 `boottime_ns` 修复（Issue #6，[0068](../patches/0068-wifi-ath11k-set-rx-boottime-ns.patch)）**：在主线 `ath11k` 接收管理帧路径补齐 `rx_status->boottime_ns = ktime_get_boottime_ns()`，修复 5 GHz 热点扫描年龄异常过期与列表不刷新问题。
- **开机首次解锁严重卡顿与 THP 内存抖动根除（`elish618_common.sh` / `elish618_early.sh` / `elish618_adb_guardian.sh`）**：在 `zygote` 启动前将透明大页切换为 `madvise` 并关闭 `defrag` / `khugepaged/defrag`（消除 `CONFIG_TRANSPARENT_HUGEPAGE_ALWAYS=y` 引发的数千次 2 MB 分配回退、5 GB `kcompactd` 搬移与 `allocstall` 卡顿），同步将全局及非冻结 `memcg` `swappiness` 压至 `10`、`watermark_scale_factor=100`、`min_free_kbytes=32768`、`lru_gen/min_ttl_ms=5000` 并关闭 `mimd.reclaim` / `use_boot_compact`。实机冷启首次解锁后 35 秒 `ZRAM` 由 `915 MB` 降至 `2 MB`（`+0` 新增换出、`allocstall=0`、`SystemUI/桌面/SF/system_server` `VmSwap` 全 `0 kB`、`PSI Memory` 峰值由 `4.07%` 降至 `1.13%`）。
- **全局 120 Hz 帧率解锁与横竖屏切换提速（`elish618_common.sh` / `elish618_props.sh` / `elish618_adb.sh` / `elish618_adb_guardian.sh` / `elish618_composer3.cpp`）**：
  - 解除 `ro.surface_flinger.game_default_frame_rate_override=60`、关闭 `persist.sys.smartpower.display.enable`、`ro.display.mimotion`、`persist.vendor.video.dfps` 与 `refresh_rate_switching`，消除 `MirimRefreshRatePolicy` / `MI-SF vsync 60` 降帧；设置横屏快滑实测 `663` 帧仅 `1` 帧超时（99.85% 稳 120 Hz），小米笔记与抖音前台均锁定 `120.00 Hz`；
  - 将 `/dev/cpuctl/display` 提升至 `uclamp.min=60`、`cpu.shares=5120`（与 `top-app` 同级），交互组保底 `uclamp.min=45`（`perfboost=60`），`com.miui.miwallpaper` 纳入空闲 `speed` 编译，`composer3` 增强混合合成吸收；通知栏连续下拉 5 次 `1842` 帧掉帧率 `0.71%`、`Davey!=0`，设置页旋转 RE 均值 `1.386 ms`，桌面旋转 `8 ms` 帧占比 `82.6%`；实测 LPDDR5 内存带宽达 `26.16 GB/s`（`2736 MHz / 5472 MT/s` 满频，未限速）。
- **社区 PR #7 合入（`@GustavMhaler`）**：新增可选的 Pogo 实体磁吸键盘输入法切换脚本（[scripts/optional/](../scripts/optional/)）。
- **开机速度与锁屏横屏切入全面提速（[0070](../patches/0070-f2fs-avoid-enable-checkpoint-16s-stall.patch) + `elish618_common.sh` / `elish618_props.sh` / `elish618_early.sh` / `elish618_adb.sh`）**：
  - `0070` 根治 Linux 6.18 `f2fs_enable_checkpoint()` 中 `nr_pages = dirty / 16` 遇持续后台写入或少于 16 脏页时必等满 `DEF_ENABLE_INTERVAL`（16 秒）超时的问题，直接走同步 `sync_inodes_sb()` 落盘并完整保留 `checkpoint=fs` 回滚保护；刷机/`fastboot set_active` 后首次开机的 `Remount on /data` 由 **`16,104 ms` 降至 `124–157 ms`**（提速超 100 倍），彻底消除进锁屏后僵死竖屏 16 秒及 `OnBootPhase_1000` / `sys.boot_completed=1` 延后；
  - 将开机早期四轮约 500 次串行 `resetprop` 改为零临时文件内置 `printf` + `resetprop -f` / `-n -f` 批量导入，提前拉升非充电开机 CPU/UFS 最低频，并将 60.7 MB 软件人脸模型拷贝异步移至 `post-fs`；同时关闭在 Turnip Vulkan 下每次开机必触发 163–190 次管线未命中的 `service.sf.prime_shader_cache` 预热循环（保留磁盘真实 `ShaderCache`）。实机复测：刷机首启到完成并自动翻横屏由 **`47.18 s` 缩短至 `26.94 s`**（**-20.2 s**），日常普通重启由 **`31.82 s` 缩短至 `26.37 s`**（**-5.45 s**，锁屏出现后约 `0.35 s` 即自动切入横屏）。
- **新增 KernelSU v3.3.2 内核级 Root 版本（`boot_ksu.img`）**：独立编译集成上游 `tiann/KernelSU v3.3.2`（版本号 `32767`，`CONFIG_KSU=y` + `CONFIG_KPROBES=y`）的 Linux 6.18.32 内核与配套签名驱动模块；通过 `elish618_ksu.sh` 在 `post-fs` 阶段独立保留 `resetprop` 并彻底隔离 `magiskd`/`su`，消除与 `ksud` 的模块目录争抢，配套提供 `KernelSU_v3.3.2_32767-release.apk` 及一键线刷脚本（`flash_all*_ksu.{sh,bat}`）。已在对照机完成冷启实测，全部 11 个签名模块、Venus 硬解、120 Hz、原厂指纹/认证链及 `ksud` 钩子均正常工作。

以下保留 v4 正式版已包含并持续生效的全部基础修复（已于 v5 回归确认）：
- **HyperOS `thermal_message` 只读温感兼容与零 `ENOENT` 刷屏（RC91，[0067](../patches/0067-thermal-elish-mi-thermal-message.patch)）**：仅在 `xiaomi,elish` 下注册 `/sys/devices/virtual/thermal/thermal_message`（`/sys/class/thermal/thermal_message`）只读属性 `board_sensor_temp`、`ambient_sensor_temp`、`temp_state`、`sconfig`，直接读取真实主线温区（优先 `skin_therm`、回退 `battery`，单位毫摄氏度，不伪造温度也不干预热保护）；实机消除 `ThermalResourceMonitor` 每 10 秒 `FileNotFoundException` 刷屏（`ENOENT` 归零），`dumpsys scenariorecognition` 机身温度恢复真实读数（`NORMAL`），`IThermal/default` 保持正常。
- **`elish618_touch_settings` 降权与开机零崩溃（RC91，`init.elish618.base.rc`）**：在 `sys.boot_completed=1` 授予 `/sys/bus/spi/devices/spi4.0/power/wakeup` 为 `system:system 0664`，将 `elish618_touch_settings` 改为 `user system` 经 `/system/bin/sh -c "exec /system/bin/app_process64 ..."` 启动；实机确认 `libzygisk.so` 零注入（`maps=NONE`）、双镜像冷启 **0 新 tombstone**，且切换 `double_tap_to_wake` 实时同步 `wakeup` 节点。
- **官方磁吸键盘（Pogo Pin）USB2 Host 与 MCU 上电（RC91，合入 PR #2 @GustavMhaler 并补齐 `vendor_boot` DTB 叠加）**：新增 `sm8250-xiaomi-elish-keyboard.dtsi` 启用 `usb_2` Host、`usb_2_hsphy` 供电与 `gpio155` 上拉，升级 `elish_pogo_kb_mon` 执行 `VDD(GPIO127) → 80 ms → RST(GPIO141) 30 ms` 上电复位时序，并在 `pack-display.mjs` 补齐 `vendor_boot.img` ABL DTB 叠加与节点断言（完整键盘枚举需配合新 `vendor_boot.img`；通用 HID 复合键鼠在原厂设置页的标签显示限制详见 PR #2）。
- **小米灵感触控笔（WGP）8 倍坐标与官方身份识别（RC91，合入 PR #3 @GustavMhaler）**：在 `nt36523_ts` 中将 WGP 笔坐标上限由 2 倍（`3199×5119`）修正为真实 8 倍（`12799×20479`，分辨率 86）并上报 `Vendor=0022 Product=4d80`（同时保留 v4 的压感上限、悬停距离与 `SW_PEN_INSERTED`），实机 `/proc/bus/input/devices` 与 `getevent -lp` 校验一致。
- **整晚卡 97% 充不满与温控保护（[0061](../patches/0061-power-elish-smb5-fv-jeita.patch)）**：在 `elish_chargepump_mon` 通过 PM8150B SPMI regmap 按原厂 `enuma_batterydata` 恢复非 FFC **4.45 V** 浮充上限（`0x1070=0x55`，严守 ≤4.45 V 不超压）、**4.40 V** 自动复充（`0x107e:0x107f=0x584e`）与完整软件/硬件 JEITA 温控（≤-10 ℃ / ≥58 ℃ 停充、48–58 ℃ 降压 4.10 V、`0x1090=0x1f` 硬件 JEITA 保持开启），并处理 `TERMINATE_CHARGE` 假截止卡死；实机已由 97% 平滑恒压充至 **100% Full**（4.441–4.444 V / 28.2–30.8 ℃）。
- **原装 67W 充电器一插即断连根治与满电 67W 图标对齐（[0062](../patches/0062-usb-typec-elish-67w-pd-stability.patch) + [0063](../patches/0063-usb-typec-ignore-pre-attach-hard-reset.patch) + [0064](../patches/0064-power-elish-report-verified-apdo-max.patch) + `pack-display.mjs`）**：
  - `0062` 将 `xiaomi,elish` 的 TCPM `sink-wait-cap-time-ms` 放宽至 `620 ms`、超时先发 `GET_SOURCE_CAP` 再决定是否 Hard Reset，在源端 PDO 未声明 `USB_COMM` 时于 `DR_SWAP` 期间屏蔽 `USB_ROLE_HOST`（既保留 67W Mi-PD UVDM 握手又彻底阻止误切 OTG Hub），并在拔线时清理陈旧 PDO 缓存；
  - `0063` 同步完整 `0056` PDPHY 修复并阻断未建连期（`!rx_enabled` / `!port->attached`）误收 `PMIC_PDPHY_SIG_RX_IRQ` Hard Reset 跳过 `SNK_ATTACHED` 触发 `ERROR_RECOVERY -> PORT_RESET` 的单次断连链路；
  - `0064` 在 `tcpm` 只读统计经小米认证（`port->attached && port->mi_verified`）的 `≤11 V` PPS APDO 最大功率（排除 20 V 笔记本档位），高电量涓流（`vbat > 4.38 V`）或温控区间不切换 PD 合同、不开启双电荷泵，仅只读上报原厂 `67W Max`（`quick_charge_type=4`、`power_max=67`、`apdo_max=67`），拔线或改插电脑 USB 自动清零；
  - **原装 67W 充电头实体机主实测通过**：RC86/RC87 全程零断连、零误切 OTG，`batterysecret` 认证解锁 `PDO 4: 3.6–11 V 6.1 A (67.1 W)`，100% 满电（4.442–4.444 V）下直出原厂 `67W Max`（`MiuiChargeManager mChargeSpeed=3`）且双电荷泵 `SC8551A` 严格保持 `online=0`、PD 合同维持固定 `9 V / 3 A`。（低于 90% 电量时的真实双电荷泵高功率直充曲线待低电量充电时补充实测。）
- **120 Hz 流畅度、`composer3` EBUSY 与冷解锁卡顿根治（RC83–RC85）**：在 `elish618_composer3` 提交前先无阻塞检测并排空上一帧 `prev_out_fence` 消除无效 `-EBUSY` ioctl 与 CRTC 锁竞争，并在 `present_fd < 0` 时防护 `ReleaseFences` 不向非空 AIDL 描述符写入 `-1`；按横屏线性 `ROT_90` RenderEngine 实测耗时将 `debug.sf.earlyGl.sf.duration` 调优至 `12.5 ms`，保持 AOSP/HyperOS 4 默认双滤波 `kawase2`（A/B 实测证实旧版 `kawase` 会在冷解锁 2560×2560 线性 `PassBlur` 上导致 `drm_sched-ring0` GPU 围栏卡死 5.7–7.6 s）；同时 `elish618_adb_guardian.sh` 跳过已是 `status=speed` 的系统包并移出无 DEX 的原生桌面，消除息屏后 `MiuiSystemUI` 23 s / 443 MB 重复 `dex2oat64` 风暴。对照机实测：冷解锁 137 ms 显屏、916 ms 桌面动画完成且零围栏超时，横屏桌面 8×160 ms 混合合成掉帧降至 **35/516（6.78%）**，设置 **0/438（0.00%，98.2% 稳 8 ms）**，抖音 **2/268（0.75%，全硬件平面）**，2400 帧仅 `ebusy=2`（0.083%），息屏 18 s 后 `dex2oat=0`。
- **侧边指纹供电/复位/唤醒对齐原厂（`src/qtee/fpc/`）**：按原厂 `fpc1540.ko` 补齐 `L4C 1.8 V` 高性能模式（`regulator-allow-set-load` / 100 mA）、上电时序内标准 `hw_reset` 脉冲及 `fpc_irq` 条件唤醒锁（移除错误清零 `fingerdown_wait`），保持 FPC/Goodix 自动识别与 `L4C 1.8 V` / `L10A 3.0 V` 电源互斥；机主实测全新 26 步录入全程零脏污/重复报错，且拔掉电脑供电（排除交流共模接地噪声影响电容式信噪比）后锁屏指纹解锁恢复正常，仅缺 Goodix 实物待补测。
- **蓝牙外设 HID 连接卡死与无输入根治（`elish618_bluetooth` + VINTF）**：补齐 HyperOS 4 `libbluetooth_jni.so` 在打开蓝牙 HID 设备时阻塞等待的 AIDL V1 `vendor.xiaomi.hw.touchfeature.ITouchFeature/default` 兼容接口；机主实测机械蓝牙键盘已可正常配对并输入文字（触控板手势与睡眠重连仍待带触控板实物复测）。
- **蓝牙耳机 A2DP 软件编码无声、视频卡顿与 15 秒强制断连根治（RC90，`elish618_bt_audio.sh` + `init.elish618.base.rc`）**：
  - 查明 `OS4.0.6.0.XPYCNXM` `/apex/com.android.bt/lib64/libbluetooth_jni.so` 中 `LHDCv2/v3/v5` 的软件编码函数均为纯 DSP offload 空桩（`send_frames` 直接 `ret`），软件 A2DP 模式下支持 LHDC 的耳机默认协商 `LHDCv5` 会导致 FMQ 8 KiB 队列写满并按 1000 ms 阻塞 `AudioFlinger`，造成耳机无声及抖音等视频播放时钟停滞；
  - 同步查明 `a2dp_encoding.cc::ack_stream_started` 的 HIDL 分支（`0x7f85c4`）遗漏了 `btif_av_cancel_start_suspend_timer()`（仅 AIDL 分支调用），导致播放满 15 秒必触发 `btif_av_start_suspend_timer_timeout` 强制断开 A2DP（`BTA_AvClose`）；
  - 在 `on load-bpf-programs`（`perform_apex_config` 完成 APEX 挂载之后、`zygote` 分叉 mount namespace 之前）通过 SHA-256 严格校验的 10 字节内存修补并 bind-mount `libbluetooth_jni.so`：跳过无软件编码器的 `LHDCv2/v3/v5`（仅保留真实软件编码器 `aptX/AAC/SBC`），并在 HIDL `ack_stream_started` 补齐 15 秒看门狗取消调用；
  - 对照机 RC90 双镜像实测：`Xiaomi 耳夹式耳机` 冷启自动直连 `AAC`（44.1 kHz / 16-bit 立体声），抖音持续播放 24 秒全程 **827/827 帧 / 3,387,392 字节 PCM** 零丢包、零下溢、零 `overflow`、零 15 秒断连，视频流畅渲染 3947 帧（卡顿 0.38%）。
- **Windows 11 高速 MTP 稳定修复（[0065](../patches/0065-usb-dwc3-elish-disable-usb2-gadget-lpm.patch) + [0066](../patches/0066-phy-qcom-snps-elish-usb2-hs-tuning.patch)）与 OTG / LSPosed 功能级验收**：
  - `0065` 对 `xiaomi,elish` 启用 `snps,usb2-gadget-lpm-disable`（`DCFG.LPMCap=0`、`bcdUSB=0x0200`），消除 `sm8250.dtsi` 关闭 PHY L1 休眠后仍向主机宣告 LPM 能力导致的 Windows xHCI L1 异常挂起；
  - `0066` 按原厂 `elish` DTBO（`fragment@142`）在 `phy-qcom-snps-femto-v2` 中仅对 `xiaomi,elish` 的 Type-C `usb2_phy0`（`0x088e3000`）恢复原厂 480 Mbps 眼图补偿序列（`0x6c=0x67`、`0x70=0x28`、`0x74=0x73`），补偿 FSA4480 开关与平板走线损耗；
  - **Windows 11 物理机（`10.0.26200 MTPClassDriver`）实测通过**：主板后置直出 USB 口下（部分机箱前置延长口 480 Mbps 衰减过大，建议优先使用主板直出或高品质数据线），默认 `max_speed=super-speed-plus` 与 `high-speed` 480 Mbps 均在 1 秒内 `CONFIGURED / On`，拔插不再弹出“无法识别的 USB 设备”，通知栏正常手动切换“传输文件”，双向/重复高速复制 APK（`666.apk`、`Magisk-v31.1.apk`）全程零 `Operation Canceled`；
  - macOS 原生 `IOKit/IOUSBLib` 实测 `mtp,adb` / 纯 `mtp` / `ptp,adb` 双向读写删除通过；实体 OTG U 盘（联想 `Thinkplus MU251` 31.5 GB FAT32）实测 Type-C 主机切换、`xhci` 枚举、`fsck_msdos`、`/storage/1B3D-111B` FUSE 挂载、媒体扫描与卸载恢复通过；Magisk 31.1 + `ZygiskNext v1.5.3` + `LSPosed v2.2.3 (7982)` 实现完整“已激活”（含 `HyperOS Runtime` `hyos_spawner`、`artd`、`installd` 注入），并通过 `IAmNotADeveloper 1.7.0` 与 `DisableFlagSecure 5.0.1` 跨重启真实注入验证。
- **已知边界与后续独立拆出项（8 项）**：BOE 面板与 Goodix 指纹模组实物复测、实体蓝牙触控板睡眠重连、手写笔侧边 IDT P9418 反向 5V 磁吸无线充守护（独立安全专项）、持久刷入后的关机充电与保数据全流程演练、低电量（<80%）67W 双电荷泵直充曲线及离电整晚长稳追踪。刷机前务必备份个人数据。

## 刷机前

- 确认 Bootloader 已解锁，备份个人文件和应用数据，准备好绑定的小米账号。刷入后不要重新锁定 Bootloader。
- 在电脑上安装 Android SDK Platform-Tools，确认能在终端运行 `adb`、`fastboot`。完整解压压缩包，保留所有文件的相对位置。
- 核对下载文件的 SHA-256。解压后可在包内执行 `shasum -a 256 -c SHA256SUMS.txt`，Linux 可用 `sha256sum -c SHA256SUMS.txt`。如有不一致，请停止刷入。
- 保数据升级时请从**原系统正常开机**，不要先临时引导或进入 Fastboot。用原密码解锁，开启 USB 调试并确认授权。只连接一台平板。在解压目录使用终端（Windows 使用 cmd）运行 `adb shell -T sh < check-upgrade.sh` 可单独只读检查，不会重启或刷写。该检查不能确认历史密钥来源或排除所有快照合并状态。
- 当前保数据入口不支持从已加密或加密状态不明的系统直接迁移。若因加密档案不符而停止，继续使用原系统并备份数据，不要修改系统属性、移除锁屏或尝试清空脚本。
- 若提示认证进程不稳定，请先正常重启原系统并完成首次解锁。若仍提示认证路径不符、无法读取状态或分区没有直接映射到 `super`，请停止操作。在原系统确认没有待重启的更新、没有正在合并的快照；不要手动取消合并、切槽或删除凭据来绕过检查。
- **仅清空安装**需要先关机，按住电源键和音量下键进入 Fastboot。保数据入口会自动检查原系统、按同一 USB 序列号重启进入 Fastboot 并继续刷写。两种入口都核对机型与解锁状态。保数据还要求 A 槽，不能为了通过检查手动切槽。

## 选择一个脚本

**保数据按兼容条件判断，支持同源 v3 / v4 / v5 / v6 直接升级到 v7。** 旧版没有标记时，仅接受已知 OS4.0.6.0.XPYCNXM / 6.18.32-elish 基线；新版须匹配 `k81a-qti-f2fs-a1`，且来源代数不得高于目标（v7 目标代数为 `7`，放行 v3/v4/v5/v6/v7，阻止向旧代降级）。两条路径均核对原厂认证服务、用户解锁、虚拟 A/B、七个逻辑分区和数据挂载。软件凭据、无法解锁、来源不明或正在合并更新时请停止。`--from-v3` 只是 `--keep-data` 的旧别名，同样执行检查。检查不迁移密码或应用密钥。

| 用户数据 | Root | macOS / Linux | Windows |
| --- | --- | --- | --- |
| 保留 | Magisk v31.1 | `./flash_all_except_storage.sh --keep-data` | `flash_all_except_storage.bat --keep-data` |
| 保留 | KernelSU v3.3.2 (LKM) | `./flash_all_except_storage_ksu.sh --keep-data` | `flash_all_except_storage_ksu.bat --keep-data` |
| 保留 | 纯净免 Root | `./flash_all_except_storage_no_magisk.sh --keep-data` | `flash_all_except_storage_no_magisk.bat --keep-data` |
| **清空** | Magisk v31.1 | `./flash_all.sh --erase-data` | `flash_all.bat --erase-data` |
| **清空** | KernelSU v3.3.2 (LKM) | `./flash_all_ksu.sh --erase-data` | `flash_all_ksu.bat --erase-data` |
| **清空** | 纯净免 Root | `./flash_all_no_magisk.sh --erase-data` | `flash_all_no_magisk.bat --erase-data` |

在解压目录中运行所选命令，不传 `--panel`。不带确认参数时脚本会停止。MiFlash 不会自动传递这些参数，请使用命令行。**不要为解决保数据入口报错而改用清空命令**。不要在升级快照合并过程中操作。

两类入口都会固定 USB 序列号。需要指定设备时，在确认参数后追加一次 `-s 序列号`。保数据预检要求 ADB 正常退出且末行是 `ELISH_KEEP_DATA_CHECK_OK`，中断时不会重启。进入 Fastboot 后约 60 秒仍未找到同一设备会停止，尚未写入；此时检查驱动与线缆，长按电源键返回原系统，从解锁和预检重新开始。若已开始写入，不要按此方法强制重启。

脚本写入启动和系统分区并激活 A 槽。保留数据入口跳过 `userdata` 和 `metadata`，**清空入口会擦除全部用户数据、在电脑端生成 F2FS 并重写 metadata**。只有清空入口需要 `fastboot` 同目录的 `make_f2fs`（Windows 为 `make_f2fs.exe`）。不要仅擦除后启动，系统不会自动补做格式化。清空流程未在实机验收。刷写过程中不要拔线。出现错误时请保留终端输出，停止后续操作。

同源 v3 优先在电量充足、备份可用时用 `fastboot boot images/boot.img`（免 Root 选 `images/boot_noroot.img`）临时引导。重启即可退出临时内核，但不会撤销已安装的 Magisk 模块或应用状态，也不更新 `super` 和 `vendor_boot`，不能验收关机充电权限或完整升级。

**临时引导后黑屏或失联**：先短按一次电源键，记录时间和画面，再检查 `adb devices` 和 `fastboot devices`。仅 USB 失联不等于关机。若 ADB 在线，先采集下方诊断摘要；若已进入 Fastboot 且此前只做过临时引导、未写入任何分区，确认只连接该设备后用 `fastboot reboot` 返回原系统。若按键无响应且电脑无法识别，确认没有写入任务时再长按电源键重启。异常复位后可能进入 Fastboot，不能仅凭这个画面认定崩溃原因。恢复后避免连续重启，以免覆盖上一轮日志。

若已持久升级后出现黑屏或解锁循环，不要删除锁屏数据库、密钥库或恢复出厂设置；核实原版本与备份，使用原来匹配的启动镜像和系统分区恢复。B 槽没有完整系统，不能直接切换回退。

## 首次开机与使用限制

发生意外关机后，恢复开机并解锁，尽量在再次重启之前从包内终端运行 `adb shell -T sh < diagnose-shutdown.sh`（Windows 使用 cmd）。脚本只读，筛选上次控制台、关机和重启摘要，不导出完整日志。没有记录不代表没有异常；如有临界电量提示，先保证安全，不要反复开机复现。

如果是解锁后桌面消失又重新出现，请在**重启前**运行同一命令。`current_home` 只列当前日志中能确认属于桌面的进程和组件事件；`missing_widget_id` 表示尚未取得组件 ID，不能单独证明退出原因。`current_control` 和 `current_last_wake` 仅描述本次启动，不能用当前中断编号推断上一次失联的原因。

若出现开机动画后回到锁屏，`current_sf_abort` 会筛选 SurfaceFlinger 的纹理创建失败时间、尺寸和格式。请说明当时正在解锁、移动指针还是播放视频；格式本身不能确定是哪个应用引起。完整重启可能清除这部分记录。

- 首次启动可能需要用绑定的小米账号激活。请设置并记住锁屏密码。使用 USB 调试时，首次连接需在平板上确认授权。
- 带 Magisk Root 版本可安装随包提供的 `Magisk-v31.1.apk`；KernelSU 版本可安装随包提供的 `KernelSU_v3.3.2_32767-release.apk`（如从 Magisk 切换至 KernelSU，建议先移除冲突的 Magisk 专有模块，Zygisk 能力可改用 ZygiskNext / ReZygisk）；纯净免 Root 版本使用独立静态 `elish618_bootinit` + `elish618_resetprop` 释放主线 HAL，不含任何 Magisk/Root 组件。
- 本移植系统关闭了 AVB 校验，SELinux 处于 Permissive 模式，用户数据未启用文件级加密。请勿将本机用于存放敏感数据。
- 指纹使用原厂认证服务。人脸解锁采用 2D 软件比对，未接入 TEE，不能用于支付认证。相关开源许可见 `FACE-LICENSES.txt`。
- 启动画面切换可能短暂黑屏。原生分辨率支持 120 Hz，部分应用开关动画仍会掉帧。低电量关机充电和长时间待机后的唤醒尚未完整验证。
- RC70–RC85 启用 SM8250 DPU 多平面硬件叠加与混合合成、`SCHED_FIFO`/大核绑核、`page-cluster=0`/`lru_gen/min_ttl_ms=1000`，补齐提交前 `prev_out_fence` 预排空、`present_fd < 0` `ReleaseFences` 防护、`earlyGl=12.5 ms` 与 `kawase2` 双滤波模糊，并消除息屏后 `MiuiSystemUI` 重复 `dex2oat64` 占用。RC85 对照机实测：冷解锁 137 ms 显屏、零 GPU 围栏超时，设置 6×160 ms 快滑掉帧 0/438（0.00%，98.2% 稳在 8 ms，`averageFrameDuration` 0.053 ms），抖音快滑切视频 2/268（0.75%，全硬件平面），横屏桌面 8×160 ms 混合合成掉帧降至 35/516（6.78%，`averageRenderEngineTiming` 4.578 ms），2400 帧仅 `ebusy=2`（0.083%）；红果首次冷启后台 GC 期立即切设置仍可能出现偶发长帧，开机动画仍可能短暂定帧。仅临时引导时，正常重启即可退出这项调度调整。
- 无线网络：RC72–RC80 修复原厂 `wpa_supplicant` `COUNTRY XX` 私有 ioctl、关闭 `ath11k` 802.11d 劫持、解除默认 `US` 交集与恢复期默认国家码覆盖（0055、0058），并在 RC80 启用 QCA6390 `s2idle` 真 WoW 挂起/恢复（0059）。实测多轮真实 `s2idle` 息屏全程零断连（`carrier_down_count` 不增）、唤醒后 0% 丢包，中国区完整开放 2.4G CH1–13 与 5G CH36–64 / 149–165；实测 2.4 GHz 便携式热点可正常开启并自动回连 STA，5 GHz 热点因主线 `ath11k` 缺少高通私有 Vendor WifiHal 国家码接口暂不支持。异常丢链兜底补扫仍保留。
- 视频：修正 YV12 行距、NV12/YV12 渲染能力上报及系统等待不存在的 AIDL Widevine 服务的问题，仍使用原厂 HIDL 插件。实测红果短剧连续 16 次切集/回看、抖音连续换片与 24 秒播放全部动态出画、44.1 kHz 立体声音轨正常、0 次 EGL 12300 与 0 崩溃，扫码登录及冷启动保留登录态已核验。NV12 请求 GPU 写入与 NV21 GPU 导入仍按硬件限制拒绝。
- 音频：机主确认外放清晰。主声卡由系统先混音再送出，已核对视频和第二条音轨并发时的播放节奏；RC90 已在软件 A2DP 路径屏蔽无软件编码器的 `LHDCv2/v3/v5` 空桩并补齐 HIDL 15 秒定时器取消，实测蓝牙耳机直连 AAC 持续播放 24 秒零断连零丢包并经机主实听确认正常。有线耳机插拔、充电器插拔和其他硬件批次仍需复测。
- USB：RC71–RC73 修复 ConfigFS `UDC="none"` 解绑，实测 `adb ↔ mtp,adb ↔ 纯 mtp ↔ adb` 往返切模零 `UDC busy`，纯 MTP（`0x2717:0xff40`）与 `mtp,adb`（`0x2717:0xff48`）均具备 `MS OS 1.0 CompatID=MTP`；RC88–RC89 合入 `0065` 关闭 USB2 Gadget LPM 及 `0066` 恢复原厂 Type-C HS-PHY 眼图调优，已在 Windows 11 物理机主板直出口完成 480 Mbps 高速 MTP 热插拔、通知栏切模与重复大文件复制验收，并在实机完成 OTG FAT32 U 盘挂载、扫描与拔出恢复验收；RC91 合入 PR #2 / PR #3 启用第二路 `usb_2` Host（Pogo 磁吸键盘，需刷入新版 `vendor_boot.img`）与 WGP 手写笔 8 倍坐标/`0022:4d80` 识别。注：macOS 无内置 MTP 驱动，未开启 OpenMTP / Android File Transfer 发起 `GetDeviceInfo` 握手满 10 秒时平板会弹出“电脑暂时无法使用传输文件”提示，属系统正常超时提醒；Windows 端如遇机箱前置面板延长口信号衰减，请改插主板后置直出 USB 口或更换短线。低电量 67W 直充曲线、蓝牙触控板与本机实测 Pogo/手写笔实物仍需复测。无线频规库许可见 `WIRELESS-REGDB-LICENSE.txt`。
- 指针：RC43 修复触控板显示 BGRA 指针时引发的系统软重启。已用虚拟设备在系统界面验证滚动与点击；实体蓝牙配对及睡眠重连尚未验收。
- 办公：RC53 起，主用户解锁且 MSLg 服务运行时，对下载和文档目录顶层写入或移入的 DWG、DXF、DOC(X)、XLS(X)、PPT(X) 请求 Android 更新单文件索引。已验证触控编辑 DWG 后按新索引重开。子目录、其他用户、Windows 端刷新及原生 CAJ 尚未验收。
- 内存：RC54 在 elish 启用 zram0 时尝试提前准备至多 12 MiB 交换表，减少内存回收期间的临时分配。仍需复测首次解锁后的多应用启动和长时间使用。只做临时引导时，正常重启可退出这两项调整，不会撤销已经保存的文档或索引更新。
- 反馈请附版本、时间和复现步骤，勿上传登录二维码、验证码、账号、密钥或未经处理的完整日志。
- 遇到异常关机，恢复开机后尽快在含 `diagnose-shutdown.sh` 的目录（源码在 `scripts/`）用终端运行 `adb shell -T sh < diagnose-shutdown.sh`，Windows 用 cmd。仅需已授权的 USB 调试，不需 root。提供事发时间附近的摘要，以及是否手动重启、是否插线。`last_sample` 只列最后一次有更新的字段，不是关机瞬间测量；日志缺失不代表没有故障。

## 赞赏支持

本项目完全免费开源，如本移植包帮到了你，欢迎自愿赞赏支持后续维护与外设适配：

<img src="images/sponsor-wechat.jpg" alt="微信赞赏码" width="240" />
