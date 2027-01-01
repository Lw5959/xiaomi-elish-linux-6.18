/*
 * elish618_init_handoff.c — 官方 KernelSU ksuinit 与 magiskinit 之间的极简 PID 1 交接桩
 *
 * 根因：官方 ksuinit 加载 /kernelsu.ko 后会执行 symlink("init.real", "/init") 再 execve("/init")；
 * 若 /init.real 直接是 magiskinit，magiskinit 第一阶段会把软链 /init 原样挪到 /data/magiskinit，
 * 导致第二阶段 execv("/data/magiskinit") 因相对软链失效而报 ENOENT 触发 InitFatalReboot。
 *
 * 本桩位于 /init.real，原始 magiskinit 位于 /init.magisk：
 * 收到 ksuinit 交接后立刻将 /init.magisk 原子重命名回常规文件 /init，清理自身并 execve("/init")，
 * 既 100% 保持官方原版 ksuinit-aarch64 零改动，又让 magiskinit 无缝释放 overlay.d。
 */

#include <stdio.h>
#include <unistd.h>

int main(int argc, char **argv, char **envp) {
    (void)argc;
    (void)unlink("/init");
    if (rename("/init.magisk", "/init") != 0) {
        (void)symlink("/system/bin/init", "/init");
    }
    (void)unlink("/init.real");
    execve("/init", argv, envp);
    execve("/system/bin/init", argv, envp);
    return 1;
}
