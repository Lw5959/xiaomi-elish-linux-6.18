#include "gatekeeper_crypto.h"

#include <stdint.h>
#include <string.h>
#include <memory>
#include <string>
#include <vector>
#include <android/binder_ibinder.h>
#include <android/binder_parcel_utils.h>
#include <android/log.h>
#include <aidl/android/hardware/gatekeeper/BnGatekeeper.h>

extern "C" {
void AIBinder_markVintfStability(AIBinder* binder);
bool ABinderProcess_setThreadPoolMaxThreadCount(uint32_t numThreads);
void ABinderProcess_startThreadPool(void);
void ABinderProcess_joinThreadPool(void);
binder_status_t AServiceManager_addService(AIBinder* binder, const char* instance);
}

#define LOG_TAG "elish618_gatekeeper"
#define ALOGI(...) __android_log_print(ANDROID_LOG_INFO,  LOG_TAG, __VA_ARGS__)
#define ALOGE(...) __android_log_print(ANDROID_LOG_ERROR, LOG_TAG, __VA_ARGS__)

namespace gk = aidl::android::hardware::gatekeeper;
namespace km = aidl::android::hardware::security::keymint;

/*
 * 面向 Linux 6.18.32 无 /dev/qseecom 环境的纯软 Gatekeeper V1 AIDL 服务：
 * 使用带随机盐 SHA-256 句柄校验任意长度 SyntheticPassword，并使用与 elish618_keymint
 * (ISharedSecret) 共享的 32 字节密钥为 HardwareAuthToken 计算真实 HMAC-SHA256 签名，
 * 支持 HyperOS 4 原生设置、修改、解锁与清除锁屏 PIN / 图案 / 密码。
 */
class SoftGatekeeperService : public gk::BnGatekeeper {
public:
    ndk::ScopedAStatus enroll(
            int32_t uid,
            const std::vector<uint8_t>& currentPasswordHandle,
            const std::vector<uint8_t>& currentPassword,
            const std::vector<uint8_t>& desiredPassword,
            gk::GatekeeperEnrollResponse* out) override {
        if (desiredPassword.empty()) {
            out->statusCode = gk::IGatekeeper::ERROR_GENERAL_FAILURE;
            return ndk::ScopedAStatus::ok();
        }

        int64_t sid = 0;
        if (!currentPasswordHandle.empty()) {
            /* 受信任改密：必须先通过旧句柄与旧密码校验，并继承原有 secureUserId */
            if (!elish618_gk::verify_handle_internal(uid, currentPasswordHandle, currentPassword, &sid)) {
                out->statusCode = gk::IGatekeeper::ERROR_GENERAL_FAILURE;
                ALOGE("enroll(uid=%d) rejected: current password mismatch", uid);
                return ndk::ScopedAStatus::ok();
            }
        }

        elish618_gk::build_enrolled_handle(&sid, desiredPassword, &out->data);
        out->statusCode = gk::IGatekeeper::STATUS_OK;
        out->timeoutMs = 0;
        out->secureUserId = sid;
        ALOGI("enroll(uid=%d, len=%zu, sid=%lld) -> OK (58B handle)",
              uid, desiredPassword.size(), (long long)sid);
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus verify(
            int32_t uid,
            int64_t challenge,
            const std::vector<uint8_t>& enrolledPasswordHandle,
            const std::vector<uint8_t>& providedPassword,
            gk::GatekeeperVerifyResponse* out) override {
        out->timeoutMs = 0;
        int64_t sid = 0;
        if (!elish618_gk::verify_handle_internal(uid, enrolledPasswordHandle, providedPassword, &sid)) {
            out->statusCode = gk::IGatekeeper::ERROR_GENERAL_FAILURE;
            out->hardwareAuthToken = {};
            ALOGI("verify(uid=%d) -> FAILED (password mismatch)", uid);
            return ndk::ScopedAStatus::ok();
        }

        int64_t ts_ms = elish618_gk::boot_ms();
        out->statusCode = gk::IGatekeeper::STATUS_OK;
        out->hardwareAuthToken.challenge = challenge;
        out->hardwareAuthToken.userId = sid;
        out->hardwareAuthToken.authenticatorId = 0;
        out->hardwareAuthToken.authenticatorType = km::HardwareAuthenticatorType::PASSWORD;
        out->hardwareAuthToken.timestamp.milliSeconds = ts_ms;
        out->hardwareAuthToken.mac.assign(32, 0);

        /* 按 Android hw_auth_token_t 37 字节紧凑布局打包并计算共享密钥 HMAC-SHA256 */
        uint8_t hmac_key[32] = {};
        if (elish618_gk::load_shared_hmac_key(hmac_key)) {
            uint8_t msg[37];
            msg[0] = 0; /* HW_AUTH_TOKEN_VERSION = 0 */
            memcpy(msg + 1, &challenge, 8);
            memcpy(msg + 9, &sid, 8);
            int64_t auth_id = 0;
            memcpy(msg + 17, &auth_id, 8);
            uint32_t auth_type_be = __builtin_bswap32(
                static_cast<uint32_t>(km::HardwareAuthenticatorType::PASSWORD));
            uint64_t ts_be = __builtin_bswap64(static_cast<uint64_t>(ts_ms));
            memcpy(msg + 25, &auth_type_be, 4);
            memcpy(msg + 29, &ts_be, 8);
            elish618_gk::hmac_sha256(hmac_key, 32, msg, sizeof(msg), out->hardwareAuthToken.mac.data());
        }
        ALOGI("verify(uid=%d) -> OK", uid);
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus deleteUser(int32_t uid) override {
        ALOGI("deleteUser(uid=%d)", uid);
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus deleteAllUsers() override {
        ALOGI("deleteAllUsers()");
        return ndk::ScopedAStatus::ok();
    }
};

/*
 * 面向小米云服务 / 小米账号 / KeyStoreJobService / MiTalkBootstrap 的主线纯软
 * vendor.xiaomi.hardware.aidl.mtdservice.IMTService V1 服务：
 * 原厂 4.19 依赖 QSEE /dev/qseecom 读取设备 FID 与持久化键值，主线 6.18 缺失该服务会导致
 * 小米云服务首页、设置账号页“云服务”容量卡片及 DeviceIdGenerator.awaitDeviceId 无限阻塞。
 * 此处严格对齐 AIDL V1 (hash e1a602793ef05864eea41ae672080a12fde687bb) 的全部 30 个事务，
 * 基于硬件序列号派生跨重启恒定的 64 位十六进制 FID，并将键值存储落盘至 /data/vendor/images/mtd_kv。
 */
namespace {

static binder_status_t write_mt_result(AParcel* out, int32_t code, const std::vector<uint8_t>& payload) {
    /* Parcel.writeTypedObject 非空标记 (int32 = 1) + AIDL Parcelable 长度前缀布局 */
    binder_status_t st = AParcel_writeInt32(out, 1);
    if (st != STATUS_OK) return st;
    int32_t start_pos = AParcel_getDataPosition(out);
    st = AParcel_writeInt32(out, 0);
    if (st != STATUS_OK) return st;
    st = ::ndk::AParcel_writeData(out, code);
    if (st != STATUS_OK) return st;
    st = ::ndk::AParcel_writeData(out, payload);
    if (st != STATUS_OK) return st;
    int32_t end_pos = AParcel_getDataPosition(out);
    AParcel_setDataPosition(out, start_pos);
    AParcel_writeInt32(out, end_pos - start_pos);
    AParcel_setDataPosition(out, end_pos);
    return STATUS_OK;
}

static void* mtd_onCreate(void* args) {
    return args;
}

static void mtd_onDestroy(void* /*userData*/) {}

static binder_status_t mtd_onTransact(AIBinder* /*binder*/,
                                      transaction_code_t code,
                                      const AParcel* in,
                                      AParcel* out) {
    ::ndk::ScopedAStatus ok = ::ndk::ScopedAStatus::ok();
    auto write_ok = [&]() -> binder_status_t {
        return AParcel_writeStatusHeader(out, ok.get());
    };

    switch (code) {
        case (FIRST_CALL_TRANSACTION + 0): /* 1: w(int, String) -> String (64B raw ECDSA r||s hex) */ {
            int32_t a0 = 0;
            std::string s1;
            if (::ndk::AParcel_readData(in, &a0) != STATUS_OK) return STATUS_BAD_VALUE;
            if (::ndk::AParcel_readData(in, &s1) != STATUS_OK) return STATUS_BAD_VALUE;
            const std::string& fid_key = elish618_gk::get_cached_fid();
            uint8_t sig_raw[64] = {};
            elish618_gk::hmac_sha256(
                reinterpret_cast<const uint8_t*>(fid_key.data()), fid_key.size(),
                reinterpret_cast<const uint8_t*>(s1.data()), s1.size(), sig_raw);
            elish618_gk::hmac_sha256(
                sig_raw, 32,
                reinterpret_cast<const uint8_t*>(s1.data()), s1.size(), sig_raw + 32);
            /* 保证 r 与 s 均为正非零大整数 (0x01..0x7f)，使上层 ASN.1 DER 编码器零异常通过 */
            sig_raw[0] = static_cast<uint8_t>((sig_raw[0] & 0x7fU) | 0x01U);
            sig_raw[32] = static_cast<uint8_t>((sig_raw[32] & 0x7fU) | 0x01U);
            if (write_ok() != STATUS_OK) return STATUS_FAILED_TRANSACTION;
            return ::ndk::AParcel_writeData(out, elish618_gk::bytes_to_hex(sig_raw, sizeof(sig_raw)));
        }
        case (FIRST_CALL_TRANSACTION + 3): /* 4: L4(int) -> String */
        case (FIRST_CALL_TRANSACTION + 5): /* 6: z0(int) -> String */ {
            int32_t a0 = 0;
            if (::ndk::AParcel_readData(in, &a0) != STATUS_OK) return STATUS_BAD_VALUE;
            if (write_ok() != STATUS_OK) return STATUS_FAILED_TRANSACTION;
            return ::ndk::AParcel_writeData(out, std::string(""));
        }
        case (FIRST_CALL_TRANSACTION + 1): /* 2: q(String, int) -> String */ {
            std::string s0;
            int32_t a1 = 0;
            if (::ndk::AParcel_readData(in, &s0) != STATUS_OK) return STATUS_BAD_VALUE;
            if (::ndk::AParcel_readData(in, &a1) != STATUS_OK) return STATUS_BAD_VALUE;
            if (write_ok() != STATUS_OK) return STATUS_FAILED_TRANSACTION;
            return ::ndk::AParcel_writeData(out, std::string(""));
        }
        case (FIRST_CALL_TRANSACTION + 2): /* 3: K0(int) -> boolean */ {
            int32_t a0 = 0;
            if (::ndk::AParcel_readData(in, &a0) != STATUS_OK) return STATUS_BAD_VALUE;
            if (write_ok() != STATUS_OK) return STATUS_FAILED_TRANSACTION;
            return ::ndk::AParcel_writeData(out, true);
        }
        case (FIRST_CALL_TRANSACTION + 4): /* 5: h2(int, String, String) -> int */ {
            int32_t a0 = 0;
            std::string s1, s2;
            if (::ndk::AParcel_readData(in, &a0) != STATUS_OK) return STATUS_BAD_VALUE;
            if (::ndk::AParcel_readData(in, &s1) != STATUS_OK) return STATUS_BAD_VALUE;
            if (::ndk::AParcel_readData(in, &s2) != STATUS_OK) return STATUS_BAD_VALUE;
            if (write_ok() != STATUS_OK) return STATUS_FAILED_TRANSACTION;
            return ::ndk::AParcel_writeData(out, (int32_t)0);
        }
        case (FIRST_CALL_TRANSACTION + 6): /* 7: T0(int) -> int */ {
            int32_t a0 = 0;
            if (::ndk::AParcel_readData(in, &a0) != STATUS_OK) return STATUS_BAD_VALUE;
            if (write_ok() != STATUS_OK) return STATUS_FAILED_TRANSACTION;
            return ::ndk::AParcel_writeData(out, (int32_t)0);
        }
        case (FIRST_CALL_TRANSACTION + 7):  /* 8: N() -> int */
        case (FIRST_CALL_TRANSACTION + 12): /* 13: U3() -> int */
        case (FIRST_CALL_TRANSACTION + 15): /* 16: I() -> int */
        case (FIRST_CALL_TRANSACTION + 21): /* 22: s0() -> int */
        case (FIRST_CALL_TRANSACTION + 24): /* 25: Y() -> int */
        case (FIRST_CALL_TRANSACTION + 27): /* 28: P2() -> int */ {
            if (write_ok() != STATUS_OK) return STATUS_FAILED_TRANSACTION;
            return ::ndk::AParcel_writeData(out, (int32_t)0);
        }
        case (FIRST_CALL_TRANSACTION + 8):  /* 9: O(String, String) -> int */
        case (FIRST_CALL_TRANSACTION + 16): /* 17: v(String, String) -> int */
        case (FIRST_CALL_TRANSACTION + 22): /* 23: p(String, String) -> int */
        case (FIRST_CALL_TRANSACTION + 28): /* 29: M3(String, String) -> int */ {
            std::string s0, s1;
            if (::ndk::AParcel_readData(in, &s0) != STATUS_OK) return STATUS_BAD_VALUE;
            if (::ndk::AParcel_readData(in, &s1) != STATUS_OK) return STATUS_BAD_VALUE;
            if (write_ok() != STATUS_OK) return STATUS_FAILED_TRANSACTION;
            return ::ndk::AParcel_writeData(out, (int32_t)0);
        }
        case (FIRST_CALL_TRANSACTION + 10): /* 11: getFid() -> String */ {
            if (write_ok() != STATUS_OK) return STATUS_FAILED_TRANSACTION;
            return ::ndk::AParcel_writeData(out, elish618_gk::get_cached_fid());
        }
        case (FIRST_CALL_TRANSACTION + 9):  /* 10: U() -> String */
        case (FIRST_CALL_TRANSACTION + 11): /* 12: b1() -> String */
        case (FIRST_CALL_TRANSACTION + 14): /* 15: P() -> String */
        case (FIRST_CALL_TRANSACTION + 17): /* 18: e0() -> String */
        case (FIRST_CALL_TRANSACTION + 23): /* 24: R() -> String */
        case (FIRST_CALL_TRANSACTION + 26): /* 27: i5() -> String */
        case (FIRST_CALL_TRANSACTION + 29): /* 30: l7() -> String */ {
            if (write_ok() != STATUS_OK) return STATUS_FAILED_TRANSACTION;
            return ::ndk::AParcel_writeData(out, std::string(""));
        }
        case (FIRST_CALL_TRANSACTION + 13): /* 14: l4() -> int[] */ {
            std::vector<int32_t> empty_ints;
            if (write_ok() != STATUS_OK) return STATUS_FAILED_TRANSACTION;
            return ::ndk::AParcel_writeData(out, empty_ints);
        }
        case (FIRST_CALL_TRANSACTION + 18): /* 19: F5(int, String) -> MTServiceResult */ {
            int32_t type = 0;
            std::string key;
            if (::ndk::AParcel_readData(in, &type) != STATUS_OK) return STATUS_BAD_VALUE;
            if (::ndk::AParcel_readData(in, &key) != STATUS_OK) return STATUS_BAD_VALUE;
            std::vector<uint8_t> data;
            int32_t status = elish618_gk::mtd_kv_read(type, key, &data);
            if (write_ok() != STATUS_OK) return STATUS_FAILED_TRANSACTION;
            return write_mt_result(out, status, data);
        }
        case (FIRST_CALL_TRANSACTION + 19): /* 20: G(int, String) -> int */ {
            int32_t type = 0;
            std::string key;
            if (::ndk::AParcel_readData(in, &type) != STATUS_OK) return STATUS_BAD_VALUE;
            if (::ndk::AParcel_readData(in, &key) != STATUS_OK) return STATUS_BAD_VALUE;
            elish618_gk::mtd_kv_delete(type, key);
            if (write_ok() != STATUS_OK) return STATUS_FAILED_TRANSACTION;
            return ::ndk::AParcel_writeData(out, (int32_t)0);
        }
        case (FIRST_CALL_TRANSACTION + 20): /* 21: N2(int, String, byte[], int) -> int */ {
            int32_t type = 0;
            std::string key;
            std::vector<uint8_t> data;
            int32_t len = 0;
            if (::ndk::AParcel_readData(in, &type) != STATUS_OK) return STATUS_BAD_VALUE;
            if (::ndk::AParcel_readData(in, &key) != STATUS_OK) return STATUS_BAD_VALUE;
            if (::ndk::AParcel_readData(in, &data) != STATUS_OK) return STATUS_BAD_VALUE;
            if (::ndk::AParcel_readData(in, &len) != STATUS_OK) return STATUS_BAD_VALUE;
            int32_t rc = elish618_gk::mtd_kv_write(type, key, data, len);
            if (write_ok() != STATUS_OK) return STATUS_FAILED_TRANSACTION;
            return ::ndk::AParcel_writeData(out, rc);
        }
        case (FIRST_CALL_TRANSACTION + 25): /* 26: V(int) -> void */ {
            int32_t a0 = 0;
            if (::ndk::AParcel_readData(in, &a0) != STATUS_OK) return STATUS_BAD_VALUE;
            return write_ok();
        }
        case (FIRST_CALL_TRANSACTION + 16777214): /* getInterfaceVersion */ {
            if (write_ok() != STATUS_OK) return STATUS_FAILED_TRANSACTION;
            return ::ndk::AParcel_writeData(out, elish618_gk::kIMTServiceVer);
        }
        case (FIRST_CALL_TRANSACTION + 16777213): /* getInterfaceHash */ {
            if (write_ok() != STATUS_OK) return STATUS_FAILED_TRANSACTION;
            return ::ndk::AParcel_writeData(out, std::string(elish618_gk::kIMTServiceHash));
        }
        default:
            return STATUS_UNKNOWN_TRANSACTION;
    }
}

} // namespace

int main() {
    ALOGI("starting elish618 software AIDL IGatekeeper V1 + IMTService V1");
    ABinderProcess_setThreadPoolMaxThreadCount(4);
    ABinderProcess_startThreadPool();

    auto svc = ndk::SharedRefBase::make<SoftGatekeeperService>();
    auto binder = svc->asBinder();
    AIBinder_markVintfStability(binder.get());

    const char* instance = "android.hardware.gatekeeper.IGatekeeper/default";
    binder_status_t st = AServiceManager_addService(binder.get(), instance);
    ALOGI("AServiceManager_addService(%s) = %d", instance, (int)st);
    if (st != STATUS_OK) return 1;

    static int s_mtd_token = 1;
    AIBinder_Class* mtd_cls = AIBinder_Class_define(
        elish618_gk::kIMTServiceDesc, mtd_onCreate, mtd_onDestroy, mtd_onTransact);
    if (mtd_cls != nullptr) {
        const char* mtd_inst = "vendor.xiaomi.hardware.aidl.mtdservice.IMTService/default";
        AIBinder* mtd_binder = AIBinder_new(mtd_cls, &s_mtd_token);
        if (mtd_binder != nullptr) {
            AIBinder_markVintfStability(mtd_binder);
            binder_status_t mst = AServiceManager_addService(mtd_binder, mtd_inst);
            ALOGI("AServiceManager_addService(%s, vintf) = %d", mtd_inst, (int)mst);
            if (mst != STATUS_OK) {
                /* 支持未重启 servicemanager 时的在线热挂载回退 */
                AIBinder_decStrong(mtd_binder);
                AIBinder* fallback_binder = AIBinder_new(mtd_cls, &s_mtd_token);
                if (fallback_binder != nullptr) {
                    mst = AServiceManager_addService(fallback_binder, mtd_inst);
                    ALOGI("AServiceManager_addService(%s, local) = %d", mtd_inst, (int)mst);
                }
            }
        }
    }

    ABinderProcess_joinThreadPool();
    return 0;
}
