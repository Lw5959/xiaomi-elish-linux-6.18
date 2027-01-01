# 小米平板 5 Pro Wi-Fi · elish

[English](README.en.md) · [刷机教程](docs/FLASHING.md) · [发行说明](docs/RELEASE.md) · [v4 目标](GOAL.md) · [验收清单](TODO.md) · [硬件与截图](docs/HARDWARE.md) · [构建与刷写](docs/BUILD.md)

本项目将 Linux 6.18.32（AOSP ACK `android17-6.18` GKI）和澎湃 OS 4（Android 17，`OS4.0.6.0.XPYCNXM`）适配到小米平板 5 Pro Wi-Fi。**v7 正式版（`elish-OS4.0.6.0.XPYCNXM-6.18.32-release-v7`）** 不要求选择硬件厂商：同一份 `vendor_boot.img` 由内核按 ABL 面板名自动匹配 CSOT / BOE 与对应触控固件，原厂指纹服务独立识别 FPC / Goodix。

## 当前状态（v7 Release）

- **AOSP `android17-6.18` 官方 GKI + 原生 KernelSU v3.3.2 LKM + 纯净免 Root**：内核升级至 `6.18.32-android17-6-elish+` 并完整对齐官方 KMI ABI，直接兼容未修改的官方 `android17-6.18_kernelsu.ko`（`242/242` 符号 0 警告，`tainted=12288`）；`boot_noroot.img` 采用完全去 Magisk 的 `elish618_bootinit` + `elish618_resetprop` 纯净启动链，支持官方 KernelSU Manager / Magisk 原生修补；同时提供官方 `ksud` 原生修补的 `boot_ksu.img` 与 Magisk `boot.img`，支持同源 v3/v4/v5/v6 `--keep-data` 保数据升级至 v7。
- **浏览器与全系统 120 Hz 深度流畅度优化**：`elish618_power`（`SCHED_FIFO`）亮屏将 `top-app` 隔离至 `4-7` 中大核（息屏/省电自动切回 `0-7`），`foreground` 千余后台服务基线归 `0` 并将 `com.android.systemui` 与 `elish618_allocator`（`NI=-8`）放入 `display`/`display-performance`，`schedutil/rate_limit_us=2000` 消除 4,287 Hz 调频抖动，拆分高频 IRQ、优化 VM 水位并改为零 fork 守护。全新开机实测：小米浏览器首页 `87.3 → 110.9 FPS`（>25 ms 卡顿 `-84%`）、真实网页 `102.7–116.3 FPS`、B 站重网页渲染线程小核误落率 `0.0%`（`DrawFrames` 峰值 `-73%`）、控制中心实时模糊 `114.8–117.0 FPS`（`janky(legacy)` `4.10%`、`deq>2ms=0`）、桌面 `113.6 FPS`、应用商店 `114.6 FPS`、`SuperTuxKart` 实景赛道 `119.9 FPS`。
- **相机点击对焦虚焦根治、Venus 硬编解码与 4.19 残留清理**：根治 `DW9714/CN3927` 硬件 LSC 阻尼期静默丢写导致的对焦后涣散，并优化 GPU ISP Pass 2 双边降噪至 13-tap `exp2()`（13MP 拍照 `386 ms`、8MP 前置 `246 ms`、1080p30 HEVC + AAC 录像及连续切镜零花屏）；`elish618_codec2` 补齐 Venus V4L2 硬件编码（AVC/HEVC，8/8 硬编解码器在线）；接入原生 `elish618_power` / `elish618_memtrack` / `elish618_wifi` / `displayfeature.default.so` + DPU1 PCC 转置修复（`0076`）与小米 `millet` 内核钩子（`0078`/`0079`）。

- **Adreno 650 GPU（Mesa 26.3.3 64/32 位 Turnip）、UBWC 3.0 硬件压缩与全局 120 Hz**：自源码零警告构建 64/32 位 Mesa 26.3.3 `Turnip`（Vulkan 1.3.363），恢复上游 A650 `GMEM_BASE=0`、关闭 `has_vm_bind`/`has_set_iova` 并修复 `tu_image.cc` 对 `MUTABLE_FORMAT` + UBWC 的 `TILE6_3` 布局冲突；在 `elish618_allocator` 与 `elish618_composer3`（`drmModeAddFB2WithModifiers`）全系统启用高通 **UBWC 3.0（`0x500000000000001`）** 硬件压缩直出并将 `earlyGl.sf.duration` 收敛至 `7.5 ms`，同时赋予 `/dev/dri/renderD128` `gpu_device` 标签。实测上滑回桌面 RenderEngine 耗时从 `7.416 ms` 降至 **`2.924 ms`（-60.6%，97.0% 稳 120 FPS）**，控制中心二次下拉 `0` 丢帧，3D 游戏 `SuperTuxKart 1.5` 实景赛道 **120.0 FPS**、《水果忍者》`0.23%` 掉帧，相机叠 3 次控制中心压测 `0` `VK_ERROR_DEVICE_LOST` / `0` 新 tombstone；配合 `THP=madvise`、`swappiness=10` 与 `0070` F2FS checkpoint 优化。
- **Adreno 650 Vulkan Compute GPU ISP、硬件视频解码与杜比音效**：相机 HAL 接入 3 阶段 GLSL 450 Vulkan Compute GPU ISP（RAW10 解包、5×5 Malvar-He-Cutler 去马赛克、白平衡后高光去饱和、增益自适应双边降噪、50 Hz 防频闪 10 ms 量化 AE 与柔和分步 VCM AF），实测 4208×3120 预览 **`17.7–24.9 ms`**（30 fps）、13MP 拍照 **`418.75 ms`**；原生 AIDL V2 `elish618_codec2` 接入主线 Venus V4L2（4K HEVC / 1080p60 H.264 零拷贝硬解通过）；恢复原厂 `dms@2.0` 与 `libhwdap.so`，「音质音效」与「小米音效 ↔ 杜比全景声」/10 段均衡器调节实时生效。
- **启动稳健、67W PPS 闭环快充与 6 GB 内存扩展**：原生 AIDL V1 `IBootControl`（`elish618_bootctrl`）+ `0069` 根治低电量关机及多次重启掉 Fastboot（Issue #5）；`0071` + `0074` 恢复 SMB5 电流上限并为双电荷泵补齐 500 ms `IBUS`/`VBAT` 闭环阶梯调压（严守单体 `<= 4.45 V` 与完整软硬件 JEITA，67W 实充峰值待低电量接原装 67W 充电头观察）；`0073` 修复开启 6 GB 内存扩展（`persist.miui.extm.bdsize=6144`）无限重启，实测连续冷启正常进桌面。
- **小米激活锁、无线、音频与 USB**：`0072` + `elish_qseecom` 放行全部原厂签名 TA（`cardapp`/`fpcenu`/`gfenu`），根治激活设备/查找平板 `cloudsp_fid 参数不能为空 (code: 10016)`，实机扫码登录小米账号并打开「查找我的平板」通过；`0068` 修复 `ath11k` 5 GHz 扫描 `boottime_ns`（Issue #6），2.4 GHz 热点与 `s2idle` 真 WoW 休眠均已验（5 GHz 热点受主线缺少 Vendor WifiHal 国家码接口限制）；蓝牙 A2DP AAC 零断连、Windows 11 480 Mbps 高速 MTP / macOS MTP / 实体 OTG U 盘均通过。
- **认证、Root、外设与社区贡献**：提供 **Magisk 31.1 / KernelSU v3.3.2（`boot_ksu.img`）/ 免 Root** 三种零编译警告启动镜像；支持同源 v3/v4/v5 `--keep-data` 保数据升级至 v6；原厂 QSEECom / Keymaster / Gatekeeper、FPC1540 侧边指纹、2D 软件人脸、蓝牙键盘、双击亮屏、办公回归与社区 PR #2 / #3 / #7 均持续生效。
- **待后续硬件复核项**：BOE 面板与 Goodix 指纹模组实物复核、手写笔侧边 IDT P9418 反向 5V 磁吸无线充守护（独立安全专项）、实体蓝牙触控板睡眠重连、低电量 67W PD/PPS 实充功率曲线与整晚离电长稳追踪，详见 [验收清单](TODO.md)。

**刷写前请备份。** 原厂认证服务无法保证沿用旧软件凭据。保留数据脚本不迁移密钥。当前 SELinux 为 Permissive，用户数据未开启文件加密。临时引导不会更新 ODM 或 vendor。

## 代码入口

| 功能 | 源码和配置 |
| --- | --- |
| 内核与设备树 | [内核覆盖文件](src/kernel/) · [板级设备树](src/kernel/arch/arm64/boot/dts/qcom/) · [补丁](patches/) · [配置](config/) |
| 面板与触控 | [面板驱动](src/kernel/drivers/gpu/drm/panel/) · [触控驱动](src/kernel/drivers/input/touchscreen/nt36523/) · [双击设置](src/touch/) |
| 图层合成与缓冲区 | [Composer3](src/composer3/) · [Allocator、Mapper 和 GLES](src/graphics/) · [GPU 内存统计](src/gpumem_bpf/) |
| 音视频与外设 | [硬件视频解码 Codec2](src/codec2/) · [音频](src/audio/) · [蓝牙](src/bluetooth/) · [相机](src/camera/) · [传感器 FastRPC](src/hexagonrpc/) |
| 启动控制与认证 | [A/B BootControl](src/bootctrl/) · [QTEE、FPC 和 Goodix](src/qtee/) · [软件人脸](src/face/) |
| PC 应用 | [MSLg 挂载和初始化](src/mslg/) |
| 构建与打包 | [内核](scripts/build-kernel.sh) · [用户态](scripts/build-userspace.sh) · [启动镜像打包](scripts/pack-display.mjs) · [组件清单](scripts/packaging/ramdisk.mjs) |
| 启动与刷写 | [init 和启动脚本](scripts/ramdisk/) · [线刷脚本](deploy/fastboot/) |

### 显示和认证服务的来源

系统通过标准 AIDL 接口调用项目的 `elish618_composer3`。启动时同一文件也挂载到高通的服务路径。当前由 SurfaceFlinger 合成图层，Composer3 通过 DRM/KMS 提交画面。详见[显示调用路径](docs/HARDWARE.md#显示服务)。

K81A v4 使用原厂 Gatekeeper 和 Keymaster。仓库保留[软件 Gatekeeper](src/gatekeeper/) 和[软件 KeyMint](src/keymint/) 供旧构建使用。

## 本地文件

`build/` 存放编译中间文件，`dist/` 存放镜像、线刷包和校验和。设备备份放在 `backups/`，原机固件放在 `firmware/`。模块签名密钥保存在仓库外，通过 `ELISH_MODULE_SIGNING_KEY` 指定。

## 许可与上游

原创代码和内核补丁默认采用 [GPL-2.0-only](LICENSE)。第三方组件沿用上游许可，详见 [NOTICE](NOTICE)、[上游来源与贡献者](docs/REFERENCES.md)、[HexagonRPC 许可](src/hexagonrpc/COPYING) 和[人脸组件许可](docs/FACE-LICENSES.txt)。

## 赞赏支持

本项目完全免费开源，如果这个 Linux 6.18 主线移植与澎湃 OS 4 适配帮到了你，欢迎自愿赞赏支持持续维护与外设适配：

<img src="docs/images/sponsor-wechat.jpg" alt="微信赞赏码" width="240" />
