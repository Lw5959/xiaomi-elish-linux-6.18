# elish 原装 Pogo 键盘：可选的 HyperOS 输入法切换脚本

仅适用于小米平板 5 Pro Wi-Fi（elish）上实测的 HyperOS 4.0.6.0.XPYCNXM、Android 17、Linux 6.18.32、Magisk 31.1 和用户 0。脚本不随镜像安装。依赖板载 USB 3206:3ffc、`xiaomi-keyboard/irq_count` 和 Magisk BusyBox ash。脚本校验 `framework.jar` 的 SHA-256，因为调用的输入服务编号与系统版本有关。系统更新后若校验失败，脚本会退出。

**限制：运行时会暂停这款键盘上报的鼠标和触控板接口。** 需要这些功能时请勿安装。实测环境曾在打字时发生 SurfaceFlinger RenderEngine 创建 54×54、format 5 纹理失败。暂停指针接口后短测未复现，尚未确定引发崩溃的图层，也未验证长期稳定性。

## 行为

板载控制器在键盘分离后仍枚举，`attached` 在两种状态下均读到 1。脚本在等待时把 `show_ime_with_hard_keyboard` 设为 1；接好后先按一次 Shift，等约一秒再打字。脚本从该键盘的 evdev 事件中判断是否有按下动作，不记录键值。唤醒后它启用合并的键鼠输入设备并把设置改为 0，搜狗小米版实测只显示候选框。

键盘中断计数变化或显示服务退出后恢复等待模式。中断并非可靠的连接状态，可能需要再按一次 Shift。系统仍可能列出实体键盘。实测接入、输入拼音、分离后重新点搜索框均正常；手动启动通过，未验证冷启动。

## 安装与撤销

先记下 `adb shell settings --user 0 get secure show_ime_with_hard_keyboard` 的结果。确认没有同名服务，在本目录执行：

```sh
adb push 91_elish_pogo.sh /data/local/tmp/91_elish_pogo.sh
adb shell 'su -c "cp /data/local/tmp/91_elish_pogo.sh /data/adb/service.d/91_elish_pogo.sh && chmod 0755 /data/adb/service.d/91_elish_pogo.sh"'
```

下次开机由 Magisk 启动。用 `adb logcat -d -s ElishPogo:I` 查看 idle / active 切换。卸载时移除 `/data/adb/service.d/91_elish_pogo.sh` 并重启，恢复指针接口。然后用 `adb shell settings --user 0 put secure show_ime_with_hard_keyboard 0` 恢复原值（若原值为 1 则改用 1；若为 null 则用 `delete secure show_ime_with_hard_keyboard`）。
