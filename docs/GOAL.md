# Xiaomi Pad 5 Pro (`elish`) Linux 6.18.32 推进目标与验收记录

## 总目标

在不修改平板原厂 `/system`、`/vendor`、`/mnt/vendor/persist`、`/data` 分区（随时可无损恢复原厂 `4.19` 澎湃 OS 4）的前提下，基于 **Linux 6.18.32 主线内核 + 自研用户态桥接栈**，完成小米平板 5 Pro (`elish` / `M2105K81AC`) 在 **澎湃 OS 4 (Android 17)** 下的日常核心体验闭环与零告警可复现工程化。

## 里程碑验收状态（全部真机冷启动验证通过）

### M1：引导、重启语义与防失联保护（已通过）
- 高通 `V816` ABL Boot v3 引导、UFS 挂载、纯软 `AIDL KeyMint V5` + `AIDL Gatekeeper V1` + 内存 `spblob` 覆盖全部跑通。
- `qcom-pon.c` 同时支持崩溃热复位回退 Fastboot 与优雅重启清零魔数：`adb reboot` 直接冷启动进入澎湃桌面，Panic 或 USB 失联超时自动退回 Fastboot。
- `adbd_elish` 自动切入运行时挂载命名空间并从 `/data/system/environ/classpath` 注入完整 `BOOTCLASSPATH`，命令行 Java 工具（`uiautomator`、`wm`、`pm`、`am`）直接可用。

### M2：120Hz 双路 DSI 显示、横屏开机画面、息屏与桌面动画流畅度（已通过）
- 关闭内核 `fbdev/simpledrm`，由 `elish618_composer3` 在 `early-init`（`~3.8s`）提前完成 `1 -> 0 (120ms) -> 1` 双路 DSI 硬件同步点亮含三个小点的澎湃横屏启动帧；在 `post-fs` 覆盖挂载等比缩放的 `1600x2400` 澎湃动画包，保持原厂固定横屏方向并无缝衔接动态加载小点。
- 优化 `KTZ8866` `24..2047` 调光曲线并修复 `setPowerMode(OFF)` 后的尾帧背光关断，插电与拔电状态下息屏均可彻底关闭背光（`BL=0, BL_POWER=4`）并秒唤醒。
- Mesa 25.0.3 Turnip + ANGLE Vulkan 渲染零 GPU 页错误；清理 4.19 跨周期 VSync 相位偏移并将 `SurfaceFlinger` 合成窗口调优至 `SF duration = 8.25 ms`（`120.00 Hz`），横屏 `ROT_270` 多层弹簧过渡与滚动 `8 ms`（120fps）命中率达 `94%+`（`droppedFrames = 0`）。

### M3：触控、传感器自动旋转、Wi-Fi 6 与蓝牙（已通过）
- `nt36523_ts.ko` 与面板复位严格同步，冷启动首屏触控与手写笔即刻响应。
- `elish618_hexagonrpcd` 驱动 SLPI 注册全部 45 个硬件传感器，横竖屏自动旋转正常工作。
- 设备树补齐 `pm8150_l16` 外部射频天线开关供电并优先匹配 `bd_k81a.elf` 与原厂 MAC，冷启动自动扫描 2.4GHz/5GHz 全频段并连接 Wi-Fi 6 (`11ax`)；`hci_qca` + `elish618_bluetooth` 正常开启系统蓝牙。

### M4：充电状态指示、系统设置稳定性、低待机负载与零告警构建（已通过）
- 内核 `bq27xxx_battery.c` 无锁同步外部供电状态，修正高电量恒压阶段误报放电问题，状态栏正常显示绿色充电闪电图标（`status: 2`）。
- 内核 `configfs.c` 补齐 `/sys/class/android_usb/android0/{state,functions,enable}` 兼容节点，`UsbService` 正常创建 `UsbDeviceManager`，“开发者选项”“USB 偏好设置”及系统设置其余全部子页面遍历零闪退。
- 屏蔽无主线驱动的指纹 feature 与 4.19 专有轮询服务后，桌面待机空闲 CPU 达 `780%+/800%`。
- `./scripts/build-kernel.sh` 与 `./scripts/build-userspace.sh` 全程 **0 编译告警**，原机启动分区备份哈希校验完好。

### M5：8 扬声器物理外放、锁屏壁纸渐变毛玻璃、小米云服务与快速唤醒触控加固（已通过）
- **8× CS35L41 扬声器外放**：设备树补齐 `&q6asmdai` 前端 DAI（`dai@0` / `dai@1`），`elish618_audio_hal.c` 采用设备级共享 `/dev/snd/pcmC0D0p`、ALSA `boundary` 连续静音回填与 2 周期前导静音预填，冷启动即刻注册 `0 [XiaomiPad5Pro]` 声卡并以 `48,000 Hz` 硬件 DMA 稳定驱动 8 颗功放发声（零 `XRUN`、零 `0x10db3 error=0x9`）。
- **锁屏壁纸与密码界面渐变毛玻璃**：启动期修补挂载 `MiuiSystemUI.apk`，锁屏常态显示清晰锁屏壁纸（`ShadeSolidBackgroundController.window=0.0`），上滑输密码平滑激活 `SurfaceFlinger` Kawase `backgroundBlurRadius=77` 全屏渐变毛玻璃，解锁态控制中心保持 `screenshot_blur=1` 120Hz 零渲染异常。
- **小米云服务与查找设备凭据**：`elish618_gatekeeper` 实现 `IMTService/default` 全套 30 个事务与 `41` 未命中返回码契约，云服务空间配额秒开且冷启动全程零 `STORAGE_CORRUPTED` 提示；`elish618_gatekeeper` 重启自动联动 `gatekeeperd`，PIN 密码稳定解锁。
- **快速息屏唤醒触控防卡死**：`nt36523_ts.ko` 手写笔切换/恢复全程加锁并在 WDT 恢复后校验 `RESET_STATE_REK`，配合 `elish618_composer3` `35ms` 亮屏时序对齐，连续快速息屏唤醒压测零 `Unknown pen format id!`。
