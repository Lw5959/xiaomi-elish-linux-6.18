/*
 * elish618_bootinit.c — 去 Magisk 的纯净 Android 17 两阶段 PID 1 引导器
 *
 * 设计目标：
 * 1) 彻底摆脱 magiskinit / .backup/.magisk / overlay.d / magiskd，使 boot_noroot.img
 *    成为 100% 纯净的无 Magisk 镜像，直接通过官方 KernelSU Manager (ksud) 原生修补。
 * 2) 兼容官方 ksuinit 交接链：
 *    - 纯净启动：内核直接运行 /init (本程序)。
 *    - 官方 KSU 修补后：内核运行 /init (官方 ksuinit) -> 加载 /kernelsu.ko ->
 *      symlink("init.real", "/init") -> execve("/init") -> 依然命中本程序。
 * 3) 两阶段交接机制：
 *    - Phase 1（初始 rootfs，未带 selinux_setup）：
 *      * 若为 Recovery 模式（既无 androidboot.force_normal_boot=1 也无 androidboot.mode=charger），
 *        直接原样 execve("/system/bin/init") 放行原生 Recovery。
 *      * 若为正常开机或关机充电：在 /postinstall 挂载可执行 tmpfs，将自身复制到
 *        /postinstall/e6i、将 /elish_stage 内容复制到 /postinstall/stage/，并把初始 rootfs
 *        中的 /system/bin/init 副本里唯一一处 "/system/bin/init\0"（16 字节）定长改写为
 *        "/postinstall/e6i\0"（同为 16 字节），卸载 /proc 后交给原厂 first_stage_init。
 *      * 原厂 first_stage_init 挂载 super/system/vendor/metadata 后调用 SwitchRoot("/system")，
 *        自动通过 MS_MOVE 把 /postinstall 迁移到新根，并执行 /postinstall/e6i selinux_setup。
 *    - Phase 2（已进入真实 /system，argv[1] == "selinux_setup"）：
 *      * 在 /dev/.elish_stage 挂载可执行 tmpfs（Android 17 second_stage 会主动卸载 /debug_ramdisk，
 *        但绝不会卸载 /dev 下的子挂载），将 /postinstall/stage 内容释放到 /dev/.elish_stage/；
 *      * 读取真实 /system/etc/init/hw/init.rc，末尾追加 "import /dev/.elish_stage/init.elish618.rc"
 *        生成 /dev/.elish_stage/.init.rc 并 bind-mount 覆盖 /system/etc/init/hw/init.rc
 *        （d_path 仍为 "/system/etc/init/hw/init.rc"，完全兼容官方 kernelsu.ko 的 is_init_rc 钩子）；
 *      * init.elish618.rc 在 early-init 首位将 /dev/.elish_stage bind-mount 到 /debug_ramdisk，
 *        使全部既有脚本和 HAL 路径保持 100% 兼容；
 *      * 若存在 /dev/.elish_stage/init.usb.configfs.rc，同样 bind-mount 覆盖原厂文件；
 *      * MNT_DETACH 清理 /postinstall 后，携带原始 envp 原样 execve("/system/bin/init", "selinux_setup")，
 *        使官方 kernelsu.ko 的 selinux_setup (preinit) 与 second_stage 钩子 100% 正常触发。
 */

#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <sys/types.h>
#include <unistd.h>

#define STAGE_SRC_DIR      "/elish_stage"
#define HANDOFF_MNT        "/postinstall"
#define HANDOFF_BIN        "/postinstall/e6i"
#define HANDOFF_STAGE_DIR  "/postinstall/stage"
#define STAGE_LIVE_DIR     "/dev/.elish_stage"
#define STOCK_INIT_BIN     "/system/bin/init"
#define SYSTEM_INIT_RC     "/system/etc/init/hw/init.rc"
#define SYSTEM_USB_RC      "/system/etc/init/hw/init.usb.configfs.rc"
#define ELISH_INIT_RC      STAGE_LIVE_DIR "/init.elish618.rc"
#define PATCHED_INIT_RC    STAGE_LIVE_DIR "/.init.rc"
#define ELISH_USB_RC       STAGE_LIVE_DIR "/init.usb.configfs.rc"

/* 两者必须严格等长（16 字符 + NUL），以便原地定长替换 first_stage_init 字符串表。 */
_Static_assert(sizeof(STOCK_INIT_BIN) == sizeof(HANDOFF_BIN),
               "HANDOFF_BIN length must equal STOCK_INIT_BIN");

static int g_kmsg_fd = -1;

static void kmsg_open(void) {
    if (g_kmsg_fd >= 0) return;
    g_kmsg_fd = open("/dev/kmsg", O_WRONLY | O_CLOEXEC);
    if (g_kmsg_fd < 0) {
        /* 极早期 devtmpfs 尚未挂载时借用临时字符设备输出日志，用完即删 */
        if (mknod("/.elish_kmsg", S_IFCHR | 0600, makedev(1, 11)) == 0) {
            g_kmsg_fd = open("/.elish_kmsg", O_WRONLY | O_CLOEXEC);
            unlink("/.elish_kmsg");
        }
    }
}

static void kmsg_log(const char *fmt, ...) {
    char buf[512];
    va_list ap;
    int n;

    if (g_kmsg_fd < 0) kmsg_open();
    if (g_kmsg_fd < 0) return;

    va_start(ap, fmt);
    n = vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if (n <= 0) return;
    if ((size_t)n >= sizeof(buf)) n = (int)(sizeof(buf) - 1);
    (void)write(g_kmsg_fd, buf, (size_t)n);
}

static bool write_all(int fd, const void *buf, size_t len) {
    const uint8_t *p = (const uint8_t *)buf;
    while (len > 0) {
        ssize_t w = write(fd, p, len);
        if (w < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        p += (size_t)w;
        len -= (size_t)w;
    }
    return true;
}

static bool copy_file_mode(const char *src, const char *dst, mode_t mode) {
    int in_fd = open(src, O_RDONLY | O_CLOEXEC);
    if (in_fd < 0) return false;

    int out_fd = open(dst, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, mode & 07777);
    if (out_fd < 0) {
        close(in_fd);
        return false;
    }

    uint8_t buf[65536];
    bool ok = true;
    for (;;) {
        ssize_t r = read(in_fd, buf, sizeof(buf));
        if (r == 0) break;
        if (r < 0) {
            if (errno == EINTR) continue;
            ok = false;
            break;
        }
        if (!write_all(out_fd, buf, (size_t)r)) {
            ok = false;
            break;
        }
    }

    if (ok) (void)fchmod(out_fd, mode & 07777);
    close(out_fd);
    close(in_fd);
    return ok;
}

static bool copy_tree_recursive(const char *src_dir, const char *dst_dir, bool unlink_src) {
    DIR *dp = opendir(src_dir);
    if (!dp) return false;

    if (mkdir(dst_dir, 0755) != 0 && errno != EEXIST) {
        closedir(dp);
        return false;
    }

    bool ok = true;
    struct dirent *de;
    while ((de = readdir(dp)) != NULL) {
        if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) continue;

        char spath[PATH_MAX];
        char dpath[PATH_MAX];
        if (snprintf(spath, sizeof(spath), "%s/%s", src_dir, de->d_name) >= (int)sizeof(spath) ||
            snprintf(dpath, sizeof(dpath), "%s/%s", dst_dir, de->d_name) >= (int)sizeof(dpath)) {
            ok = false;
            continue;
        }

        struct stat st;
        if (lstat(spath, &st) != 0) {
            ok = false;
            continue;
        }

        if (S_ISDIR(st.st_mode)) {
            if (mkdir(dpath, st.st_mode & 07777) != 0 && errno != EEXIST) {
                ok = false;
                continue;
            }
            (void)chmod(dpath, st.st_mode & 07777);
            if (!copy_tree_recursive(spath, dpath, unlink_src)) ok = false;
            if (unlink_src) (void)rmdir(spath);
        } else if (S_ISLNK(st.st_mode)) {
            char target[PATH_MAX];
            ssize_t len = readlink(spath, target, sizeof(target) - 1);
            if (len < 0) {
                ok = false;
                continue;
            }
            target[len] = '\0';
            (void)unlink(dpath);
            if (symlink(target, dpath) != 0) ok = false;
            if (unlink_src) (void)unlink(spath);
        } else if (S_ISREG(st.st_mode)) {
            if (!copy_file_mode(spath, dpath, st.st_mode)) {
                ok = false;
            } else if (unlink_src) {
                (void)unlink(spath);
            }
        }
    }

    closedir(dp);
    return ok;
}

static bool patch_first_stage_init_inplace(void) {
    struct stat st;
    if (stat(STOCK_INIT_BIN, &st) != 0 || st.st_size <= 0 || st.st_size > 32 * 1024 * 1024) {
        kmsg_log("<3>elish618_bootinit: invalid %s stat (errno=%d)\n", STOCK_INIT_BIN, errno);
        return false;
    }

    size_t size = (size_t)st.st_size;
    uint8_t *buf = (uint8_t *)malloc(size);
    if (!buf) return false;

    int fd = open(STOCK_INIT_BIN, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        free(buf);
        return false;
    }

    size_t off = 0;
    while (off < size) {
        ssize_t r = read(fd, buf + off, size - off);
        if (r <= 0) {
            if (r < 0 && errno == EINTR) continue;
            close(fd);
            free(buf);
            return false;
        }
        off += (size_t)r;
    }
    close(fd);

    const size_t pat_len = sizeof(STOCK_INIT_BIN); /* 含末尾 NUL */
    size_t hits = 0;
    for (size_t i = 0; i + pat_len <= size; i++) {
        if (memcmp(buf + i, STOCK_INIT_BIN, pat_len) == 0) {
            memcpy(buf + i, HANDOFF_BIN, pat_len);
            hits++;
        }
    }

    if (hits == 0) {
        kmsg_log("<3>elish618_bootinit: pattern %s not found in first_stage_init\n", STOCK_INIT_BIN);
        free(buf);
        return false;
    }

    const char *tmp_path = "/system/bin/.init.elish.tmp";
    int out = open(tmp_path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0755);
    if (out < 0) {
        free(buf);
        return false;
    }
    bool ok = write_all(out, buf, size);
    if (ok) (void)fchmod(out, st.st_mode & 07777);
    close(out);
    free(buf);

    if (!ok || rename(tmp_path, STOCK_INIT_BIN) != 0) {
        (void)unlink(tmp_path);
        return false;
    }

    kmsg_log("<6>elish618_bootinit: patched first_stage_init handoff target (%zu hit)\n", hits);
    return true;
}

static bool read_cmdline(char *buf, size_t cap) {
    int fd = open("/proc/cmdline", O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    ssize_t n = read(fd, buf, cap - 1);
    close(fd);
    if (n < 0) return false;
    buf[n] = '\0';
    return true;
}

static int run_phase1(int argc, char **argv, char **envp) {
    (void)argc;
    bool proc_mounted = false;
    if (access("/proc/cmdline", R_OK) != 0) {
        (void)mkdir("/proc", 0555);
        if (mount("proc", "/proc", "proc", 0, NULL) == 0) proc_mounted = true;
    }

    char cmdline[4096];
    bool is_normal_or_charger = true;
    if (read_cmdline(cmdline, sizeof(cmdline))) {
        bool normal = strstr(cmdline, "androidboot.force_normal_boot=1") != NULL;
        bool charger = strstr(cmdline, "androidboot.mode=charger") != NULL;
        if (!normal && !charger) {
            is_normal_or_charger = false;
        }
    }

    if (!is_normal_or_charger) {
        kmsg_log("<6>elish618_bootinit: recovery mode detected, passing through to stock init\n");
        if (proc_mounted) (void)umount("/proc");
        if (g_kmsg_fd >= 0) { close(g_kmsg_fd); g_kmsg_fd = -1; }
        execve(STOCK_INIT_BIN, argv, envp);
        return 1;
    }

    if (access(STAGE_SRC_DIR, F_OK) == 0) {
        (void)mkdir(HANDOFF_MNT, 0755);
        /* elish 为 force_normal_boot 设备，first_stage_init 会先 SwitchRoot("/first_stage_ramdisk")
         * 再 SwitchRoot("/system")；必须先创建 /first_stage_ramdisk/postinstall 供首次 MS_MOVE 落脚。 */
        (void)mkdir("/first_stage_ramdisk", 0755);
        (void)mkdir("/first_stage_ramdisk" HANDOFF_MNT, 0755);
        if (mount("tmpfs", HANDOFF_MNT, "tmpfs", 0, "mode=0755") == 0) {
            bool staged = copy_file_mode("/proc/self/exe", HANDOFF_BIN, 0755) &&
                          copy_tree_recursive(STAGE_SRC_DIR, HANDOFF_STAGE_DIR, true);
            (void)rmdir(STAGE_SRC_DIR);
            if (staged && patch_first_stage_init_inplace()) {
                kmsg_log("<6>elish618_bootinit: phase 1 staged cleanly on %s\n", HANDOFF_MNT);
            } else {
                kmsg_log("<3>elish618_bootinit: phase 1 staging failed (errno=%d), falling back\n", errno);
                (void)umount2(HANDOFF_MNT, MNT_DETACH);
            }
        } else {
            kmsg_log("<3>elish618_bootinit: mount tmpfs on %s failed (errno=%d)\n", HANDOFF_MNT, errno);
        }
    } else {
        kmsg_log("<4>elish618_bootinit: %s absent, skipping stage\n", STAGE_SRC_DIR);
    }

    if (proc_mounted) (void)umount("/proc");
    if (g_kmsg_fd >= 0) { close(g_kmsg_fd); g_kmsg_fd = -1; }
    execve(STOCK_INIT_BIN, argv, envp);
    return 1;
}

static bool prepare_patched_init_rc(void) {
    struct stat st;
    if (stat(SYSTEM_INIT_RC, &st) != 0 || st.st_size <= 0 || st.st_size > 2 * 1024 * 1024) {
        kmsg_log("<3>elish618_bootinit: cannot stat %s (errno=%d)\n", SYSTEM_INIT_RC, errno);
        return false;
    }

    size_t size = (size_t)st.st_size;
    char *buf = (char *)malloc(size);
    if (!buf) return false;

    int in_fd = open(SYSTEM_INIT_RC, O_RDONLY | O_CLOEXEC);
    if (in_fd < 0) {
        free(buf);
        return false;
    }
    size_t off = 0;
    while (off < size) {
        ssize_t r = read(in_fd, buf + off, size - off);
        if (r <= 0) {
            if (r < 0 && errno == EINTR) continue;
            close(in_fd);
            free(buf);
            return false;
        }
        off += (size_t)r;
    }
    close(in_fd);

    int out_fd = open(PATCHED_INIT_RC, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (out_fd < 0) {
        free(buf);
        return false;
    }

    static const char kImportLine[] = "import " ELISH_INIT_RC "\n";
    static const char kVendorAnchor[] = "import /vendor/etc/init/hw/init.";
    /* 必须插在 import /vendor/etc/init/hw/init.${ro.hardware}.rc 之前，
     * 使 init.elish618.rc 中的停用服务桩先于 init.qcom.rc / init.target.rc 登记，
     * 防止 vendor.per_mgr / vendor.qrtr-ns / vendor.lowi / displayfeature 等 4.19 旧服务逃逸启动。 */
    char *anchor = NULL;
    for (size_t i = 0; i + sizeof(kVendorAnchor) - 1 <= size; i++) {
        if ((i == 0 || buf[i - 1] == '\n') &&
            memcmp(buf + i, kVendorAnchor, sizeof(kVendorAnchor) - 1) == 0) {
            anchor = buf + i;
            break;
        }
    }

    bool ok;
    if (anchor) {
        size_t head_len = (size_t)(anchor - buf);
        ok = write_all(out_fd, buf, head_len) &&
             write_all(out_fd, kImportLine, sizeof(kImportLine) - 1) &&
             write_all(out_fd, anchor, size - head_len);
    } else {
        ok = write_all(out_fd, kImportLine, sizeof(kImportLine) - 1) &&
             write_all(out_fd, buf, size);
    }
    if (ok) (void)fchmod(out_fd, 0644);
    close(out_fd);
    free(buf);
    if (!ok) return false;

    if (mount(PATCHED_INIT_RC, SYSTEM_INIT_RC, NULL, MS_BIND, NULL) != 0) {
        kmsg_log("<3>elish618_bootinit: bind-mount %s failed (errno=%d)\n", SYSTEM_INIT_RC, errno);
        return false;
    }
    return true;
}

static int run_phase2(int argc, char **argv, char **envp) {
    kmsg_log("<6>elish618_bootinit: phase 2 entered inside /system\n");

    /* Android 17 second_stage 会在解析 init.rc 前主动 umount("/debug_ramdisk")；
     * 将运行期组件挂载到 /dev/.elish_stage（不受 second_stage 卸载影响），再由 early-init 首位绑定回 /debug_ramdisk。 */
    (void)umount2(STAGE_LIVE_DIR, MNT_DETACH);
    (void)mkdir(STAGE_LIVE_DIR, 0755);
    if (mount("tmpfs", STAGE_LIVE_DIR, "tmpfs", 0, "mode=0755") != 0) {
        kmsg_log("<3>elish618_bootinit: mount tmpfs on %s failed (errno=%d)\n",
                 STAGE_LIVE_DIR, errno);
    } else {
        (void)chmod(STAGE_LIVE_DIR, 0755);
        if (!copy_tree_recursive(HANDOFF_STAGE_DIR, STAGE_LIVE_DIR, true)) {
            kmsg_log("<4>elish618_bootinit: some stage files failed to copy into %s\n",
                     STAGE_LIVE_DIR);
        }
        if (access(ELISH_INIT_RC, R_OK) == 0) {
            if (prepare_patched_init_rc()) {
                kmsg_log("<6>elish618_bootinit: injected %s via %s\n", ELISH_INIT_RC, SYSTEM_INIT_RC);
            }
        }
        if (access(ELISH_USB_RC, R_OK) == 0 && access(SYSTEM_USB_RC, F_OK) == 0) {
            if (mount(ELISH_USB_RC, SYSTEM_USB_RC, NULL, MS_BIND, NULL) == 0) {
                kmsg_log("<6>elish618_bootinit: bind-mounted %s\n", SYSTEM_USB_RC);
            } else {
                kmsg_log("<4>elish618_bootinit: bind-mount %s failed (errno=%d)\n",
                         SYSTEM_USB_RC, errno);
            }
        }
    }

    /* 延迟卸载中转挂载点，execve 后内核自动回收全部临时内存，/postinstall 不留残余 */
    (void)umount2(HANDOFF_MNT, MNT_DETACH);

    /* 构造标准 argv[0] = "/system/bin/init", argv[1] = "selinux_setup"，保留原始 envp */
    char **new_argv = (char **)calloc((size_t)argc + 1, sizeof(char *));
    if (new_argv) {
        new_argv[0] = (char *)STOCK_INIT_BIN;
        for (int i = 1; i < argc; i++) new_argv[i] = argv[i];
        new_argv[argc] = NULL;
    }

    kmsg_log("<6>elish618_bootinit: handing off to %s %s\n",
             STOCK_INIT_BIN, argc >= 2 ? argv[1] : "");
    if (g_kmsg_fd >= 0) { close(g_kmsg_fd); g_kmsg_fd = -1; }

    execve(STOCK_INIT_BIN, new_argv ? new_argv : argv, envp);
    return 1;
}

int main(int argc, char **argv, char **envp) {
    /* 防止内核/早期 init 继承 0077 umask 导致非 root 服务无法访问阶段目录与配置文件 */
    umask(0);
    if (argc >= 2 && strcmp(argv[1], "selinux_setup") == 0) {
        return run_phase2(argc, argv, envp);
    }
    return run_phase1(argc, argv, envp);
}
