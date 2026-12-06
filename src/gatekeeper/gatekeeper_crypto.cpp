#include "gatekeeper_crypto.h"

#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/system_properties.h>
#include <time.h>
#include <unistd.h>

/* 自包含 FIPS 180-4 SHA-256 与 RFC 2104 HMAC-SHA256 实现，用于密码摘要、共享密钥加载与持久化键值存储 */
namespace elish618_gk {

namespace {

struct Sha256Ctx {
    uint32_t state[8];
    uint64_t bitlen;
    uint8_t  buf[64];
    size_t   buflen;
};

inline uint32_t rotr32(uint32_t x, uint32_t n) {
    return (x >> n) | (x << (32U - n));
}

void sha256_transform(Sha256Ctx* ctx, const uint8_t data[64]) {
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

void sha256_init(Sha256Ctx* ctx) {
    ctx->state[0] = 0x6a09e667U; ctx->state[1] = 0xbb67ae85U;
    ctx->state[2] = 0x3c6ef372U; ctx->state[3] = 0xa54ff53aU;
    ctx->state[4] = 0x510e527fU; ctx->state[5] = 0x9b05688cU;
    ctx->state[6] = 0x1f83d9abU; ctx->state[7] = 0x5be0cd19U;
    ctx->bitlen = 0;
    ctx->buflen = 0;
}

void sha256_update(Sha256Ctx* ctx, const uint8_t* data, size_t len) {
    for (size_t i = 0; i < len; ++i) {
        ctx->buf[ctx->buflen++] = data[i];
        if (ctx->buflen == 64) {
            sha256_transform(ctx, ctx->buf);
            ctx->bitlen += 512;
            ctx->buflen = 0;
        }
    }
}

void sha256_final(Sha256Ctx* ctx, uint8_t hash[32]) {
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

void fill_random(uint8_t* dst, size_t len) {
    int fd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
    if (fd >= 0) {
        ssize_t r = read(fd, dst, len);
        (void)r;
        close(fd);
    }
}

void hash_password_v3(uint8_t version,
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

void hash_password_v2(const uint8_t salt[16],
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

std::string compute_deterministic_fid() {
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

std::string mtd_kv_path(int32_t type, const std::string& key) {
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

} // namespace

int64_t boot_ms() {
    struct timespec ts {};
    clock_gettime(CLOCK_BOOTTIME, &ts);
    return (int64_t)ts.tv_sec * 1000LL + ts.tv_nsec / 1000000LL;
}

void hmac_sha256(const uint8_t* key, size_t key_len,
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

bool load_shared_hmac_key(uint8_t key[32]) {
    int fd = open("/dev/elish618_ov/km_hmac_key", O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    ssize_t n = read(fd, key, 32);
    close(fd);
    return (n == 32);
}

void build_enrolled_handle(int64_t* inout_sid,
                           const std::vector<uint8_t>& desired_pw,
                           std::vector<uint8_t>* out_handle) {
    int64_t sid = *inout_sid;
    if (sid == 0) {
        uint64_t r = 0;
        fill_random(reinterpret_cast<uint8_t*>(&r), sizeof(r));
        sid = static_cast<int64_t>((r & 0x7fffffffffffffffULL) | 0x6180000000000001ULL);
        *inout_sid = sid;
    }

    uint64_t flags = 0;
    uint64_t salt = 0;
    uint8_t digest[32] = {};
    fill_random(reinterpret_cast<uint8_t*>(&salt), sizeof(salt));
    hash_password_v3(kHandleVersionV3, sid, flags, salt, desired_pw, digest);

    out_handle->assign(kPasswordHandleSize, 0);
    (*out_handle)[0] = kHandleVersionV3;
    memcpy(out_handle->data() + 1, &sid, sizeof(sid));
    memcpy(out_handle->data() + 9, &flags, sizeof(flags));
    memcpy(out_handle->data() + 17, &salt, sizeof(salt));
    memcpy(out_handle->data() + 25, digest, sizeof(digest));
    (*out_handle)[57] = 1; /* hardware_backed = true */
}

bool verify_handle_internal(int32_t uid,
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

std::string bytes_to_hex(const uint8_t* data, size_t len) {
    static const char kHex[] = "0123456789abcdef";
    std::string out;
    out.reserve(len * 2);
    for (size_t i = 0; i < len; ++i) {
        out.push_back(kHex[(data[i] >> 4) & 0xf]);
        out.push_back(kHex[data[i] & 0xf]);
    }
    return out;
}

const std::string& get_cached_fid() {
    static const std::string kFid = compute_deterministic_fid();
    return kFid;
}

int32_t mtd_kv_read(int32_t type, const std::string& key, std::vector<uint8_t>* out_data) {
    std::string path = mtd_kv_path(type, key);
    out_data->clear();
    /* FindDevice (af/f.java) 约定未找到键值返回 41，返回负数会被误判为 STORAGE_CORRUPTED */
    int32_t status = 41;
    int fd = open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd >= 0) {
        struct stat st {};
        if (fstat(fd, &st) == 0 && st.st_size > 0 && st.st_size <= 1024 * 1024) {
            out_data->resize((size_t)st.st_size);
            size_t off = 0;
            while (off < out_data->size()) {
                ssize_t n = read(fd, out_data->data() + off, out_data->size() - off);
                if (n <= 0) break;
                off += (size_t)n;
            }
            if (off == out_data->size()) {
                status = 0;
            }
        }
        close(fd);
    }
    return status;
}

void mtd_kv_delete(int32_t type, const std::string& key) {
    std::string path = mtd_kv_path(type, key);
    unlink(path.c_str());
}

int32_t mtd_kv_write(int32_t type, const std::string& key, std::vector<uint8_t>& data, int32_t len) {
    if (len >= 0 && (size_t)len < data.size()) {
        data.resize((size_t)len);
    }
    mkdir("/data/vendor/images", 0770);
    mkdir(kMtdKvDir, 0770);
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
    return rc;
}

} // namespace elish618_gk
