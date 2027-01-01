# Xiaomi Pad 5 Pro Wi-Fi · elish

[简体中文](README.md) · [Flashing guide (Chinese)](docs/FLASHING.md) · [Release notes (Chinese)](docs/RELEASE.md) · [Build and restore](docs/BUILD.en.md) · [Screenshots](docs/HARDWARE.md#实机截图)

This port runs AOSP ACK `android17-6.18` GKI Linux 6.18.32 (`6.18.32-android17-6-elish+`) and Xiaomi HyperOS 4 (Android 17, `OS4.0.6.0.XPYCNXM`) on the Wi-Fi model. **v7 Release (`elish-OS4.0.6.0.XPYCNXM-6.18.32-release-v7`)** uses one unified `vendor_boot.img` for both displays: the kernel matches CSOT / BOE and touch firmware from the ABL panel ID, while the stock fingerprint service identifies FPC / Goodix independently. Built on v6, v7 migrates the kernel base to **Google AOSP ACK `android17-6.18` GKI** with full KMI ABI alignment so official unmodified `android17-6.18_kernelsu.ko` loads natively in **KernelSU v3.3.2 LKM mode** (`boot_ksu.img`) and `boot_noroot.img` drops all Magisk traces (`elish618_bootinit` + `elish618_resetprop`), optimizes **browser and system-wide 120 Hz scheduling** (screen-on `top-app=4-7` big-core isolation with auto `0-7` restore on sleep/low-power, `SystemUI` + `elish618_allocator` in `display-performance`, `schedutil/rate_limit_us=2000`, zero-fork guardian — lifting browser home `87.3 -> 110.9 FPS`, Bilibili heavy page little-core leaks `23-31% -> 0%`, Control Center `114.8–117.0 FPS`, `SuperTuxKart` `119.9 FPS`), fixes **DW9714/CN3927 tap-to-focus drift** + accelerates GPU ISP denoising, adds **Venus V4L2 hardware video encoding** (`8/8` HW codecs online) + native AIDL Power / Memtrack / Wi-Fi / DisplayFeature replacing remaining 4.19 HALs + Xiaomi `millet` hooks, and completely fixes **Windows `.bat` flashing scripts** (CP936/GBK UTF-8 comment byte-swallowing crash & `findstr` LF failures). Hardware-gated or long-soak items remain tracked in [TODO.md](TODO.md).

**Back up before flashing.** The stock credential services may reject older software credentials. Keeping userdata does not migrate keys. SELinux is permissive and userdata encryption is disabled.

## Project layout

- [Kernel sources](src/kernel/), [patches](patches/) and [configuration](config/) target the SM8250 platform.
- [Graphics](src/graphics/) contains the allocator, mapper and GLES shim. The project’s [Composer3](src/composer3/) also appears at the Qualcomm service path through an early bind mount. SurfaceFlinger performs client composition. The display runs at 120 Hz, but app transitions still drop frames.
- [QTEE, FPC and Goodix](src/qtee/) use the stock credential services. [Local 2D face unlock](src/face/) is a convenience feature for the owner.
- [Startup scripts](scripts/ramdisk/), the [component list](scripts/packaging/ramdisk.mjs) and the [image packer](scripts/pack-display.mjs) determine which services run.
- Local build files live under `build/` and releases under `dist/`. Keep the signing key outside the repository.

## Hardware support

| Subsystem | Status | Mainline Driver / Userspace HAL Implementation |
| :--- | :---: | :--- |
| **Qualcomm V816 ABL boot & A/B Slot Control** | Verified (Issue #5 fixed) | Boot Header v3, native AIDL V1 `IBootControl` (`elish618_bootctrl`) marks `boot_a` `successful=1` to prevent retry-count Fastboot fallback, and `qcom-pon` (`0069`) disarms failsafe bootloader latch after boot and in charger mode. |
| **11" 2560×1600 120Hz Dual-DSI Display** | CSOT verified, BOE untested | Mainline `drm/msm` DPU1 + `panel-novatek-nt36523` (automatic panel/touch selection) + `AIDL IComposer3`, global 120 Hz lock (`SmartPower`/`MiMotion`/game 60 fps caps removed), `display` `uclamp=60/shares=5120`, and `THP=madvise` + `swappiness=10` cold-boot tuning. |
| **Adreno 650 GPU Vulkan / GLES** | Verified (Mesa 26.3.3 64/32-bit) | Source-built 64/32-bit Mesa 26.3.3 `Turnip` (`Vulkan 1.3.363`) + Android 17 `ANGLE`, upstream A650 `GMEM_BASE=0`, `has_vm_bind=false`/`has_set_iova=false` for Linux 6.18 `drm_gpuvm`, and `/dev/dri/renderD128` `gpu_device` label; `SuperTuxKart 1.5` 3D race verified at 120.0 FPS with zero GPU faults or `mediaserver32` crashes. |
| **Real-Time Kawase Blur & Lockscreen Blur** | Working | `SkiaVk` Kawase blur + runtime `MiuiSystemUI` patch for crisp lockscreen wallpaper and `backgroundBlurRadius=77` PIN bouncer frosted glass |
| **Touch, Stylus & Pogo Keyboard** | Verified (CSOT + PR #2/#3) | DRM panel follower touch & double-tap wake (`elish618_touch_settings` non-root, zero boot crashes); WGP pen 8x coordinates (`12799×20479`) & Xiaomi Smart Pen ID (`0022:4d80`, PR #3); USB2 host & Pogo MCU power in kernel & `vendor_boot` DTB (PR #2). IDT P9418 magnetic wireless charging TX daemon is tracked separately. |
| **CS35L41, MiSound/Dolby & Bluetooth Audio** | Verified | 8× CS35L41 speakers + WCD938x fixes + restored `vendor.dolby.hardware.dms@2.0-service` & `libhwdap.so` (MiSound ↔ Dolby Atmos & 10-band EQ live verified); software A2DP strips offload-only `LHDCv2/v3/v5` stubs and fixes the HIDL 15 s disconnect watchdog (sustained AAC playback verified). Physical Type-C wired earphone plug/unplug remains to be tested. |
| **Front/Rear Cameras, GPU ISP, AF & Torch** | Verified (Adreno GPU ISP + AF fix) | Mainline `camss` + rear `OV13B10` (13MP) + `DW9714` LSC busy-wait gated ROI AF (`386 ms` 13MP still, 3 s zero-drift lock) + front `OV8856` (8MP, `246 ms`) + `PM8150L` flash LED + 3-stage Adreno 650 Vulkan Compute GPU ISP (`20.8–28.6 ms` preview, 13-tap `exp2()` denoise, 50 Hz anti-banding AE) |
| **Venus Hardware Video Codec** | Verified (8/8 codecs) | Native AIDL V2 `elish618_codec2` backed by mainline V4L2 `qcom-venus-decoder` + `qcom-venus-encoder` exposing 5 HW decoders (`avc/hevc/vp9/vp8/mpeg2`) and 3 HW encoders (`avc/hevc/vp8`, live 1080p30 HEVC + 48 kHz AAC recording verified). |
| **Wi-Fi 6 (`QCA6390`) & Xiaomi HyperConnect** | Verified (`s2idle` WoW + 5G scan) | `ath11k_pci` with signed CN regulatory database, `boottime_ns` scan timestamp fix (`0068`, Issue #6), and true QCA6390 `s2idle` WoW suspend/resume (zero disconnect across suspend cycles). |
| **Bluetooth (`QCA6390`)** | Audio & HID keyboard verified | `ITouchFeature/default` shim resolves HID keyboard hang/no-input; Turnip BGRA pointer mapping fixes touchpad cursor soft-reboot. Physical Bluetooth touchpad sleep reconnect remains to be tested. |
| **SLPI sensors, Thermal & Folio Switches** | Verified | 45 sensors + `SW_LID`/`SW_TABLET_MODE` + AIDL `IThermal/default` + read-only `/sys/class/thermal/thermal_message/*` backed by real thermal zones (`0` framework `ENOENT` spam). |
| **Dual-Cell Fuel Gauge, 67W PPS & Backlight** | Verified (`0071`+`0074`) | Dual `bq27z561` + stock 4.45 V float / 4.40 V recharge / full HW+SW JEITA (`100% Full`); `0071` SMB5 ICL/FCC fix + `0074` 500 ms `IBUS`/`VBAT` closed-loop dual-chargepump PPS voltage ramping (`<=4.45 V` strict) + read-only `67W Max` badge; `KTZ8866` 11-bit backlight. Live `<80%` 67W peak curve & overnight unplugged soak remain to be tracked on stock 67W adapter. |
| **Lock screen, Keystore & Xiaomi Activation** | Verified | Stock Gatekeeper, Keymaster, and QSEECom (`0072` allowing all stock-signed TAs including `cardapp`) verified end-to-end with Xiaomi Account QR login and FindDevice (`cloudsp_fid` error 10016 fixed). |
| **Type-C, OTG & Windows 11 480 Mbps MTP** | Verified (Win11 + macOS + OTG) | ConfigFS `ffs.adb`/`ffs.mtp` clean unbind, USB2 gadget LPM disabled (`DCFG.LPMCap=0`), stock HS-PHY eye tuning restored (`0066`): Windows 11 480 Mbps MTP, macOS MTP and FAT32 OTG drive verified. |
| **Fingerprint, Face & Root Modules** | Magisk / Official KSU LKM / No-Root / FPC1540 verified | Stock `FPC1540` load/reset/wake alignment (FPC/Goodix mutually exclusive), 2D software face unlock, pure no-Magisk `boot_noroot.img` (`elish618_bootinit` + `elish618_resetprop`), official `ksud boot-patch` KernelSU v3.3.2 LKM (`boot_ksu.img`), and Magisk 31.1 (`boot.img`) verified. Goodix hardware batch remains untested. |

## Credits

See [`docs/REFERENCES.md`](docs/REFERENCES.md) for detailed component mapping and license verification:

1. **[Linux Kernel Stable (`linux-6.18.y` / v6.18.32)](https://git.kernel.org/pub/scm/linux/kernel/git/stable/linux.git)** (`GPL-2.0-only`) — Upstream `SM8250` platform, `drm/msm`, `q6dsp`, `cs35l41`, `ath11k`, `hci_qca`, `venus`, `camss`, `ov13b10`, `ov8856`, `dw9714`, `ktz8866`, `bq27xxx`, and base `sm8250-xiaomi-elish` DTS.
2. **[SM8250 Mainline & postmarketOS Community (`sm8250-mainline/linux` / `pmaports`)](https://gitlab.com/sm8250-mainline/linux)** (`GPL-2.0-only`) — Thanks to Jianhua Lu (`lujianhua000`) and SM8250 Mainline / [postmarketOS](https://gitlab.postmarketos.org/postmarketOS/pmaports) contributors for `xiaomi-elish` device-tree bringup, dual-DSI C-PHY `panel-novatek-nt36523`, and 8× `CS35L41` speaker topology.
3. **[Xiaomi Kernel OpenSource (`elish-r-oss`)](https://github.com/MiCode/Xiaomi_Kernel_OpenSource/tree/elish-r-oss)** (`GPL-2.0-only`) — Reference stock kernel and Novatek `nt36523` SPI no-flash TDDI touch/stylus driver (forward-ported to Linux 6.18 in `src/kernel/drivers/input/touchscreen/nt36523/`).
4. **[HexagonRPC (`linux-msm/hexagonrpc`)](https://github.com/linux-msm/hexagonrpc)** (`GPL-3.0-or-later`) — Reverse FastRPC filesystem/memory daemon by The Sensor Shell Contributors (`src/hexagonrpc/`).
5. **[Mesa 3D Freedreno / Turnip (`mesa`)](https://gitlab.freedesktop.org/mesa/mesa)** (`MIT`) — Open-source Adreno 650 `Turnip` Vulkan 1.3 driver and `u_gralloc` linear modifier bridge (`patches/0002-mesa-turnip-elish618-gralloc-linear.patch`).
6. **[ANGLE — Almost Native Graphics Layer Engine](https://chromium.googlesource.com/angle/angle)** (`BSD-3-Clause`) — OpenGL ES-on-Vulkan translation paired with `src/graphics/elish618_gles_shim.c`.
7. **[Android Open Source Project (AOSP)](https://android.googlesource.com/)** (`Apache-2.0` / `GPL-2.0-only`) — Hardware AIDL specifications, software KeyMint reference libraries, `libdrm` headers, and staging `ashmem` (`src/ashmem_elish/`).
8. **[Magisk (`topjohnwu/Magisk`)](https://github.com/topjohnwu/Magisk)** (`GPL-3.0-or-later`) — Ramdisk `overlay.d` early-init injection and `resetprop` mechanism.

---

## License

- Original code and kernel patches in this repository are licensed under **GPL-2.0-only**; bundled or derived third-party components retain their respective open-source licenses (see [`LICENSE`](LICENSE), [`NOTICE`](NOTICE), and `src/hexagonrpc/COPYING`).
- Always back up and verify your device's stock `boot`, `vendor_boot`, and `dtbo` partitions via `./scripts/backup-device.sh` before flashing.

See [face component licenses](docs/FACE-LICENSES.txt) for OpenCV, YuNet, SFace and libc++.

## Sponsor

This project is completely free and open source. If this mainline Linux 6.18 + HyperOS 4 port for Xiaomi Pad 5 Pro helped you, voluntary sponsorship is appreciated:

<img src="docs/images/sponsor-wechat.jpg" alt="WeChat Sponsor QR" width="240" />
