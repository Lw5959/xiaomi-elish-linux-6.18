# Mainline Linux 6.18.32 & HyperOS 4 Userspace HAL Stack for Xiaomi Pad 5 Pro (`elish`)

<p align="left">
  <a href="README.md">简体中文</a> · <b>English</b>
</p>

Mainline **Linux 6.18.32** kernel patches, ABL device-tree adaptation, and a zero-partition-modification userspace HAL stack for **Xiaomi Pad 5 Pro Wi-Fi** (`elish` / `M2105K81AC`, Qualcomm Snapdragon 870 / `SM8250`) running **Xiaomi HyperOS 4 (`OS4.0.6.0.XPYCNXM` / Android 17, also compatible with `OS4.0.0.42`)**.

Without modifying `/system`, `/vendor`, `/mnt/vendor/persist`, or `/data`, the entire mainline adaptation boots cleanly via `boot`, `vendor_boot`, and `dtbo` using an in-memory `overlay.d` layer. Stock Linux 4.19 can be restored bit-for-bit at any time with a single command.

---

## 1. Real-Device Screenshots

> Captured directly on Xiaomi Pad 5 Pro (`M2105K81AC`) running Linux `6.18.32-elish-6.18-exp`. Account identifiers, location labels, and Wi-Fi SSIDs have been privacy-masked.

<table>
  <tr>
    <td align="center" width="46%" rowspan="2">
      <img src="docs/images/about-device-kernel-6.18.32.png" alt="HyperOS 4 Detailed Info & Linux 6.18.32 Kernel" width="100%" />
      <br />
      <sub><b>Settings -> My Device -> Detailed Info & Specs</b><br />HyperOS <code>4.0.0.42.XPYCNXM</code> · Android 17 · Kernel <code>6.18.32-elish-6.18-exp</code></sub>
    </td>
    <td align="center" width="54%">
      <img src="docs/images/desktop-home-hyperos4.png" alt="HyperOS 4 Landscape Home Screen" width="100%" />
      <br />
      <sub><b>HyperOS 4 Landscape Home Screen (120Hz Turnip Vulkan + ANGLE)</b><br />Smooth 120Hz animations, widgets, and hardware GPU rendering</sub>
    </td>
  </tr>
  <tr>
    <td align="center" width="54%">
      <img src="docs/images/control-center-blur.png" alt="Control Center Real-Time Kawase Frosted Glass Blur" width="100%" />
      <br />
      <sub><b>Control Center Real-Time Kawase Frosted-Glass Blur</b><br /><code>SkiaVk</code> background blur & specular borders with zero snapshot race</sub>
    </td>
  </tr>
  <tr>
    <td align="center" width="50%">
      <img src="docs/images/lockscreen-charging-6.18.32.png" alt="Lockscreen Wallpaper & Dual-Cell Battery Charging" width="100%" />
      <br />
      <sub><b>Lockscreen Wallpaper & Charging Indicator</b><br />Crisp lockscreen wallpaper with <code>bq27z561</code> dual-cell charging sync</sub>
    </td>
    <td align="center" width="50%">
      <img src="docs/images/xiaomi-cloud-services.png" alt="Xiaomi Cloud Quota & Sync Status" width="100%" />
      <br />
      <sub><b>Xiaomi Cloud & Credential Services</b><br />Cloud quota & sync via software <code>KeyMint / Gatekeeper / IMTService</code></sub>
    </td>
  </tr>
  <tr>
    <td align="center" colspan="2">
      <img src="docs/images/boot-splash-hyperos.png" alt="early-init Dual-Channel C-PHY DSI Landscape Splash" width="68%" />
      <br />
      <sub><b>early-init Dual-Channel C-PHY DSI Landscape Boot Splash</b><br />Native landscape splash lit at ~3.8s without <code>simpledrm</code> handover flicker</sub>
    </td>
  </tr>
</table>

---

## 2. Hardware & System Support Matrix

| Subsystem | Status | Mainline Driver / Userspace HAL Implementation |
| :--- | :---: | :--- |
| **Qualcomm V816 ABL Boot & Panic Recovery** | Working | Boot Header v3 DTB adaptation + firmware `no-map` regions; clean `adb reboot` to OS, automatic fallback to Fastboot on kernel panic |
| **11" 2560×1600 120Hz Dual-DSI Display** | Working | Mainline `drm/msm` DPU1 + `panel-novatek-nt36523` (CSOT & BOE panels) + custom `AIDL IComposer3` |
| **Adreno 650 GPU Vulkan / GLES** | Working | Mesa 25.0.3 `Turnip` Vulkan 1.3 + Android 17 `ANGLE` + custom 32/64-bit `AIMapper V5` / `IAllocator V2` / `GLES` shim |
| **Real-Time Kawase Blur & Lockscreen Blur** | Working | `SkiaVk` Kawase blur + runtime `MiuiSystemUI` patch for crisp lockscreen wallpaper and `backgroundBlurRadius=77` PIN bouncer frosted glass |
| **10-Finger Touch & Active Stylus** | Working | Forward-ported `nt36523_ts.ko` SPI no-flash TDDI driver with stylus support and sleep/wake mutex serialization |
| **8× CS35L41 Speakers & Dual DMIC** | Working | Mainline `QDSP6` (`q6afe`/`q6adm`/`q6asm`) + `snd-sm8250` + 8× `CS35L41` amps + custom 32/64-bit `audio.primary.kona.so` |
| **Front/Rear Cameras, AF, Video & Torch** | Working | Mainline `camss` + rear `OV13B10` (13MP) + `DW9714` Tenengrad contrast AF + front `OV8856` (8MP) + `PM8150L` flash LED + custom soft-ISP Camera HAL3 |
| **Venus Hardware Video Codec** | Working | Mainline `qcom-venus` (`/dev/video14` decoder & `/dev/video15` encoder), supporting 1080p HEVC recording and native screen recording |
| **Wi-Fi 6 (`QCA6390`) & Xiaomi HyperConnect** | Working | Mainline `ath11k_pci` + `pm8150_l16` RF switch supply + `bd_k81a.elf` + concurrent `wlan0` / `p2p0` Wi-Fi Direct |
| **Bluetooth (`QCA6390`)** | Working | Mainline `hci_qca` + custom `AIDL IBluetoothHci V1` daemon (`elish618_bluetooth`) |
| **45× SLPI Sensors & Auto-Rotation** | Working | Mainline `fastrpc` + `elish618_hexagonrpcd` serving SLPI/ADSP; accelerometer, gyro, ALS, and Hall folio lid wakeup active |
| **Dual-Cell Fuel Gauge & Backlight** | Working | `bq27xxx` external power status sync + `KTZ8866` 11-bit backlight curve (`bl_power=4` true off on sleep) |
| **PIN Lockscreen, Keystore & Xiaomi Cloud** | Working | `ashmem_linux.ko` + software `AIDL KeyMint V5` / `IGatekeeper V1` / `IMTService V1` (reliable PIN unlock & Cloud sync) |
| **Persistent Early USB ADB & MTP** | Working | ConfigFS `ffs.adb` + `ffs.mtp` coexistence + legacy `/sys/class/android_usb/android0` sysfs compatibility |
| **Side Fingerprint (`FPC1540` / `GF3626`)** | Hardware Blocked | Fingerprint SPI bus is locked by Qualcomm TrustZone xPU and closed-source TAs require 4.19 `/dev/qseecom` + hardware `keymaster`; feature masked in RAM to prevent retry drain |

---

## 3. Zero-Partition-Modification Architecture

All userspace shims, HAL binaries, VINTF manifest overrides, and kernel modules live inside the `boot.img` `overlay.d` ramdisk layer, leaving stock EROFS/EXT4/F2FS partitions untouched:

1. **Bootloader & DTB Adaptation (`scripts/patch-elish-dtb-for-abl.py` + `scripts/build-dtbo.py`)**
   - Adapts upstream `sm8250-xiaomi-elish-{csot,boe}.dtb` to Qualcomm `V816` ABL expectations (`/memory`, `/soc`, `dwc3@a600000`, `/firmware/android`), injects missing firmware `no-map` regions (`res_xbl_uefi_log_region`, `dfps_data_region`, `disp_rdump_region`), and enables `pm8150_l16` antenna switch power.
2. **Graphics & UI Compositing (`elish618_allocator` + `elish618_mapper` + `elish618_composer3` + `elish618_gles_shim`)**
   - Allocates DMA-BUF system heap buffers and drives `/dev/dri/card0` (MSM DPU1) at `1600×2560@120Hz` alongside Mesa Turnip Vulkan and ANGLE; applies tmpfs bind-mount patches to `libhwui.so` and `MiuiSystemUI.apk` during `early-init` for artifact-free Kawase blur.
3. **Audio, Camera & Security Services (`elish618_audio_hal` + `elish618_camera_hal` + `elish618_gatekeeper` + `elish618_keymint`)**
   - `elish618_audio_hal.c` multiplexes output streams over a mutex-shared `/dev/snd/pcmC0D0p` descriptor with ALSA `boundary` continuous silence fill, avoiding `q6asm-dai` `ADSP_EALREADY` session leaks and underruns across all 8 `CS35L41` amplifiers.
   - `elish618_camera_hal.cpp` configures the MediaController `camss` pipeline and runs a multithreaded software ISP with contrast autofocus and hardware torch support.
   - `elish618_gatekeeper.cpp` implements `IGatekeeper` (little-endian `HardwareAuthToken` HMAC verification) and Xiaomi's 30-transaction `IMTService` contract.

---

## 4. Reproducible Build Guide

### Prerequisites

- **Host**: macOS (Apple Silicon) or Linux (ARM64/x86_64) with Docker, Python 3.10+, `dtc` (`device-tree-compiler`), `adb` / `fastboot`, and **Android NDK r27 / r28+** (with API 35 LLVM toolchain; set `ANDROID_NDK_HOME` if installed in a custom path).
- **Target Device**: Bootloader-unlocked Xiaomi Pad 5 Pro Wi-Fi (`elish` / `M2105K81AC`) running Xiaomi HyperOS 4 (Android 17) with root access on stock kernel for initial backup and firmware extraction.

### Step 1: Extract Stock Backups, Firmware Blobs & System Link Stubs

Proprietary firmware binaries and stock partition images are excluded from Git. Connect your tablet over ADB and run:

```bash
./scripts/extract-device-deps.sh <YOUR_DEVICE_SERIAL>
```

### Step 2: Build Userspace HALs & Mainline Linux 6.18.32 Kernel

```bash
# 1. Build 32/64-bit userspace HALs, GLES shim, KeyMint/Gatekeeper, FastRPC & runtime patchers
./scripts/build-userspace.sh

# 2. Build Docker image, fetch Linux 6.18.32 from kernel.org, and compile kernel + modules
./scripts/build-kernel.sh
```

### Step 3: Pack Boot v3 / Vendor Boot v3 / DTBO Images

Choose `csot` (most common) or `boe` matching your display panel:

```bash
export ANDROID_SERIAL="<YOUR_DEVICE_SERIAL>"
export PANEL="csot"   # or boe

python3 scripts/patch-elish-dtb-for-abl.py \
  --in "dist/dtbs/sm8250-xiaomi-elish-${PANEL}.dtb" \
  --out "dist/dtbs/sm8250-xiaomi-elish-${PANEL}-abl.dtb"

python3 scripts/build-dtbo.py --out dist/dtbo-6.18.32-elish-v3.img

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

## 5. Safe Flashing & Lossless Stock Restore

> **Safety Check**: Flashing scripts verify the presence of `backups/<SERIAL>/{boot_a,vendor_boot_a,dtbo_a}.img` and validate image headers before touching the device via `fastboot -s <SERIAL>`.

### Flash & Boot Linux 6.18.32 (in Fastboot mode)

```bash
# Defaults to csot panel; pass ELISH_PANEL=boe for BOE panels
ANDROID_SERIAL="<YOUR_DEVICE_SERIAL>" ./scripts/boot-618-safe.sh
```

### Restore Stock Linux 4.19 HyperOS 4

```bash
# Option A: Bit-for-bit stock boot_a / vendor_boot_a / dtbo_a restoration
ANDROID_SERIAL="<YOUR_DEVICE_SERIAL>" ./scripts/restore-stock.sh

# Option B: Stock 4.19 kernel with persistent early USB ADB before lockscreen unlock
ANDROID_SERIAL="<YOUR_DEVICE_SERIAL>" ./scripts/restore-stock.sh --early-adb
```

---

## 6. Upstream References & Credits

See [`docs/REFERENCES.md`](docs/REFERENCES.md) for detailed component mapping and license verification:

1. **[Linux Kernel Stable (`linux-6.18.y` / v6.18.32)](https://git.kernel.org/pub/scm/linux/kernel/git/stable/linux.git)** (`GPL-2.0-only`) — Upstream `SM8250` platform, `drm/msm`, `q6dsp`, `cs35l41`, `ath11k`, `hci_qca`, `venus`, `camss`, `ov13b10`, `ov8856`, `dw9714`, `ktz8866`, `bq27xxx`, and base `sm8250-xiaomi-elish` DTS.
2. **[SM8250 Mainline & postmarketOS Community (`sm8250-mainline/linux` / `pmaports`)](https://gitlab.com/sm8250-mainline/linux)** (`GPL-2.0-only`) — Thanks to Jianhua Lu (`lujianhua000`) and SM8250 Mainline / [postmarketOS](https://gitlab.postmarketos.org/postmarketOS/pmaports) contributors for `xiaomi-elish` device-tree bringup, dual-DSI C-PHY `panel-novatek-nt36523`, and 8× `CS35L41` speaker topology.
3. **[Xiaomi Kernel OpenSource (`elish-r-oss`)](https://github.com/MiCode/Xiaomi_Kernel_OpenSource/tree/elish-r-oss)** (`GPL-2.0-only`) — Reference stock kernel and Novatek `nt36523` SPI no-flash TDDI touch/stylus driver (forward-ported to Linux 6.18 in `patches/0003-input-touchscreen-nt36523-spi-elish.patch`).
4. **[HexagonRPC (`linux-msm/hexagonrpc`)](https://github.com/linux-msm/hexagonrpc)** (`GPL-3.0-or-later`) — Reverse FastRPC filesystem/memory daemon by The Sensor Shell Contributors (`src/hexagonrpc/`).
5. **[Mesa 3D Freedreno / Turnip (`mesa`)](https://gitlab.freedesktop.org/mesa/mesa)** (`MIT`) — Open-source Adreno 650 `Turnip` Vulkan 1.3 driver and `u_gralloc` linear modifier bridge (`patches/0002-mesa-turnip-elish618-gralloc-linear.patch`).
6. **[ANGLE — Almost Native Graphics Layer Engine](https://chromium.googlesource.com/angle/angle)** (`BSD-3-Clause`) — OpenGL ES-on-Vulkan translation paired with `src/elish618_gles_shim.c`.
7. **[Android Open Source Project (AOSP)](https://android.googlesource.com/)** (`Apache-2.0` / `GPL-2.0-only`) — Hardware AIDL specifications, software KeyMint reference libraries, `libdrm` headers, and staging `ashmem` (`src/ashmem_elish/`).
8. **[Magisk (`topjohnwu/Magisk`)](https://github.com/topjohnwu/Magisk)** (`GPL-3.0-or-later`) — Ramdisk `overlay.d` early-init injection and `resetprop` mechanism.

---

## 7. License & Disclaimer

- Original code and kernel patches in this repository are licensed under **GPL-2.0-only**; bundled or derived third-party components retain their respective open-source licenses (see [`LICENSE`](LICENSE), [`NOTICE`](NOTICE), and `src/hexagonrpc/COPYING`).
- Always back up and verify your device's stock `boot`, `vendor_boot`, and `dtbo` partitions via `./scripts/backup-device.sh` before flashing.
