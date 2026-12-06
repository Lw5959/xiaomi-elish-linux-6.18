# Xiaomi Pad 5 Pro (`elish`) Linux 6.18.32 主线内核与澎湃 OS 4 适配工程

<p align="left">
  <b>简体中文</b> · <a href="README.en.md">English</a>
</p>

面向小米平板 5 Pro Wi-Fi（代号 `elish`，型号 `M2105K81AC`，骁龙 870 / `SM8250`）的 **Linux 6.18.32 主线内核** 与用户态硬件抽象层桥接工程。

在不修改平板原厂 `/system`、`/vendor`、`/mnt/vendor/persist`、`/data` 任何持久化分区的前提下，仅通过 `boot`、`vendor_boot`、`dtbo` 三个启动分区即可在 **Xiaomi HyperOS 4（`OS4.0.6.0.XPYCNXM` / Android 17，亦兼容 `OS4.0.0.42`）** 系统上直接冷启动进入桌面，完成双路 120Hz 显示、0.31 秒开机画面交接、强制内核模块签名校验、Magisk `v31.1` / 无 Root 双启动镜像、2D 人脸解锁、触控与手写笔、8 扬声器外放、前后置相机、Wi-Fi 6、澎湃妙享跨屏协同、蓝牙、45 路传感器及锁屏密码/小米云服务等适配。

---

## 一、实机运行截图

> 以下截图均来自运行 Linux `6.18.32-elish-6.18-exp` 的小米平板 5 Pro 真机，涉及账号、地区与 Wi-Fi 名称的局部区域已做隐私打码处理。

<table>
  <tr>
    <td align="center" width="46%" rowspan="2">
      <img src="docs/images/about-device-kernel-6.18.32.png" alt="澎湃 OS 4 全部参数与 Linux 6.18.32 内核信息" width="100%" />
      <br />
      <sub><b>设置 -> 我的设备 -> 全部参数与信息</b><br />HyperOS <code>4.0.6.0.XPYCNXM.D01</code> · Android 17 · 内核 <code>6.18.32-elish-6.18-exp</code></sub>
    </td>
    <td align="center" width="54%">
      <img src="docs/images/desktop-home-hyperos4.png" alt="澎湃 OS 4 横屏桌面与组件渲染" width="100%" />
      <br />
      <sub><b>澎湃 OS 4 横屏桌面（120Hz Turnip Vulkan + ANGLE）</b><br />桌面小部件、充电状态图标与满帧动画正常渲染</sub>
    </td>
  </tr>
  <tr>
    <td align="center" width="54%">
      <img src="docs/images/control-center-blur.png" alt="控制中心实时 Kawase 毛玻璃与高光描边" width="100%" />
      <br />
      <sub><b>控制中心实时 Kawase 毛玻璃</b><br /><code>SkiaVk</code> 实时背景模糊与立体高光边，下拉零纹理竞争</sub>
    </td>
  </tr>
  <tr>
    <td align="center" width="50%">
      <img src="docs/images/lockscreen-charging-6.18.32.png" alt="锁屏原彩壁纸与双串电芯充电状态" width="100%" />
      <br />
      <sub><b>锁屏原彩壁纸与充电状态上报</b><br />锁屏壁纸清晰显示，双串电芯 <code>bq27z561</code> 充电百分比与闪电图标正常同步</sub>
    </td>
    <td align="center" width="50%">
      <img src="docs/images/magisk-v31.1.png" alt="Magisk v31.1 单流 Ramdisk 实机状态" width="100%" />
      <br />
      <sub><b>Magisk <code>v31.1 (31100)</code> 单流 Ramdisk</b><br />标准单流 gzip CPIO，官方直修保留 <code>overlay.d/</code>；同时支持 <code>--no-root</code> 无 Root 镜像</sub>
    </td>
  </tr>
  <tr>
    <td align="center" colspan="2">
      <img src="docs/images/boot-splash-hyperos.png" alt="early-init 双路 C-PHY DSI 横屏澎湃开机画面" width="68%" />
      <br />
      <sub><b>early-init 双通道 C-PHY DSI 引导画面交接</b><br />保留 UEFI <code>cont-splash</code>（SMMU 1:1 映射 + MDSS/DPU PM + 双路 DSI PLL bias），单次 <code>0→1</code> 切屏黑屏约 <code>310 ms</code></sub>
    </td>
  </tr>
</table>

---

## 二、硬件与系统功能支持矩阵

| 模块 | 当前状态 | 主线驱动 / 自研桥接实现说明 |
| :--- | :---: | :--- |
| **高通 V816 ABL 引导与防变砖** | 已打通 | 适配 Boot Header v3、保留固件 `no-map` 内存区；支持正常 `adb reboot` 直达桌面，内核 Panic 自动退回 Fastboot |
| **11" 2560×1600 120Hz 双路 DSI 显示** | 已打通 | 主线 `drm/msm` DPU1 + `panel-novatek-nt36523`（支持华星 CSOT / 京东方 BOE）+ 自研 `AIDL IComposer3` |
| **Adreno 650 GPU Vulkan / GLES 加速** | 已打通 | Mesa 25.0.3 `Turnip` Vulkan 1.3 + Android 17 内置 `ANGLE` + 自研 `AIMapper V5` / `IAllocator V2` / `GLES` 垫片 |
| **澎湃实时毛玻璃与锁屏渐变模糊** | 已打通 | `SkiaVk` Kawase 背景模糊 + `MiuiSystemUI` 锁屏清晰壁纸与密码页 `backgroundBlurRadius=77` 全屏渐变毛玻璃 |
| **10 指触控与主动式手写笔** | 已打通 | 移植 `nt36523_ts.ko` SPI 无 Flash TDDI 驱动，支持手写笔协议与快速息屏唤醒互斥防死锁 |
| **8× CS35L41 扬声器外放与双麦录音** | 已打通 | 主线 `QDSP6`（`q6afe`/`q6adm`/`q6asm`）+ `snd-sm8250` + 8 颗 `CS35L41` 功放 + 自研 32/64 位 `audio.primary.kona.so` |
| **前后置相机、自动对焦、录像与手电筒** | 已打通 | 主线 `camss` + 后置 `OV13B10`（13MP）+ `DW9714` 反差自动对焦 + 前置 `OV8856`（8MP）+ `PM8150L` 闪光灯 + 自研软 ISP Camera HAL3 |
| **Venus 硬件视频编解码** | 已打通 | 主线 `qcom-venus` 模块就绪 `/dev/video14`（解码）与 `/dev/video15`（编码），支持 1080p HEVC 录像与原画录屏 |
| **Wi-Fi 6 (`QCA6390`) 与澎湃妙享协同** | 已打通 | 主线 `ath11k_pci` + `pm8150_l16` 射频供电 + `bd_k81a.elf` + `wlan0`/`p2p0` 双接口，澎湃妙享手机投屏稳定建组 |
| **蓝牙 (`QCA6390`)** | 已打通 | 主线 `hci_qca` + 自研 `AIDL IBluetoothHci V1` 服务（`elish618_bluetooth`） |
| **SLPI 45 路传感器与自动旋转** | 已打通 | 主线 `fastrpc` + `elish618_hexagonrpcd` 守护 SLPI/ADSP，加速度计、陀螺仪、光感、霍尔皮套磁吸唤醒全部就绪 |
| **双串电池电量计与背光调光** | 已打通 | `bq27xxx` 电量与充电状态同步、`KTZ8866` 11-bit 平滑背光曲线（息屏 `bl_power=4` 彻底关断背光） |
| **锁屏密码、密钥库与小米云服务** | 已打通 | `ashmem_linux.ko` + 纯软 `AIDL KeyMint V5` / `IGatekeeper V1` / `IMTService V1`，PIN 秒解锁、云空间正常读取 |
| **USB 持久 ADB 与 MTP 文件传输** | 已打通 | ConfigFS `ffs.adb` + `ffs.mtp` 共存，并补齐 `/sys/class/android_usb/android0` 兼容节点 |
| **侧边电容指纹 (`FPC1540` / `GF3626`)** | 硬件受限 | 指纹 SPI 受高通 TrustZone xPU 硬件隔离，闭源 TA 依赖 4.19 专有 `/dev/qseecom` 与硬件 `keymaster` 联签；当前在内存层屏蔽指纹特性以避免后台重试耗电 |

---

## 三、零分区侵入架构设计

为保证原机澎湃 OS 4 系统与用户数据安全，本工程不在 `/system`、`/vendor`、`/data` 写入任何永久改动，全部桥接逻辑封装在 `boot.img` 的 `overlay.d` 内存覆盖层中：

1. **引导与设备树适配（`scripts/patch-elish-dtb-for-abl.py` + `scripts/build-dtbo.py`）**
   - 将主线 `sm8250-xiaomi-elish-{csot,boe}.dtb` 转换为高通 `V816` ABL 可识别的根节点结构（`/memory`、`/soc`、`dwc3@a600000`、`/firmware/android`），补齐 `res_xbl_uefi_log_region`、`dfps_data_region`、`disp_rdump_region` 三段固件保留内存及 `pm8150_l16` 天线开关供电。
2. **显示与渲染栈（`elish618_allocator` + `elish618_mapper` + `elish618_composer3` + `elish618_gles_shim`）**
   - 直接基于 `/dev/dri/card0`（MSM DPU1）与 `/dev/dma_heap/system` 分配线性/渲染缓冲区，配合开源 Mesa Turnip Vulkan 驱动与 ANGLE 完成 120Hz 合成；在 `early-init` 阶段对 `libhwui.so` 和 `MiuiSystemUI.apk` 执行 `tmpfs` 绑定挂载修补，兼顾锁屏清晰壁纸、密码输入页实时 Kawase 渐变毛玻璃与控制中心 120Hz 流畅下拉。
3. **音频、相机、网络与安全守护（`elish618_audio_hal` + `elish618_camera_hal` + `elish618_gatekeeper` + `elish618_keymint`）**
   - `elish618_audio_hal.c` 通过设备级共享 `/dev/snd/pcmC0D0p` 与 ALSA `boundary` 连续静音回填驱动主线 `QDSP6` 前端 DAI 与 8 颗 `CS35L41` 扬声器功放，避免 `q6asm-dai` 并发抢占与欠载断流。
   - `elish618_camera_hal.cpp` 通过 MediaController 拓扑配置 `camss` 管线，内置多线程软 ISP、反差自动对焦与硬件闪光灯控制。
   - `elish618_gatekeeper.cpp` 同时承载 `IGatekeeper`（小端 `HardwareAuthToken` 验签，重启自动联动 `gatekeeperd`）与小米 `IMTService` 30 个 Binder 事务契约，消除查找设备存储报错。

---

## 四、快速复现构建指南

### 1. 环境准备

- **宿主机**：macOS（Apple Silicon）或 Linux ARM64/x86_64，安装 Docker、Python 3.10+、`dtc`（`device-tree-compiler`）、`adb` / `fastboot`，以及 **Android NDK r27 / r28+**（包含 API 35 LLVM 工具链，可通过 `export ANDROID_NDK_HOME=...` 指定）。
- **目标设备**：小米平板 5 Pro Wi-Fi（`elish` / `M2105K81AC`），已解锁 Bootloader，系统为澎湃 OS 4（Android 17）并在原厂内核下具备临时或常驻 root 以提取分区备份与固件。

### 2. 从本人平板提取分区备份、专有微码与系统链接库

本仓库不包含任何受版权保护的高通/联咏专有固件或原厂系统镜像。首次构建前，连接平板并通过 ADB 一键提取到被 `.gitignore` 忽略的 `backups/`、`firmware/`、`build/` 目录：

```bash
# 若电脑同时连接了多台 Android 设备，请显式传入平板序列号或导出 ANDROID_SERIAL
./scripts/extract-device-deps.sh <你的平板序列号>
```

### 3. 编译用户态 HAL 与 Linux 6.18.32 主线内核

```bash
# 1. 编译全部 32/64 位用户态 HAL、GLES 垫片、KeyMint/Gatekeeper、FastRPC 与内存补丁工具
./scripts/build-userspace.sh

# 2. 自动构建 Docker 编译镜像、拉取 kernel.org Linux 6.18.32 源码并在区分大小写卷中编译内核与模块
./scripts/build-kernel.sh
```

### 4. 打包可刷写的 Boot v3 / Vendor Boot v3 / DTBO 镜像

根据你的平板屏幕面板型号选择 `csot`（华星光电，常见）或 `boe`（京东方）：

```bash
export ANDROID_SERIAL="<你的平板序列号>"
export PANEL="csot"   # 或 boe

# 1. 生成适配 V816 ABL 的设备树与空操作匹配 DTBO
python3 scripts/patch-elish-dtb-for-abl.py \
  --in "dist/dtbs/sm8250-xiaomi-elish-${PANEL}.dtb" \
  --out "dist/dtbs/sm8250-xiaomi-elish-${PANEL}-abl.dtb"

python3 scripts/build-dtbo.py --out dist/dtbo-6.18.32-elish-v3.img

# 2. 基于原机备份重打包 vendor_boot 与带 overlay.d 内存桥接层的 boot 镜像
python3 scripts/pack-bootimg.py repack-vendor-boot \
  --base "backups/${ANDROID_SERIAL}/vendor_boot_a.img" \
  --dtb "dist/dtbs/sm8250-xiaomi-elish-${PANEL}-abl.dtb" \
  --extra-cmdline "reboot=warm panic=5 loglevel=7 ignore_loglevel clk_ignore_unused pd_ignore_unused androidboot.selinux=permissive" \
  --out "dist/vendor_boot-6.18.32-elish-${PANEL}-v3-drm.img"

python3 scripts/pack-early-adb-boot.py \
  --base "backups/${ANDROID_SERIAL}/boot_a.img" \
  --out dist/boot-6.18.32-elish-v3.img
```

---

## 五、安全刷入与无损恢复原厂系统

> **安全机制**：刷写脚本在执行前会强制校验 `backups/<序列号>/` 下的原机三分区备份与镜像头部结构，并通过 `-s <序列号>` 严格绑定目标平板。

### 1. 刷入并启动 Linux 6.18.32（平板进入 Fastboot 模式后执行）

```bash
# 默认刷入 csot 面板镜像；若为京东方屏幕可指定 ELISH_PANEL=boe
ANDROID_SERIAL="<你的平板序列号>" ./scripts/boot-618-safe.sh
```

### 2. 一键无损恢复原厂 Linux 4.19 澎湃 OS 4

```bash
# 方式 A：逐字节恢复原机备份的 boot_a / vendor_boot_a / dtbo_a
ANDROID_SERIAL="<你的平板序列号>" ./scripts/restore-stock.sh

# 方式 B：恢复原厂 4.19 内核并附带锁屏早期 USB ADB
ANDROID_SERIAL="<你的平板序列号>" ./scripts/restore-stock.sh --early-adb
```

---

## 六、目录结构

```text
.
├── README.md                              # 项目说明（默认简体中文）
├── README.en.md                           # 英文项目说明（English Documentation）
├── LICENSE                                # GNU GPL v2.0 许可证全文
├── NOTICE                                 # 多组件 SPDX 开源许可与固件边界声明
├── assets/
│   └── splash_hyperos.rle                 # early-init 横屏澎湃开机启动帧资源
├── config/
│   └── elish-6.18.32-android.fragment     # SM8250 / elish Android 17 内核配置片段
├── deploy/
│   └── Dockerfile                         # Debian Trixie ARM64 内核编译容器定义
├── docs/
│   ├── GOAL.md                            # 阶段目标与真机冷启动验收记录
│   ├── REFERENCES.md                      # 上游开源参考源、技术借鉴点与许可证核对清单
│   └── images/                            # 脱敏后的系统参数、桌面、控制中心、锁屏与云服务截图
├── patches/
│   ├── 0001-elish-6.18.32-boot-safety-usb-pon-bq27xxx.patch
│   ├── 0002-mesa-turnip-elish618-gralloc-linear.patch
│   ├── 0003-input-touchscreen-nt36523-spi-elish.patch
│   ├── 0004-drm-panel-nt36523-backlight-ktz8866-smooth-off.patch
│   ├── 0005-media-camss-ov13b10-ov8856-elish.patch
│   ├── 0006-audio-leds-vcm-hall-elish.patch
│   └── 0007-Revert-wifi-ath11k-move-to-new-pci_alloc_irq_vectors.patch
├── scripts/
│   ├── extract-device-deps.sh             # 从本人平板提取分区备份、微码固件与链接桩
│   ├── backup-device.sh                   # 原机 boot / dtbo / vendor_boot 只读备份与哈希校验
│   ├── build-userspace.sh                 # 用户态 HAL、GLES 垫片、安全服务与 BPF 编译脚本
│   ├── build-kernel.sh                    # Docker 区分大小写卷内核与模块自动构建脚本
│   ├── patch-elish-dtb-for-abl.py         # V816 ABL 设备树节点与保留内存适配工具
│   ├── build-dtbo.py                      # V816 ABL 匹配 DTBO 镜像生成脚本
│   ├── patch-libhwui-blur.py              # SkiaVk 实时模糊与控制中心渲染补丁生成工具
│   ├── gen-gles-trampolines.py            # GLESv2/v3 符号转发汇编跳板生成脚本
│   ├── pack-early-adb-boot.py             # Boot v3 overlay.d 内存覆盖层与早期 ADB 打包工具
│   ├── pack-bootimg.py                    # Boot v3 / Vendor Boot v3 解包、重打包与校验工具
│   ├── boot-618-safe.sh                   # Fastboot 安全校验并刷入 Linux 6.18.32
│   └── restore-stock.sh                   # 一键无损恢复原厂 Linux 4.19 启动分区
└── src/
    ├── elish618_allocator.c               # AIDL IAllocator V2 (DMA-BUF system heap)
    ├── elish618_mapper.c                  # AIMapper V5 32/64 位图形缓冲区映射实现
    ├── elish618_composer3.cpp             # AIDL IComposer3 V3 DRM/KMS 120Hz 合成服务
    ├── elish618_gles_shim.c               # ANGLE OpenGL ES 2.0/3.x 属性与帧缓冲兼容垫片
    ├── elish618_audio_hal.c               # QDSP6 + 8× CS35L41 ALSA Primary Audio HAL
    ├── elish618_camera_hal.cpp            # CAMSS V4L2 软 ISP + DW9714 自动对焦 Camera HAL3
    ├── elish618_cameraopt_shim.c          # MiuiCamera 平台特性兼容库
    ├── elish618_bluetooth.c               # AIDL IBluetoothHci V1 蓝牙桥接服务
    ├── elish618_gatekeeper.cpp            # 纯软 AIDL IGatekeeper V1 + 小米 IMTService V1
    ├── elish618_keymint.c                 # 纯软 AIDL KeyMint V5 宿主进程
    ├── elish618_gpumem_bpf.c              # GPU 内存统计、libhwui 与 SystemUI 启动期修补器
    ├── aidl/                              # AOSP NDK AIDL 生成头文件与桩代码
    ├── ashmem_elish/                      # 面向 Linux 6.18 API 移植的 ashmem_linux.ko 源码
    ├── hexagonrpc/                        # 开源 HexagonRPC (SLPI/ADSP FastRPC 守护进程)
    └── include/                           # libdrm / Mesa DRM UAPI 头文件
```

---

## 七、参考源与上游致谢

本工程站在多个优秀上游开源项目与社区主线化工作的基础上完成，详细技术对应关系参见 [`docs/REFERENCES.md`](docs/REFERENCES.md)：

1. **[Linux Kernel Stable (`linux-6.18.y` / v6.18.32)](https://git.kernel.org/pub/scm/linux/kernel/git/stable/linux.git)**（`GPL-2.0-only`）  
   提供高通 `SM8250` 主线平台支持、`drm/msm`（DPU1 / DSI / Adreno A650）、`q6dsp`（`q6afe` / `q6adm` / `q6asm` / `snd-sm8250`）、`cs35l41` 功放、`ath11k`（`QCA6390`）、`hci_qca`、`venus`、`camss`、`ov13b10`、`ov8856`、`dw9714`、`ktz8866`、`bq27xxx` 驱动及 `sm8250-xiaomi-elish` 基础设备树。
2. **[SM8250 Mainline & postmarketOS 社区 (`sm8250-mainline/linux` / `pmaports`)](https://gitlab.com/sm8250-mainline/linux)**（`GPL-2.0-only`）  
   感谢 Jianhua Lu (`lujianhua000`) 及 `sm8250-mainline` / [postmarketOS](https://gitlab.postmarketos.org/postmarketOS/pmaports) 社区维护者在小米平板 5 Pro（`xiaomi-elish`）主线设备树、双通道 C-PHY `panel-novatek-nt36523`（CSOT/BOE）面板驱动、8× `CS35L41` 扬声器拓扑及 PMIC 供电映射上的开拓工作。
3. **[Xiaomi Kernel OpenSource (`elish-r-oss`)](https://github.com/MiCode/Xiaomi_Kernel_OpenSource/tree/elish-r-oss)**（`GPL-2.0-only`）  
   提供小米平板 5 系列原厂开源内核参考及联咏 `nt36523` SPI 无 Flash TDDI 触控与主动笔驱动源码（本仓库在 `patches/0003-input-touchscreen-nt36523-spi-elish.patch` 中将其前向移植至 Linux 6.18 内核接口并修复唤醒竞态）。
4. **[HexagonRPC (`linux-msm/hexagonrpc`)](https://github.com/linux-msm/hexagonrpc)**（`GPL-3.0-or-later`）  
   感谢 The Sensor Shell Contributors 开发的开源高通 FastRPC 反向文件系统与内存监听守护进程（收录于 `src/hexagonrpc/`），用于在主线 `/dev/fastrpc-*` 节点上向 SLPI 与 ADSP 提供传感器注册表与校准文件。
5. **[Mesa 3D Freedreno / Turnip (`mesa`)](https://gitlab.freedesktop.org/mesa/mesa)**（`MIT`）  
   提供开源 Adreno 650 `Turnip` Vulkan 1.3 驱动，以及 `u_gralloc` 线性 modifier 映射思路（参见 `patches/0002-mesa-turnip-elish618-gralloc-linear.patch`）。
6. **[ANGLE — Almost Native Graphics Layer Engine](https://chromium.googlesource.com/angle/angle)**（`BSD-3-Clause`）  
   Android 17 系统内置的 OpenGL ES-on-Vulkan 转换层，与本仓库 `src/elish618_gles_shim.c` 配合完成系统应用与桌面 GLES 渲染。
7. **[Android Open Source Project (AOSP)](https://android.googlesource.com/)**（`Apache-2.0` / `GPL-2.0-only`）  
   提供 `IComposer3`、`IAllocator`、`AIMapper V5`、`IGatekeeper`、`IKeyMintDevice V5`、`IBluetoothHci` 等硬件接口规范、纯软 KeyMint 参考库、`libdrm` 头文件，以及 staging `ashmem` 驱动基础实现（`src/ashmem_elish/`）。
8. **[Magisk (`topjohnwu/Magisk`)](https://github.com/topjohnwu/Magisk)**（`GPL-3.0-or-later`）  
   提供 boot ramdisk `overlay.d` 早期挂载覆盖机制与 `resetprop` 属性工具支持，使全部用户态 HAL 与配置能够在不触碰原厂分区的条件下运行。

---

## 八、开源许可与免责声明

- 本仓库原创代码与内核补丁默认遵循 **GPL-2.0-only** 开源协议，仓库内引用的第三方子目录或衍生接口分别保留其原始开源协议（详见根目录 [`LICENSE`](LICENSE)、[`NOTICE`](NOTICE) 与 `src/hexagonrpc/COPYING`）。
- 刷写启动分区存在操作风险，请在执行任何刷写操作前务必通过 `./scripts/backup-device.sh` 完整备份并核对本人设备的 `boot`、`vendor_boot`、`dtbo` 分区镜像。
