#include "gpumem_bpf.h"

#include <fcntl.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>

/*
 * 修复澎湃 OS 4 /system_ext/framework/miui-wifi-service.jar 在原厂 HIDL wpa_supplicant 下的空指针崩溃：
 * 平板跨屏协同打开手机应用（如手机 QQ）建立平板 GO P2P 组时，HIDL 回调不填充 WifiP2pGroup.interfaceAddress，
 * 原方法 WifiP2pServiceImplInjector.saveGroupInterfaceMacAddress 直接调用 macAddressFromByteArray(null)
 * 导致 system_server WifiHandlerThread 抛出 IllegalArgumentException 崩溃重启。
 * 此处自适应兼容 OS4.0.0.42 (0x203078) 与 OS4.0.6.0 (0x20e41c)，将其替换为读取 group.getOwner().deviceAddress，
 * 并同步更新 DEX SHA-1 / Adler-32 与 ZIP CRC-32。
 */
int patch_wifi_jar(const char *in_path, const char *out_path) {
    typedef struct {
        size_t off;
        uint8_t orig[12];
        uint8_t repl[12];
    } WifiJarPatchSpec;

    static const WifiJarPatchSpec kSpecs[] = {
        {
            /* OS4.0.0.42: field@0074 + method@4058 -> method@0360 + field@006c */
            0x203078UL,
            { 0x54, 0x30, 0x74, 0x00, 0x71, 0x10, 0x58, 0x40, 0x00, 0x00, 0x0c, 0x00 },
            { 0x6e, 0x10, 0x60, 0x03, 0x03, 0x00, 0x0c, 0x00, 0x54, 0x00, 0x6c, 0x00 },
        },
        {
            /* OS4.0.6.0.XPYCNXM: field@0075 + method@418f -> method@0366 + field@006d */
            0x20e41cUL,
            { 0x54, 0x30, 0x75, 0x00, 0x71, 0x10, 0x8f, 0x41, 0x00, 0x00, 0x0c, 0x00 },
            { 0x6e, 0x10, 0x66, 0x03, 0x03, 0x00, 0x0c, 0x00, 0x54, 0x00, 0x6d, 0x00 },
        },
    };
    const size_t nspecs = sizeof(kSpecs) / sizeof(kSpecs[0]);

    int fd = open(in_path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return 1;
    struct stat st;
    if (fstat(fd, &st) != 0 || st.st_size <= 0x203100 || st.st_size > 16 * 1024 * 1024) {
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
                memcmp(buf + i + 30, "classes.dex", 11) == 0 && csize > 64) {
                uint8_t *dex = buf + data_off;
                if (memcmp(dex, "dex\n", 4) == 0) {
                    for (size_t s = 0; s < nspecs; s++) {
                        size_t poff = kSpecs[s].off;
                        if (csize >= poff + 12 &&
                            memcmp(dex + poff, kSpecs[s].orig, 12) == 0) {
                            memcpy(dex + poff, kSpecs[s].repl, 12);
                            calc_sha1(dex + 32, csize - 32, dex + 12);
                            wr32(dex + 8, calc_adler32(dex + 12, csize - 12));
                            new_crc = calc_crc32(dex, csize);
                            wr32(buf + i + 14, new_crc);
                            patched = 1;
                            break;
                        }
                    }
                    if (patched) break;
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
int patch_bootanim_zip(const char *in_path, const char *out_path) {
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
 * 在 classes3.dex 内按通配字段/方法索引的 Dalvik 字节码特征动态定位 4 处毛玻璃与色彩门控点：
 * 严格要求 4 处特征在 DEX 内各自精确命中 1 次，自适应兼容 OS4.0.0.42、OS4.0.6.0 及后续小版本。
 */
static int find_sysui_patch_sites(const uint8_t *dex, size_t len,
                                  size_t *out1, size_t *out2, size_t *out3, size_t *out4) {
    static const uint8_t kPre1[10] = {
        0x39, 0x01, 0x03, 0x00, 0x28, 0x1b, 0x38, 0x06, 0x16, 0x00
    };
    static const uint8_t kAnchor3[12] = {
        0x12, 0x05, 0x38, 0x07, 0x04, 0x00, 0x01, 0x51, 0x28, 0x30, 0x54, 0x67
    };

    size_t hit1 = 0, hit2 = 0, hit3 = 0, hit4 = 0;
    size_t cnt1 = 0, cnt2 = 0, cnt3 = 0, cnt4 = 0;

    for (size_t p = 10; p + 0x32 <= len; p += 2) {
        /* 1. ShadeSolidBackgroundController$start$$inlined$combine$1$3: isKeyguard 门控 */
        if (dex[p] == 0x54 && dex[p + 1] == 0xa1 &&
            dex[p + 4] == 0x54 && dex[p + 5] == 0x11 &&
            memcmp(dex + p - 10, kPre1, 10) == 0 &&
            memcmp(dex + p + 24, "\x38\x01\x08\x00", 4) == 0 &&
            memcmp(dex + p + 0x30, "\x12\x0b", 2) == 0) {
            hit1 = p;
            cnt1++;
        }

        /* 2. ShadeWindowBlurControllerImpl$start$1$1$1: 拦截 windowBackground.setBackgroundColor */
        if (dex[p] == 0xb6 && dex[p + 1] == 0xa9 &&
            dex[p + 2] == 0x54 && dex[p + 3] == 0x88 &&
            dex[p + 6] == 0x54 && dex[p + 7] == 0x88 &&
            dex[p + 10] == 0x72 && dex[p + 11] == 0x10 &&
            memcmp(dex + p + 14, "\x08\x00\x0c\x08\x1f\x08", 6) == 0 &&
            dex[p + 22] == 0x6e && dex[p + 23] == 0x20 &&
            memcmp(dex + p + 26, "\x98\x00\x07\x74\x28\x04", 6) == 0) {
            hit2 = p + 22;
            cnt2++;
        }

        /* 3. ShadeWindowBlurControllerImpl$windowBlurRatio$2$1: screenshotBlur=true 放行锁屏渐变模糊 */
        if (dex[p] == 0x38 && dex[p + 1] == 0x07 &&
            dex[p - 6] == 0x55 && dex[p - 5] == 0x77 &&
            memcmp(dex + p - 2, kAnchor3, 12) == 0) {
            hit3 = p;
            cnt3++;
        }

        /* 4. ScreenshotDrawableHelper$createScreenshot: 将 #4d555555 中性灰遮罩改为 #2e000000 纯黑微压暗 */
        if (memcmp(dex + p, "\x14\x09\x55\x55\x55\x4d", 6) == 0 &&
            dex[p - 2] == 0x0a && dex[p - 1] == 0x08 &&
            dex[p + 6] == 0x70 && dex[p + 7] == 0x30) {
            hit4 = p;
            cnt4++;
        }
    }

    if (cnt1 != 1 || cnt2 != 1 || cnt3 != 1 || cnt4 != 1) {
        return 0;
    }
    *out1 = hit1;
    *out2 = hit2;
    *out3 = hit3;
    *out4 = hit4;
    return 1;
}

/*
 * 修复澎湃 OS 4 MiuiSystemUI.apk 在开启 debug.sysui.screenshot_blur=1 时的锁屏毛玻璃与控制中心灰雾问题：
 * 1) 解锁态下拉控制中心 / 通知中心继续保持 screenshot_blur=1 的 120Hz ScreenCapture + RenderEffect 快速路径，
 *    避免 libhwui MiSelfBlur mergeSnapshot 纹理竞争导致的控制中心上下滑动渲染异常与 PassBlur 掉帧；
 * 2) 将 ScreenshotDrawableHelper 截屏混合的 #4d555555 (30% 中性灰) 改为 #2e000000 (18% 纯黑微压暗)：
 *    纯黑背景保持深邃纯黑零泛灰，彩色壁纸 100% 保留色度饱和度，纯白背景柔和压暗至 ~209 确保顶栏白字清晰；
 * 3) 锁屏态将 ShadeSolidBackgroundController.window 强制置 0.0f，并放行锁屏输密码实时 Kawase 模糊。
 */
int patch_sysui_apk(const char *in_path, const char *out_path) {
    static const uint8_t kRepl1[4] = { 0x28, 0x18, 0x00, 0x00 }; /* goto +0x18 (0080); nop */
    static const uint8_t kRepl2[6] = { 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 };
    static const uint8_t kRepl3[4] = { 0x39, 0x07, 0x33, 0x00 }; /* if-nez v7, +0x33 (0053) */
    static const uint8_t kRepl4[6] = { 0x14, 0x09, 0x00, 0x00, 0x00, 0x2e }; /* const v9, #0x2e000000 */

    int fd = open(in_path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return 1;
    struct stat st;
    if (fstat(fd, &st) != 0 || st.st_size <= 0x100000 || st.st_size > 128 * 1024 * 1024) {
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
                memcmp(buf + i + 30, "classes3.dex", 12) == 0 && csize > 128) {
                uint8_t *dex = buf + data_off;
                size_t off1 = 0, off2 = 0, off3 = 0, off4 = 0;
                if (memcmp(dex, "dex\n", 4) == 0 &&
                    find_sysui_patch_sites(dex, csize, &off1, &off2, &off3, &off4)) {
                    memcpy(dex + off1, kRepl1, sizeof(kRepl1));
                    memcpy(dex + off2, kRepl2, sizeof(kRepl2));
                    memcpy(dex + off3, kRepl3, sizeof(kRepl3));
                    memcpy(dex + off4, kRepl4, sizeof(kRepl4));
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
