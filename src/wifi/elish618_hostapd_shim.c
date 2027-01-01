/*
 * elish618_hostapd_shim.c — 修复主线 ath11k 下 hostapd 2.4GHz SoftAP 100% 失败与 ACS 11 秒卡顿
 *
 * 根因：原厂 /vendor/bin/hw/hostapd 生成 /data/vendor/wifi/hostapd/hostapd_*.conf 时，
 *   1) 即使 hw_mode=g (2.4GHz) 也写入 ieee80211ac=1、vht_oper_chwidth=1 (80MHz)、
 *      he_oper_chwidth=1、ht_capab=[HT40+]，在主线 cfg80211/ath11k 上触发带宽校验失败；
 *   2) 未设置 acs_num_scans（默认 5 轮扫描约 11 秒），拖慢热点与小米互传 LocalOnlyHotspot 拉起。
 *
 * 做法：通过 LD_PRELOAD 拦截 hostapd 只读打开 hostapd_*.conf 的 fopen()，使用内核原生 memfd
 * 返回净化后的配置：2.4GHz 清除非法 VHT/80MHz 参数，双频统一加 acs_num_scans=1。
 */

#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/syscall.h>
#include <unistd.h>

#include <android/log.h>

#define LOG_TAG "elish618_hostapd_shim"
#define ALOGI(...) __android_log_print(ANDROID_LOG_INFO, LOG_TAG, __VA_ARGS__)

#define HOSTAPD_CONF_MAX_BYTES 16384
#define HOSTAPD_CONF_PREFIX    "hostapd_"
#define HOSTAPD_CONF_SUFFIX    ".conf"
#define HOSTAPD_2G_TOKEN       "hw_mode=g"
#define HOSTAPD_2G_FREQLIST    "2412 2437 2462"

static bool starts_with(const char* s, const char* prefix) {
    return strncmp(s, prefix, strlen(prefix)) == 0;
}

static bool ends_with(const char* s, const char* suffix) {
    size_t slen = strlen(s);
    size_t suflen = strlen(suffix);
    return slen >= suflen && strcmp(s + slen - suflen, suffix) == 0;
}

static bool is_hostapd_conf(const char* path) {
    if (!path) return false;
    const char* base = strrchr(path, '/');
    base = base ? base + 1 : path;
    size_t min_len = strlen(HOSTAPD_CONF_PREFIX) + strlen(HOSTAPD_CONF_SUFFIX) + 1;
    return strlen(base) >= min_len &&
           starts_with(base, HOSTAPD_CONF_PREFIX) &&
           ends_with(base, HOSTAPD_CONF_SUFFIX);
}

static bool is_read_only_mode(const char* mode) {
    if (!mode || mode[0] != 'r') return false;
    return strchr(mode, '+') == NULL && strchr(mode, 'w') == NULL && strchr(mode, 'a') == NULL;
}

FILE* fopen(const char* pathname, const char* mode) {
    typedef FILE* (*fopen_fn)(const char*, const char*);
    static fopen_fn real_fopen = NULL;
    if (!real_fopen) {
        real_fopen = (fopen_fn)dlsym(RTLD_NEXT, "fopen");
    }
    if (!real_fopen) {
        errno = ENOSYS;
        return NULL;
    }

    FILE* orig = real_fopen(pathname, mode);
    if (!orig || !is_read_only_mode(mode) || !is_hostapd_conf(pathname)) {
        return orig;
    }

    char raw[HOSTAPD_CONF_MAX_BYTES];
    size_t n = fread(raw, 1, sizeof(raw) - 1, orig);
    raw[n] = '\0';
    if (n == 0) {
        rewind(orig);
        return orig;
    }

    bool is_2g = (strstr(raw, HOSTAPD_2G_TOKEN "\n") != NULL ||
                  strstr(raw, HOSTAPD_2G_TOKEN "\r") != NULL ||
                  ends_with(raw, HOSTAPD_2G_TOKEN));

    int mfd = (int)syscall(SYS_memfd_create, "hostapd_conf_618", 0U);
    if (mfd < 0) {
        rewind(orig);
        return orig;
    }
    FILE* out = fdopen(mfd, "w+");
    if (!out) {
        close(mfd);
        rewind(orig);
        return orig;
    }

    bool has_acs_scans = false;
    char* saveptr = NULL;
    char* line = strtok_r(raw, "\n", &saveptr);
    while (line) {
        size_t l = strlen(line);
        while (l > 0 && line[l - 1] == '\r') line[--l] = '\0';

        if (starts_with(line, "acs_num_scans=")) {
            fputs("acs_num_scans=1\n", out);
            has_acs_scans = true;
        } else if (starts_with(line, "acs_exclude_dfs=")) {
            fputs("acs_exclude_dfs=1\n", out);
        } else if (is_2g && strcmp(line, "freqlist=") == 0) {
            /* 原厂在 2.4GHz 下输出空 freqlist= 导致 ACS 卡死，补齐 1/6/11 三个非重叠信道 */
            fputs("freqlist=" HOSTAPD_2G_FREQLIST "\n", out);
        } else if (is_2g && starts_with(line, "ieee80211ac=")) {
            fputs("ieee80211ac=0\n", out);
        } else if (is_2g && starts_with(line, "ieee80211ax=")) {
            fputs("ieee80211ax=0\n", out);
        } else if (is_2g && starts_with(line, "vht_oper_chwidth=")) {
            fputs("vht_oper_chwidth=0\n", out);
        } else if (is_2g && starts_with(line, "he_oper_chwidth=")) {
            fputs("he_oper_chwidth=0\n", out);
        } else if (is_2g && starts_with(line, "vht_capab=")) {
            /* 2.4GHz 下移除非法的 VHT 能力声明 */
        } else if (is_2g && starts_with(line, "ht_capab=")) {
            fputs("ht_capab=[SHORT-GI-20]\n", out);
        } else {
            fputs(line, out);
            fputc('\n', out);
        }
        line = strtok_r(NULL, "\n", &saveptr);
    }

    if (!has_acs_scans) {
        fputs("acs_num_scans=1\n", out);
    }
    fflush(out);
    rewind(out);
    fclose(orig);

    ALOGI("sanitized %s (band=%s, acs_num_scans=1)", pathname, is_2g ? "2.4GHz" : "5GHz");
    return out;
}
