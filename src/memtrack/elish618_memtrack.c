/*
 * elish618_memtrack.c — 小米平板 5 Pro (elish) Linux 6.18.32 原生 AIDL android.hardware.memtrack.IMemtrack/default (V1)
 *
 * 交易码、Parcelable 布局及全部常量已对照 AOSP hardware/interfaces/memtrack/aidl (MemtrackType.aidl /
 * MemtrackRecord.aidl) 及本机 /system/lib64/android.hardware.memtrack-V1-ndk.so 反汇编精确核验。
 *   - 主线 drm/msm 模式读取 /proc/<pid>/fdinfo/<fd> 的 drm-total-memory / drm-shared-memory；
 *   - KGSL 模式兼容读取 /sys/class/kgsl/kgsl/proc/<pid>/gpumem_{mapped,unmapped}。
 */

#define _GNU_SOURCE
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <android/binder_ibinder.h>
#include <android/binder_parcel.h>
#include <android/binder_status.h>
#include <android/log.h>

#define LOG_TAG "elish618_memtrack"
#define ALOGI(...) __android_log_print(ANDROID_LOG_INFO,  LOG_TAG, __VA_ARGS__)
#define ALOGE(...) __android_log_print(ANDROID_LOG_ERROR, LOG_TAG, __VA_ARGS__)

extern void AIBinder_markVintfStability(AIBinder* binder);
extern bool ABinderProcess_setThreadPoolMaxThreadCount(uint32_t numThreads);
extern void ABinderProcess_startThreadPool(void);
extern void ABinderProcess_joinThreadPool(void);
extern binder_status_t AServiceManager_addService(AIBinder* binder, const char* instance);

static const char* const kMemtrackDesc = "android.hardware.memtrack.IMemtrack";
static const char* const kMemtrackInst = "android.hardware.memtrack.IMemtrack/default";
static const int32_t kMemtrackVersion  = 1;
static const char* const kMemtrackHash = "25438132a462bf5b6f4334d966c95b70824e66c0";

/* 核验自 android.hardware.memtrack-V1-ndk.so BpMemtrack */
enum {
    TX_GET_MEMORY             = FIRST_CALL_TRANSACTION + 0,
    TX_GET_GPU_DEVICE_INFO    = FIRST_CALL_TRANSACTION + 1,
    TX_GET_INTERFACE_VERSION  = LAST_CALL_TRANSACTION - 0,
    TX_GET_INTERFACE_HASH     = LAST_CALL_TRANSACTION - 1,
};

/* AOSP hardware/interfaces/memtrack/aidl/android/hardware/memtrack/MemtrackType.aidl */
enum MemtrackType {
    MEMTRACK_TYPE_OTHER      = 0,
    MEMTRACK_TYPE_GL         = 1,
    MEMTRACK_TYPE_GRAPHICS   = 2,
    MEMTRACK_TYPE_MULTIMEDIA = 3,
    MEMTRACK_TYPE_CAMERA     = 4,
};

/* AOSP hardware/interfaces/memtrack/aidl/android/hardware/memtrack/MemtrackRecord.aidl */
#define FLAG_SMAPS_ACCOUNTED   (1 << 1)
#define FLAG_SMAPS_UNACCOUNTED (1 << 2)
#define FLAG_SHARED            (1 << 3)
#define FLAG_SHARED_PSS        (1 << 4)
#define FLAG_PRIVATE           (1 << 5)
#define FLAG_SYSTEM            (1 << 6)
#define FLAG_DEDICATED         (1 << 7)
#define FLAG_NONSECURE         (1 << 8)
#define FLAG_SECURE            (1 << 9)

#define AIDL_STATUS_OK            0
#define AIDL_PARCEL_NON_NULL      1
#define MEMTRACK_BINDER_THREADS   2
#define MEMTRACK_MAX_SEEN_CLIENTS 32
#define MEMTRACK_GPU_DEV_ID       0
#define BYTES_PER_KIB             1024ULL
#define BYTES_PER_MIB             (1024ULL * 1024ULL)
#define BYTES_PER_GIB             (1024ULL * 1024ULL * 1024ULL)

struct mem_rec {
    int32_t flags;
    int64_t bytes;
};

static bool starts_with(const char* s, const char* prefix) {
    return strncmp(s, prefix, strlen(prefix)) == 0;
}

static int64_t parse_drm_size_bytes(const char* val) {
    while (*val && isspace((unsigned char)*val)) val++;
    char* end = NULL;
    unsigned long long num = strtoull(val, &end, 10);
    if (!end || end == val) return 0;
    while (*end && isspace((unsigned char)*end)) end++;
    if (strncasecmp(end, "KiB", 3) == 0 || strncasecmp(end, "kB", 2) == 0) {
        return (int64_t)(num * BYTES_PER_KIB);
    }
    if (strncasecmp(end, "MiB", 3) == 0 || strncasecmp(end, "MB", 2) == 0) {
        return (int64_t)(num * BYTES_PER_MIB);
    }
    if (strncasecmp(end, "GiB", 3) == 0 || strncasecmp(end, "GB", 2) == 0) {
        return (int64_t)(num * BYTES_PER_GIB);
    }
    return (int64_t)num;
}

static bool read_u64_sysfs(const char* path, int64_t* out) {
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    char buf[64];
    ssize_t n = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if (n <= 0) return false;
    buf[n] = '\0';
    *out = strtoll(buf, NULL, 10);
    return true;
}

/* 扫描 /proc/<pid>/fdinfo 汇总主线 drm/msm 进程独享与共享显存，按 drm-client-id 去重 */
static void collect_drm_msm_memory(int32_t pid, int64_t* out_priv, int64_t* out_shared) {
    *out_priv = 0;
    *out_shared = 0;
    if (pid <= 0) return;

    char fd_dir_path[64];
    snprintf(fd_dir_path, sizeof(fd_dir_path), "/proc/%d/fd", pid);
    DIR* dir = opendir(fd_dir_path);
    if (!dir) return;

    uint64_t seen_clients[MEMTRACK_MAX_SEEN_CLIENTS];
    int seen_cnt = 0;

    static const char kDriPrefix[]      = "/dev/dri/";
    static const char kKeyDriver[]      = "drm-driver:";
    static const char kKeyClientId[]    = "drm-client-id:";
    static const char kKeyTotalMem[]    = "drm-total-memory:";
    static const char kKeySharedMem[]   = "drm-shared-memory:";

    struct dirent* ent;
    while ((ent = readdir(dir)) != NULL) {
        if (!isdigit((unsigned char)ent->d_name[0])) continue;
        char link_path[96], target[128];
        snprintf(link_path, sizeof(link_path), "/proc/%d/fd/%s", pid, ent->d_name);
        ssize_t tlen = readlink(link_path, target, sizeof(target) - 1);
        if (tlen <= 0) continue;
        target[tlen] = '\0';
        if (!starts_with(target, kDriPrefix)) continue;

        char info_path[96];
        snprintf(info_path, sizeof(info_path), "/proc/%d/fdinfo/%s", pid, ent->d_name);
        FILE* fp = fopen(info_path, "re");
        if (!fp) continue;

        bool is_msm = false;
        bool has_client = false;
        uint64_t client_id = 0;
        int64_t total_b = 0, shared_b = 0;
        char line[256];
        while (fgets(line, sizeof(line), fp) != NULL) {
            if (starts_with(line, kKeyDriver)) {
                if (strstr(line + sizeof(kKeyDriver) - 1, "msm") != NULL) is_msm = true;
            } else if (starts_with(line, kKeyClientId)) {
                client_id = strtoull(line + sizeof(kKeyClientId) - 1, NULL, 10);
                has_client = true;
            } else if (starts_with(line, kKeyTotalMem)) {
                total_b = parse_drm_size_bytes(line + sizeof(kKeyTotalMem) - 1);
            } else if (starts_with(line, kKeySharedMem)) {
                shared_b = parse_drm_size_bytes(line + sizeof(kKeySharedMem) - 1);
            }
        }
        fclose(fp);

        if (!is_msm) continue;
        if (has_client) {
            bool dup = false;
            for (int i = 0; i < seen_cnt; i++) {
                if (seen_clients[i] == client_id) {
                    dup = true;
                    break;
                }
            }
            if (dup) continue;
            if (seen_cnt < MEMTRACK_MAX_SEEN_CLIENTS) seen_clients[seen_cnt++] = client_id;
        }
        if (shared_b > total_b) shared_b = total_b;
        *out_shared += shared_b;
        *out_priv += (total_b - shared_b);
    }
    closedir(dir);
}

static bool collect_kgsl_memory(int32_t pid, int64_t* out_mapped, int64_t* out_unmapped) {
    char p1[96], p2[96];
    snprintf(p1, sizeof(p1), "/sys/class/kgsl/kgsl/proc/%d/gpumem_mapped", pid);
    snprintf(p2, sizeof(p2), "/sys/class/kgsl/kgsl/proc/%d/gpumem_unmapped", pid);
    int64_t m = 0, u = 0;
    bool ok1 = read_u64_sysfs(p1, &m);
    bool ok2 = read_u64_sysfs(p2, &u);
    if (!ok1 && !ok2) return false;
    *out_mapped = m;
    *out_unmapped = u;
    return true;
}

static int32_t parcelable_begin(AParcel* out) {
    int32_t pos = AParcel_getDataPosition(out);
    (void)AParcel_writeInt32(out, 0);
    return pos;
}

static void parcelable_end(AParcel* out, int32_t start_pos) {
    int32_t end_pos = AParcel_getDataPosition(out);
    (void)AParcel_setDataPosition(out, start_pos);
    (void)AParcel_writeInt32(out, end_pos - start_pos);
    (void)AParcel_setDataPosition(out, end_pos);
}

static void* noop_create(void* args) { return args; }
static void  noop_destroy(void* userData) { (void)userData; }

static binder_status_t memtrack_on_transact(AIBinder* binder, transaction_code_t code,
                                            const AParcel* in, AParcel* out) {
    (void)binder;
    switch (code) {
    case TX_GET_MEMORY: {
        int32_t pid = 0, type = 0;
        if (AParcel_readInt32(in, &pid) != STATUS_OK ||
            AParcel_readInt32(in, &type) != STATUS_OK) {
            return STATUS_BAD_VALUE;
        }
        struct mem_rec recs[2];
        int nrec = 0;

        if (type == MEMTRACK_TYPE_GL) {
            int64_t m = 0, u = 0;
            if (collect_kgsl_memory(pid, &m, &u)) {
                if (m > 0) {
                    recs[nrec].flags = FLAG_SMAPS_ACCOUNTED | FLAG_PRIVATE | FLAG_SYSTEM | FLAG_NONSECURE;
                    recs[nrec].bytes = m;
                    nrec++;
                }
                if (u > 0) {
                    recs[nrec].flags = FLAG_SMAPS_UNACCOUNTED | FLAG_PRIVATE | FLAG_SYSTEM | FLAG_NONSECURE;
                    recs[nrec].bytes = u;
                    nrec++;
                }
            } else {
                int64_t priv_b = 0, shared_b = 0;
                collect_drm_msm_memory(pid, &priv_b, &shared_b);
                if (priv_b > 0) {
                    recs[nrec].flags = FLAG_SMAPS_UNACCOUNTED | FLAG_PRIVATE | FLAG_SYSTEM | FLAG_NONSECURE;
                    recs[nrec].bytes = priv_b;
                    nrec++;
                }
                if (shared_b > 0) {
                    recs[nrec].flags = FLAG_SMAPS_UNACCOUNTED | FLAG_SHARED | FLAG_SYSTEM | FLAG_NONSECURE;
                    recs[nrec].bytes = shared_b;
                    nrec++;
                }
            }
        }

        binder_status_t st = AParcel_writeInt32(out, AIDL_STATUS_OK);
        if (st != STATUS_OK) return st;
        (void)AParcel_writeInt32(out, nrec);
        for (int i = 0; i < nrec; i++) {
            (void)AParcel_writeInt32(out, AIDL_PARCEL_NON_NULL);
            int32_t pos = parcelable_begin(out);
            (void)AParcel_writeInt32(out, recs[i].flags);
            (void)AParcel_writeInt64(out, recs[i].bytes);
            parcelable_end(out, pos);
        }
        return STATUS_OK;
    }
    case TX_GET_GPU_DEVICE_INFO: {
        const char* name = (access("/dev/kgsl-3d0", F_OK) == 0)
            ? "Adreno 650 (KGSL 6.18)"
            : "Adreno 650 (drm/msm 6.18)";
        binder_status_t st = AParcel_writeInt32(out, AIDL_STATUS_OK);
        if (st != STATUS_OK) return st;
        (void)AParcel_writeInt32(out, 1); /* 1 GPU device */
        (void)AParcel_writeInt32(out, AIDL_PARCEL_NON_NULL);
        int32_t pos = parcelable_begin(out);
        (void)AParcel_writeInt32(out, MEMTRACK_GPU_DEV_ID);
        (void)AParcel_writeString(out, name, (int32_t)strlen(name));
        parcelable_end(out, pos);
        return STATUS_OK;
    }
    case TX_GET_INTERFACE_VERSION: {
        binder_status_t st = AParcel_writeInt32(out, AIDL_STATUS_OK);
        if (st != STATUS_OK) return st;
        return AParcel_writeInt32(out, kMemtrackVersion);
    }
    case TX_GET_INTERFACE_HASH: {
        binder_status_t st = AParcel_writeInt32(out, AIDL_STATUS_OK);
        if (st != STATUS_OK) return st;
        return AParcel_writeString(out, kMemtrackHash, (int32_t)strlen(kMemtrackHash));
    }
    default:
        return STATUS_UNKNOWN_TRANSACTION;
    }
}

int main(void) {
    ALOGI("starting elish618 native 6.18 AIDL IMemtrack V1 service");
    ABinderProcess_setThreadPoolMaxThreadCount(MEMTRACK_BINDER_THREADS);
    ABinderProcess_startThreadPool();

    AIBinder_Class* cls = AIBinder_Class_define(kMemtrackDesc, noop_create, noop_destroy, memtrack_on_transact);
    if (!cls) {
        ALOGE("failed to define IMemtrack binder class");
        return 1;
    }
    AIBinder* binder = AIBinder_new(cls, (void*)0x1);
    if (!binder) {
        ALOGE("failed to allocate IMemtrack binder");
        return 1;
    }
    AIBinder_markVintfStability(binder);

    binder_status_t st = AServiceManager_addService(binder, kMemtrackInst);
    if (st != STATUS_OK) {
        ALOGE("AServiceManager_addService(%s) failed: %d", kMemtrackInst, st);
        return 1;
    }

    ALOGI("registered %s successfully", kMemtrackInst);
    ABinderProcess_joinThreadPool();
    return 0;
}
