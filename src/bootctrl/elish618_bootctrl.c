#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <limits.h>
#include <linux/fs.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/system_properties.h>
#include <unistd.h>

#include <android/binder_ibinder.h>
#include <android/binder_parcel.h>
#include <android/binder_status.h>
#include <android/log.h>

/* LLNDK libbinder_ndk.so 导出的进程与 ServiceManager 符号（不在 NDK 公共头中） */
extern void AIBinder_markVintfStability(AIBinder* binder);
extern bool ABinderProcess_setThreadPoolMaxThreadCount(uint32_t numThreads);
extern void ABinderProcess_startThreadPool(void);
extern void ABinderProcess_joinThreadPool(void);
extern binder_status_t AServiceManager_addService(AIBinder* binder, const char* instance);

#define LOG_TAG "elish618_bootctrl"
#define ALOGI(...) __android_log_print(ANDROID_LOG_INFO,  LOG_TAG, __VA_ARGS__)
#define ALOGW(...) __android_log_print(ANDROID_LOG_WARN,  LOG_TAG, __VA_ARGS__)
#define ALOGE(...) __android_log_print(ANDROID_LOG_ERROR, LOG_TAG, __VA_ARGS__)

/*
 * Android 17 update_engine 仅查找 AIDL android.hardware.boot.IBootControl/default，
 * elish 原厂 vendor 只自带 HIDL @1.1，导致 update_engine 退回空桩且永不调用 markBootSuccessful()，
 * 每次重启消耗一次 slot-retry-count 直至归零掉入 Fastboot。
 * 本服务实现标准 VINTF AIDL V1 接口，经 /vendor/bin/hw 命名空间直接复用原厂 libboot_control_qti.so
 * 操作 UFS GPT A/B 槽位属性与 misc 合并状态。
 */
static const char* kDescriptor   = "android.hardware.boot.IBootControl";
static const char* kInstanceName = "android.hardware.boot.IBootControl/default";
static const char* kIfaceHash    = "2400346954240a5de495a1debc81429dd012d7b7";
static const int32_t kIfaceVer   = 1;

/* 已与系统 android.hardware.boot-V1-ndk.so BpBootControl 反汇编逐项核对的事务号 */
enum {
    TX_GET_ACTIVE_BOOT_SLOT      = FIRST_CALL_TRANSACTION + 0,  /* 1 */
    TX_GET_CURRENT_SLOT          = FIRST_CALL_TRANSACTION + 1,  /* 2 */
    TX_GET_NUMBER_SLOTS          = FIRST_CALL_TRANSACTION + 2,  /* 3 */
    TX_GET_SNAPSHOT_MERGE_STATUS = FIRST_CALL_TRANSACTION + 3,  /* 4 */
    TX_GET_SUFFIX                = FIRST_CALL_TRANSACTION + 4,  /* 5 */
    TX_IS_SLOT_BOOTABLE          = FIRST_CALL_TRANSACTION + 5,  /* 6 */
    TX_IS_SLOT_MARKED_SUCCESSFUL = FIRST_CALL_TRANSACTION + 6,  /* 7 */
    TX_MARK_BOOT_SUCCESSFUL      = FIRST_CALL_TRANSACTION + 7,  /* 8 */
    TX_SET_ACTIVE_BOOT_SLOT      = FIRST_CALL_TRANSACTION + 8,  /* 9 */
    TX_SET_SLOT_AS_UNBOOTABLE    = FIRST_CALL_TRANSACTION + 9,  /* 10 */
    TX_SET_SNAPSHOT_MERGE_STATUS = FIRST_CALL_TRANSACTION + 10, /* 11 */
    TX_GET_INTERFACE_HASH        = FIRST_CALL_TRANSACTION + 16777213, /* 0x00fffffe */
    TX_GET_INTERFACE_VERSION     = FIRST_CALL_TRANSACTION + 16777214, /* 0x00ffffff */
};

/* AOSP IBootControl.aidl 冻结服务错误码 */
enum {
    BOOT_ERR_INVALID_SLOT   = -1,
    BOOT_ERR_COMMAND_FAILED = -2,
};

/* 原厂 /vendor/lib64/libboot_control_qti.so 导出的函数指针集合 */
typedef struct qti_bootctrl_ops {
    void*       handle;
    void        (*init)(void);
    uint32_t    (*get_number_slots)(void);
    uint32_t    (*get_current_slot)(void);
    int         (*mark_boot_successful)(void);
    int         (*set_active_boot_slot)(uint32_t slot);
    int         (*set_slot_as_unbootable)(uint32_t slot);
    int         (*is_slot_bootable)(uint32_t slot);
    int         (*is_slot_marked_successful)(uint32_t slot);
    const char* (*get_suffix)(uint32_t slot);
    bool        (*set_snapshot_merge_status)(int32_t status);
    int32_t     (*get_snapshot_merge_status)(void);
} qti_bootctrl_ops_t;

static qti_bootctrl_ops_t g_ops;
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;

static uint32_t read_le32(const uint8_t* p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint64_t read_le64(const uint8_t* p) {
    return (uint64_t)read_le32(p) | ((uint64_t)read_le32(p + 4) << 32);
}

static bool pread_full(int fd, void* buf, size_t len, off_t off) {
    uint8_t* p = (uint8_t*)buf;
    size_t done = 0;
    while (done < len) {
        ssize_t n = pread(fd, p + done, len - done, off + (off_t)done);
        if (n < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        if (n == 0) return false;
        done += (size_t)n;
    }
    return true;
}

static bool gpt_name_equals_ascii(const uint8_t* utf16_name, const char* ascii) {
    size_t i = 0;
    for (; ascii[i] != '\0' && i < 36; i++) {
        uint16_t ch = (uint16_t)utf16_name[i * 2] | ((uint16_t)utf16_name[i * 2 + 1] << 8);
        if (ch != (uint8_t)ascii[i]) return false;
    }
    if (i < 36) {
        uint16_t term = (uint16_t)utf16_name[i * 2] | ((uint16_t)utf16_name[i * 2 + 1] << 8);
        if (term != 0) return false;
    }
    return true;
}

/*
 * 原厂 HIDL @1.1 libboot_control_qti.so 未导出 getActiveBootSlot()（HIDL 1.2 / AIDL V1 新增）。
 * 直接只读解析 boot_a/boot_b 所在物理磁盘的 GPT 表项属性：
 *   bit 48..49: priority (0..3)
 *   bit 50:     active (1 表示下一次启动的目标活跃槽位)
 * 若块设备不可读或无有效标记，则回退为 get_current_slot()。
 */
static int32_t read_active_boot_slot_from_gpt(int32_t fallback_slot) {
    char part_path[PATH_MAX];
    if (!realpath("/dev/block/by-name/boot_a", part_path)) {
        return fallback_slot;
    }

    char disk_path[PATH_MAX];
    size_t len = strlen(part_path);
    if (len >= sizeof(disk_path)) return fallback_slot;
    memcpy(disk_path, part_path, len + 1);

    /* 将 /dev/block/sde14 还原为 /dev/block/sde，兼容 mmcblk0pN 的 'p' 后缀 */
    while (len > 0 && disk_path[len - 1] >= '0' && disk_path[len - 1] <= '9') {
        disk_path[--len] = '\0';
    }
    if (len > 1 && disk_path[len - 1] == 'p' &&
        disk_path[len - 2] >= '0' && disk_path[len - 2] <= '9') {
        disk_path[--len] = '\0';
    }

    int fd = open(disk_path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return fallback_slot;

    int sec_sz = 0;
    if (ioctl(fd, BLKSSZGET, &sec_sz) != 0 || sec_sz < 512 || sec_sz > 16384) {
        sec_sz = 4096;
    }

    uint8_t hdr[512];
    if (!pread_full(fd, hdr, sizeof(hdr), (off_t)sec_sz) || memcmp(hdr, "EFI PART", 8) != 0) {
        close(fd);
        return fallback_slot;
    }

    uint64_t entries_lba = read_le64(hdr + 72);
    uint32_t num_entries = read_le32(hdr + 80);
    uint32_t entry_size  = read_le32(hdr + 84);
    if (entry_size < 128 || entry_size > 512 || num_entries == 0 || num_entries > 256) {
        close(fd);
        return fallback_slot;
    }

    size_t arr_bytes = (size_t)num_entries * (size_t)entry_size;
    uint8_t* entries = (uint8_t*)malloc(arr_bytes);
    if (!entries) {
        close(fd);
        return fallback_slot;
    }

    bool ok = pread_full(fd, entries, arr_bytes, (off_t)(entries_lba * (uint64_t)sec_sz));
    close(fd);
    if (!ok) {
        free(entries);
        return fallback_slot;
    }

    bool found[2] = { false, false };
    uint64_t attrs[2] = { 0, 0 };
    for (uint32_t i = 0; i < num_entries; i++) {
        const uint8_t* ent = entries + (size_t)i * (size_t)entry_size;
        const uint8_t* name = ent + 56;
        if (!found[0] && gpt_name_equals_ascii(name, "boot_a")) {
            found[0] = true;
            attrs[0] = read_le64(ent + 48);
        } else if (!found[1] && gpt_name_equals_ascii(name, "boot_b")) {
            found[1] = true;
            attrs[1] = read_le64(ent + 48);
        }
    }
    free(entries);

    if (!found[0] && !found[1]) return fallback_slot;

    int32_t best_slot = -1;
    uint32_t best_score = 0;
    for (int32_t s = 0; s < 2; s++) {
        if (!found[s]) continue;
        uint32_t flags = (uint32_t)((attrs[s] >> 48) & 0xffU);
        uint32_t prio = flags & 0x3U;
        uint32_t active = (flags >> 2) & 0x1U;
        uint32_t score = (active << 4) | prio;
        if (score > best_score) {
            best_score = score;
            best_slot = s;
        }
    }
    return (best_slot >= 0) ? best_slot : fallback_slot;
}

static bool load_qti_bootctrl(void) {
    memset(&g_ops, 0, sizeof(g_ops));
    g_ops.handle = dlopen("/vendor/lib64/libboot_control_qti.so", RTLD_NOW);
    if (!g_ops.handle) {
        ALOGE("dlopen libboot_control_qti.so failed: %s", dlerror());
        return false;
    }

    g_ops.init                      = (void (*)(void))dlsym(g_ops.handle, "_Z16bootcontrol_initv");
    g_ops.get_number_slots          = (uint32_t (*)(void))dlsym(g_ops.handle, "_Z16get_number_slotsv");
    g_ops.get_current_slot          = (uint32_t (*)(void))dlsym(g_ops.handle, "_Z16get_current_slotv");
    g_ops.mark_boot_successful      = (int (*)(void))dlsym(g_ops.handle, "_Z20mark_boot_successfulv");
    g_ops.set_active_boot_slot      = (int (*)(uint32_t))dlsym(g_ops.handle, "_Z20set_active_boot_slotj");
    g_ops.set_slot_as_unbootable    = (int (*)(uint32_t))dlsym(g_ops.handle, "_Z22set_slot_as_unbootablej");
    g_ops.is_slot_bootable          = (int (*)(uint32_t))dlsym(g_ops.handle, "_Z16is_slot_bootablej");
    g_ops.is_slot_marked_successful = (int (*)(uint32_t))dlsym(g_ops.handle, "_Z25is_slot_marked_successfulj");
    g_ops.get_suffix                = (const char* (*)(uint32_t))dlsym(g_ops.handle, "_Z10get_suffixj");
    g_ops.set_snapshot_merge_status = (bool (*)(int32_t))dlsym(
        g_ops.handle, "_Z25set_snapshot_merge_statusN7android8hardware4boot4V1_111MergeStatusE");
    g_ops.get_snapshot_merge_status = (int32_t (*)(void))dlsym(g_ops.handle, "_Z25get_snapshot_merge_statusv");

    if (!g_ops.init || !g_ops.get_number_slots || !g_ops.get_current_slot ||
        !g_ops.mark_boot_successful || !g_ops.set_active_boot_slot ||
        !g_ops.set_slot_as_unbootable || !g_ops.is_slot_bootable ||
        !g_ops.is_slot_marked_successful || !g_ops.get_suffix ||
        !g_ops.set_snapshot_merge_status || !g_ops.get_snapshot_merge_status) {
        ALOGE("missing required symbol in libboot_control_qti.so");
        return false;
    }

    g_ops.init();
    uint32_t nslots = g_ops.get_number_slots();
    uint32_t cur = g_ops.get_current_slot();
    int32_t active = read_active_boot_slot_from_gpt((int32_t)cur);
    ALOGI("loaded libboot_control_qti.so: slots=%u current=%u active=%d", nslots, cur, active);
    return true;
}

static binder_status_t write_ok_status(AParcel* out) {
    AStatus* st = AStatus_newOk();
    binder_status_t ret = AParcel_writeStatusHeader(out, st);
    AStatus_delete(st);
    return ret;
}

static binder_status_t write_service_error(AParcel* out, int32_t err_code, const char* msg) {
    AStatus* st = AStatus_fromServiceSpecificErrorWithMessage(err_code, msg);
    binder_status_t ret = AParcel_writeStatusHeader(out, st);
    AStatus_delete(st);
    return ret;
}

static bool slot_is_valid_locked(int32_t slot) {
    if (slot < 0) return false;
    return (uint32_t)slot < g_ops.get_number_slots();
}

static binder_status_t on_transact(AIBinder* binder, transaction_code_t code,
                                   const AParcel* in, AParcel* out) {
    (void)binder;
    binder_status_t st = STATUS_OK;

    switch (code) {
    case TX_GET_ACTIVE_BOOT_SLOT: {
        pthread_mutex_lock(&g_lock);
        int32_t cur = (int32_t)g_ops.get_current_slot();
        int32_t active = read_active_boot_slot_from_gpt(cur);
        pthread_mutex_unlock(&g_lock);
        st = write_ok_status(out);
        if (st != STATUS_OK) return st;
        return AParcel_writeInt32(out, active);
    }
    case TX_GET_CURRENT_SLOT: {
        pthread_mutex_lock(&g_lock);
        int32_t cur = (int32_t)g_ops.get_current_slot();
        pthread_mutex_unlock(&g_lock);
        st = write_ok_status(out);
        if (st != STATUS_OK) return st;
        return AParcel_writeInt32(out, cur);
    }
    case TX_GET_NUMBER_SLOTS: {
        pthread_mutex_lock(&g_lock);
        int32_t num = (int32_t)g_ops.get_number_slots();
        pthread_mutex_unlock(&g_lock);
        st = write_ok_status(out);
        if (st != STATUS_OK) return st;
        return AParcel_writeInt32(out, num);
    }
    case TX_GET_SNAPSHOT_MERGE_STATUS: {
        pthread_mutex_lock(&g_lock);
        int32_t ms = g_ops.get_snapshot_merge_status();
        pthread_mutex_unlock(&g_lock);
        st = write_ok_status(out);
        if (st != STATUS_OK) return st;
        return AParcel_writeInt32(out, ms);
    }
    case TX_GET_SUFFIX: {
        int32_t slot = 0;
        st = AParcel_readInt32(in, &slot);
        if (st != STATUS_OK) return st;
        const char* suffix = "";
        pthread_mutex_lock(&g_lock);
        if (slot_is_valid_locked(slot)) {
            const char* s = g_ops.get_suffix((uint32_t)slot);
            if (s) suffix = s;
        }
        pthread_mutex_unlock(&g_lock);
        st = write_ok_status(out);
        if (st != STATUS_OK) return st;
        return AParcel_writeString(out, suffix, (int32_t)strlen(suffix));
    }
    case TX_IS_SLOT_BOOTABLE: {
        int32_t slot = 0;
        st = AParcel_readInt32(in, &slot);
        if (st != STATUS_OK) return st;
        pthread_mutex_lock(&g_lock);
        if (!slot_is_valid_locked(slot)) {
            pthread_mutex_unlock(&g_lock);
            return write_service_error(out, BOOT_ERR_INVALID_SLOT, "invalid slot");
        }
        int r = g_ops.is_slot_bootable((uint32_t)slot);
        pthread_mutex_unlock(&g_lock);
        if (r < 0) {
            int32_t err = (r == -EINVAL) ? BOOT_ERR_INVALID_SLOT : BOOT_ERR_COMMAND_FAILED;
            return write_service_error(out, err, strerror(-r));
        }
        st = write_ok_status(out);
        if (st != STATUS_OK) return st;
        return AParcel_writeBool(out, r > 0);
    }
    case TX_IS_SLOT_MARKED_SUCCESSFUL: {
        int32_t slot = 0;
        st = AParcel_readInt32(in, &slot);
        if (st != STATUS_OK) return st;
        pthread_mutex_lock(&g_lock);
        if (!slot_is_valid_locked(slot)) {
            pthread_mutex_unlock(&g_lock);
            return write_service_error(out, BOOT_ERR_INVALID_SLOT, "invalid slot");
        }
        int r = g_ops.is_slot_marked_successful((uint32_t)slot);
        pthread_mutex_unlock(&g_lock);
        if (r < 0) {
            int32_t err = (r == -EINVAL) ? BOOT_ERR_INVALID_SLOT : BOOT_ERR_COMMAND_FAILED;
            return write_service_error(out, err, strerror(-r));
        }
        st = write_ok_status(out);
        if (st != STATUS_OK) return st;
        return AParcel_writeBool(out, r > 0);
    }
    case TX_MARK_BOOT_SUCCESSFUL: {
        pthread_mutex_lock(&g_lock);
        int r = g_ops.mark_boot_successful();
        pthread_mutex_unlock(&g_lock);
        ALOGI("markBootSuccessful() -> %d", r);
        if (r != 0) {
            return write_service_error(out, BOOT_ERR_COMMAND_FAILED, strerror(r < 0 ? -r : r));
        }
        return write_ok_status(out);
    }
    case TX_SET_ACTIVE_BOOT_SLOT: {
        int32_t slot = 0;
        st = AParcel_readInt32(in, &slot);
        if (st != STATUS_OK) return st;
        pthread_mutex_lock(&g_lock);
        if (!slot_is_valid_locked(slot)) {
            pthread_mutex_unlock(&g_lock);
            return write_service_error(out, BOOT_ERR_INVALID_SLOT, "invalid slot");
        }
        int r = g_ops.set_active_boot_slot((uint32_t)slot);
        pthread_mutex_unlock(&g_lock);
        ALOGI("setActiveBootSlot(%d) -> %d", slot, r);
        if (r != 0) {
            int32_t err = (r == -EINVAL) ? BOOT_ERR_INVALID_SLOT : BOOT_ERR_COMMAND_FAILED;
            return write_service_error(out, err, strerror(r < 0 ? -r : r));
        }
        return write_ok_status(out);
    }
    case TX_SET_SLOT_AS_UNBOOTABLE: {
        int32_t slot = 0;
        st = AParcel_readInt32(in, &slot);
        if (st != STATUS_OK) return st;
        pthread_mutex_lock(&g_lock);
        if (!slot_is_valid_locked(slot)) {
            pthread_mutex_unlock(&g_lock);
            return write_service_error(out, BOOT_ERR_INVALID_SLOT, "invalid slot");
        }
        int r = g_ops.set_slot_as_unbootable((uint32_t)slot);
        pthread_mutex_unlock(&g_lock);
        ALOGI("setSlotAsUnbootable(%d) -> %d", slot, r);
        if (r != 0) {
            int32_t err = (r == -EINVAL) ? BOOT_ERR_INVALID_SLOT : BOOT_ERR_COMMAND_FAILED;
            return write_service_error(out, err, strerror(r < 0 ? -r : r));
        }
        return write_ok_status(out);
    }
    case TX_SET_SNAPSHOT_MERGE_STATUS: {
        int32_t ms = 0;
        st = AParcel_readInt32(in, &ms);
        if (st != STATUS_OK) return st;
        pthread_mutex_lock(&g_lock);
        bool ok = g_ops.set_snapshot_merge_status(ms);
        pthread_mutex_unlock(&g_lock);
        ALOGI("setSnapshotMergeStatus(%d) -> %s", ms, ok ? "ok" : "failed");
        if (!ok) {
            return write_service_error(out, BOOT_ERR_COMMAND_FAILED, "setSnapshotMergeStatus failed");
        }
        return write_ok_status(out);
    }
    case TX_GET_INTERFACE_VERSION: {
        st = write_ok_status(out);
        if (st != STATUS_OK) return st;
        return AParcel_writeInt32(out, kIfaceVer);
    }
    case TX_GET_INTERFACE_HASH: {
        st = write_ok_status(out);
        if (st != STATUS_OK) return st;
        return AParcel_writeString(out, kIfaceHash, (int32_t)strlen(kIfaceHash));
    }
    default:
        return STATUS_UNKNOWN_TRANSACTION;
    }
}

static void* on_create(void* args) { return args; }
static void on_destroy(void* userData) { (void)userData; }

int main(void) {
    ALOGI("starting elish618 AIDL IBootControl V1 service");

    for (int w = 0; w < 50; w++) {
        if (access("/dev/block/by-name/boot_a", F_OK) == 0) break;
        usleep(100000);
    }
    if (!load_qti_bootctrl()) {
        return 1;
    }

    for (int w = 0; w < 150; w++) {
        char sm_st[PROP_VALUE_MAX] = {0};
        __system_property_get("init.svc.servicemanager", sm_st);
        if (access("/dev/binderfs/binder", R_OK | W_OK) == 0 && strcmp(sm_st, "running") == 0) {
            break;
        }
        usleep(100000);
    }

    ABinderProcess_setThreadPoolMaxThreadCount(2);
    ABinderProcess_startThreadPool();

    AIBinder_Class* clazz = AIBinder_Class_define(kDescriptor, on_create, on_destroy, on_transact);
    if (!clazz) {
        ALOGE("AIBinder_Class_define failed");
        return 1;
    }

    AIBinder* binder = AIBinder_new(clazz, NULL);
    if (!binder) {
        ALOGE("AIBinder_new failed");
        return 1;
    }
    AIBinder_markVintfStability(binder);

    binder_status_t st = STATUS_FAILED_TRANSACTION;
    for (int retry = 0; retry < 100; retry++) {
        st = AServiceManager_addService(binder, kInstanceName);
        if (st == STATUS_OK) break;
        usleep(100000);
    }
    ALOGI("AServiceManager_addService(%s) = %d", kInstanceName, (int)st);
    if (st != STATUS_OK) {
        AIBinder_decStrong(binder);
        return 2;
    }

    ABinderProcess_joinThreadPool();
    AIBinder_decStrong(binder);
    return 0;
}
