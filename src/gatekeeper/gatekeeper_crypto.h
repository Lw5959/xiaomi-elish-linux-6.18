#pragma once
/*
 * elish618_gatekeeper 共享常量、密码句柄紧凑结构说明、HMAC-SHA256 与持久化存储声明。
 */
#include <stddef.h>
#include <stdint.h>
#include <string>
#include <vector>

namespace elish618_gk {

/*
 * 标准 AOSP password_handle_t 紧凑布局（总长必须严格为 58 字节 = 0x3a）：
 *   [0]      uint8_t  version         (= 2)
 *   [1..8]   int64_t  user_id         (SyntheticPasswordManager 与 gatekeeperd 均从 +1 读取 sid)
 *   [9..16]  uint64_t flags           (= 0)
 *   [17..24] uint64_t salt
 *   [25..56] uint8_t  signature[32]
 *   [57]     uint8_t  hardware_backed (= 1)
 */
inline constexpr size_t kPasswordHandleSize = 58;
inline constexpr uint8_t kHandleVersionV3 = 2;

inline constexpr const char* kIMTServiceDesc = "vendor.xiaomi.hardware.aidl.mtdservice.IMTService";
inline constexpr const char* kIMTServiceHash = "e1a602793ef05864eea41ae672080a12fde687bb";
inline constexpr int32_t kIMTServiceVer = 1;
inline constexpr const char* kMtdKvDir = "/data/vendor/images/mtd_kv";

int64_t boot_ms();

void hmac_sha256(const uint8_t* key, size_t key_len,
                 const uint8_t* msg, size_t msg_len,
                 uint8_t out_mac[32]);

bool load_shared_hmac_key(uint8_t key[32]);

void build_enrolled_handle(int64_t* inout_sid,
                           const std::vector<uint8_t>& desired_pw,
                           std::vector<uint8_t>* out_handle);

bool verify_handle_internal(int32_t uid,
                            const std::vector<uint8_t>& handle,
                            const std::vector<uint8_t>& pw,
                            int64_t* out_sid);

std::string bytes_to_hex(const uint8_t* data, size_t len);
const std::string& get_cached_fid();
int32_t mtd_kv_read(int32_t type, const std::string& key, std::vector<uint8_t>* out_data);
void mtd_kv_delete(int32_t type, const std::string& key);
int32_t mtd_kv_write(int32_t type, const std::string& key, std::vector<uint8_t>& data, int32_t len);

} // namespace elish618_gk
