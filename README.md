# 小米平板 5 Pro Wi-Fi · elish

[English](README.en.md) · [v4 目标](GOAL.md) · [验收清单](TODO.md) · [硬件与截图](docs/HARDWARE.md) · [构建与刷写](docs/BUILD.md) · [线刷说明](docs/RELEASE.md)

本项目将 Linux 6.18.32 和澎湃 OS 4（Android 17）适配到小米平板 5 Pro Wi-Fi。v4 本地候选包不要求选择硬件厂商：同一份 `vendor_boot.img` 由内核按 ABL 面板名匹配 CSOT / BOE 和对应触控固件，原厂指纹服务独立识别 FPC / Goodix。目前仅在 CSOT + FPC 的 K81A 上临时引导，未持久刷入新分区，其他组合待测。

## 当前状态

- 屏幕工作在 2560×1600、120 Hz。机主已验证双击亮屏，应用开关动画仍有长帧。
- 侧边指纹使用原机认证服务。软件 2D 人脸已验证录入和本人解锁，仅供主用户日常使用，不支持 TEE 比对或支付。
- v4 已在本机复测部分 YV12 纹理导入、抖音换片与登录态保留、5200 MHz 联网和 macOS MTP 双向传输。NV12 渲染目标、红果原剧集、Windows、快充和关机充电等尚未通过完整验收。
- 机主此前已确认蓝牙音箱播放，以及 OTG U 盘读写和安全弹出。v4 已实测 WPS 编辑 DOCX、CAJViewer 翻阅 PDF、中望 CAD 触控编辑 DWG 并重开；原生 CAJ 与 CAD 键盘坐标编辑未通过验收。键盘触控板和主动笔目前只有输入层证据。

**刷写前请备份。** 原厂认证服务无法保证沿用旧软件凭据。保留数据脚本不迁移密钥。当前 SELinux 为 Permissive，用户数据未开启文件加密。临时引导不会更新 ODM 或 vendor。

## 代码入口

| 功能 | 源码和配置 |
| --- | --- |
| 内核与设备树 | [内核覆盖文件](src/kernel/) · [板级设备树](src/kernel/arch/arm64/boot/dts/qcom/) · [补丁](patches/) · [配置](config/) |
| 面板与触控 | [面板驱动](src/kernel/drivers/gpu/drm/panel/) · [触控驱动](src/kernel/drivers/input/touchscreen/nt36523/) · [双击设置](src/touch/) |
| 图层合成与缓冲区 | [Composer3](src/composer3/) · [Allocator、Mapper 和 GLES](src/graphics/) · [GPU 内存统计](src/gpumem_bpf/) |
| 音视频与外设 | [音频](src/audio/) · [蓝牙](src/bluetooth/) · [相机](src/camera/) · [传感器 FastRPC](src/hexagonrpc/) |
| 认证与解锁 | [QTEE、FPC 和 Goodix](src/qtee/) · [软件人脸](src/face/) |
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
