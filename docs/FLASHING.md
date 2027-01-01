# 小米平板 5 Pro Wi-Fi（elish）澎湃 OS 4 · Linux 6.18.32 v7 刷机说明

本指南面向 **v7 正式线刷包（`elish-OS4.0.6.0.XPYCNXM-6.18.32-release-v7.7z`）**，覆盖 Windows、macOS 与 Linux 的完整线刷流程、版本选择与常见报错排查。

---

## 一、确认适用范围与注意事项

- **仅限机型**：小米平板 5 Pro 11 英寸 **Wi-Fi 版**（代号 `elish` / `K81A` / 型号 `M2105K81AC`）。**严禁用于 5G 版（`enuma`）或其他机型**。
- **无需选屏幕/指纹批次**：包内统一使用一份 `vendor_boot.img`，开机按 ABL 面板 ID 自动匹配 CSOT / BOE 屏幕及触控固件，原厂指纹服务独立识别 FPC / Goodix。
- **必须已解锁 Bootloader**：且**刷机后严禁重新锁定 Bootloader**（本包关闭 AVB 校验，回锁必变砖）。
- **必须先备份个人数据**：刷机有风险；且当前系统 SELinux 为 Permissive、用户数据未启用文件级加密（FBE），请勿用于存放敏感信息。
- **不是卡刷包，不支持 MiFlash，也不要直接双击 `.bat`**：为防止误清数据，脚本强制要求在命令行传入 `--erase-data` 或 `--keep-data` 确认参数。

---

## 二、刷机前准备

### 1. 核对压缩包与解压

使用 **7-Zip**（Windows 推荐）、**Bandizip** 或 macOS `7z` 完整解压 `elish-OS4.0.6.0.XPYCNXM-6.18.32-release-v7.7z`，**保留完整的 `images/` 子目录结构**，切勿单独拖出脚本运行。

校验包内文件完整性（推荐）：
- **Windows（PowerShell）**：
  ```powershell
  Get-FileHash .\elish-OS4.0.6.0.XPYCNXM-6.18.32-release-v7.7z -Algorithm SHA256
  ```
  核对输出结果与随包发布的 `.7z.sha256` 一致（v7：`62a01adfcb116bfefb63d9d7079a551e3e0483c85c948db989886d51b499ec82`）。
- **macOS**：在解压目录执行 `shasum -a 256 -c SHA256SUMS.txt`
- **Linux**：在解压目录执行 `sha256sum -c SHA256SUMS.txt`

### 2. 准备 Android SDK Platform-Tools（ADB + Fastboot）

- 下载官方最新版 **Android SDK Platform-Tools**（**清空安装必须包含 `fastboot` 同目录下的 `make_f2fs` / `make_f2fs.exe`**，不要用精简版/老旧版 fastboot）。
- 两种用法任选其一：
  1. 将 `platform-tools` 目录加入系统 `PATH`；
  2. **最省事（Windows 推荐）**：直接把 `adb.exe`、`fastboot.exe`、`make_f2fs.exe`、`AdbWinApi.dll`、`AdbWinUsbApi.dll` 等全部文件复制到**线刷包解压后的根目录**（与 `flash_all.bat` 同级），脚本会自动优先使用当前目录下的工具。
- **Windows 驱动与接口**：确保已安装小米 / Google USB Fastboot 驱动；遇到连接不稳定或识别失败时，优先插**台式机主板后置直出 USB 口**并换用支持数据传输的优质线缆。

---

## 三、选择 Root 版本与刷机方式

### 1. 三种 Root 版本怎么选

| 版本 | 对应镜像 | 刷完后安装的管理端（随包提供） | 适用人群 |
| --- | --- | --- | --- |
| **KernelSU v3.3.2 原生 LKM（推荐）** | `images/boot_ksu.img` | `KernelSU_v3.3.2_32767-release.apk` | 基于 AOSP `android17-6.18` GKI 官方 `ksud` 原生修补，内核级授权更隐蔽 |
| **Magisk v31.1** | `images/boot.img` | `Magisk-v31.1.apk` | 习惯 Magisk 生态与既有模块的用户 |
| **纯净免 Root** | `images/boot_noroot.img` | 无需安装 | 不需要 Root，或希望直接把纯净 `boot_noroot.img` 交给官方 KernelSU / Magisk App 自行修补 |

> **为什么是修补 `boot.img` 而不是 `init_boot.img`？**  
> 小米平板 5 Pro（elish）出厂基于 Android 11 / Boot Header v3 分区表，整机只有 `boot_a/b` 和 `vendor_boot_a/b`，**硬件分区表不存在 `init_boot` 分区**，因此官方 KernelSU / Magisk 均直接修补 `boot.img`。

### 2. 清空刷机 vs 保数据升级怎么选

| 当前平板状态 | 应该选哪种 | 说明 |
| --- | --- | --- |
| 官方 MIUI / 澎湃 OS、其他类原生 / 移植包，或首次刷入本项目 | **必须选「清空刷机」** | 不同系统加密状态、分区布局与认证链不兼容，保数据预检会主动拦截 |
| 已刷入本项目同源 **v3 / v4 / v5 / v6**，且原系统可正常开机解锁 | **可选「保数据升级」** | 仅升级系统与内核链，保留 `/data`；升级前仍务必做好重要数据备份 |

---

## 四、开始刷机

先打开终端并进入**解压后的线刷包目录**（里面能看到 `flash_all.bat`、`images/` 等文件）：
- **Windows 快速打开 CMD**：在解压目录的文件资源管理器地址栏直接输入 `cmd` 并回车。
- **Windows PowerShell 注意**：PowerShell 运行当前目录脚本需要在命令前加 `.\`（例如 `.\flash_all_ksu.bat --erase-data`），推荐直接用 **CMD（命令提示符）**，省去前缀与编码差异。

### 路线 A：全新安装 / 清空数据线刷（会清空全部数据）

1. 平板彻底**关机**，同时长按 **电源键 + 音量下键**，屏幕出现 `FASTBOOT` 字样后松手。
2. 用 USB 数据线连接电脑，确保只连接这一台设备（如连接多台设备，可在命令末尾追加 `-s 序列号`）。
3. 可先执行 `fastboot devices`，确认能看到设备序列号及 `fastboot`。
4. 按你需要的 Root 版本，执行下方对应命令：

| Root 版本 | Windows（CMD） | Windows（PowerShell） | macOS / Linux |
| --- | --- | --- | --- |
| **KernelSU v3.3.2（推荐）** | `flash_all_ksu.bat --erase-data` | `.\flash_all_ksu.bat --erase-data` | `./flash_all_ksu.sh --erase-data` |
| **Magisk v31.1** | `flash_all.bat --erase-data` | `.\flash_all.bat --erase-data` | `./flash_all.sh --erase-data` |
| **纯净免 Root** | `flash_all_no_magisk.bat --erase-data` | `.\flash_all_no_magisk.bat --erase-data` | `./flash_all_no_magisk.sh --erase-data` |

5. 脚本会自动核对机型（`elish`）、解锁状态与 `make_f2fs`，随后依次刷入 `vbmeta`、`dtbo_a`、`vendor_boot_a`、`boot_a`、`super`，格式化 `userdata` 为 F2FS、刷入 `metadata` 并激活 A 槽自动重启。**全程切勿拔线或断电**（刷写 `super.img` 约 9 GB，耗时数分钟，请耐心等待）。

---

### 路线 B：同源 v3 / v4 / v5 / v6 保数据升级至 v7

1. **不要手动进 Fastboot！** 让平板**正常开机进入原系统**，输入原锁屏密码解锁到桌面。
2. 在原系统中开启「开发者选项 → USB 调试」，用数据线连接电脑并在平板弹窗上点击「允许 USB 调试」。
3. （可选）先单独做只读预检（不会重启或刷写）：
   - Windows（**仅限 CMD**）：`adb shell -T sh < check-upgrade.sh`
   - macOS / Linux：`adb shell -T sh < check-upgrade.sh`
   - 末行显示 `ELISH_KEEP_DATA_CHECK_OK` 即表示满足升级条件。
4. 按你需要的 Root 版本，在解压目录执行下方命令：

| Root 版本 | Windows（CMD） | Windows（PowerShell） | macOS / Linux |
| --- | --- | --- | --- |
| **KernelSU v3.3.2（推荐）** | `flash_all_except_storage_ksu.bat --keep-data` | `.\flash_all_except_storage_ksu.bat --keep-data` | `./flash_all_except_storage_ksu.sh --keep-data` |
| **Magisk v31.1** | `flash_all_except_storage.bat --keep-data` | `.\flash_all_except_storage.bat --keep-data` | `./flash_all_except_storage.sh --keep-data` |
| **纯净免 Root** | `flash_all_except_storage_no_magisk.bat --keep-data` | `.\flash_all_except_storage_no_magisk.bat --keep-data` | `./flash_all_except_storage_no_magisk.sh --keep-data` |

5. 脚本会自动完成预检、按同一 USB 序列号重启进入 Fastboot、等待最多 60 秒识别 Fastboot、核对机型/解锁/A 槽后刷入系统与内核分区并重启（跳过 `userdata` 与 `metadata`）。

---

### 路线 C（可选）：仅临时 RAM 引导体验（不写入任何分区）

仅适合已在本项目同源基线、想先无损体验新内核的用户（重启一次即完全退回原内核；不会更新 `super` 与 `vendor_boot`）：

```bash
fastboot boot images/boot_ksu.img      # KernelSU v3.3.2 版
# 或 fastboot boot images/boot.img     # Magisk v31.1 版
# 或 fastboot boot images/boot_noroot.img  # 纯净免 Root 版
```

---

## 五、刷机完成后的配置

- 首次开机约 30–60 秒，过渡动画期间可能出现短暂黑屏，属正常现象。
- 进桌面后按所选版本安装随包提供的管理端 APK：
  - KernelSU 版：安装 `KernelSU_v3.3.2_32767-release.apk`
  - Magisk 版：安装 `Magisk-v31.1.apk`
- **从 Magisk 切换到 KernelSU 的用户**：建议先在原系统或安全模式下移除 Magisk 专有冲突模块；如需 Zygisk 能力，可在 KernelSU 中安装 `ZygiskNext` 或 `ReZygisk`。
- **请勿重新锁定 Bootloader**；B 槽不包含完整系统，请勿手动切换至 B 槽。

---

## 六、常见问题与报错排查

| 现象 / 报错 | 原因与解决方法 |
| --- | --- |
| 双击 `.bat` 提示 `Stopped before flashing...` 或一闪而过 | 正常安全拦截。请按上文在 **CMD** 中进入解压目录并显式加 `--erase-data` 或 `--keep-data` 运行，不要双击，也不要用 MiFlash。 |
| PowerShell 提示“无法将 `flash_all.bat` 识别为 cmdlet” | PowerShell 运行当前目录脚本必须加 `.\`，如 `.\flash_all_ksu.bat --erase-data`，或改用 CMD 运行。 |
| 报错 `fastboot.exe not found` / `adb.exe not found` / `make_f2fs.exe not found` | 未安装完整版 Android SDK Platform-Tools 或未加入 `PATH`。最简方法：将官方 Platform-Tools 全部文件直接复制到与 `flash_all.bat` 同级目录。 |
| 报错 `No Fastboot device detected` 或等待 60 秒超时 `Fastboot device ... not found within 60s` | Fastboot USB 驱动未装好或数据线/前置 USB 口不稳定。此时**尚未刷写任何分区**，检查设备管理器驱动、换主板后置 USB 口后重试（保数据超时后长按电源键可重启回原系统）。 |
| 报错 `Multiple Fastboot devices detected` 或多台 ADB 设备冲突 | 电脑同时连了多台安卓设备。拔掉多余设备，或在命令后追加 `-s 设备序列号`（先用 `fastboot devices` / `adb devices` 查看）。 |
| 保数据预检报错（如加密状态不符、来源不明、不是 A 槽、发现更新快照） | 当前系统不满足无损升级条件。**不要为了跳过报错直接改成清空脚本或删除锁屏文件/手动切槽**，先正常使用原系统完整备份后，再决定是否做全新清空安装。 |
| 遇到异常关机、黑屏或桌面异常退出 | 恢复开机并解锁后，尽量在再次重启前，于解压目录通过 **CMD** 运行只读诊断命令 `adb shell -T sh < diagnose-shutdown.sh`，保存终端输出以便反馈排查。 |

完整更新日志、已验证能力边界与历史版本变更请查看 [RELEASE.md](RELEASE.md)。
