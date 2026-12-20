# Xiaomi Pad 5 Pro Wi-Fi · elish

[简体中文](README.md) · [Build and restore](docs/BUILD.en.md) · [Screenshots](docs/HARDWARE.md#实机截图) · [Flashing guide (Chinese)](docs/RELEASE.md)

This port runs Linux 6.18.32 and Xiaomi HyperOS 4 (Android 17) on the Wi-Fi model. The local v4 candidate uses one `vendor_boot.img` for both displays. The kernel uses the ABL panel name; the stock fingerprint service identifies the sensor independently. Only CSOT + FPC has been tested with a temporary boot on v3 partitions. BOE, Goodix and full upgrades remain unverified. See the [acceptance checklist](TODO.md).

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
| **Qualcomm V816 ABL boot** | Normal reboot verified | The port uses Boot Header v3, preserves firmware memory reservations and restores the original reboot mode. Panic recovery is unverified. |
| **11" 2560×1600 120Hz Dual-DSI Display** | CSOT verified, BOE untested | Mainline `drm/msm` DPU1 + `panel-novatek-nt36523` (automatic panel and touch firmware selection) + custom `AIDL IComposer3` |
| **Adreno 650 GPU Vulkan / GLES** | Partial | Mesa 25.0.3 `Turnip` + Android 17 `ANGLE`. YV12 texture imports passed on five sizes. NV12 render targets and NV21 sampling can still fail. |
| **Real-Time Kawase Blur & Lockscreen Blur** | Working | `SkiaVk` Kawase blur + runtime `MiuiSystemUI` patch for crisp lockscreen wallpaper and `backgroundBlurRadius=77` PIN bouncer frosted glass |
| **Touch and stylus** | Double tap confirmed on CSOT | DRM panel notifications drive touch recovery independently of the first displayed frame. Stylus input remains unverified. |
| **CS35L41 audio** | Partial | Factory coefficients and calibration read back for all eight amplifiers. Playback and capture routing on the full package await device verification. |
| **Front/Rear Cameras, AF, Video & Torch** | Working | Mainline `camss` + rear `OV13B10` (13MP) + `DW9714` Tenengrad contrast AF + front `OV8856` (8MP) + `PM8150L` flash LED + custom soft-ISP Camera HAL3 |
| **Venus Hardware Video Codec** | Direct decoding verified, app integration pending | On RC25, `/dev/video14` decoded H.264 and HEVC Main / Main 10. The system player used software Codec2 for H.264. `/dev/video15` alone does not establish hardware encoding in apps. |
| **Wi-Fi 6 (`QCA6390`) & Xiaomi HyperConnect** | Connected at 5200 MHz | `ath11k_pci` with signed cfg80211 regulatory data. Other regions and channels remain unverified. |
| **Bluetooth (`QCA6390`)** | Audio tested previously | Composite keyboard and touchpad input tested via virtual HID only. No physical pairing or gesture test yet. |
| **SLPI sensors and folio switches** | 45 sensors enumerated | The CSOT tablet registered both `SW_LID` and `SW_TABLET_MODE` with the temporary device tree overlay. Physical cover behavior remains unverified. |
| **Dual-Cell Fuel Gauge & Backlight** | Working | `bq27xxx` external power status sync + `KTZ8866` 11-bit backlight curve (`bl_power=4` true off on sleep) |
| **Lock screen, Keystore and Xiaomi services** | Native services registered | Android uses the original Gatekeeper and Keymaster HALs. Shared-secret negotiation and the Xiaomi setup wizard completed on the CSOT tablet. |
| **Type-C and OTG** | Verified by owner | The FAT32 drive mounted in 3.74 seconds after a write and safe ejection. Wired ADB reconnected automatically. |
| **Persistent Early USB ADB & MTP** | macOS transfer verified | ConfigFS `ffs.adb` and `ffs.mtp` coexisted. A 4096-byte object round-tripped intact. Windows remains untested. |
| **Fingerprint and face** | FPC service and existing enrollment verified on v4 | The owner verified FPC and local 2D face unlock on an earlier build. New enrollment, touch authentication and Goodix still need testing on v4. |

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
