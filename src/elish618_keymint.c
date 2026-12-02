/*
 * elish618_keymint.c - 基于系统自带 libkeymint_fake_latest.so 的纯软 KeyMint V5 宿主服务
 *
 * 背景：主线 Linux 6.18.32 不再提供高通 4.19 私有 /dev/qseecom 接口，导致原厂闭源
 * android.hardware.keymaster@4.0-service-qti 阻塞，进而让 keystore2 与 post-fs-data
 * 阶段的 vdc keymaster earlyBootEnded 无限等待。
 *
 * 本程序不依赖外部 NDK 头文件，直接链接机内 /system/lib64/libkeymint_fake_latest.so
 * 与 libbinder_ndk.so，向 servicemanager 注册标准 AIDL KeyMint / SharedSecret /
 * SecureClock / RKP 服务实例。
 */

#define _GNU_SOURCE
#include <dlfcn.h>
#include <fcntl.h>
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/*
 * 跨重启防回滚密钥持久化兼容层：
 * PureSoftKeymasterContext 在 TRUSTED_ENVIRONMENT 级别下会把带 KM_TAG_ROLLBACK_RESISTANCE
 * 的密钥 ID 存入纯内存表 PureSoftSecureKeyStorage，设备重启后内存表清空会导致已加密持久化的
 * 系统密钥在 ParseKeyBlob 时返回 KM_ERROR_INVALID_KEY_BLOB (-33)。
 * 这里通过主程序动态符号接管，将表容量扩容至 4096，并在 ParseKeyBlob 完成 AES-OCB 认证解密后
 * 自动将合法密钥 ID 回填进内存表，保证所有系统与应用密钥跨重启永久有效且完全兼容 LLVM CFI。
 */
static void *g_secure_storage = NULL;

typedef void (*orig_storage_ctor_fn)(void *self, uint32_t max_slot);
typedef uint8_t (*orig_create_key_id_fn)(const void *enf, const void *blob, uint64_t *out_id);
typedef int32_t (*vfn_write_key_t)(void *self, uint64_t keyid, const void *blob);
typedef int32_t (*vfn_key_exists_t)(void *self, uint64_t keyid, uint8_t *exists);

__attribute__((visibility("default"), used))
void _ZN9keymaster24PureSoftSecureKeyStorageC1Ej(void *self, uint32_t max_slot) {
    (void)max_slot;
    orig_storage_ctor_fn real_ctor = (orig_storage_ctor_fn)dlsym(
        RTLD_NEXT, "_ZN9keymaster24PureSoftSecureKeyStorageC1Ej");
    if (real_ctor) {
        real_ctor(self, 4096U);
        g_secure_storage = self;
    }
}

__attribute__((visibility("default"), used))
uint8_t _ZNK9keymaster24SoftKeymasterEnforcement11CreateKeyIdERK20keymaster_key_blob_tPm(
    const void *enf, const void *blob, uint64_t *out_id) {
    void *ret_addr = __builtin_return_address(0);
    orig_create_key_id_fn real_fn = (orig_create_key_id_fn)dlsym(
        RTLD_NEXT, "_ZNK9keymaster24SoftKeymasterEnforcement11CreateKeyIdERK20keymaster_key_blob_tPm");
    if (!real_fn) {
        return 0;
    }
    uint8_t ok = real_fn(enf, blob, out_id);
    if (ok && out_id && g_secure_storage && blob) {
        Dl_info info;
        int is_create_or_del = 0;
        if (dladdr(ret_addr, &info) != 0 && info.dli_sname != NULL) {
            if (strstr(info.dli_sname, "CreateKeyBlob") != NULL ||
                strstr(info.dli_sname, "DeleteKey") != NULL) {
                is_create_or_del = 1;
            }
        }
        if (!is_create_or_del) {
            void **vtable = *(void ***)g_secure_storage;
            vfn_key_exists_t key_exists = (vfn_key_exists_t)vtable[3];
            vfn_write_key_t  write_key  = (vfn_write_key_t)vtable[2];
            uint8_t exists = 0;
            if (key_exists(g_secure_storage, *out_id, &exists) == 0 && !exists) {
                (void)write_key(g_secure_storage, *out_id, blob);
            }
        }
    }
    return ok;
}

/*
 * ISharedSecret 共享 HMAC 密钥导出桥接：
 * keystore2 在开机 early_hal 阶段会调用 ISharedSecret::computeSharedSecret 协商 32 字节
 * hmac_key_，用于校验 Gatekeeper 签发的 HardwareAuthToken.mac。这里拦截底层 CKDF 派生出口，
 * 当标签为 "KeymasterSharedMac" (18B) 时将派生出的 32 字节密钥写入仅 root 可读的内存文件
 * /dev/elish618_ov/km_hmac_key，供同机 elish618_gatekeeper 计算真实密码解锁令牌签名。
 */
struct km_raw_blob {
    const uint8_t *data;
    size_t data_length;
};

typedef int32_t (*orig_ckdf_fn)(
    const void *key, const struct km_raw_blob *label,
    const struct km_raw_blob *chunks, size_t num_chunks, struct km_raw_blob *out);

__attribute__((visibility("default"), used))
int32_t _ZN9keymaster4ckdfERKNS_14TKeymasterBlobI20keymaster_key_blob_tEERKNS0_I16keymaster_blob_tEEPKS5_mPS2_(
    const void *key, const struct km_raw_blob *label,
    const struct km_raw_blob *chunks, size_t num_chunks, struct km_raw_blob *out) {
    orig_ckdf_fn real_ckdf = (orig_ckdf_fn)dlsym(
        RTLD_NEXT,
        "_ZN9keymaster4ckdfERKNS_14TKeymasterBlobI20keymaster_key_blob_tEERKNS0_I16keymaster_blob_tEEPKS5_mPS2_");
    if (!real_ckdf) {
        return -100;
    }
    int32_t err = real_ckdf(key, label, chunks, num_chunks, out);
    if (err == 0 && label && label->data && label->data_length == 18 &&
        memcmp(label->data, "KeymasterSharedMac", 18) == 0 &&
        out && out->data && out->data_length == 32) {
        mkdir("/dev/elish618_ov", 0755);
        int fd = open("/dev/elish618_ov/km_hmac_key.tmp",
                      O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
        if (fd >= 0) {
            if (write(fd, out->data, 32) == 32) {
                fchmod(fd, 0600);
                close(fd);
                (void)rename("/dev/elish618_ov/km_hmac_key.tmp",
                             "/dev/elish618_ov/km_hmac_key");
            } else {
                close(fd);
            }
        }
    }
    return err;
}

#include <android/binder_ibinder.h>
#include <android/binder_parcel.h>
#include <android/binder_status.h>

extern void AIBinder_markVintfStability(AIBinder *binder);
extern bool ABinderProcess_setThreadPoolMaxThreadCount(uint32_t numThreads);
extern void ABinderProcess_startThreadPool(void);
extern void ABinderProcess_joinThreadPool(void);
extern binder_status_t AServiceManager_addService(AIBinder *binder, const char *instance);

/*
 * 小米澎湃互联 MiTrustService 快速回退桩：
 * HyperOS 4 的 com.xiaomi.trustservice 在每次跨屏协同建连时会通过反射调用
 * ServiceManager.waitForService("vendor.xiaomi.hardware.misauth.IMiSharedAuth/default")
 * （而非 checkService），在无 TEE/QSEE 的主线内核上会无条件阻塞主线程满 20 秒触发 ANR，
 * 造成澎湃互联首次连接明显卡顿。此处注册非阻塞桩并立即返回 b=-1（不支持硬件共享认证），
 * 使 MiTrustService 在 <1ms 内平滑走标准账号信任链路，消除 20s 阻塞与 ANR。
 */
enum {
    TX_AIDL_GET_IFACE_HASH = FIRST_CALL_TRANSACTION + 16777213,
    TX_AIDL_GET_IFACE_VER  = FIRST_CALL_TRANSACTION + 16777214,
};

static void *stub_on_create(void *args) { return args; }
static void stub_on_destroy(void *userData) { (void)userData; }

static binder_status_t misauth_on_transact(AIBinder *binder, transaction_code_t code,
                                           const AParcel *in, AParcel *out) {
    (void)binder;
    (void)in;
    if (code == TX_AIDL_GET_IFACE_VER) {
        AStatus *ok = AStatus_newOk();
        binder_status_t st = AParcel_writeStatusHeader(out, ok);
        AStatus_delete(ok);
        return (st == STATUS_OK) ? AParcel_writeInt32(out, 1) : st;
    }
    if (code == TX_AIDL_GET_IFACE_HASH) {
        AStatus *ok = AStatus_newOk();
        binder_status_t st = AParcel_writeStatusHeader(out, ok);
        AStatus_delete(ok);
        return (st == STATUS_OK) ? AParcel_writeString(out, "", 0) : st;
    }
    if (code >= FIRST_CALL_TRANSACTION && code < FIRST_CALL_TRANSACTION + 100) {
        /* 返回非空 SharedAuthResponse{a = byte[0], b = -1} */
        int8_t empty_byte = 0;
        AStatus *ok = AStatus_newOk();
        binder_status_t st = AParcel_writeStatusHeader(out, ok);
        AStatus_delete(ok);
        if (st == STATUS_OK) st = AParcel_writeInt32(out, 1); /* non-null parcelable */
        int32_t start = AParcel_getDataPosition(out);
        if (st == STATUS_OK) st = AParcel_writeInt32(out, 0); /* parcelable size placeholder */
        if (st == STATUS_OK) st = AParcel_writeByteArray(out, &empty_byte, 0);
        if (st == STATUS_OK) st = AParcel_writeInt32(out, -1);
        if (st == STATUS_OK) {
            int32_t end = AParcel_getDataPosition(out);
            st = AParcel_setDataPosition(out, start);
            if (st == STATUS_OK) st = AParcel_writeInt32(out, end - start);
            if (st == STATUS_OK) st = AParcel_setDataPosition(out, end);
        }
        return st;
    }
    return STATUS_UNKNOWN_TRANSACTION;
}

static binder_status_t cpace_on_transact(AIBinder *binder, transaction_code_t code,
                                         const AParcel *in, AParcel *out) {
    (void)binder;
    (void)in;
    (void)out;
    if (code >= FIRST_CALL_TRANSACTION && code < FIRST_CALL_TRANSACTION + 100) {
        return STATUS_FAILED_TRANSACTION;
    }
    return STATUS_UNKNOWN_TRANSACTION;
}

static void register_xiaomi_auth_stubs(void) {
    AIBinder_Class *misauth_cls = AIBinder_Class_define(
        "vendor.xiaomi.hardware.misauth.IMiSharedAuth",
        stub_on_create, stub_on_destroy, misauth_on_transact);
    if (misauth_cls) {
        AIBinder *b = AIBinder_new(misauth_cls, NULL);
        if (b) {
            AIBinder_markVintfStability(b);
            binder_status_t r = AServiceManager_addService(
                b, "vendor.xiaomi.hardware.misauth.IMiSharedAuth/default");
            fprintf(stderr, "elish618_keymint: addService misauth=%d\n", r);
        }
    }
    AIBinder_Class *cpace_cls = AIBinder_Class_define(
        "vendor.xiaomi.hardware.miauthsecretd.ICpaceService",
        stub_on_create, stub_on_destroy, cpace_on_transact);
    if (cpace_cls) {
        AIBinder *b = AIBinder_new(cpace_cls, NULL);
        if (b) {
            AIBinder_markVintfStability(b);
            binder_status_t r = AServiceManager_addService(
                b, "vendor.xiaomi.hardware.miauthsecretd.ICpaceService/default");
            fprintf(stderr, "elish618_keymint: addService cpace=%d\n", r);
        }
    }
}

/* 对应 libc++ std::shared_ptr<T> 的最小布局（前 8 字节为裸指针，后 8 字节为控制块） */
struct fake_shared_ptr {
    void *ptr;
    void *ctrl;
};

/* libkeymint_fake_latest.so 导出的构造符号 */
extern void _ZN4aidl7android8hardware8security7keymint20AndroidKeyMintDeviceC1ENS3_13SecurityLevelE(
    void *self, int32_t security_level);
extern void _ZN4aidl7android8hardware8security12sharedsecret19AndroidSharedSecretC1ERKNSt3__110shared_ptrINS2_7keymint20AndroidKeyMintDeviceEEE(
    void *self, const struct fake_shared_ptr *km);
extern void _ZN4aidl7android8hardware8security11secureclock18AndroidSecureClockC1ERKNSt3__110shared_ptrINS2_7keymint20AndroidKeyMintDeviceEEE(
    void *self, const struct fake_shared_ptr *km);
extern void _ZN4aidl7android8hardware8security7keymint41AndroidRemotelyProvisionedComponentDeviceC1ERKNSt3__110shared_ptrINS3_20AndroidKeyMintDeviceEEE(
    void *self, const struct fake_shared_ptr *km);

/* ARM64 sret（x8）调用约定辅助：ndk::SpAIBinder 为非平凡类型，返回值通过 x8 写回 */
__attribute__((noinline, naked)) static void call_sret_this(void *obj, void *out_ptr, void *fn) {
    /* x0=obj, x1=out_ptr, x2=fn -> x0=obj, x8=out_ptr, br x2 */
    __asm__ volatile(
        "mov x8, x1\n"
        "br x2\n"
    );
}

static AIBinder *call_create_binder(void *fn, void *obj) {
    AIBinder *out = NULL;
    call_sret_this(obj, &out, fn);
    return out;
}

extern void _ZN4aidl7android8hardware8security7keymint15BnKeyMintDevice12createBinderEv(void);
extern void _ZN4aidl7android8hardware8security12sharedsecret14BnSharedSecret12createBinderEv(void);
extern void _ZN4aidl7android8hardware8security11secureclock13BnSecureClock12createBinderEv(void);
extern void _ZN4aidl7android8hardware8security7keymint30BnRemotelyProvisionedComponent12createBinderEv(void);

/* Bionic 动态可执行入口：避免依赖外部 crtbegin_dynamic.o */
static int run_service(void) {
    /* 为四个常驻对象分配充足的零初始化空间（实测对象大小均 < 128 B） */
    void *km = calloc(1, 512);
    void *ss = calloc(1, 512);
    void *sc = calloc(1, 512);
    void *rkp = calloc(1, 512);
    if (!km || !ss || !sc || !rkp) {
        return 1;
    }

    ABinderProcess_setThreadPoolMaxThreadCount(8);

    /* SecurityLevel::TRUSTED_ENVIRONMENT = 1 */
    _ZN4aidl7android8hardware8security7keymint20AndroidKeyMintDeviceC1ENS3_13SecurityLevelE(km, 1);

    struct fake_shared_ptr km_sp = { .ptr = km, .ctrl = NULL };
    _ZN4aidl7android8hardware8security12sharedsecret19AndroidSharedSecretC1ERKNSt3__110shared_ptrINS2_7keymint20AndroidKeyMintDeviceEEE(ss, &km_sp);
    _ZN4aidl7android8hardware8security11secureclock18AndroidSecureClockC1ERKNSt3__110shared_ptrINS2_7keymint20AndroidKeyMintDeviceEEE(sc, &km_sp);
    _ZN4aidl7android8hardware8security7keymint41AndroidRemotelyProvisionedComponentDeviceC1ERKNSt3__110shared_ptrINS3_20AndroidKeyMintDeviceEEE(rkp, &km_sp);

    AIBinder *b_km = call_create_binder(
        (void *)_ZN4aidl7android8hardware8security7keymint15BnKeyMintDevice12createBinderEv, km);
    AIBinder *b_ss = call_create_binder(
        (void *)_ZN4aidl7android8hardware8security12sharedsecret14BnSharedSecret12createBinderEv, ss);
    AIBinder *b_sc = call_create_binder(
        (void *)_ZN4aidl7android8hardware8security11secureclock13BnSecureClock12createBinderEv, sc);
    AIBinder *b_rkp = call_create_binder(
        (void *)_ZN4aidl7android8hardware8security7keymint30BnRemotelyProvisionedComponent12createBinderEv, rkp);

    binder_status_t r1 = AServiceManager_addService(
        b_km, "android.hardware.security.keymint.IKeyMintDevice/default");
    binder_status_t r2 = AServiceManager_addService(
        b_ss, "android.hardware.security.sharedsecret.ISharedSecret/default");
    binder_status_t r3 = AServiceManager_addService(
        b_sc, "android.hardware.security.secureclock.ISecureClock/default");
    binder_status_t r4 = AServiceManager_addService(
        b_rkp, "android.hardware.security.keymint.IRemotelyProvisionedComponent/default");

    register_xiaomi_auth_stubs();

    fprintf(stderr, "elish618_keymint: addService km=%d ss=%d sc=%d rkp=%d\n", r1, r2, r3, r4);
    fflush(stderr);

    if (r1 != 0) {
        return 2;
    }

    ABinderProcess_startThreadPool();
    ABinderProcess_joinThreadPool();
    return 0;
}

extern void __libc_init(void *raw_args, void (*onexit)(void), int (*slingshot)(int, char **, char **), void *structors);

void *g_structors[4] = { 0, 0, 0, 0 };

int main_entry(int argc, char **argv, char **envp) {
    (void)argc;
    (void)argv;
    (void)envp;
    return run_service();
}

/* 使用 naked 入口将内核原始栈顶（argc/argv/envp/auxv）原样传给 Bionic __libc_init */
__attribute__((naked, used)) void _start(void) {
    __asm__ volatile(
        "mov x0, sp\n"
        "mov x1, #0\n"
        "adrp x2, main_entry\n"
        "add x2, x2, :lo12:main_entry\n"
        "adrp x3, g_structors\n"
        "add x3, x3, :lo12:g_structors\n"
        "b __libc_init\n"
    );
}
