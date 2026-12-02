#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/system_properties.h>
#include <time.h>
#include <unistd.h>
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

static int64_t boot_ms() {
    struct timespec ts {};
    clock_gettime(CLOCK_BOOTTIME, &ts);
    return (int64_t)ts.tv_sec * 1000LL + ts.tv_nsec / 1000000LL;
}

/* 自包含 FIPS 180-4 SHA-256 与 RFC 2104 HMAC-SHA256 实现，用于密码摘要与 HardwareAuthToken 签名 */
namespace {

struct Sha256Ctx {
    uint32_t state[8];
    uint64_t bitlen;
    uint8_t  buf[64];
    size_t   buflen;
};

static inline uint32_t rotr32(uint32_t x, uint32_t n) {
    return (x >> n) | (x << (32U - n));
}

static void sha256_transform(Sha256Ctx* ctx, const uint8_t data[64]) {
    static const uint32_t k[64] = {
        0x428a2f98U, 0x71374491U, 0xb5c0fbcfU, 0xe9b5dba5U,
        0x3956c25bU, 0x59f111f1U, 0x923f82a4U, 0xab1c5ed5U,
        0xd807aa98U, 0x12835b01U, 0x243185beU, 0x550c7dc3U,
        0x72be5d74U, 0x80deb1feU, 0x9bdc06a7U, 0xc19bf174U,
        0xe49b69c1U, 0xefbe4786U, 0x0fc19dc6U, 0x240ca1ccU,
        0x2de92c6fU, 0x4a7484aaU, 0x5cb0a9dcU, 0x76f988daU,
        0x983e5152U, 0xa831c66dU, 0xb00327c8U, 0xbf597fc7U,
        0xc6e00bf3U, 0xd5a79147U, 0x06ca6351U, 0x14292967U,
        0x27b70a85U, 0x2e1b2138U, 0x4d2c6dfcU, 0x53380d13U,
        0x650a7354U, 0x766a0abbU, 0x81c2c92eU, 0x92722c85U,
        0xa2bfe8a1U, 0xa81a664bU, 0xc24b8b70U, 0xc76c51a3U,
        0xd192e819U, 0xd6990624U, 0xf40e3585U, 0x106aa070U,
        0x19a4c116U, 0x1e376c08U, 0x2748774cU, 0x34b0bcb5U,
        0x391c0cb3U, 0x4ed8aa4aU, 0x5b9cca4fU, 0x682e6ff3U,
        0x748f82eeU, 0x78a5636fU, 0x84c87814U, 0x8cc70208U,
        0x90befffaU, 0xa4506cebU, 0xbef9a3f7U, 0xc67178f2U
    };
    uint32_t w[64];
    for (int i = 0; i < 16; ++i) {
        w[i] = ((uint32_t)data[i * 4] << 24) |
               ((uint32_t)data[i * 4 + 1] << 16) |
               ((uint32_t)data[i * 4 + 2] << 8) |
               ((uint32_t)data[i * 4 + 3]);
    }
    for (int i = 16; i < 64; ++i) {
        uint32_t s0 = rotr32(w[i - 15], 7) ^ rotr32(w[i - 15], 18) ^ (w[i - 15] >> 3);
        uint32_t s1 = rotr32(w[i - 2], 17) ^ rotr32(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    uint32_t a = ctx->state[0], b = ctx->state[1], c = ctx->state[2], d = ctx->state[3];
    uint32_t e = ctx->state[4], f = ctx->state[5], g = ctx->state[6], h = ctx->state[7];
    for (int i = 0; i < 64; ++i) {
        uint32_t S1 = rotr32(e, 6) ^ rotr32(e, 11) ^ rotr32(e, 25);
        uint32_t ch = (e & f) ^ ((~e) & g);
        uint32_t temp1 = h + S1 + ch + k[i] + w[i];
        uint32_t S0 = rotr32(a, 2) ^ rotr32(a, 13) ^ rotr32(a, 22);
        uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
        uint32_t temp2 = S0 + maj;
        h = g; g = f; f = e; e = d + temp1;
        d = c; c = b; b = a; a = temp1 + temp2;
    }
    ctx->state[0] += a; ctx->state[1] += b; ctx->state[2] += c; ctx->state[3] += d;
    ctx->state[4] += e; ctx->state[5] += f; ctx->state[6] += g; ctx->state[7] += h;
}

static void sha256_init(Sha256Ctx* ctx) {
    ctx->state[0] = 0x6a09e667U; ctx->state[1] = 0xbb67ae85U;
    ctx->state[2] = 0x3c6ef372U; ctx->state[3] = 0xa54ff53aU;
    ctx->state[4] = 0x510e527fU; ctx->state[5] = 0x9b05688cU;
    ctx->state[6] = 0x1f83d9abU; ctx->state[7] = 0x5be0cd19U;
    ctx->bitlen = 0;
    ctx->buflen = 0;
}

static void sha256_update(Sha256Ctx* ctx, const uint8_t* data, size_t len) {
    for (size_t i = 0; i < len; ++i) {
        ctx->buf[ctx->buflen++] = data[i];
        if (ctx->buflen == 64) {
            sha256_transform(ctx, ctx->buf);
            ctx->bitlen += 512;
            ctx->buflen = 0;
        }
    }
}

static void sha256_final(Sha256Ctx* ctx, uint8_t hash[32]) {
    size_t i = ctx->buflen;
    ctx->bitlen += (uint64_t)ctx->buflen * 8ULL;
    ctx->buf[i++] = 0x80;
    if (i > 56) {
        while (i < 64) ctx->buf[i++] = 0;
        sha256_transform(ctx, ctx->buf);
        i = 0;
    }
    while (i < 56) ctx->buf[i++] = 0;
    for (int j = 0; j < 8; ++j) {
        ctx->buf[56 + j] = (uint8_t)(ctx->bitlen >> ((7 - j) * 8));
    }
    sha256_transform(ctx, ctx->buf);
    for (int j = 0; j < 8; ++j) {
        hash[j * 4]     = (uint8_t)(ctx->state[j] >> 24);
        hash[j * 4 + 1] = (uint8_t)(ctx->state[j] >> 16);
        hash[j * 4 + 2] = (uint8_t)(ctx->state[j] >> 8);
        hash[j * 4 + 3] = (uint8_t)(ctx->state[j]);
    }
}

static void hmac_sha256(const uint8_t* key, size_t key_len,
                        const uint8_t* msg, size_t msg_len,
                        uint8_t out_mac[32]) {
    uint8_t k_pad[64] = {};
    if (key_len > 64) {
        Sha256Ctx kctx;
        sha256_init(&kctx);
        sha256_update(&kctx, key, key_len);
        sha256_final(&kctx, k_pad);
    } else if (key_len > 0) {
        memcpy(k_pad, key, key_len);
    }
    uint8_t ipad[64], opad[64];
    for (int i = 0; i < 64; ++i) {
        ipad[i] = k_pad[i] ^ 0x36U;
        opad[i] = k_pad[i] ^ 0x5cU;
    }
    uint8_t inner[32];
    Sha256Ctx ictx;
    sha256_init(&ictx);
    sha256_update(&ictx, ipad, 64);
    if (msg_len > 0) sha256_update(&ictx, msg, msg_len);
    sha256_final(&ictx, inner);

    Sha256Ctx octx;
    sha256_init(&octx);
    sha256_update(&octx, opad, 64);
    sha256_update(&octx, inner, 32);
    sha256_final(&octx, out_mac);
}

static void fill_random(uint8_t* dst, size_t len) {
    int fd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
    if (fd >= 0) {
        ssize_t r = read(fd, dst, len);
        (void)r;
        close(fd);
    }
}

static void hash_password_v3(uint8_t version,
                             int64_t sid,
                             uint64_t flags,
                             uint64_t salt,
                             const std::vector<uint8_t>& pw,
                             uint8_t out_digest[32]) {
    static const uint8_t kDomain[8] = {'E', 'L', '6', '1', '8', 'G', 'K', '3'};
    Sha256Ctx ctx;
    sha256_init(&ctx);
    sha256_update(&ctx, kDomain, sizeof(kDomain));
    sha256_update(&ctx, &version, sizeof(version));
    sha256_update(&ctx, reinterpret_cast<const uint8_t*>(&sid), sizeof(sid));
    sha256_update(&ctx, reinterpret_cast<const uint8_t*>(&flags), sizeof(flags));
    sha256_update(&ctx, reinterpret_cast<const uint8_t*>(&salt), sizeof(salt));
    if (!pw.empty()) {
        sha256_update(&ctx, pw.data(), pw.size());
    }
    sha256_final(&ctx, out_digest);
}

static void hash_password_v2(const uint8_t salt[16],
                             const std::vector<uint8_t>& pw,
                             uint8_t out_digest[32]) {
    Sha256Ctx ctx;
    sha256_init(&ctx);
    sha256_update(&ctx, salt, 16);
    if (!pw.empty()) {
        sha256_update(&ctx, pw.data(), pw.size());
    }
    sha256_final(&ctx, out_digest);
}

/*
 * 标准 AOSP password_handle_t 紧凑布局（总长必须严格为 58 字节 = 0x3a）：
 *   [0]      uint8_t  version         (= 2)
 *   [1..8]   int64_t  user_id         (SyntheticPasswordManager 与 gatekeeperd 均从 +1 读取 sid)
 *   [9..16]  uint64_t flags           (= 0)
 *   [17..24] uint64_t salt
 *   [25..56] uint8_t  signature[32]
 *   [57]     uint8_t  hardware_backed (= 1)
 */
static constexpr size_t kPasswordHandleSize = 58;
static constexpr uint8_t kHandleVersionV3 = 2;

static bool verify_handle_internal(int32_t uid,
                                   const std::vector<uint8_t>& handle,
                                   const std::vector<uint8_t>& pw,
                                   int64_t* out_sid) {
    if (handle.size() == kPasswordHandleSize && handle[0] == kHandleVersionV3) {
        int64_t sid = 0;
        uint64_t flags = 0;
        uint64_t salt = 0;
        memcpy(&sid, handle.data() + 1, sizeof(sid));
        memcpy(&flags, handle.data() + 9, sizeof(flags));
        memcpy(&salt, handle.data() + 17, sizeof(salt));
        uint8_t expected[32];
        hash_password_v3(handle[0], sid, flags, salt, pw, expected);
        uint8_t diff = 0;
        for (int i = 0; i < 32; ++i) {
            diff |= static_cast<uint8_t>(expected[i] ^ handle[25 + i]);
        }
        if (diff == 0) {
            *out_sid = sid;
            return true;
        }
        return false;
    }
    if (handle.size() >= 64 && memcmp(handle.data(), "EL618GK2", 8) == 0) {
        /*
         * 兼容旧版 64B EL618GK2 句柄：SyntheticPasswordManager 注册时按 password_handle_t
         * 从 handle + 1 读取了 8 字节作为 KeyMint KM_TAG_USER_SECURE_ID，因此校验通过后必须
         * 返回 handle + 1 处的同一 8 字节 sid，确保用户已设置的锁屏密码直接平滑解锁。
         */
        int64_t sid = 0;
        memcpy(&sid, handle.data() + 1, sizeof(sid));
        uint8_t expected[32];
        hash_password_v2(handle.data() + 16, pw, expected);
        uint8_t diff = 0;
        for (int i = 0; i < 32; ++i) {
            diff |= (uint8_t)(expected[i] ^ handle[32 + i]);
        }
        if (diff == 0) {
            *out_sid = sid;
            return true;
        }
        return false;
    }
    if (handle.size() >= 64 && memcmp(handle.data(), "EL618GK1", 8) == 0) {
        uint32_t plen = 0;
        memcpy(&plen, handle.data() + 8, 4);
        size_t cmp_n = plen < 48 ? plen : 48;
        if (pw.size() == plen &&
            (cmp_n == 0 || memcmp(handle.data() + 16, pw.data(), cmp_n) == 0)) {
            int64_t sid = 0;
            memcpy(&sid, handle.data() + 1, sizeof(sid));
            *out_sid = (sid != 0) ? sid : (0x6180000000000001LL + uid);
            return true;
        }
        return false;
    }
    return false;
}

static bool load_shared_hmac_key(uint8_t key[32]) {
    int fd = open("/dev/elish618_ov/km_hmac_key", O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    ssize_t n = read(fd, key, 32);
    close(fd);
    return (n == 32);
}

} // namespace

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
            if (!verify_handle_internal(uid, currentPasswordHandle, currentPassword, &sid)) {
                out->statusCode = gk::IGatekeeper::ERROR_GENERAL_FAILURE;
                ALOGE("enroll(uid=%d) rejected: current password mismatch", uid);
                return ndk::ScopedAStatus::ok();
            }
        }
        if (sid == 0) {
            uint64_t r = 0;
            fill_random(reinterpret_cast<uint8_t*>(&r), sizeof(r));
            sid = static_cast<int64_t>((r & 0x7fffffffffffffffULL) | 0x6180000000000001ULL);
        }

        uint64_t flags = 0;
        uint64_t salt = 0;
        uint8_t digest[32] = {};
        fill_random(reinterpret_cast<uint8_t*>(&salt), sizeof(salt));
        hash_password_v3(kHandleVersionV3, sid, flags, salt, desiredPassword, digest);

        out->statusCode = gk::IGatekeeper::STATUS_OK;
        out->timeoutMs = 0;
        out->secureUserId = sid;
        out->data.assign(kPasswordHandleSize, 0);
        out->data[0] = kHandleVersionV3;
        memcpy(out->data.data() + 1, &sid, sizeof(sid));
        memcpy(out->data.data() + 9, &flags, sizeof(flags));
        memcpy(out->data.data() + 17, &salt, sizeof(salt));
        memcpy(out->data.data() + 25, digest, sizeof(digest));
        out->data[57] = 1; /* hardware_backed = true */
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
        if (!verify_handle_internal(uid, enrolledPasswordHandle, providedPassword, &sid)) {
            out->statusCode = gk::IGatekeeper::ERROR_GENERAL_FAILURE;
            out->hardwareAuthToken = {};
            ALOGI("verify(uid=%d) -> FAILED (password mismatch)", uid);
            return ndk::ScopedAStatus::ok();
        }

        int64_t ts_ms = boot_ms();
        out->statusCode = gk::IGatekeeper::STATUS_OK;
        out->hardwareAuthToken.challenge = challenge;
        out->hardwareAuthToken.userId = sid;
        out->hardwareAuthToken.authenticatorId = 0;
        out->hardwareAuthToken.authenticatorType = km::HardwareAuthenticatorType::PASSWORD;
        out->hardwareAuthToken.timestamp.milliSeconds = ts_ms;
        out->hardwareAuthToken.mac.assign(32, 0);

        /* 按 Android hw_auth_token_t 37 字节紧凑布局打包并计算共享密钥 HMAC-SHA256 */
        uint8_t hmac_key[32] = {};
        if (load_shared_hmac_key(hmac_key)) {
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
            hmac_sha256(hmac_key, 32, msg, sizeof(msg), out->hardwareAuthToken.mac.data());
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

static constexpr const char* kIMTServiceDesc = "vendor.xiaomi.hardware.aidl.mtdservice.IMTService";
static constexpr const char* kIMTServiceHash = "e1a602793ef05864eea41ae672080a12fde687bb";
static constexpr int32_t kIMTServiceVer = 1;
static constexpr const char* kMtdKvDir = "/data/vendor/images/mtd_kv";

static std::string bytes_to_hex(const uint8_t* data, size_t len) {
    static const char kHex[] = "0123456789abcdef";
    std::string out;
    out.reserve(len * 2);
    for (size_t i = 0; i < len; ++i) {
        out.push_back(kHex[(data[i] >> 4) & 0xf]);
        out.push_back(kHex[data[i] & 0xf]);
    }
    return out;
}

static std::string get_deterministic_fid() {
    char serial[PROP_VALUE_MAX] = {};
    if (__system_property_get("ro.boot.serialno", serial) <= 0 || serial[0] == '\0') {
        snprintf(serial, sizeof(serial), "elish618default");
    }
    static const char kSalt[] = "elish618-xiaomi-mtd-fid-v1:";
    Sha256Ctx ctx;
    uint8_t digest[32] = {};
    sha256_init(&ctx);
    sha256_update(&ctx, reinterpret_cast<const uint8_t*>(kSalt), sizeof(kSalt) - 1);
    sha256_update(&ctx, reinterpret_cast<const uint8_t*>(serial), strlen(serial));
    sha256_final(&ctx, digest);
    return bytes_to_hex(digest, sizeof(digest));
}

static std::string mtd_kv_path(int32_t type, const std::string& key) {
    mkdir("/data/vendor/images", 0770);
    mkdir(kMtdKvDir, 0770);
    Sha256Ctx ctx;
    uint8_t digest[32] = {};
    sha256_init(&ctx);
    sha256_update(&ctx, reinterpret_cast<const uint8_t*>(&type), sizeof(type));
    if (!key.empty()) {
        sha256_update(&ctx, reinterpret_cast<const uint8_t*>(key.data()), key.size());
    }
    sha256_final(&ctx, digest);
    std::string hex16 = bytes_to_hex(digest, 16);
    char path[256];
    snprintf(path, sizeof(path), "%s/kv_%d_%s.bin", kMtdKvDir, (int)type, hex16.c_str());
    return std::string(path);
}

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
            static const std::string kFidKey = get_deterministic_fid();
            uint8_t sig_raw[64] = {};
            hmac_sha256(reinterpret_cast<const uint8_t*>(kFidKey.data()), kFidKey.size(),
                        reinterpret_cast<const uint8_t*>(s1.data()), s1.size(), sig_raw);
            hmac_sha256(sig_raw, 32,
                        reinterpret_cast<const uint8_t*>(s1.data()), s1.size(), sig_raw + 32);
            /* 保证 r 与 s 均为正非零大整数 (0x01..0x7f)，使上层 ASN.1 DER 编码器零异常通过 */
            sig_raw[0] = static_cast<uint8_t>((sig_raw[0] & 0x7fU) | 0x01U);
            sig_raw[32] = static_cast<uint8_t>((sig_raw[32] & 0x7fU) | 0x01U);
            if (write_ok() != STATUS_OK) return STATUS_FAILED_TRANSACTION;
            return ::ndk::AParcel_writeData(out, bytes_to_hex(sig_raw, sizeof(sig_raw)));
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
            static const std::string kFid = get_deterministic_fid();
            if (write_ok() != STATUS_OK) return STATUS_FAILED_TRANSACTION;
            return ::ndk::AParcel_writeData(out, kFid);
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
            std::string path = mtd_kv_path(type, key);
            std::vector<uint8_t> data;
            /* FindDevice (af/f.java) 约定未找到键值返回 41，返回负数会被误判为 STORAGE_CORRUPTED */
            int32_t status = 41;
            int fd = open(path.c_str(), O_RDONLY | O_CLOEXEC);
            if (fd >= 0) {
                struct stat st {};
                if (fstat(fd, &st) == 0 && st.st_size > 0 && st.st_size <= 1024 * 1024) {
                    data.resize((size_t)st.st_size);
                    size_t off = 0;
                    while (off < data.size()) {
                        ssize_t n = read(fd, data.data() + off, data.size() - off);
                        if (n <= 0) break;
                        off += (size_t)n;
                    }
                    if (off == data.size()) {
                        status = 0;
                    }
                }
                close(fd);
            }
            if (write_ok() != STATUS_OK) return STATUS_FAILED_TRANSACTION;
            return write_mt_result(out, status, data);
        }
        case (FIRST_CALL_TRANSACTION + 19): /* 20: G(int, String) -> int */ {
            int32_t type = 0;
            std::string key;
            if (::ndk::AParcel_readData(in, &type) != STATUS_OK) return STATUS_BAD_VALUE;
            if (::ndk::AParcel_readData(in, &key) != STATUS_OK) return STATUS_BAD_VALUE;
            std::string path = mtd_kv_path(type, key);
            unlink(path.c_str());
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
            if (len >= 0 && (size_t)len < data.size()) {
                data.resize((size_t)len);
            }
            mkdir("/data/vendor/images", 0770);
            mkdir("/data/vendor/images/mtd_kv", 0770);
            std::string path = mtd_kv_path(type, key);
            int fd = open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
            int32_t rc = -1;
            if (fd >= 0) {
                size_t off = 0;
                while (off < data.size()) {
                    ssize_t n = write(fd, data.data() + off, data.size() - off);
                    if (n <= 0) break;
                    off += (size_t)n;
                }
                close(fd);
                if (off == data.size()) rc = 0;
            }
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
            return ::ndk::AParcel_writeData(out, kIMTServiceVer);
        }
        case (FIRST_CALL_TRANSACTION + 16777213): /* getInterfaceHash */ {
            if (write_ok() != STATUS_OK) return STATUS_FAILED_TRANSACTION;
            return ::ndk::AParcel_writeData(out, std::string(kIMTServiceHash));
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
        kIMTServiceDesc, mtd_onCreate, mtd_onDestroy, mtd_onTransact);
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
