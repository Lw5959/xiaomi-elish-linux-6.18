#define _GNU_SOURCE
/*
 * elish618_wifi.c — 主线 Linux 6.18 ath11k (QCA6390) 原生 AIDL android.hardware.wifi.IWifi V1 服务
 *
 * 解决主线停用原厂 qcacld vendor.wifi_hal_legacy 后的三类核心问题：
 *   1. SoftApManager 5GHz 热点调用 IWifiApIface::setCountryCode() 返回失败导致无法开 5GHz 热点；
 *   2. 热点复用 wlan0 导致关闭热点时 wlan0 置 DOWN 断网（改为通过 nl80211 动态创建/销毁独立 ap0，
 *      实现 STA + AP 双信道并发，绝不干扰 wlan0）；
 *   3. 补齐工厂 MAC 读取、随机 MAC 设置与 phy0 实时可用信道（跳过 DFS/NO_IR 信道用于 SoftAP）。
 */
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <linux/ethtool.h>
#include <linux/genetlink.h>
#include <linux/if_arp.h>
#include <linux/netlink.h>
#include <linux/nl80211.h>
#include <linux/sockios.h>
#include <net/if.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <unistd.h>

#include <android/binder_ibinder.h>
#include <android/binder_parcel.h>
#include <android/binder_status.h>
#include <android/log.h>

extern void AIBinder_markVintfStability(AIBinder* binder);
extern bool ABinderProcess_setThreadPoolMaxThreadCount(uint32_t numThreads);
extern void ABinderProcess_startThreadPool(void);
extern void ABinderProcess_joinThreadPool(void);
extern binder_status_t AServiceManager_addService(AIBinder* binder, const char* instance);

#define LOG_TAG "elish618_wifi"
#define ALOGI(...) __android_log_print(ANDROID_LOG_INFO,  LOG_TAG, __VA_ARGS__)
#define ALOGW(...) __android_log_print(ANDROID_LOG_WARN,  LOG_TAG, __VA_ARGS__)
#define ALOGE(...) __android_log_print(ANDROID_LOG_ERROR, LOG_TAG, __VA_ARGS__)

/* AIDL android.hardware.wifi V1 描述符、版本与事务号（与 service-wifi.jar 逐项核对） */
static const char* kWifiDesc        = "android.hardware.wifi.IWifi";
static const char* kWifiInst        = "android.hardware.wifi.IWifi/default";
static const char* kWifiCbDesc      = "android.hardware.wifi.IWifiEventCallback";
static const char* kChipDesc        = "android.hardware.wifi.IWifiChip";
static const char* kChipCbDesc      = "android.hardware.wifi.IWifiChipEventCallback";
static const char* kStaDesc         = "android.hardware.wifi.IWifiStaIface";
static const char* kApDesc          = "android.hardware.wifi.IWifiApIface";
static const char* kP2pDesc         = "android.hardware.wifi.IWifiP2pIface";
static const char* kIfaceHash       = "aa2d34a8d196759e8f89109768ebe16039e47518";
static const int32_t kIfaceVer      = 1;

enum {
    TX_GET_INTERFACE_HASH    = FIRST_CALL_TRANSACTION + 16777213,
    TX_GET_INTERFACE_VERSION = FIRST_CALL_TRANSACTION + 16777214,
};

/* WifiStatusCode */
enum {
    WIFI_STATUS_ERROR_WIFI_CHIP_INVALID   = 1,
    WIFI_STATUS_ERROR_WIFI_IFACE_INVALID  = 2,
    WIFI_STATUS_ERROR_WIFI_RTT_INVALID    = 3,
    WIFI_STATUS_ERROR_NOT_SUPPORTED       = 4,
    WIFI_STATUS_ERROR_NOT_AVAILABLE       = 5,
    WIFI_STATUS_ERROR_NOT_STARTED         = 6,
    WIFI_STATUS_ERROR_INVALID_ARGS        = 7,
    WIFI_STATUS_ERROR_BUSY                = 8,
    WIFI_STATUS_ERROR_UNKNOWN             = 9,
};

/* IfaceType & IfaceConcurrencyType */
enum {
    IFACE_TYPE_STA = 0,
    IFACE_TYPE_AP  = 1,
    IFACE_TYPE_P2P = 2,
};

enum {
    CONCURRENCY_STA = 0,
    CONCURRENCY_AP  = 1,
    CONCURRENCY_P2P = 3,
};

/* WifiUsableChannel ifaceModeMask (HAL bitmask) */
enum {
    HAL_IFACE_MODE_STA        = 1 << 0,
    HAL_IFACE_MODE_SOFTAP     = 1 << 1,
    HAL_IFACE_MODE_P2P_CLIENT = 1 << 3,
    HAL_IFACE_MODE_P2P_GO     = 1 << 4,
};

/* WifiChannelWidthInMhz (HAL enum) */
enum {
    HAL_WIDTH_20 = 0,
    HAL_WIDTH_40 = 1,
    HAL_WIDTH_80 = 2,
};

/* WifiBand (HAL bitmask) */
enum {
    HAL_BAND_UNSPECIFIED = 0,
    HAL_BAND_24GHZ       = 1,
    HAL_BAND_5GHZ        = 2,
    HAL_BAND_5GHZ_DFS    = 4,
};

/* IWifi 事务号 */
enum {
    WIFI_TX_GET_CHIP                = 1,
    WIFI_TX_GET_CHIP_IDS            = 2,
    WIFI_TX_IS_STARTED              = 3,
    WIFI_TX_REGISTER_EVENT_CALLBACK = 4,
    WIFI_TX_START                   = 5,
    WIFI_TX_STOP                    = 6,
};

/* IWifiEventCallback 事务号 (oneway) */
enum {
    WIFICB_TX_ON_FAILURE = 1,
    WIFICB_TX_ON_START   = 2,
    WIFICB_TX_ON_STOP    = 3,
};

/* IWifiChip 事务号 */
enum {
    CHIP_TX_CONFIGURE_CHIP                   = 1,
    CHIP_TX_CREATE_AP_IFACE                  = 2,
    CHIP_TX_CREATE_BRIDGED_AP_IFACE          = 3,
    CHIP_TX_CREATE_NAN_IFACE                 = 4,
    CHIP_TX_CREATE_P2P_IFACE                 = 5,
    CHIP_TX_CREATE_RTT_CONTROLLER            = 6,
    CHIP_TX_CREATE_STA_IFACE                 = 7,
    CHIP_TX_ENABLE_DEBUG_ERROR_ALERTS        = 8,
    CHIP_TX_FLUSH_RING_BUFFER_TO_FILE        = 9,
    CHIP_TX_FORCE_DUMP_TO_DEBUG_RING_BUFFER  = 10,
    CHIP_TX_GET_AP_IFACE                     = 11,
    CHIP_TX_GET_AP_IFACE_NAMES               = 12,
    CHIP_TX_GET_AVAILABLE_MODES              = 13,
    CHIP_TX_GET_FEATURE_SET                  = 14,
    CHIP_TX_GET_DEBUG_HOST_WAKE_STATS        = 15,
    CHIP_TX_GET_DEBUG_RING_BUFFERS_STATUS    = 16,
    CHIP_TX_GET_ID                           = 17,
    CHIP_TX_GET_MODE                         = 18,
    CHIP_TX_GET_NAN_IFACE                    = 19,
    CHIP_TX_GET_NAN_IFACE_NAMES              = 20,
    CHIP_TX_GET_P2P_IFACE                    = 21,
    CHIP_TX_GET_P2P_IFACE_NAMES              = 22,
    CHIP_TX_GET_STA_IFACE                    = 23,
    CHIP_TX_GET_STA_IFACE_NAMES              = 24,
    CHIP_TX_GET_SUPPORTED_RADIO_COMBINATIONS = 25,
    CHIP_TX_GET_WIFI_CHIP_CAPABILITIES       = 26,
    CHIP_TX_GET_USABLE_CHANNELS              = 27,
    CHIP_TX_SET_AFC_CHANNEL_ALLOWANCE        = 28,
    CHIP_TX_REGISTER_EVENT_CALLBACK          = 29,
    CHIP_TX_REMOVE_AP_IFACE                  = 30,
    CHIP_TX_REMOVE_IFACE_FROM_BRIDGED_AP     = 31,
    CHIP_TX_REMOVE_NAN_IFACE                 = 32,
    CHIP_TX_REMOVE_P2P_IFACE                 = 33,
    CHIP_TX_REMOVE_STA_IFACE                 = 34,
    CHIP_TX_REQUEST_CHIP_DEBUG_INFO          = 35,
    CHIP_TX_REQUEST_DRIVER_DEBUG_DUMP        = 36,
    CHIP_TX_REQUEST_FIRMWARE_DEBUG_DUMP      = 37,
    CHIP_TX_RESET_TX_POWER_SCENARIO          = 38,
    CHIP_TX_SELECT_TX_POWER_SCENARIO         = 39,
    CHIP_TX_SET_COEX_UNSAFE_CHANNELS         = 40,
    CHIP_TX_SET_COUNTRY_CODE                 = 41,
    CHIP_TX_SET_LATENCY_MODE                 = 42,
    CHIP_TX_SET_MULTI_STA_USE_CASE           = 44,
    CHIP_TX_START_LOGGING_TO_RING_BUFFER     = 45,
    CHIP_TX_STOP_LOGGING_TO_RING_BUFFER      = 46,
    CHIP_TX_TRIGGER_SUBSYSTEM_RESTART        = 47,
    CHIP_TX_ENABLE_STA_CHANNEL_FOR_PEER      = 48,
    CHIP_TX_SET_MLO_MODE                     = 49,
    CHIP_TX_CREATE_AP_OR_BRIDGED_AP          = 50,
    CHIP_TX_SET_VOIP_MODE                    = 51,
    CHIP_TX_CREATE_AP_OR_BRIDGED_AP_PARAMS   = 52,
};

/* IWifiChipEventCallback 事务号 (oneway) */
enum {
    CHIPCB_TX_ON_CHIP_RECONFIGURE_FAILURE = 1,
    CHIPCB_TX_ON_CHIP_RECONFIGURED        = 2,
    CHIPCB_TX_ON_IFACE_ADDED              = 3,
    CHIPCB_TX_ON_IFACE_REMOVED            = 4,
};

/* IWifiStaIface 事务号 */
enum {
    STA_TX_GET_NAME                         = 1,
    STA_TX_CONFIGURE_ROAMING                = 2,
    STA_TX_ENABLE_LINK_LAYER_STATS          = 4,
    STA_TX_ENABLE_ND_OFFLOAD                = 5,
    STA_TX_GET_APF_CAPABILITIES             = 6,
    STA_TX_GET_BG_SCAN_CAPABILITIES         = 7,
    STA_TX_GET_FEATURE_SET                  = 8,
    STA_TX_GET_FACTORY_MAC_ADDRESS          = 11,
    STA_TX_GET_ROAMING_CAPABILITIES         = 13,
    STA_TX_REGISTER_EVENT_CALLBACK          = 16,
    STA_TX_SET_MAC_ADDRESS                  = 17,
    STA_TX_SET_ROAMING_STATE                = 18,
    STA_TX_SET_SCAN_MODE                    = 19,
    STA_TX_SET_DTIM_MULTIPLIER              = 27,
};

/* IWifiApIface 事务号 */
enum {
    AP_TX_GET_NAME                  = 1,
    AP_TX_GET_BRIDGED_INSTANCES     = 2,
    AP_TX_GET_FACTORY_MAC_ADDRESS   = 3,
    AP_TX_SET_COUNTRY_CODE          = 4,
    AP_TX_RESET_TO_FACTORY_MAC      = 5,
    AP_TX_SET_MAC_ADDRESS           = 6,
};

/* IWifiP2pIface 事务号 */
enum {
    P2P_TX_GET_NAME = 1,
};

struct usable_chan {
    int32_t freq_mhz;
    int32_t width;
    int32_t iface_mode_mask;
    bool    is_dfs;
};

#define MAX_USABLE_CHANS 128

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static AIBinder_Class* g_wifi_cls    = NULL;
static AIBinder_Class* g_wifi_cb_cls = NULL;
static AIBinder_Class* g_chip_cls    = NULL;
static AIBinder_Class* g_chip_cb_cls = NULL;
static AIBinder_Class* g_sta_cls     = NULL;
static AIBinder_Class* g_ap_cls      = NULL;
static AIBinder_Class* g_p2p_cls     = NULL;

static bool      g_started       = false;
static bool      g_chip_cfg      = false;
static int32_t   g_chip_mode     = 0;
static bool      g_sta_active    = false;
static bool      g_ap_active     = false;
static bool      g_p2p_active    = false;
static AIBinder* g_wifi_cb       = NULL;
static AIBinder* g_chip_cb       = NULL;
static AIBinder* g_chip_binder   = NULL;
static AIBinder* g_sta_binder    = NULL;
static AIBinder* g_ap_binder     = NULL;
static AIBinder* g_p2p_binder    = NULL;

static uint32_t  g_nl_seq        = 1;

static void* noop_create(void* args) { return args; }
static void  noop_destroy(void* userData) { (void)userData; }

/* ============================================================
 * AIDL Parcel 辅助函数
 * ============================================================ */

static binder_status_t write_ok(AParcel* out) {
    return AParcel_writeInt32(out, EX_NONE);
}

static binder_status_t write_service_error(AParcel* out, int32_t code, const char* msg) {
    AStatus* st = AStatus_fromServiceSpecificErrorWithMessage(code, msg ? msg : "");
    binder_status_t ret = AParcel_writeStatusHeader(out, st);
    AStatus_delete(st);
    return ret;
}

static binder_status_t write_version_or_hash(transaction_code_t code, AParcel* out) {
    binder_status_t st = write_ok(out);
    if (st != STATUS_OK) return st;
    if (code == TX_GET_INTERFACE_VERSION) {
        return AParcel_writeInt32(out, kIfaceVer);
    }
    return AParcel_writeString(out, kIfaceHash, (int32_t)strlen(kIfaceHash));
}

struct fixed_bytes_ctx {
    uint8_t* buf;
    int32_t  expected;
    int32_t  actual;
};

static bool fixed_bytes_alloc(void* arrayData, int32_t length, int8_t** outBuffer) {
    struct fixed_bytes_ctx* ctx = (struct fixed_bytes_ctx*)arrayData;
    ctx->actual = length;
    if (length != ctx->expected) return false;
    *outBuffer = (int8_t*)ctx->buf;
    return true;
}

static bool read_fixed_bytes(const AParcel* in, uint8_t* buf, int32_t len) {
    struct fixed_bytes_ctx ctx = { .buf = buf, .expected = len, .actual = -1 };
    return AParcel_readByteArray(in, &ctx, fixed_bytes_alloc) == STATUS_OK && ctx.actual == len;
}

struct str_ctx {
    char*  buf;
    size_t cap;
};

static bool str_alloc(void* stringData, int32_t length, char** buffer) {
    struct str_ctx* ctx = (struct str_ctx*)stringData;
    if (length < 0 || (size_t)length >= ctx->cap) return false;
    *buffer = ctx->buf;
    return true;
}

static bool read_string_buf(const AParcel* in, char* buf, size_t cap) {
    struct str_ctx ctx = { .buf = buf, .cap = cap };
    buf[0] = '\0';
    return AParcel_readString(in, &ctx, str_alloc) == STATUS_OK;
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

/* ============================================================
 * 原生 Linux nl80211 / 网络接口控制
 * ============================================================ */

struct nl_msg_buf {
    struct nlmsghdr  nlh;
    struct genlmsghdr genl;
    uint8_t          data[1024];
};

static void nla_put(struct nl_msg_buf* msg, uint16_t type, const void* data, uint16_t len) {
    struct nlattr* nla = (struct nlattr*)((uint8_t*)&msg->nlh + NLMSG_ALIGN(msg->nlh.nlmsg_len));
    nla->nla_type = type;
    nla->nla_len = (uint16_t)NLA_HDRLEN + len;
    if (len > 0 && data) {
        memcpy((uint8_t*)nla + NLA_HDRLEN, data, len);
    }
    msg->nlh.nlmsg_len = NLMSG_ALIGN(msg->nlh.nlmsg_len) + NLA_ALIGN(nla->nla_len);
}

static void nla_put_u32(struct nl_msg_buf* msg, uint16_t type, uint32_t val) {
    nla_put(msg, type, &val, sizeof(val));
}

static void nla_put_str(struct nl_msg_buf* msg, uint16_t type, const char* str) {
    nla_put(msg, type, str, (uint16_t)(strlen(str) + 1));
}

static int nl_open_genl(void) {
    int fd = socket(AF_NETLINK, SOCK_RAW | SOCK_CLOEXEC, NETLINK_GENERIC);
    if (fd < 0) return -1;
    struct timeval tv = { .tv_sec = 2, .tv_usec = 0 };
    (void)setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    int rcvbuf = 256 * 1024;
    (void)setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &rcvbuf, sizeof(rcvbuf));
    struct sockaddr_nl sa;
    memset(&sa, 0, sizeof(sa));
    sa.nl_family = AF_NETLINK;
    if (bind(fd, (struct sockaddr*)&sa, sizeof(sa)) < 0) {
        close(fd);
        return -1;
    }
    return fd;
}

static int nl_get_family_id(int fd, const char* name) {
    struct nl_msg_buf req;
    memset(&req, 0, sizeof(req));
    req.nlh.nlmsg_len   = NLMSG_LENGTH(GENL_HDRLEN);
    req.nlh.nlmsg_type  = GENL_ID_CTRL;
    req.nlh.nlmsg_flags = NLM_F_REQUEST;
    req.nlh.nlmsg_seq   = g_nl_seq++;
    req.genl.cmd        = CTRL_CMD_GETFAMILY;
    req.genl.version    = 1;
    nla_put_str(&req, CTRL_ATTR_FAMILY_NAME, name);

    if (send(fd, &req, req.nlh.nlmsg_len, 0) < 0) return -1;

    uint8_t resp[4096];
    ssize_t len = recv(fd, resp, sizeof(resp), 0);
    if (len < (ssize_t)sizeof(struct nlmsghdr)) return -1;

    struct nlmsghdr* nlh = (struct nlmsghdr*)resp;
    if (nlh->nlmsg_type == NLMSG_ERROR) return -1;

    struct nlattr* nla = (struct nlattr*)((uint8_t*)NLMSG_DATA(nlh) + GENL_HDRLEN);
    int rem = (int)nlh->nlmsg_len - NLMSG_LENGTH(GENL_HDRLEN);
    while (rem >= (int)NLA_HDRLEN && nla->nla_len >= NLA_HDRLEN && nla->nla_len <= rem) {
        if ((nla->nla_type & NLA_TYPE_MASK) == CTRL_ATTR_FAMILY_ID &&
            nla->nla_len >= NLA_HDRLEN + sizeof(uint16_t)) {
            uint16_t id = 0;
            memcpy(&id, (uint8_t*)nla + NLA_HDRLEN, sizeof(id));
            return (int)id;
        }
        int step = NLA_ALIGN(nla->nla_len);
        nla = (struct nlattr*)((uint8_t*)nla + step);
        rem -= step;
    }
    return -1;
}

static int nl_send_and_ack(int fd, struct nl_msg_buf* req) {
    req->nlh.nlmsg_flags |= NLM_F_REQUEST | NLM_F_ACK;
    req->nlh.nlmsg_seq = g_nl_seq++;
    if (send(fd, req, req->nlh.nlmsg_len, 0) < 0) return -errno;

    uint8_t resp[4096];
    for (;;) {
        ssize_t n = recv(fd, resp, sizeof(resp), 0);
        if (n < 0) return -errno;
        struct nlmsghdr* nlh = (struct nlmsghdr*)resp;
        for (; NLMSG_OK(nlh, (unsigned int)n); nlh = NLMSG_NEXT(nlh, n)) {
            if (nlh->nlmsg_type == NLMSG_ERROR) {
                struct nlmsgerr* err = (struct nlmsgerr*)NLMSG_DATA(nlh);
                return err->error;
            }
            if (nlh->nlmsg_type == NLMSG_DONE) return 0;
        }
    }
}

static uint32_t get_wlan0_wiphy(int fd, int nl80211_id) {
    unsigned int ifidx = if_nametoindex("wlan0");
    if (ifidx == 0) return 0;

    struct nl_msg_buf req;
    memset(&req, 0, sizeof(req));
    req.nlh.nlmsg_len   = NLMSG_LENGTH(GENL_HDRLEN);
    req.nlh.nlmsg_type  = (uint16_t)nl80211_id;
    req.nlh.nlmsg_flags = NLM_F_REQUEST;
    req.nlh.nlmsg_seq   = g_nl_seq++;
    req.genl.cmd        = NL80211_CMD_GET_INTERFACE;
    req.genl.version    = 1;
    nla_put_u32(&req, NL80211_ATTR_IFINDEX, ifidx);

    if (send(fd, &req, req.nlh.nlmsg_len, 0) < 0) return 0;

    uint8_t resp[4096];
    ssize_t len = recv(fd, resp, sizeof(resp), 0);
    if (len < (ssize_t)NLMSG_LENGTH(GENL_HDRLEN)) return 0;
    struct nlmsghdr* nlh = (struct nlmsghdr*)resp;
    if (nlh->nlmsg_type == NLMSG_ERROR) return 0;

    struct nlattr* nla = (struct nlattr*)((uint8_t*)NLMSG_DATA(nlh) + GENL_HDRLEN);
    int rem = (int)nlh->nlmsg_len - NLMSG_LENGTH(GENL_HDRLEN);
    while (rem >= (int)NLA_HDRLEN && nla->nla_len >= NLA_HDRLEN && nla->nla_len <= rem) {
        if ((nla->nla_type & NLA_TYPE_MASK) == NL80211_ATTR_WIPHY &&
            nla->nla_len >= NLA_HDRLEN + sizeof(uint32_t)) {
            uint32_t wiphy = 0;
            memcpy(&wiphy, (uint8_t*)nla + NLA_HDRLEN, sizeof(wiphy));
            return wiphy;
        }
        int step = NLA_ALIGN(nla->nla_len);
        nla = (struct nlattr*)((uint8_t*)nla + step);
        rem -= step;
    }
    return 0;
}

static bool read_factory_mac(const char* ifname, uint8_t out[6]) {
    uint8_t base[6] = { 0x02, 0x00, 0x63, 0x90, 0x00, 0x01 };
    bool got_base = false;

    FILE* fp = fopen("/mnt/vendor/persist/wlan/wlan_mac.bin", "re");
    if (fp) {
        char line[128];
        while (fgets(line, sizeof(line), fp)) {
            if (strncmp(line, "wlan0=", 6) == 0 && strlen(line + 6) >= 12) {
                unsigned int b[6];
                if (sscanf(line + 6, "%2x%2x%2x%2x%2x%2x",
                           &b[0], &b[1], &b[2], &b[3], &b[4], &b[5]) == 6) {
                    for (int i = 0; i < 6; i++) base[i] = (uint8_t)b[i];
                    got_base = true;
                    break;
                }
            }
        }
        fclose(fp);
    }

    if (!got_base) {
        int s = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
        if (s >= 0) {
            struct ifreq ifr;
            memset(&ifr, 0, sizeof(ifr));
            snprintf(ifr.ifr_name, sizeof(ifr.ifr_name), "%s", "wlan0");
            if (ioctl(s, SIOCGIFHWADDR, &ifr) == 0) {
                memcpy(base, ifr.ifr_hwaddr.sa_data, 6);
                got_base = true;
            }
            close(s);
        }
    }

    memcpy(out, base, 6);
    if (ifname && strcmp(ifname, "ap0") == 0) {
        /* 派生固定本地管理 MAC，与 wlan0 及 p2p0 互不冲突 */
        out[0] = (uint8_t)((out[0] | 0x02) ^ 0x08);
    } else if (ifname && strcmp(ifname, "p2p0") == 0) {
        uint8_t b0 = (uint8_t)((out[0] ^ 0x02) | 0x02);
        if (b0 == out[0]) b0 ^= 0x04;
        out[0] = b0;
    }
    return got_base;
}

static bool set_iface_up(const char* ifname, bool up) {
    int s = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (s < 0) return false;
    struct ifreq ifr;
    memset(&ifr, 0, sizeof(ifr));
    snprintf(ifr.ifr_name, sizeof(ifr.ifr_name), "%s", ifname);
    if (ioctl(s, SIOCGIFFLAGS, &ifr) < 0) {
        close(s);
        return false;
    }
    if (up) ifr.ifr_flags |= IFF_UP;
    else    ifr.ifr_flags &= (short)~IFF_UP;
    bool ok = (ioctl(s, SIOCSIFFLAGS, &ifr) == 0);
    close(s);
    return ok;
}

static bool set_iface_mac(const char* ifname, const uint8_t mac[6]) {
    int s = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (s < 0) return false;

    struct ifreq ifr;
    memset(&ifr, 0, sizeof(ifr));
    snprintf(ifr.ifr_name, sizeof(ifr.ifr_name), "%s", ifname);
    if (ioctl(s, SIOCGIFHWADDR, &ifr) == 0 &&
        memcmp(ifr.ifr_hwaddr.sa_data, mac, 6) == 0) {
        close(s);
        return true;
    }

    short orig_flags = 0;
    bool was_up = false;
    memset(&ifr, 0, sizeof(ifr));
    snprintf(ifr.ifr_name, sizeof(ifr.ifr_name), "%s", ifname);
    if (ioctl(s, SIOCGIFFLAGS, &ifr) == 0) {
        orig_flags = ifr.ifr_flags;
        was_up = (orig_flags & IFF_UP) != 0;
    }
    if (was_up) {
        ifr.ifr_flags = (short)(orig_flags & ~IFF_UP);
        (void)ioctl(s, SIOCSIFFLAGS, &ifr);
    }

    memset(&ifr, 0, sizeof(ifr));
    snprintf(ifr.ifr_name, sizeof(ifr.ifr_name), "%s", ifname);
    ifr.ifr_hwaddr.sa_family = ARPHRD_ETHER;
    memcpy(ifr.ifr_hwaddr.sa_data, mac, 6);
    int rc = ioctl(s, SIOCSIFHWADDR, &ifr);

    if (was_up) {
        memset(&ifr, 0, sizeof(ifr));
        snprintf(ifr.ifr_name, sizeof(ifr.ifr_name), "%s", ifname);
        ifr.ifr_flags = orig_flags;
        (void)ioctl(s, SIOCSIFFLAGS, &ifr);
    }
    close(s);
    if (rc != 0) {
        ALOGW("SIOCSIFHWADDR(%s) failed: %s", ifname, strerror(errno));
        return false;
    }
    return true;
}

/* 与 elish618_adb.sh 保持一致：关闭 QCA6390 ath11k 损坏的硬件 TX checksum offload */
static void disable_tx_csum_offload(const char* ifname) {
    int s = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (s < 0) return;
    struct ifreq ifr;
    struct ethtool_value ev;
    memset(&ifr, 0, sizeof(ifr));
    snprintf(ifr.ifr_name, sizeof(ifr.ifr_name), "%s", ifname);
    ev.cmd = ETHTOOL_STXCSUM;
    ev.data = 0;
    ifr.ifr_data = (char*)&ev;
    (void)ioctl(s, SIOCETHTOOL, &ifr);
    close(s);
}

static bool nl_set_country_code(const uint8_t cc[2]) {
    if (!isupper((unsigned char)cc[0]) || !isupper((unsigned char)cc[1])) {
        ALOGW("rejecting invalid country code: 0x%02x 0x%02x", cc[0], cc[1]);
        return false;
    }
    int fd = nl_open_genl();
    if (fd < 0) return false;
    int nl80211_id = nl_get_family_id(fd, "nl80211");
    if (nl80211_id < 0) {
        close(fd);
        return false;
    }

    char alpha2[3] = { (char)cc[0], (char)cc[1], '\0' };
    struct nl_msg_buf req;
    memset(&req, 0, sizeof(req));
    req.nlh.nlmsg_len  = NLMSG_LENGTH(GENL_HDRLEN);
    req.nlh.nlmsg_type = (uint16_t)nl80211_id;
    req.genl.cmd       = NL80211_CMD_REQ_SET_REG;
    req.genl.version   = 1;
    nla_put_str(&req, NL80211_ATTR_REG_ALPHA2, alpha2);

    int rc = nl_send_and_ack(fd, &req);
    close(fd);

    /* QCA6390 为 self-managed regulatory 设备，重复下发相同国家码时内核可能返回 -EALREADY */
    if (rc != 0 && rc != -EALREADY) {
        ALOGW("NL80211_CMD_REQ_SET_REG(%s) rc=%d", alpha2, rc);
    } else {
        ALOGI("set regulatory country code -> %s (rc=%d)", alpha2, rc);
    }
    return true;
}

static bool nl_create_ap_iface(const char* ifname) {
    if (if_nametoindex(ifname) != 0) {
        (void)set_iface_up(ifname, false);
        disable_tx_csum_offload(ifname);
        return true;
    }

    int fd = nl_open_genl();
    if (fd < 0) return false;
    int nl80211_id = nl_get_family_id(fd, "nl80211");
    if (nl80211_id < 0) {
        close(fd);
        return false;
    }

    uint32_t wiphy = get_wlan0_wiphy(fd, nl80211_id);
    uint8_t mac[6];
    read_factory_mac(ifname, mac);

    struct nl_msg_buf req;
    memset(&req, 0, sizeof(req));
    req.nlh.nlmsg_len  = NLMSG_LENGTH(GENL_HDRLEN);
    req.nlh.nlmsg_type = (uint16_t)nl80211_id;
    req.genl.cmd       = NL80211_CMD_NEW_INTERFACE;
    req.genl.version   = 1;
    nla_put_u32(&req, NL80211_ATTR_WIPHY, wiphy);
    nla_put_str(&req, NL80211_ATTR_IFNAME, ifname);
    nla_put_u32(&req, NL80211_ATTR_IFTYPE, NL80211_IFTYPE_AP);
    nla_put(&req, NL80211_ATTR_MAC, mac, 6);

    int rc = nl_send_and_ack(fd, &req);
    close(fd);
    if (rc != 0) {
        ALOGE("NL80211_CMD_NEW_INTERFACE(%s, AP) failed: %d", ifname, rc);
        return false;
    }

    disable_tx_csum_offload(ifname);
    ALOGI("created independent AP iface %s on wiphy%u (mac=%02x:%02x:%02x:%02x:%02x:%02x)",
          ifname, wiphy, mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    return true;
}

static void nl_delete_iface(const char* ifname) {
    unsigned int ifidx = if_nametoindex(ifname);
    if (ifidx == 0) return;

    (void)set_iface_up(ifname, false);

    int fd = nl_open_genl();
    if (fd < 0) return;
    int nl80211_id = nl_get_family_id(fd, "nl80211");
    if (nl80211_id < 0) {
        close(fd);
        return;
    }

    struct nl_msg_buf req;
    memset(&req, 0, sizeof(req));
    req.nlh.nlmsg_len  = NLMSG_LENGTH(GENL_HDRLEN);
    req.nlh.nlmsg_type = (uint16_t)nl80211_id;
    req.genl.cmd       = NL80211_CMD_DEL_INTERFACE;
    req.genl.version   = 1;
    nla_put_u32(&req, NL80211_ATTR_IFINDEX, ifidx);

    int rc = nl_send_and_ack(fd, &req);
    close(fd);
    ALOGI("deleted AP iface %s (ifindex=%u rc=%d)", ifname, ifidx, rc);
}

static void parse_freq_nla(const struct nlattr* freq_attr,
                           struct usable_chan* chans, int* count) {
    if (*count >= MAX_USABLE_CHANS) return;

    uint32_t freq = 0;
    bool disabled = false;
    bool no_ir = false;
    bool radar = false;

    const struct nlattr* sub = (const struct nlattr*)((const uint8_t*)freq_attr + NLA_HDRLEN);
    int rem = (int)freq_attr->nla_len - NLA_HDRLEN;
    while (rem >= (int)NLA_HDRLEN && sub->nla_len >= NLA_HDRLEN && sub->nla_len <= rem) {
        uint16_t t = sub->nla_type & NLA_TYPE_MASK;
        if (t == NL80211_FREQUENCY_ATTR_FREQ && sub->nla_len >= NLA_HDRLEN + sizeof(uint32_t)) {
            memcpy(&freq, (const uint8_t*)sub + NLA_HDRLEN, sizeof(freq));
        } else if (t == NL80211_FREQUENCY_ATTR_DISABLED) {
            disabled = true;
        } else if (t == NL80211_FREQUENCY_ATTR_NO_IR) {
            no_ir = true;
        } else if (t == NL80211_FREQUENCY_ATTR_RADAR) {
            radar = true;
        }
        int step = NLA_ALIGN(sub->nla_len);
        sub = (const struct nlattr*)((const uint8_t*)sub + step);
        rem -= step;
    }

    if (disabled || freq == 0) return;

    /* 避免 split wiphy dump 重复上报同一信道 */
    for (int i = 0; i < *count; i++) {
        if (chans[i].freq_mhz == (int32_t)freq) return;
    }

    struct usable_chan c;
    c.freq_mhz = (int32_t)freq;
    c.is_dfs = radar;
    c.width = (freq >= 5000) ? HAL_WIDTH_80 : HAL_WIDTH_20;
    /* DFS 或 NO_IR 信道仅限 STA 使用，避免 SoftAP 选到需雷达探测的信道而启动失败 */
    if (no_ir || radar) {
        c.iface_mode_mask = HAL_IFACE_MODE_STA;
    } else {
        c.iface_mode_mask = HAL_IFACE_MODE_STA | HAL_IFACE_MODE_SOFTAP |
                            HAL_IFACE_MODE_P2P_CLIENT | HAL_IFACE_MODE_P2P_GO;
    }
    chans[(*count)++] = c;
}

static int nl_query_usable_channels(struct usable_chan* chans) {
    int count = 0;
    int fd = nl_open_genl();
    if (fd < 0) return 0;
    int nl80211_id = nl_get_family_id(fd, "nl80211");
    if (nl80211_id < 0) {
        close(fd);
        return 0;
    }

    uint32_t wiphy = get_wlan0_wiphy(fd, nl80211_id);
    struct nl_msg_buf req;
    memset(&req, 0, sizeof(req));
    req.nlh.nlmsg_len   = NLMSG_LENGTH(GENL_HDRLEN);
    req.nlh.nlmsg_type  = (uint16_t)nl80211_id;
    req.nlh.nlmsg_flags = NLM_F_REQUEST | NLM_F_DUMP;
    req.nlh.nlmsg_seq   = g_nl_seq++;
    req.genl.cmd        = NL80211_CMD_GET_WIPHY;
    req.genl.version    = 1;
    nla_put_u32(&req, NL80211_ATTR_WIPHY, wiphy);
    nla_put(&req, NL80211_ATTR_SPLIT_WIPHY_DUMP, NULL, 0);

    if (send(fd, &req, req.nlh.nlmsg_len, 0) < 0) {
        close(fd);
        return 0;
    }

    uint8_t* resp = (uint8_t*)malloc(32768);
    if (!resp) {
        close(fd);
        return 0;
    }

    bool done = false;
    while (!done) {
        ssize_t n = recv(fd, resp, 32768, 0);
        if (n <= 0) break;
        struct nlmsghdr* nlh = (struct nlmsghdr*)resp;
        for (; NLMSG_OK(nlh, (unsigned int)n); nlh = NLMSG_NEXT(nlh, n)) {
            if (nlh->nlmsg_type == NLMSG_DONE || nlh->nlmsg_type == NLMSG_ERROR) {
                done = true;
                break;
            }
            const struct nlattr* nla = (const struct nlattr*)((const uint8_t*)NLMSG_DATA(nlh) + GENL_HDRLEN);
            int rem = (int)nlh->nlmsg_len - NLMSG_LENGTH(GENL_HDRLEN);
            while (rem >= (int)NLA_HDRLEN && nla->nla_len >= NLA_HDRLEN && nla->nla_len <= rem) {
                if ((nla->nla_type & NLA_TYPE_MASK) == NL80211_ATTR_WIPHY_BANDS) {
                    const struct nlattr* band = (const struct nlattr*)((const uint8_t*)nla + NLA_HDRLEN);
                    int brem = (int)nla->nla_len - NLA_HDRLEN;
                    while (brem >= (int)NLA_HDRLEN && band->nla_len >= NLA_HDRLEN && band->nla_len <= brem) {
                        const struct nlattr* battr = (const struct nlattr*)((const uint8_t*)band + NLA_HDRLEN);
                        int batrem = (int)band->nla_len - NLA_HDRLEN;
                        while (batrem >= (int)NLA_HDRLEN && battr->nla_len >= NLA_HDRLEN && battr->nla_len <= batrem) {
                            if ((battr->nla_type & NLA_TYPE_MASK) == NL80211_BAND_ATTR_FREQS) {
                                const struct nlattr* freq = (const struct nlattr*)((const uint8_t*)battr + NLA_HDRLEN);
                                int frem = (int)battr->nla_len - NLA_HDRLEN;
                                while (frem >= (int)NLA_HDRLEN && freq->nla_len >= NLA_HDRLEN && freq->nla_len <= frem) {
                                    parse_freq_nla(freq, chans, &count);
                                    int fstep = NLA_ALIGN(freq->nla_len);
                                    freq = (const struct nlattr*)((const uint8_t*)freq + fstep);
                                    frem -= fstep;
                                }
                            }
                            int bastep = NLA_ALIGN(battr->nla_len);
                            battr = (const struct nlattr*)((const uint8_t*)battr + bastep);
                            batrem -= bastep;
                        }
                        int bstep = NLA_ALIGN(band->nla_len);
                        band = (const struct nlattr*)((const uint8_t*)band + bstep);
                        brem -= bstep;
                    }
                }
                int step = NLA_ALIGN(nla->nla_len);
                nla = (const struct nlattr*)((const uint8_t*)nla + step);
                rem -= step;
            }
        }
    }

    free(resp);
    close(fd);
    return count;
}

/* ============================================================
 * Oneway 回调通知辅助
 * ============================================================ */

static void notify_wifi_event(uint32_t tx_code) {
    AIBinder* cb = NULL;
    pthread_mutex_lock(&g_lock);
    if (g_wifi_cb) {
        cb = g_wifi_cb;
        AIBinder_incStrong(cb);
    }
    pthread_mutex_unlock(&g_lock);
    if (!cb) return;

    AParcel* in = NULL;
    AParcel* out = NULL;
    if (AIBinder_prepareTransaction(cb, &in) == STATUS_OK) {
        (void)AIBinder_transact(cb, tx_code, &in, &out, FLAG_ONEWAY);
        if (out) AParcel_delete(out);
    }
    AIBinder_decStrong(cb);
}

static void notify_chip_reconfigured(int32_t mode_id) {
    AIBinder* cb = NULL;
    pthread_mutex_lock(&g_lock);
    if (g_chip_cb) {
        cb = g_chip_cb;
        AIBinder_incStrong(cb);
    }
    pthread_mutex_unlock(&g_lock);
    if (!cb) return;

    AParcel* in = NULL;
    AParcel* out = NULL;
    if (AIBinder_prepareTransaction(cb, &in) == STATUS_OK) {
        (void)AParcel_writeInt32(in, mode_id);
        (void)AIBinder_transact(cb, CHIPCB_TX_ON_CHIP_RECONFIGURED, &in, &out, FLAG_ONEWAY);
        if (out) AParcel_delete(out);
    }
    AIBinder_decStrong(cb);
}

static void notify_chip_iface_change(uint32_t tx_code, int32_t iface_type, const char* name) {
    AIBinder* cb = NULL;
    pthread_mutex_lock(&g_lock);
    if (g_chip_cb) {
        cb = g_chip_cb;
        AIBinder_incStrong(cb);
    }
    pthread_mutex_unlock(&g_lock);
    if (!cb) return;

    AParcel* in = NULL;
    AParcel* out = NULL;
    if (AIBinder_prepareTransaction(cb, &in) == STATUS_OK) {
        (void)AParcel_writeInt32(in, iface_type);
        (void)AParcel_writeString(in, name, (int32_t)strlen(name));
        (void)AIBinder_transact(cb, tx_code, &in, &out, FLAG_ONEWAY);
        if (out) AParcel_delete(out);
    }
    AIBinder_decStrong(cb);
}

/* ============================================================
 * IWifiP2pIface
 * ============================================================ */

static binder_status_t p2p_on_transact(AIBinder* binder, transaction_code_t code,
                                       const AParcel* in, AParcel* out) {
    (void)binder;
    (void)in;
    if (code == TX_GET_INTERFACE_VERSION || code == TX_GET_INTERFACE_HASH) {
        return write_version_or_hash(code, out);
    }
    if (code == P2P_TX_GET_NAME) {
        binder_status_t st = write_ok(out);
        if (st != STATUS_OK) return st;
        return AParcel_writeString(out, "p2p0", 4);
    }
    return write_service_error(out, WIFI_STATUS_ERROR_NOT_SUPPORTED, "unsupported p2p tx");
}

/* ============================================================
 * IWifiApIface
 * ============================================================ */

static binder_status_t ap_on_transact(AIBinder* binder, transaction_code_t code,
                                      const AParcel* in, AParcel* out) {
    (void)binder;
    if (code == TX_GET_INTERFACE_VERSION || code == TX_GET_INTERFACE_HASH) {
        return write_version_or_hash(code, out);
    }

    switch (code) {
    case AP_TX_GET_NAME: {
        binder_status_t st = write_ok(out);
        if (st != STATUS_OK) return st;
        return AParcel_writeString(out, "ap0", 3);
    }
    case AP_TX_GET_BRIDGED_INSTANCES: {
        binder_status_t st = write_ok(out);
        if (st != STATUS_OK) return st;
        return AParcel_writeInt32(out, 0);
    }
    case AP_TX_GET_FACTORY_MAC_ADDRESS: {
        uint8_t mac[6];
        read_factory_mac("ap0", mac);
        binder_status_t st = write_ok(out);
        if (st != STATUS_OK) return st;
        return AParcel_writeByteArray(out, (const int8_t*)mac, 6);
    }
    case AP_TX_SET_COUNTRY_CODE: {
        uint8_t cc[2] = { 0, 0 };
        if (!read_fixed_bytes(in, cc, 2)) {
            return write_service_error(out, WIFI_STATUS_ERROR_INVALID_ARGS, "invalid country code");
        }
        if (!nl_set_country_code(cc)) {
            return write_service_error(out, WIFI_STATUS_ERROR_INVALID_ARGS, "bad country code");
        }
        return write_ok(out);
    }
    case AP_TX_RESET_TO_FACTORY_MAC: {
        uint8_t mac[6];
        read_factory_mac("ap0", mac);
        (void)set_iface_mac("ap0", mac);
        return write_ok(out);
    }
    case AP_TX_SET_MAC_ADDRESS: {
        uint8_t mac[6];
        if (!read_fixed_bytes(in, mac, 6)) {
            return write_service_error(out, WIFI_STATUS_ERROR_INVALID_ARGS, "invalid mac");
        }
        if (!set_iface_mac("ap0", mac)) {
            return write_service_error(out, WIFI_STATUS_ERROR_UNKNOWN, "set_iface_mac failed");
        }
        return write_ok(out);
    }
    default:
        return write_service_error(out, WIFI_STATUS_ERROR_NOT_SUPPORTED, "unsupported ap tx");
    }
}

/* ============================================================
 * IWifiStaIface
 * ============================================================ */

static binder_status_t sta_on_transact(AIBinder* binder, transaction_code_t code,
                                       const AParcel* in, AParcel* out) {
    (void)binder;
    if (code == TX_GET_INTERFACE_VERSION || code == TX_GET_INTERFACE_HASH) {
        return write_version_or_hash(code, out);
    }

    switch (code) {
    case STA_TX_GET_NAME: {
        binder_status_t st = write_ok(out);
        if (st != STATUS_OK) return st;
        return AParcel_writeString(out, "wlan0", 5);
    }
    case STA_TX_GET_FEATURE_SET: {
        binder_status_t st = write_ok(out);
        if (st != STATUS_OK) return st;
        return AParcel_writeInt32(out, 0);
    }
    case STA_TX_GET_FACTORY_MAC_ADDRESS: {
        uint8_t mac[6];
        read_factory_mac("wlan0", mac);
        binder_status_t st = write_ok(out);
        if (st != STATUS_OK) return st;
        return AParcel_writeByteArray(out, (const int8_t*)mac, 6);
    }
    case STA_TX_SET_MAC_ADDRESS: {
        uint8_t mac[6];
        if (!read_fixed_bytes(in, mac, 6)) {
            return write_service_error(out, WIFI_STATUS_ERROR_INVALID_ARGS, "invalid mac");
        }
        if (!set_iface_mac("wlan0", mac)) {
            return write_service_error(out, WIFI_STATUS_ERROR_UNKNOWN, "set_iface_mac failed");
        }
        return write_ok(out);
    }
    case STA_TX_REGISTER_EVENT_CALLBACK:
    case STA_TX_ENABLE_LINK_LAYER_STATS:
    case STA_TX_ENABLE_ND_OFFLOAD:
    case STA_TX_SET_SCAN_MODE:
    case STA_TX_SET_DTIM_MULTIPLIER:
        return write_ok(out);
    case STA_TX_GET_APF_CAPABILITIES:
    case STA_TX_GET_BG_SCAN_CAPABILITIES:
    case STA_TX_GET_ROAMING_CAPABILITIES:
    case STA_TX_CONFIGURE_ROAMING:
    case STA_TX_SET_ROAMING_STATE:
    default:
        return write_service_error(out, WIFI_STATUS_ERROR_NOT_SUPPORTED, "unsupported sta tx");
    }
}

/* ============================================================
 * IWifiChip
 * ============================================================ */

static binder_status_t write_available_modes(AParcel* out) {
    binder_status_t st = write_ok(out);
    if (st != STATUS_OK) return st;

    /* ChipMode[] 数组长度 = 1 */
    (void)AParcel_writeInt32(out, 1);
    /* 非空标记 */
    (void)AParcel_writeInt32(out, 1);
    int32_t mode_pos = parcelable_begin(out);
    (void)AParcel_writeInt32(out, 0); /* id = 0 */

    /* availableCombinations: ChipConcurrencyCombination[] 长度 = 1 */
    (void)AParcel_writeInt32(out, 1);
    (void)AParcel_writeInt32(out, 1);
    int32_t comb_pos = parcelable_begin(out);

    /* limits: ChipConcurrencyCombinationLimit[] 长度 = 3 (STA:1, AP:1, P2P:1) */
    const int32_t types[3] = { CONCURRENCY_STA, CONCURRENCY_AP, CONCURRENCY_P2P };
    (void)AParcel_writeInt32(out, 3);
    for (int i = 0; i < 3; i++) {
        (void)AParcel_writeInt32(out, 1);
        int32_t lim_pos = parcelable_begin(out);
        (void)AParcel_writeInt32Array(out, &types[i], 1);
        (void)AParcel_writeInt32(out, 1); /* maxIfaces = 1 */
        parcelable_end(out, lim_pos);
    }

    parcelable_end(out, comb_pos);
    parcelable_end(out, mode_pos);
    return STATUS_OK;
}

static binder_status_t write_radio_combinations(AParcel* out) {
    binder_status_t st = write_ok(out);
    if (st != STATUS_OK) return st;

    /* WifiRadioCombination[] 长度 = 1，含 2.4GHz 2x2 + 5GHz 2x2 双并发组合 */
    (void)AParcel_writeInt32(out, 1);
    (void)AParcel_writeInt32(out, 1);
    int32_t rc_pos = parcelable_begin(out);

    const int32_t bands[2] = { HAL_BAND_24GHZ, HAL_BAND_5GHZ };
    (void)AParcel_writeInt32(out, 2);
    for (int i = 0; i < 2; i++) {
        (void)AParcel_writeInt32(out, 1);
        int32_t cfg_pos = parcelable_begin(out);
        (void)AParcel_writeInt32(out, bands[i]);
        (void)AParcel_writeInt32(out, 2); /* WIFI_ANTENNA_MODE_2X2 */
        parcelable_end(out, cfg_pos);
    }

    parcelable_end(out, rc_pos);
    return STATUS_OK;
}

static binder_status_t write_usable_channels(const AParcel* in, AParcel* out) {
    int32_t band = 0, iface_mode_mask = 0, filter_mask = 0;
    (void)AParcel_readInt32(in, &band);
    (void)AParcel_readInt32(in, &iface_mode_mask);
    (void)AParcel_readInt32(in, &filter_mask);
    (void)filter_mask;

    struct usable_chan all[MAX_USABLE_CHANS];
    int total = nl_query_usable_channels(all);

    struct usable_chan filtered[MAX_USABLE_CHANS];
    int fcnt = 0;
    for (int i = 0; i < total; i++) {
        bool is_2g = (all[i].freq_mhz >= 2400 && all[i].freq_mhz <= 2500);
        bool is_5g = (all[i].freq_mhz >= 5000 && all[i].freq_mhz <= 5900);
        bool band_ok = false;
        if (band == HAL_BAND_UNSPECIFIED) {
            band_ok = true;
        } else {
            if ((band & HAL_BAND_24GHZ) && is_2g) band_ok = true;
            if ((band & HAL_BAND_5GHZ) && is_5g && !all[i].is_dfs) band_ok = true;
            if ((band & HAL_BAND_5GHZ_DFS) && is_5g && all[i].is_dfs) band_ok = true;
        }
        if (!band_ok) continue;
        int32_t mode = all[i].iface_mode_mask;
        if (iface_mode_mask != 0) {
            mode &= iface_mode_mask;
            if (mode == 0) continue;
        }
        filtered[fcnt] = all[i];
        filtered[fcnt].iface_mode_mask = mode;
        fcnt++;
    }

    binder_status_t st = write_ok(out);
    if (st != STATUS_OK) return st;

    (void)AParcel_writeInt32(out, fcnt);
    for (int i = 0; i < fcnt; i++) {
        (void)AParcel_writeInt32(out, 1);
        int32_t pos = parcelable_begin(out);
        (void)AParcel_writeInt32(out, filtered[i].freq_mhz);
        (void)AParcel_writeInt32(out, filtered[i].width);
        (void)AParcel_writeInt32(out, filtered[i].iface_mode_mask);
        parcelable_end(out, pos);
    }
    return STATUS_OK;
}

static binder_status_t chip_create_ap_common(AParcel* out) {
    pthread_mutex_lock(&g_lock);
    bool ok = nl_create_ap_iface("ap0");
    if (ok) g_ap_active = true;
    AIBinder* ap = g_ap_binder;
    pthread_mutex_unlock(&g_lock);

    if (!ok) {
        return write_service_error(out, WIFI_STATUS_ERROR_UNKNOWN, "failed to create ap0");
    }
    notify_chip_iface_change(CHIPCB_TX_ON_IFACE_ADDED, IFACE_TYPE_AP, "ap0");

    binder_status_t st = write_ok(out);
    if (st != STATUS_OK) return st;
    return AParcel_writeStrongBinder(out, ap);
}

static binder_status_t chip_on_transact(AIBinder* binder, transaction_code_t code,
                                        const AParcel* in, AParcel* out) {
    (void)binder;
    if (code == TX_GET_INTERFACE_VERSION || code == TX_GET_INTERFACE_HASH) {
        return write_version_or_hash(code, out);
    }

    switch (code) {
    case CHIP_TX_GET_ID: {
        binder_status_t st = write_ok(out);
        if (st != STATUS_OK) return st;
        return AParcel_writeInt32(out, 0);
    }
    case CHIP_TX_GET_MODE: {
        pthread_mutex_lock(&g_lock);
        bool cfg = g_chip_cfg;
        int32_t mode = g_chip_mode;
        pthread_mutex_unlock(&g_lock);
        if (!cfg) {
            return write_service_error(out, WIFI_STATUS_ERROR_NOT_AVAILABLE, "chip not configured");
        }
        binder_status_t st = write_ok(out);
        if (st != STATUS_OK) return st;
        return AParcel_writeInt32(out, mode);
    }
    case CHIP_TX_GET_AVAILABLE_MODES:
        return write_available_modes(out);
    case CHIP_TX_CONFIGURE_CHIP: {
        int32_t mode_id = 0;
        if (AParcel_readInt32(in, &mode_id) != STATUS_OK || mode_id != 0) {
            return write_service_error(out, WIFI_STATUS_ERROR_INVALID_ARGS, "invalid mode");
        }
        pthread_mutex_lock(&g_lock);
        g_chip_cfg = true;
        g_chip_mode = mode_id;
        pthread_mutex_unlock(&g_lock);
        notify_chip_reconfigured(mode_id);
        return write_ok(out);
    }
    case CHIP_TX_GET_FEATURE_SET: {
        binder_status_t st = write_ok(out);
        if (st != STATUS_OK) return st;
        return AParcel_writeInt32(out, 0);
    }
    case CHIP_TX_REGISTER_EVENT_CALLBACK: {
        AIBinder* cb = NULL;
        if (AParcel_readStrongBinder(in, &cb) != STATUS_OK) {
            return write_service_error(out, WIFI_STATUS_ERROR_INVALID_ARGS, "bad cb");
        }
        if (cb) {
            AIBinder_associateClass(cb, g_chip_cb_cls);
        }
        pthread_mutex_lock(&g_lock);
        if (g_chip_cb) AIBinder_decStrong(g_chip_cb);
        g_chip_cb = cb;
        pthread_mutex_unlock(&g_lock);
        return write_ok(out);
    }
    case CHIP_TX_CREATE_STA_IFACE: {
        pthread_mutex_lock(&g_lock);
        g_sta_active = true;
        AIBinder* sta = g_sta_binder;
        pthread_mutex_unlock(&g_lock);
        notify_chip_iface_change(CHIPCB_TX_ON_IFACE_ADDED, IFACE_TYPE_STA, "wlan0");
        binder_status_t st = write_ok(out);
        if (st != STATUS_OK) return st;
        return AParcel_writeStrongBinder(out, sta);
    }
    case CHIP_TX_GET_STA_IFACE_NAMES: {
        pthread_mutex_lock(&g_lock);
        bool active = g_sta_active;
        pthread_mutex_unlock(&g_lock);
        binder_status_t st = write_ok(out);
        if (st != STATUS_OK) return st;
        if (!active) return AParcel_writeInt32(out, 0);
        (void)AParcel_writeInt32(out, 1);
        return AParcel_writeString(out, "wlan0", 5);
    }
    case CHIP_TX_GET_STA_IFACE: {
        char name[32];
        if (!read_string_buf(in, name, sizeof(name))) {
            return write_service_error(out, WIFI_STATUS_ERROR_INVALID_ARGS, "bad name");
        }
        pthread_mutex_lock(&g_lock);
        bool ok = g_sta_active && strcmp(name, "wlan0") == 0;
        AIBinder* sta = g_sta_binder;
        pthread_mutex_unlock(&g_lock);
        if (!ok) return write_service_error(out, WIFI_STATUS_ERROR_INVALID_ARGS, "no sta iface");
        binder_status_t st = write_ok(out);
        if (st != STATUS_OK) return st;
        return AParcel_writeStrongBinder(out, sta);
    }
    case CHIP_TX_REMOVE_STA_IFACE: {
        char name[32];
        (void)read_string_buf(in, name, sizeof(name));
        /* 仅逻辑注销，绝不从内核删除原生 wlan0 网络设备 */
        pthread_mutex_lock(&g_lock);
        g_sta_active = false;
        pthread_mutex_unlock(&g_lock);
        notify_chip_iface_change(CHIPCB_TX_ON_IFACE_REMOVED, IFACE_TYPE_STA, "wlan0");
        return write_ok(out);
    }
    case CHIP_TX_CREATE_AP_IFACE:
    case CHIP_TX_CREATE_AP_OR_BRIDGED_AP:
    case CHIP_TX_CREATE_AP_OR_BRIDGED_AP_PARAMS:
        return chip_create_ap_common(out);
    case CHIP_TX_GET_AP_IFACE_NAMES: {
        pthread_mutex_lock(&g_lock);
        bool active = g_ap_active;
        pthread_mutex_unlock(&g_lock);
        binder_status_t st = write_ok(out);
        if (st != STATUS_OK) return st;
        if (!active) return AParcel_writeInt32(out, 0);
        (void)AParcel_writeInt32(out, 1);
        return AParcel_writeString(out, "ap0", 3);
    }
    case CHIP_TX_GET_AP_IFACE: {
        char name[32];
        if (!read_string_buf(in, name, sizeof(name))) {
            return write_service_error(out, WIFI_STATUS_ERROR_INVALID_ARGS, "bad name");
        }
        pthread_mutex_lock(&g_lock);
        bool ok = g_ap_active && strcmp(name, "ap0") == 0;
        AIBinder* ap = g_ap_binder;
        pthread_mutex_unlock(&g_lock);
        if (!ok) return write_service_error(out, WIFI_STATUS_ERROR_INVALID_ARGS, "no ap iface");
        binder_status_t st = write_ok(out);
        if (st != STATUS_OK) return st;
        return AParcel_writeStrongBinder(out, ap);
    }
    case CHIP_TX_REMOVE_AP_IFACE: {
        char name[32];
        (void)read_string_buf(in, name, sizeof(name));
        pthread_mutex_lock(&g_lock);
        g_ap_active = false;
        nl_delete_iface("ap0");
        pthread_mutex_unlock(&g_lock);
        notify_chip_iface_change(CHIPCB_TX_ON_IFACE_REMOVED, IFACE_TYPE_AP, "ap0");
        return write_ok(out);
    }
    case CHIP_TX_CREATE_P2P_IFACE: {
        pthread_mutex_lock(&g_lock);
        g_p2p_active = true;
        AIBinder* p2p = g_p2p_binder;
        pthread_mutex_unlock(&g_lock);
        notify_chip_iface_change(CHIPCB_TX_ON_IFACE_ADDED, IFACE_TYPE_P2P, "p2p0");
        binder_status_t st = write_ok(out);
        if (st != STATUS_OK) return st;
        return AParcel_writeStrongBinder(out, p2p);
    }
    case CHIP_TX_GET_P2P_IFACE_NAMES: {
        pthread_mutex_lock(&g_lock);
        bool active = g_p2p_active;
        pthread_mutex_unlock(&g_lock);
        binder_status_t st = write_ok(out);
        if (st != STATUS_OK) return st;
        if (!active) return AParcel_writeInt32(out, 0);
        (void)AParcel_writeInt32(out, 1);
        return AParcel_writeString(out, "p2p0", 4);
    }
    case CHIP_TX_GET_P2P_IFACE: {
        char name[32];
        if (!read_string_buf(in, name, sizeof(name))) {
            return write_service_error(out, WIFI_STATUS_ERROR_INVALID_ARGS, "bad name");
        }
        pthread_mutex_lock(&g_lock);
        bool ok = g_p2p_active && strcmp(name, "p2p0") == 0;
        AIBinder* p2p = g_p2p_binder;
        pthread_mutex_unlock(&g_lock);
        if (!ok) return write_service_error(out, WIFI_STATUS_ERROR_INVALID_ARGS, "no p2p iface");
        binder_status_t st = write_ok(out);
        if (st != STATUS_OK) return st;
        return AParcel_writeStrongBinder(out, p2p);
    }
    case CHIP_TX_REMOVE_P2P_IFACE: {
        char name[32];
        (void)read_string_buf(in, name, sizeof(name));
        pthread_mutex_lock(&g_lock);
        g_p2p_active = false;
        pthread_mutex_unlock(&g_lock);
        notify_chip_iface_change(CHIPCB_TX_ON_IFACE_REMOVED, IFACE_TYPE_P2P, "p2p0");
        return write_ok(out);
    }
    case CHIP_TX_GET_NAN_IFACE_NAMES: {
        binder_status_t st = write_ok(out);
        if (st != STATUS_OK) return st;
        return AParcel_writeInt32(out, 0);
    }
    case CHIP_TX_SET_COUNTRY_CODE: {
        uint8_t cc[2] = { 0, 0 };
        if (!read_fixed_bytes(in, cc, 2) || !nl_set_country_code(cc)) {
            return write_service_error(out, WIFI_STATUS_ERROR_INVALID_ARGS, "bad country code");
        }
        return write_ok(out);
    }
    case CHIP_TX_GET_USABLE_CHANNELS:
        return write_usable_channels(in, out);
    case CHIP_TX_GET_SUPPORTED_RADIO_COMBINATIONS:
        return write_radio_combinations(out);
    case CHIP_TX_GET_WIFI_CHIP_CAPABILITIES: {
        binder_status_t st = write_ok(out);
        if (st != STATUS_OK) return st;
        (void)AParcel_writeInt32(out, 1); /* non-null */
        int32_t pos = parcelable_begin(out);
        (void)AParcel_writeInt32(out, 0);
        (void)AParcel_writeInt32(out, 0);
        (void)AParcel_writeInt32(out, 0);
        parcelable_end(out, pos);
        return STATUS_OK;
    }
    case CHIP_TX_REQUEST_CHIP_DEBUG_INFO: {
        const char* drv = "ath11k_pci (Linux 6.18.32-elish)";
        const char* fw  = "QCA6390 hw2.0";
        binder_status_t st = write_ok(out);
        if (st != STATUS_OK) return st;
        (void)AParcel_writeInt32(out, 1); /* non-null */
        int32_t pos = parcelable_begin(out);
        (void)AParcel_writeString(out, drv, (int32_t)strlen(drv));
        (void)AParcel_writeString(out, fw, (int32_t)strlen(fw));
        parcelable_end(out, pos);
        return STATUS_OK;
    }
    case CHIP_TX_GET_DEBUG_RING_BUFFERS_STATUS:
    case CHIP_TX_REQUEST_DRIVER_DEBUG_DUMP:
    case CHIP_TX_REQUEST_FIRMWARE_DEBUG_DUMP: {
        binder_status_t st = write_ok(out);
        if (st != STATUS_OK) return st;
        return AParcel_writeInt32(out, 0);
    }
    case CHIP_TX_ENABLE_DEBUG_ERROR_ALERTS:
    case CHIP_TX_FLUSH_RING_BUFFER_TO_FILE:
    case CHIP_TX_FORCE_DUMP_TO_DEBUG_RING_BUFFER:
    case CHIP_TX_STOP_LOGGING_TO_RING_BUFFER:
    case CHIP_TX_RESET_TX_POWER_SCENARIO:
    case CHIP_TX_SELECT_TX_POWER_SCENARIO:
    case CHIP_TX_SET_COEX_UNSAFE_CHANNELS:
    case CHIP_TX_SET_LATENCY_MODE:
    case CHIP_TX_SET_MULTI_STA_USE_CASE:
    case CHIP_TX_ENABLE_STA_CHANNEL_FOR_PEER:
    case CHIP_TX_SET_VOIP_MODE:
        return write_ok(out);
    default:
        return write_service_error(out, WIFI_STATUS_ERROR_NOT_SUPPORTED, "unsupported chip tx");
    }
}

/* ============================================================
 * IWifi 顶层服务
 * ============================================================ */

static binder_status_t wifi_on_transact(AIBinder* binder, transaction_code_t code,
                                        const AParcel* in, AParcel* out) {
    (void)binder;
    if (code == TX_GET_INTERFACE_VERSION || code == TX_GET_INTERFACE_HASH) {
        return write_version_or_hash(code, out);
    }

    switch (code) {
    case WIFI_TX_GET_CHIP: {
        int32_t chip_id = -1;
        if (AParcel_readInt32(in, &chip_id) != STATUS_OK || chip_id != 0) {
            return write_service_error(out, WIFI_STATUS_ERROR_INVALID_ARGS, "invalid chip id");
        }
        pthread_mutex_lock(&g_lock);
        bool started = g_started;
        AIBinder* chip = g_chip_binder;
        pthread_mutex_unlock(&g_lock);
        if (!started) {
            return write_service_error(out, WIFI_STATUS_ERROR_NOT_STARTED, "wifi not started");
        }
        binder_status_t st = write_ok(out);
        if (st != STATUS_OK) return st;
        return AParcel_writeStrongBinder(out, chip);
    }
    case WIFI_TX_GET_CHIP_IDS: {
        pthread_mutex_lock(&g_lock);
        bool started = g_started;
        pthread_mutex_unlock(&g_lock);
        if (!started) {
            return write_service_error(out, WIFI_STATUS_ERROR_NOT_STARTED, "wifi not started");
        }
        const int32_t ids[1] = { 0 };
        binder_status_t st = write_ok(out);
        if (st != STATUS_OK) return st;
        return AParcel_writeInt32Array(out, ids, 1);
    }
    case WIFI_TX_IS_STARTED: {
        pthread_mutex_lock(&g_lock);
        bool started = g_started;
        pthread_mutex_unlock(&g_lock);
        binder_status_t st = write_ok(out);
        if (st != STATUS_OK) return st;
        return AParcel_writeBool(out, started);
    }
    case WIFI_TX_REGISTER_EVENT_CALLBACK: {
        AIBinder* cb = NULL;
        if (AParcel_readStrongBinder(in, &cb) != STATUS_OK) {
            return write_service_error(out, WIFI_STATUS_ERROR_INVALID_ARGS, "bad cb");
        }
        if (cb) {
            AIBinder_associateClass(cb, g_wifi_cb_cls);
        }
        pthread_mutex_lock(&g_lock);
        if (g_wifi_cb) AIBinder_decStrong(g_wifi_cb);
        g_wifi_cb = cb;
        pthread_mutex_unlock(&g_lock);
        return write_ok(out);
    }
    case WIFI_TX_START: {
        pthread_mutex_lock(&g_lock);
        g_started = true;
        pthread_mutex_unlock(&g_lock);
        notify_wifi_event(WIFICB_TX_ON_START);
        ALOGI("IWifi::start() -> ath11k ready (chip0)");
        return write_ok(out);
    }
    case WIFI_TX_STOP: {
        pthread_mutex_lock(&g_lock);
        if (g_ap_active) {
            nl_delete_iface("ap0");
            g_ap_active = false;
        }
        g_sta_active = false;
        g_p2p_active = false;
        g_chip_cfg   = false;
        g_started    = false;
        pthread_mutex_unlock(&g_lock);
        notify_wifi_event(WIFICB_TX_ON_STOP);
        ALOGI("IWifi::stop()");
        return write_ok(out);
    }
    default:
        return write_service_error(out, WIFI_STATUS_ERROR_NOT_SUPPORTED, "unsupported wifi tx");
    }
}

static binder_status_t noop_transact(AIBinder* binder, transaction_code_t code,
                                     const AParcel* in, AParcel* out) {
    (void)binder; (void)code; (void)in; (void)out;
    return STATUS_UNKNOWN_TRANSACTION;
}

int main(void) {
    ALOGI("starting elish618 AIDL android.hardware.wifi.IWifi V1 mainline ath11k service");
    ABinderProcess_setThreadPoolMaxThreadCount(4);
    ABinderProcess_startThreadPool();

    g_wifi_cls    = AIBinder_Class_define(kWifiDesc,   noop_create, noop_destroy, wifi_on_transact);
    g_wifi_cb_cls = AIBinder_Class_define(kWifiCbDesc, noop_create, noop_destroy, noop_transact);
    g_chip_cls    = AIBinder_Class_define(kChipDesc,   noop_create, noop_destroy, chip_on_transact);
    g_chip_cb_cls = AIBinder_Class_define(kChipCbDesc, noop_create, noop_destroy, noop_transact);
    g_sta_cls     = AIBinder_Class_define(kStaDesc,    noop_create, noop_destroy, sta_on_transact);
    g_ap_cls      = AIBinder_Class_define(kApDesc,     noop_create, noop_destroy, ap_on_transact);
    g_p2p_cls     = AIBinder_Class_define(kP2pDesc,    noop_create, noop_destroy, p2p_on_transact);
    if (!g_wifi_cls || !g_wifi_cb_cls || !g_chip_cls || !g_chip_cb_cls ||
        !g_sta_cls || !g_ap_cls || !g_p2p_cls) {
        ALOGE("failed to define AIDL binder classes");
        return 1;
    }

    g_chip_binder = AIBinder_new(g_chip_cls, (void*)0x1);
    g_sta_binder  = AIBinder_new(g_sta_cls,  (void*)0x1);
    g_ap_binder   = AIBinder_new(g_ap_cls,   (void*)0x1);
    g_p2p_binder  = AIBinder_new(g_p2p_cls,  (void*)0x1);
    AIBinder* wifi_binder = AIBinder_new(g_wifi_cls, (void*)0x1);
    if (!g_chip_binder || !g_sta_binder || !g_ap_binder || !g_p2p_binder || !wifi_binder) {
        ALOGE("failed to allocate AIDL binders");
        return 1;
    }

    AIBinder_markVintfStability(g_chip_binder);
    AIBinder_markVintfStability(g_sta_binder);
    AIBinder_markVintfStability(g_ap_binder);
    AIBinder_markVintfStability(g_p2p_binder);
    AIBinder_markVintfStability(wifi_binder);

    binder_status_t st = AServiceManager_addService(wifi_binder, kWifiInst);
    if (st != STATUS_OK) {
        ALOGE("AServiceManager_addService(%s) failed: %d", kWifiInst, st);
        return 1;
    }

    ALOGI("registered %s successfully (STA=wlan0 AP=ap0 P2P=p2p0)", kWifiInst);
    ABinderProcess_joinThreadPool();
    return 0;
}
