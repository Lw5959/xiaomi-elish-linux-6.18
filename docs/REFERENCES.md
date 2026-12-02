# 上游参考源与许可证核对清单

本文档梳理本工程在内核补丁、设备树、图形栈、音频栈、触控相机驱动及用户态桥接层所参考或集成的上游开源项目，明确各部分的来源仓库、在本工程中的具体用途与适用许可证。

---

## 1. Linux Kernel Stable (`linux-6.18.y`)

- **上游地址**：https://git.kernel.org/pub/scm/linux/kernel/git/stable/linux.git
- **基准版本**：`v6.18.32`（源码包：`https://cdn.kernel.org/pub/linux/kernel/v6.x/linux-6.18.32.tar.xz`）
- **许可证**：`GPL-2.0-only`
- **在本工程中的作用**：
  - 高通 `SM8250`（骁龙 870）SoC 核心架构、GCC/DISPCC/CAMCC 时钟、RPMh 电源域、UFS 存储与 DwC3 USB 控制器驱动；
  - `drivers/gpu/drm/msm`（DPU1 显示控制器、双通道 C-PHY DSI 主机、Adreno A650 GPU 调度与 GMU 管理）；
  - `sound/soc/qcom/qdsp6`（`q6afe`、`q6adm`、`q6asm`、`q6asm-dai`、`q6routing`、`snd-sm8250`）与 `sound/soc/codecs/cs35l41` 功放驱动；
  - `drivers/media/platform/qcom/camss`、`drivers/media/platform/qcom/venus`、`ov13b10`、`ov8856`、`dw9714` 音圈马达驱动；
  - `drivers/net/wireless/ath/ath11k`（`QCA6390` Wi-Fi 6）、`drivers/bluetooth/hci_qca.c`、`drivers/misc/fastrpc.c`、`ktz8866` 背光及 `bq27xxx_battery` 电量计驱动。
- **本仓库对应文件**：
  - [`config/elish-6.18.32-android.fragment`](../config/elish-6.18.32-android.fragment)
  - [`patches/0001-elish-6.18.32-boot-safety-usb-pon-bq27xxx.patch`](../patches/0001-elish-6.18.32-boot-safety-usb-pon-bq27xxx.patch)
  - [`patches/0004-drm-panel-nt36523-backlight-ktz8866-smooth-off.patch`](../patches/0004-drm-panel-nt36523-backlight-ktz8866-smooth-off.patch)
  - [`patches/0005-media-camss-ov13b10-ov8856-elish.patch`](../patches/0005-media-camss-ov13b10-ov8856-elish.patch)
  - [`patches/0006-audio-leds-vcm-hall-elish.patch`](../patches/0006-audio-leds-vcm-hall-elish.patch)
  - [`patches/0007-Revert-wifi-ath11k-move-to-new-pci_alloc_irq_vectors.patch`](../patches/0007-Revert-wifi-ath11k-move-to-new-pci_alloc_irq_vectors.patch)

---

## 2. SM8250 Mainline & postmarketOS 社区

- **上游地址**：
  - https://gitlab.com/sm8250-mainline/linux
  - https://gitlab.postmarketos.org/postmarketOS/pmaports （`device/testing/device-xiaomi-elish` 与 `linux-postmarketos-qcom-sm8250`）
- **主要贡献者**：Jianhua Lu (`lujianhua000`) 及 SM8250 Mainline 社区维护者
- **许可证**：`GPL-2.0-only`
- **在本工程中的作用**：
  - 已合入主线的 `sm8250-xiaomi-elish-common.dtsi`、`sm8250-xiaomi-elish-csot.dts`、`sm8250-xiaomi-elish-boe.dts` 设备树结构；
  - `panel-novatek-nt36523.c` 双路 DSI C-PHY 120Hz 初始化序列；
  - 8 颗 Cirrus Logic `CS35L41` 扬声器功放的 SPI/I2C 片选、声道命名与 ALSA UCM 寄存器配置思路（ASP TX/RX 槽位、模拟增益与解静音顺序）；
  - `PM8008` 相机 PMIC 与传感器引脚映射参考。

---

## 3. Xiaomi MiCode Kernel OpenSource (`elish-r-oss`)

- **上游地址**：https://github.com/MiCode/Xiaomi_Kernel_OpenSource/tree/elish-r-oss
- **许可证**：`GPL-2.0-only`
- **在本工程中的作用**：
  - 提供联咏 `Novatek NT36523` SPI 无 Flash TDDI 触控与主动式手写笔固件下载驱动（`drivers/input/touchscreen/nt36523/`）；
  - 提供原厂 4.19 内核设备树中 `res_xbl_uefi_log_region`、`dfps_data_region`、`disp_rdump_region` 保留内存区间、`pm8150_l16` 射频开关供电、`PM8150L` 闪光灯电流及 `DW9714` 对焦马达参数核对依据。
- **本仓库对应文件**：
  - [`patches/0003-input-touchscreen-nt36523-spi-elish.patch`](../patches/0003-input-touchscreen-nt36523-spi-elish.patch)（前向移植至 Linux 6.18 内核接口，移除 `fb/drm_notifier` 旧耦合，增加手写笔模式互斥锁与看门狗重刷后的 `RESET_STATE_REK` 就绪同步）
  - [`scripts/patch-elish-dtb-for-abl.py`](../scripts/patch-elish-dtb-for-abl.py)

---

## 4. HexagonRPC (`linux-msm/hexagonrpc`)

- **上游地址**：https://github.com/linux-msm/hexagonrpc
- **版权归属**：The Sensor Shell Contributors
- **许可证**：`GPL-3.0-or-later`（完整许可证见 [`src/hexagonrpc/COPYING`](../src/hexagonrpc/COPYING)）
- **在本工程中的作用**：
  - 实现主线 `/dev/fastrpc-sdsp` 与 `/dev/fastrpc-adsp` 所需的用户态反向调用监听器（`apps_std`、`apps_mem` 与虚拟只读目录映射），使高通 SLPI 传感器协处理器能够读取 `/mnt/vendor/persist/sensors/registry` 并注册全部 45 个硬件传感器。
- **本仓库对应文件**：
  - [`src/hexagonrpc/`](../src/hexagonrpc/)

---

## 5. Mesa 3D (`Turnip` Freedreno Vulkan Driver)

- **上游地址**：https://gitlab.freedesktop.org/mesa/mesa
- **基准版本**：Mesa `25.0.3`
- **许可证**：`MIT`
- **在本工程中的作用**：
  - 提供开源 Adreno 650 `Turnip` Vulkan 1.3 ICD，替代依赖闭源 KGSL `/dev/kgsl-3d0` 的原厂高通驱动，直接在主线 `/dev/dri/renderD128`（MSM DRM）上完成硬件加速合成与渲染；
  - 参考 `u_gralloc` fallback prime 线性缓冲区导入路径，适配自研 `elish618_gralloc_handle_t` 魔数与 stride/size 校验。
- **本仓库对应文件**：
  - [`patches/0002-mesa-turnip-elish618-gralloc-linear.patch`](../patches/0002-mesa-turnip-elish618-gralloc-linear.patch)
  - [`src/elish618_gralloc.h`](../src/elish618_gralloc.h)
  - [`src/include/`](../src/include/)

---

## 6. ANGLE (Almost Native Graphics Layer Engine)

- **上游地址**：https://chromium.googlesource.com/angle/angle
- **许可证**：`BSD-3-Clause`
- **在本工程中的作用**：
  - 利用 Android 17 系统内置的 ANGLE 库将 OpenGL ES 2.0/3.x 调用转换为 Turnip Vulkan 执行；本仓库编写 `src/elish618_gles_shim.c` 与 `scripts/gen-gles-trampolines.py` 作为前端垫片，修正部分系统应用（如小米天气）在顶点属性槽位与默认帧缓冲状态查询上的差异。
- **本仓库对应文件**：
  - [`src/elish618_gles_shim.c`](../src/elish618_gles_shim.c)
  - [`src/gles2_exports.txt`](../src/gles2_exports.txt)
  - [`scripts/gen-gles-trampolines.py`](../scripts/gen-gles-trampolines.py)

---

## 7. Android Open Source Project (AOSP)

- **上游地址**：https://android.googlesource.com/
- **许可证**：`Apache-2.0`（用户态 AIDL / HAL 接口规范与参考库）及 `GPL-2.0-only`（内核 staging `ashmem`）
- **在本工程中的作用**：
  - 提供 `android.hardware.graphics.composer3`、`android.hardware.graphics.allocator`、`AIMapper V5`、`android.hardware.security.keymint`、`android.hardware.gatekeeper`、`android.hardware.bluetooth`、Camera HAL 3.2 与 Audio HAL 2.0 标准接口定义；
  - 提供 `drivers/staging/android/ashmem` 历史源码，前向适配 Linux 6.18 的 `file_operations` / `mmap` / `shrinker` API 后编译为 `ashmem_linux.ko`。
- **本仓库对应文件**：
  - [`src/aidl/`](../src/aidl/)
  - [`src/ashmem_elish/`](../src/ashmem_elish/)
  - `src/elish618_*` 各用户态 HAL 实现

---

## 8. Magisk (`overlay.d` & `resetprop`)

- **上游地址**：https://github.com/topjohnwu/Magisk
- **许可证**：`GPL-3.0-or-later`
- **在本工程中的作用**：
  - 复用原机已集成 Magisk `init` 的 `overlay.d` 早期 ramdisk 注入约定与 `resetprop` 属性修改能力，在不触碰原厂只读 EROFS/EXT4 分区的前提下完成 VINTF 清单覆盖、HAL 服务替换与系统属性调优。
- **本仓库对应文件**：
  - [`scripts/pack-early-adb-boot.py`](../scripts/pack-early-adb-boot.py)
