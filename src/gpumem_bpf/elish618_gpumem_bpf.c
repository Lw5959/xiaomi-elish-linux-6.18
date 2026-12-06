#include "gpumem_bpf.h"

#include <errno.h>
#include <fcntl.h>
#include <linux/bpf.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

#include "hwui_blur_patch.inc"

/*
 * 在 early-init 阶段校验并修补 /system/lib64/libhwui.so 到 tmpfs 内存副本：
 * 按 PT_LOAD[0x400000] 原始 p_filesz 自适应选择 OS4.0.0.42 (0x91bba8) 或 OS4.0.6.0 (0x920b08) 配置，
 * 校验补丁表中的每个原始指令/常量和全零 Cave，再写入补丁。
 * OS4.0.6.0 的表额外包含关闭顶部 MiGradientBlur 的同步入口 Hook。
 */
static int patch_hwui_so(const char *in_path, const char *out_path) {
    int fd = open(in_path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return 1;
    struct stat st;
    if (fstat(fd, &st) != 0 || st.st_size < 0xd1d000 || st.st_size > 32 * 1024 * 1024) {
        close(fd);
        return 2;
    }
    size_t sz = (size_t)st.st_size;
    uint8_t *buf = (uint8_t *)malloc(sz);
    if (!buf) {
        close(fd);
        return 3;
    }
    size_t off = 0;
    while (off < sz) {
        ssize_t n = read(fd, buf + off, sz - off);
        if (n <= 0) {
            free(buf);
            close(fd);
            return 4;
        }
        off += (size_t)n;
    }
    close(fd);

    if (memcmp(buf, "\x7f""ELF", 4) != 0) {
        free(buf);
        return 5;
    }

    uint64_t cur_filesz = rd64_le(buf + HWUI_PHDR_FILESZ_OFF);
    uint64_t cur_memsz = rd64_le(buf + HWUI_PHDR_FILESZ_OFF + 8);
    const HwuiPatchProfile *prof = NULL;
    const size_t nprofs = sizeof(kHwuiProfiles) / sizeof(kHwuiProfiles[0]);
    for (size_t p = 0; p < nprofs; p++) {
        if (cur_filesz == kHwuiProfiles[p].orig_filesz &&
            cur_memsz == kHwuiProfiles[p].orig_filesz &&
            sz >= kHwuiProfiles[p].cave_end) {
            prof = &kHwuiProfiles[p];
            break;
        }
    }
    if (!prof) {
        free(buf);
        return 5;
    }

    for (size_t i = prof->cave_off; i < prof->cave_end; i++) {
        if (buf[i] != 0) {
            free(buf);
            return 6;
        }
    }
    for (size_t i = 0; i < prof->nhooks; i++) {
        if ((size_t)prof->hooks[i].off + 4 > sz ||
            rd32(buf + prof->hooks[i].off) != prof->hooks[i].orig) {
            free(buf);
            return 7;
        }
    }

    wr64_le(buf + HWUI_PHDR_FILESZ_OFF, prof->new_filesz);
    wr64_le(buf + HWUI_PHDR_FILESZ_OFF + 8, prof->new_filesz);
    for (size_t i = 0; i < prof->nhooks; i++) {
        wr32(buf + prof->hooks[i].off, prof->hooks[i].repl);
    }
    memcpy(buf + prof->cave_off, prof->cave_bytes, prof->cave_len);

    int ofd = open(out_path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (ofd < 0) {
        free(buf);
        return 8;
    }
    size_t woff = 0;
    while (woff < sz) {
        ssize_t n = write(ofd, buf + woff, sz - woff);
        if (n <= 0) {
            close(ofd);
            free(buf);
            return 9;
        }
        woff += (size_t)n;
    }
    close(ofd);
    chmod(out_path, 0644);
    free(buf);
    return 0;
}

/*
 * 在 early-init (netd 启动前) 修补 /system_ext/lib64/liboemnetdimpl.so 到内存副本：
 * 将澎湃 OS 后台流量丢包限速器 TrafficLimiter / TrafficMobileLimiter 的 6 个核心入口
 * 替换为返回 0 (成功) 的 BTI 空操作，根除 netd 创建 tc_limiter_OUTPUT / tc_limiter 链
 * 并下发 65kbit/s (8.1KB/s) xt_hashlimit 丢包规则导致小米应用商店与后台下载卡死的问题。
 */
static int patch_oemnetd_so(const char *in_path, const char *out_path) {
    typedef struct {
        uint32_t off;
        uint32_t orig[3];
    } OemNetdStub;
    static const OemNetdStub kStubs[6] = {
        { 0x060650U, { 0xd503233fU, 0xd101c3ffU, 0xa9027bfdU } }, /* TrafficLimiter::enable() */
        { 0x061094U, { 0xd503233fU, 0xd10143ffU, 0xa9037bfdU } }, /* TrafficLimiter::updateWifiUploadBlackList */
        { 0x0611b4U, { 0xd503233fU, 0xd10203ffU, 0xa9057bfdU } }, /* TrafficLimiter::updateWifiUploadLimiter */
        { 0x061334U, { 0xd503245fU, 0x3941a408U, 0x7100051fU } }, /* TrafficLimiter::limit(bool, long) */
        { 0x061ce0U, { 0xd503233fU, 0xd10183ffU, 0xa9027bfdU } }, /* TrafficMobileLimiter::enable */
        { 0x062348U, { 0xd503245fU, 0x3941a408U, 0x7100051fU } }, /* TrafficMobileLimiter::limit */
    };
    int fd = open(in_path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return 1;
    struct stat st;
    if (fstat(fd, &st) != 0 || st.st_size < 0x070000 || st.st_size > 8 * 1024 * 1024) {
        close(fd);
        return 2;
    }
    size_t sz = (size_t)st.st_size;
    uint8_t *buf = (uint8_t *)malloc(sz);
    if (!buf) {
        close(fd);
        return 3;
    }
    size_t off = 0;
    while (off < sz) {
        ssize_t n = read(fd, buf + off, sz - off);
        if (n <= 0) {
            free(buf);
            close(fd);
            return 4;
        }
        off += (size_t)n;
    }
    close(fd);

    if (memcmp(buf, "\x7f""ELF", 4) != 0) {
        free(buf);
        return 5;
    }
    for (size_t i = 0; i < 6; i++) {
        uint32_t a = kStubs[i].off;
        if (rd32(buf + a) != kStubs[i].orig[0] ||
            rd32(buf + a + 4) != kStubs[i].orig[1] ||
            rd32(buf + a + 8) != kStubs[i].orig[2]) {
            free(buf);
            return 6;
        }
    }
    for (size_t i = 0; i < 6; i++) {
        uint32_t a = kStubs[i].off;
        wr32(buf + a, 0xd503245fU);     /* bti c */
        wr32(buf + a + 4, 0x2a1f03e0U); /* mov w0, wzr */
        wr32(buf + a + 8, 0xd65f03c0U); /* ret */
    }

    int ofd = open(out_path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (ofd < 0) {
        free(buf);
        return 7;
    }
    size_t woff = 0;
    while (woff < sz) {
        ssize_t n = write(ofd, buf + woff, sz - woff);
        if (n <= 0) {
            close(ofd);
            free(buf);
            return 8;
        }
        woff += (size_t)n;
    }
    close(ofd);
    chmod(out_path, 0644);
    free(buf);
    return 0;
}

/*
 * 为 Android 17 libmeminfo.so::ReadProcessGpuUsageKb() 创建并固定匹配规格的内核 BPF Hash Map
 * (/sys/fs/bpf/map_gpuMem_gpu_mem_total_map: key=uint64_t, value=uint64_t)，
 * 避免主线 Linux 6.18 缺少 GKI gpu_mem_total tracepoint 时触发 BpfMapRO::abortOnMismatch()。
 */
int main(int argc, char **argv) {
    if (argc == 4 && strcmp(argv[1], "--patch-bootanim") == 0) {
        return patch_bootanim_zip(argv[2], argv[3]);
    }
    if (argc == 4 && strcmp(argv[1], "--patch-hwui") == 0) {
        return patch_hwui_so(argv[2], argv[3]);
    }
    if (argc == 4 && strcmp(argv[1], "--patch-wifi-jar") == 0) {
        return patch_wifi_jar(argv[2], argv[3]);
    }
    if (argc == 4 && strcmp(argv[1], "--patch-oemnetd") == 0) {
        return patch_oemnetd_so(argv[2], argv[3]);
    }
    if (argc == 4 && strcmp(argv[1], "--patch-sysui-apk") == 0) {
        return patch_sysui_apk(argv[2], argv[3]);
    }

    const char *path = "/sys/fs/bpf/map_gpuMem_gpu_mem_total_map";
    if (access(path, F_OK) == 0) {
        chmod(path, 0644);
        printf("already pinned: %s\n", path);
        return 0;
    }
    union bpf_attr attr;
    memset(&attr, 0, sizeof(attr));
    attr.map_type = BPF_MAP_TYPE_HASH;
    attr.key_size = sizeof(uint64_t);
    attr.value_size = sizeof(uint64_t);
    attr.max_entries = 1024;
    strncpy(attr.map_name, "gpu_mem_total", sizeof(attr.map_name) - 1);

    int map_fd = (int)syscall(__NR_bpf, BPF_MAP_CREATE, &attr, sizeof(attr));
    if (map_fd < 0) {
        fprintf(stderr, "BPF_MAP_CREATE failed: %s\n", strerror(errno));
        return 1;
    }

    union bpf_attr pin;
    memset(&pin, 0, sizeof(pin));
    pin.pathname = (uint64_t)(uintptr_t)path;
    pin.bpf_fd = (uint32_t)map_fd;
    if (syscall(__NR_bpf, BPF_OBJ_PIN, &pin, sizeof(pin)) < 0) {
        fprintf(stderr, "BPF_OBJ_PIN(%s) failed: %s\n", path, strerror(errno));
        close(map_fd);
        return 2;
    }
    close(map_fd);
    chmod(path, 0644);
    printf("pinned BPF map ok: %s\n", path);
    return 0;
}
