#include <errno.h>
#include <fcntl.h>
#include <linux/bpf.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>
#include "hwui_blur_patch.inc"

static uint64_t rd64_le(const uint8_t *p) {
    uint64_t v = 0;
    for (int i = 0; i < 8; i++) v |= ((uint64_t)p[i] << (i * 8));
    return v;
}

static void wr64_le(uint8_t *p, uint64_t v) {
    for (int i = 0; i < 8; i++) p[i] = (uint8_t)((v >> (i * 8)) & 0xffU);
}

static uint32_t calc_crc32(const uint8_t *buf, size_t len) {
    uint32_t crc = 0xffffffffU;
    for (size_t i = 0; i < len; i++) {
        crc ^= buf[i];
        for (int b = 0; b < 8; b++) {
            crc = (crc >> 1) ^ (0xedb88320U & (0U - (crc & 1U)));
        }
    }
    return ~crc;
}

static uint16_t rd16(const uint8_t *p) {
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static uint32_t rd32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void wr32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xffU);
    p[1] = (uint8_t)((v >> 8) & 0xffU);
    p[2] = (uint8_t)((v >> 16) & 0xffU);
    p[3] = (uint8_t)((v >> 24) & 0xffU);
}

static void wr32_be(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)((v >> 24) & 0xffU);
    p[1] = (uint8_t)((v >> 16) & 0xffU);
    p[2] = (uint8_t)((v >> 8) & 0xffU);
    p[3] = (uint8_t)(v & 0xffU);
}

static uint32_t rotl32(uint32_t x, int n) {
    return (x << n) | (x >> (32 - n));
}

static uint32_t calc_adler32(const uint8_t *buf, size_t len) {
    uint32_t s1 = 1U;
    uint32_t s2 = 0U;
    size_t i = 0;
    while (i < len) {
        size_t chunk = len - i;
        if (chunk > 5552U) chunk = 5552U;
        for (size_t j = 0; j < chunk; j++) {
            s1 += buf[i + j];
            s2 += s1;
        }
        s1 %= 65521U;
        s2 %= 65521U;
        i += chunk;
    }
    return (s2 << 16) | s1;
}

static void sha1_block(uint32_t h[5], const uint8_t blk[64]) {
    uint32_t w[80];
    for (int i = 0; i < 16; i++) {
        w[i] = ((uint32_t)blk[i * 4] << 24) |
               ((uint32_t)blk[i * 4 + 1] << 16) |
               ((uint32_t)blk[i * 4 + 2] << 8) |
               (uint32_t)blk[i * 4 + 3];
    }
    for (int i = 16; i < 80; i++) {
        w[i] = rotl32(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
    }
    uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4];
    for (int i = 0; i < 80; i++) {
        uint32_t f, k;
        if (i < 20) {
            f = (b & c) | ((~b) & d);
            k = 0x5a827999U;
        } else if (i < 40) {
            f = b ^ c ^ d;
            k = 0x6ed9eba1U;
        } else if (i < 60) {
            f = (b & c) | (b & d) | (c & d);
            k = 0x8f1bbcdcU;
        } else {
            f = b ^ c ^ d;
            k = 0xca62c1d6U;
        }
        uint32_t tmp = rotl32(a, 5) + f + e + k + w[i];
        e = d;
        d = c;
        c = rotl32(b, 30);
        b = a;
        a = tmp;
    }
    h[0] += a;
    h[1] += b;
    h[2] += c;
    h[3] += d;
    h[4] += e;
}

static void calc_sha1(const uint8_t *buf, size_t len, uint8_t out[20]) {
    uint32_t h[5] = {
        0x67452301U, 0xefcdab89U, 0x98badcfeU, 0x10325476U, 0xc3d2e1f0U
    };
    size_t off = 0;
    while (off + 64 <= len) {
        sha1_block(h, buf + off);
        off += 64;
    }
    uint8_t tail[128];
    memset(tail, 0, sizeof(tail));
    size_t rem = len - off;
    if (rem > 0) {
        memcpy(tail, buf + off, rem);
    }
    tail[rem] = 0x80U;
    size_t total_blk = (rem < 56) ? 64 : 128;
    uint64_t bit_len = (uint64_t)len * 8ULL;
    for (int i = 0; i < 8; i++) {
        tail[total_blk - 1 - i] = (uint8_t)((bit_len >> (i * 8)) & 0xffU);
    }
    sha1_block(h, tail);
    if (total_blk == 128) {
        sha1_block(h, tail + 64);
    }
    for (int i = 0; i < 5; i++) {
        wr32_be(out + i * 4, h[i]);
    }
}

/*
 * 修复澎湃 OS 4 /system_ext/framework/miui-wifi-service.jar 在原厂 HIDL wpa_supplicant 下的空指针崩溃：
 * 平板跨屏协同打开手机应用（如手机 QQ）建立平板 GO P2P 组时，HIDL 回调不填充 WifiP2pGroup.interfaceAddress，
 * 原方法 WifiP2pServiceImplInjector.saveGroupInterfaceMacAddress 直接调用 macAddressFromByteArray(null)
 * 导致 system_server WifiHandlerThread 抛出 IllegalArgumentException 崩溃重启。
 * 此处在内存副本中将 0x203078 处的 12 字节替换为读取已填充的 group.getOwner().deviceAddress，并更新 DEX 与 ZIP 校验。
 */
static int patch_wifi_jar(const char *in_path, const char *out_path) {
    static const uint8_t kOrigSeq[12] = {
        0x54, 0x30, 0x74, 0x00, 0x71, 0x10, 0x58, 0x40, 0x00, 0x00, 0x0c, 0x00
    };
    static const uint8_t kReplSeq[12] = {
        0x6e, 0x10, 0x60, 0x03, 0x03, 0x00, 0x0c, 0x00, 0x54, 0x00, 0x6c, 0x00
    };
    const size_t kPatchOff = 0x203078UL;

    int fd = open(in_path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return 1;
    struct stat st;
    if (fstat(fd, &st) != 0 || st.st_size <= (off_t)(kPatchOff + 64) || st.st_size > 16 * 1024 * 1024) {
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

    int patched = 0;
    uint32_t new_crc = 0;
    for (size_t i = 0; i + 30 <= sz; i++) {
        if (rd32(buf + i) == 0x04034b50U) {
            uint16_t method = rd16(buf + i + 8);
            uint32_t csize = rd32(buf + i + 18);
            uint16_t fnlen = rd16(buf + i + 26);
            uint16_t exlen = rd16(buf + i + 28);
            size_t data_off = i + 30 + fnlen + exlen;
            if (method == 0 && fnlen == 11 && data_off + csize <= sz &&
                memcmp(buf + i + 30, "classes.dex", 11) == 0 &&
                csize >= kPatchOff + sizeof(kOrigSeq)) {
                uint8_t *dex = buf + data_off;
                if (memcmp(dex, "dex\n", 4) == 0 &&
                    memcmp(dex + kPatchOff, kOrigSeq, sizeof(kOrigSeq)) == 0) {
                    memcpy(dex + kPatchOff, kReplSeq, sizeof(kReplSeq));
                    calc_sha1(dex + 32, csize - 32, dex + 12);
                    wr32(dex + 8, calc_adler32(dex + 12, csize - 12));
                    new_crc = calc_crc32(dex, csize);
                    wr32(buf + i + 14, new_crc);
                    patched = 1;
                    break;
                }
            }
        }
    }
    if (!patched) {
        free(buf);
        return 5;
    }

    for (size_t i = 0; i + 46 <= sz; i++) {
        if (rd32(buf + i) == 0x02014b50U) {
            uint16_t fnlen = rd16(buf + i + 28);
            if (fnlen == 11 && i + 46 + fnlen <= sz &&
                memcmp(buf + i + 46, "classes.dex", 11) == 0) {
                wr32(buf + i + 16, new_crc);
            }
        }
    }

    int ofd = open(out_path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (ofd < 0) {
        free(buf);
        return 6;
    }
    size_t woff = 0;
    while (woff < sz) {
        ssize_t n = write(ofd, buf + woff, sz - woff);
        if (n <= 0) {
            close(ofd);
            free(buf);
            return 7;
        }
        woff += (size_t)n;
    }
    close(ofd);
    chmod(out_path, 0644);
    free(buf);
    return 0;
}


/*
 * 将原厂 Stored (无压缩) bootanimation.zip 中 desc.txt 的 "2136 3200 " 等比缩放为
 * "1600 2400 " 并同步更新 ZIP Local Header 与 Central Directory 的 CRC-32，
 * 避免 2136x3200 画布在 1600x2560 面板上居中裁剪掉左侧 (横屏底部) 的三个动态加载小点。
 */
static int patch_bootanim_zip(const char *in_path, const char *out_path) {
    int fd = open(in_path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return 1;
    struct stat st;
    if (fstat(fd, &st) != 0 || st.st_size <= 64 || st.st_size > 16 * 1024 * 1024) {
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

    int patched = 0;
    uint32_t new_crc = 0;
    /* 1. 查找 desc.txt 的 Local File Header (0x04034b50) 并原地替换分辨率与 CRC-32 */
    for (size_t i = 0; i + 30 <= sz; i++) {
        if (rd32(buf + i) == 0x04034b50U) {
            uint16_t method = rd16(buf + i + 8);
            uint32_t csize = rd32(buf + i + 18);
            uint16_t fnlen = rd16(buf + i + 26);
            uint16_t exlen = rd16(buf + i + 28);
            size_t data_off = i + 30 + fnlen + exlen;
            if (method == 0 && fnlen == 8 && data_off + csize <= sz &&
                memcmp(buf + i + 30, "desc.txt", 8) == 0 && csize >= 10) {
                for (size_t k = 0; k + 10 <= csize; k++) {
                    if (memcmp(buf + data_off + k, "2136 3200 ", 10) == 0) {
                        memcpy(buf + data_off + k, "1600 2400 ", 10);
                        new_crc = calc_crc32(buf + data_off, csize);
                        wr32(buf + i + 14, new_crc);
                        patched = 1;
                        break;
                    }
                }
            }
        }
    }
    if (!patched) {
        free(buf);
        return 5;
    }

    /* 2. 同步更新 Central Directory Header (0x02014b50) 中 desc.txt 的 CRC-32 */
    for (size_t i = 0; i + 46 <= sz; i++) {
        if (rd32(buf + i) == 0x02014b50U) {
            uint16_t fnlen = rd16(buf + i + 28);
            if (fnlen == 8 && i + 46 + fnlen <= sz &&
                memcmp(buf + i + 46, "desc.txt", 8) == 0) {
                wr32(buf + i + 16, new_crc);
            }
        }
    }

    int ofd = open(out_path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (ofd < 0) {
        free(buf);
        return 6;
    }
    size_t woff = 0;
    while (woff < sz) {
        ssize_t n = write(ofd, buf + woff, sz - woff);
        if (n <= 0) {
            close(ofd);
            free(buf);
            return 7;
        }
        woff += (size_t)n;
    }
    close(ofd);
    chmod(out_path, 0644);
    free(buf);
    return 0;
}


/*
 * 在 early-init 阶段校验并修补 /system/lib64/libhwui.so 到 tmpfs 内存副本：
 * 仅当 ELF 头、PT_LOAD 可执行段尺寸、9 处目标指令与尾部全零 Cave 完全匹配时写入补丁，
 * 恢复控制中心卡片/磁贴/滑轨与通知栏卡片在无父级模糊容器下的 CIE-LAB 半透明背景。
 */
static int patch_hwui_so(const char *in_path, const char *out_path) {
    int fd = open(in_path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return 1;
    struct stat st;
    if (fstat(fd, &st) != 0 || (size_t)st.st_size < HWUI_CAVE_END || st.st_size > 32 * 1024 * 1024) {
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

    if (memcmp(buf, "\x7f""ELF", 4) != 0 ||
        rd64_le(buf + HWUI_PHDR_FILESZ_OFF) != HWUI_ORIG_FILESZ ||
        rd64_le(buf + HWUI_PHDR_FILESZ_OFF + 8) != HWUI_ORIG_FILESZ) {
        free(buf);
        return 5;
    }
    for (size_t i = HWUI_CAVE_OFF; i < HWUI_CAVE_END; i++) {
        if (buf[i] != 0) {
            free(buf);
            return 6;
        }
    }
    const size_t nhooks = sizeof(kHwuiHooks) / sizeof(kHwuiHooks[0]);
    for (size_t i = 0; i < nhooks; i++) {
        if (rd32(buf + kHwuiHooks[i].off) != kHwuiHooks[i].orig) {
            free(buf);
            return 7;
        }
    }

    wr64_le(buf + HWUI_PHDR_FILESZ_OFF, HWUI_NEW_FILESZ);
    wr64_le(buf + HWUI_PHDR_FILESZ_OFF + 8, HWUI_NEW_FILESZ);
    for (size_t i = 0; i < nhooks; i++) {
        wr32(buf + kHwuiHooks[i].off, kHwuiHooks[i].repl);
    }
    memcpy(buf + HWUI_CAVE_OFF, kHwuiCaveBytes, sizeof(kHwuiCaveBytes));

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
 * 修复澎湃 OS 4 MiuiSystemUI.apk 在开启 debug.sysui.screenshot_blur=1 时的锁屏密码界面毛玻璃失效与残留背景问题：
 * 1) 解锁态下拉控制中心 / 通知中心继续保持 screenshot_blur=1 的 120Hz ScreenCapture + RenderEffect 快速路径，
 *    避免 libhwui MiSelfBlur mergeSnapshot 纹理竞争导致的控制中心上下滑动渲染异常与 150ms 卡顿；
 * 2) 锁屏态 (isKeyguard / statusBarState == 1) 将 ShadeSolidBackgroundController.window 强制置 0.0f，
 *    禁止把息屏前前台应用截图 (如设置页) 或纯灰兜底色 (0x7f060db8) 绘制到锁屏底层；
 * 3) 允许 ShadeWindowBlurControllerImpl 在锁屏输密码 (Bouncer) 时向 SurfaceFlinger 下发实时 SkiaVk Kawase
 *    窗口毛玻璃模糊 (backgroundBlurRadius=77)，直接模糊真实的锁屏壁纸且不覆盖解锁态 ScreenshotDrawable。
 */
static int patch_sysui_apk(const char *in_path, const char *out_path) {
    /* 1. ShadeSolidBackgroundController$start$$inlined$combine$1$3: isKeyguard 时跳转 0080 返回 0.0f */
    static const uint8_t kOrig1[4] = { 0x54, 0xa1, 0x08, 0x9c };
    static const uint8_t kRepl1[4] = { 0x28, 0x18, 0x00, 0x00 }; /* goto +0x18 (0080); nop */
    const size_t kOff1 = 0x514944UL;

    /* 2. ShadeWindowBlurControllerImpl$start$1$1$1: 禁止 setBackgroundColor 覆盖 windowBackground 的 ScreenshotDrawable */
    static const uint8_t kOrig2[6] = { 0x6e, 0x20, 0x01, 0x0e, 0x98, 0x00 };
    static const uint8_t kRepl2[6] = { 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 };
    const size_t kOff2 = 0x5164bcUL;

    /* 3. ShadeWindowBlurControllerImpl$windowBlurRatio$2$1: screenshotBlur=true 时直接返回 keyguardWindowBlurRatio (0.0->1.0 渐变) */
    static const uint8_t kOrig3[4] = { 0x38, 0x07, 0x04, 0x00 };
    static const uint8_t kRepl3[4] = { 0x39, 0x07, 0x33, 0x00 }; /* if-nez v7, +0x33 (0053) */
    const size_t kOff3 = 0x517574UL;

    int fd = open(in_path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return 1;
    struct stat st;
    if (fstat(fd, &st) != 0 || st.st_size <= (off_t)(kOff3 + 64) || st.st_size > 128 * 1024 * 1024) {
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

    int patched = 0;
    uint32_t new_crc = 0;
    for (size_t i = 0; i + 30 <= sz; i++) {
        if (rd32(buf + i) == 0x04034b50U) {
            uint16_t method = rd16(buf + i + 8);
            uint32_t csize = rd32(buf + i + 18);
            uint16_t fnlen = rd16(buf + i + 26);
            uint16_t exlen = rd16(buf + i + 28);
            size_t data_off = i + 30 + fnlen + exlen;
            if (method == 0 && fnlen == 12 && data_off + csize <= sz &&
                memcmp(buf + i + 30, "classes3.dex", 12) == 0 &&
                csize >= kOff3 + sizeof(kOrig3)) {
                uint8_t *dex = buf + data_off;
                if (memcmp(dex, "dex\n", 4) == 0 &&
                    memcmp(dex + kOff1, kOrig1, sizeof(kOrig1)) == 0 &&
                    memcmp(dex + kOff2, kOrig2, sizeof(kOrig2)) == 0 &&
                    memcmp(dex + kOff3, kOrig3, sizeof(kOrig3)) == 0) {
                    memcpy(dex + kOff1, kRepl1, sizeof(kRepl1));
                    memcpy(dex + kOff2, kRepl2, sizeof(kRepl2));
                    memcpy(dex + kOff3, kRepl3, sizeof(kRepl3));
                    calc_sha1(dex + 32, csize - 32, dex + 12);
                    wr32(dex + 8, calc_adler32(dex + 12, csize - 12));
                    new_crc = calc_crc32(dex, csize);
                    wr32(buf + i + 14, new_crc);
                    patched = 1;
                    break;
                }
            }
        }
    }
    if (!patched) {
        free(buf);
        return 5;
    }

    for (size_t i = 0; i + 46 <= sz; i++) {
        if (rd32(buf + i) == 0x02014b50U) {
            uint16_t fnlen = rd16(buf + i + 28);
            if (fnlen == 12 && i + 46 + fnlen <= sz &&
                memcmp(buf + i + 46, "classes3.dex", 12) == 0) {
                wr32(buf + i + 16, new_crc);
            }
        }
    }

    int ofd = open(out_path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (ofd < 0) {
        free(buf);
        return 6;
    }
    size_t woff = 0;
    while (woff < sz) {
        ssize_t n = write(ofd, buf + woff, sz - woff);
        if (n <= 0) {
            close(ofd);
            free(buf);
            return 7;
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
