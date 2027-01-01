/*
 * elish618_power.c — 小米平板 5 Pro (elish) Linux 6.18.32 原生 AIDL android.hardware.power.IPower/default (V1)
 *
 * 交易码与枚举已对照 AOSP hardware/interfaces/power/aidl (Mode.aidl / Boost.aidl) 及本机
 * /system/lib64/android.hardware.power-V7-ndk.so (BpPower::setMode/isModeSupported/setBoost/isBoostSupported) 核验。
 * 将 Android 17 的提频/场景请求直接映射到主线 6.18 uclamp，零 4.19 perf-hal 残留。
 */

#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <sched.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <time.h>
#include <unistd.h>

#include <android/binder_ibinder.h>
#include <android/binder_parcel.h>
#include <android/binder_status.h>
#include <android/log.h>

#define LOG_TAG "elish618_power"
#define ALOGI(...) __android_log_print(ANDROID_LOG_INFO,  LOG_TAG, __VA_ARGS__)
#define ALOGW(...) __android_log_print(ANDROID_LOG_WARN,  LOG_TAG, __VA_ARGS__)
#define ALOGE(...) __android_log_print(ANDROID_LOG_ERROR, LOG_TAG, __VA_ARGS__)

extern void AIBinder_markVintfStability(AIBinder* binder);
extern bool ABinderProcess_setThreadPoolMaxThreadCount(uint32_t numThreads);
extern void ABinderProcess_startThreadPool(void);
extern void ABinderProcess_joinThreadPool(void);
extern binder_status_t AServiceManager_addService(AIBinder* binder, const char* instance);

static const char* const kPowerDesc = "android.hardware.power.IPower";
static const char* const kPowerInst = "android.hardware.power.IPower/default";
static const int32_t kPowerVersion  = 1;
static const char* const kPowerHash = "d5bbe80a8c4df49931e8453f3138820e82dc525c";

/* AOSP AIDL 协议保留交易码（android/binder_ibinder.h FIRST_CALL_TRANSACTION / LAST_CALL_TRANSACTION） */
enum {
    TX_SET_MODE               = FIRST_CALL_TRANSACTION + 0,
    TX_IS_MODE_SUPPORTED      = FIRST_CALL_TRANSACTION + 1,
    TX_SET_BOOST              = FIRST_CALL_TRANSACTION + 2,
    TX_IS_BOOST_SUPPORTED     = FIRST_CALL_TRANSACTION + 3,
    TX_GET_INTERFACE_VERSION  = LAST_CALL_TRANSACTION - 0,
    TX_GET_INTERFACE_HASH     = LAST_CALL_TRANSACTION - 1,
};

/* AOSP hardware/interfaces/power/aidl/android/hardware/power/Mode.aidl */
enum PowerMode {
    MODE_DOUBLE_TAP_TO_WAKE        = 0,
    MODE_LOW_POWER                 = 1,
    MODE_SUSTAINED_PERFORMANCE     = 2,
    MODE_FIXED_PERFORMANCE         = 3,
    MODE_VR                        = 4,
    MODE_LAUNCH                    = 5,
    MODE_EXPENSIVE_RENDERING       = 6,
    MODE_INTERACTIVE               = 7,
    MODE_DEVICE_IDLE               = 8,
    MODE_DISPLAY_INACTIVE          = 9,
    MODE_AUDIO_STREAMING_LOW_LAT   = 10,
    MODE_CAMERA_STREAMING_SECURE   = 11,
    MODE_CAMERA_STREAMING_LOW      = 12,
    MODE_CAMERA_STREAMING_MID      = 13,
    MODE_CAMERA_STREAMING_HIGH     = 14,
    MODE_GAME                      = 15,
    MODE_GAME_LOADING              = 16,
};

/* AOSP hardware/interfaces/power/aidl/android/hardware/power/Boost.aidl */
enum PowerBoost {
    BOOST_INTERACTION             = 0,
    BOOST_DISPLAY_UPDATE_IMMINENT = 1,
    BOOST_ML_ACC                  = 2,
    BOOST_AUDIO_LAUNCH            = 3,
    BOOST_CAMERA_LAUNCH           = 4,
    BOOST_CAMERA_SHOT             = 5,
};

#define NS_PER_MS                    1000000LL
#define NS_PER_SEC                   1000000000LL
#define AIDL_STATUS_OK               0
#define POWER_BINDER_THREADS         4

/*
 * SM8250 主线 CONFIG_UCLAMP_BUCKETS_COUNT=5（桶宽 204，A55 小核算力 284）：
 * - top-app / foreground_window 亮屏基线 45（第 2 桶 408 > 284），突发 82（第 4 桶 816 -> 2.42/2.84 GHz）；
 * - foreground 含千余后台/常驻服务线程（system_server/systemui/miui 服务），静息保持 0 留给小核，
 *   仅在触控/模糊突发期拉至 45 让控制中心实时模糊与输入分发即时上大核，避免 1600+ 线程挤占 4-7 核把前台应用挤去小核；
 * - 亮屏交互态将 cpuset/top-app 隔离至 4-7 大核，息屏或省电模式恢复 0-7 让小核承担待机。
 */
#define UCLAMP_BASELINE_INTERACTIVE  45
#define UCLAMP_BOOST_HIGH            82
#define UCLAMP_FG_BASELINE           0
#define UCLAMP_FG_BOOST              45
#define UCLAMP_DISPLAY_BASELINE      60
#define UCLAMP_LOW_POWER             20
#define UCLAMP_DISPLAY_OFF           0

/* 各类提频请求的默认时长与上限（ms），交互窗口覆盖完整平板惯性滑动减速段，防客户端传短值或 0 提前回落 */
#define BOOST_LAUNCH_FALLBACK_MS     1500
#define BOOST_INTERACT_MIN_MS        1000
#define BOOST_INTERACT_DEFAULT_MS    1200
#define BOOST_INTERACT_MAX_MS        1800
#define BOOST_DISPLAY_DEFAULT_MS     200
#define BOOST_DISPLAY_MAX_MS         500
#define BOOST_MEDIA_DEFAULT_MS       800
#define BOOST_MEDIA_MAX_MS           2000

static pthread_mutex_t g_mtx = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t  g_cv;
static bool g_interactive     = true;
static bool g_display_off     = false;
static bool g_low_power       = false;
static bool g_launch_active   = false;
static bool g_game_active     = false;
static bool g_fixed_perf      = false;
static bool g_expensive_rend  = false;
static int64_t g_boost_until_ns = 0;
static int g_applied_uclamp   = -1;
static int g_applied_top_big  = -1;

static int64_t mono_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * NS_PER_SEC + ts.tv_nsec;
}

static void write_str_file(const char* path, const char* val) {
    int fd = open(path, O_WRONLY | O_CLOEXEC);
    if (fd < 0) return;
    size_t len = strlen(val);
    (void)write(fd, val, len);
    close(fd);
}

static void apply_uclamp_locked(int target) {
    int want_top_big = (target >= UCLAMP_BASELINE_INTERACTIVE) ? 1 : 0;
    if (want_top_big != g_applied_top_big) {
        write_str_file("/dev/cpuset/top-app/cpus", want_top_big ? "4-7" : "0-7");
        g_applied_top_big = want_top_big;
    }
    if (target == g_applied_uclamp) return;
    char buf[16];
    snprintf(buf, sizeof(buf), "%d", target);
    write_str_file("/dev/cpuctl/top-app/cpu.uclamp.min", buf);
    write_str_file("/dev/cpuctl/foreground_window/cpu.uclamp.min", buf);
    /* foreground 含千余服务线程，静息保持 0 释放 4-7 核，突发交互/下拉控制中心时短时提至 45 */
    int fg_target = (target >= UCLAMP_BOOST_HIGH) ? UCLAMP_FG_BOOST : UCLAMP_FG_BASELINE;
    snprintf(buf, sizeof(buf), "%d", fg_target);
    write_str_file("/dev/cpuctl/foreground/cpu.uclamp.min", buf);
    /* 交互/模糊重渲染突发期间同步拉升 display 组至桶 4，防止 SurfaceFlinger/RenderEngine/Allocator 抢占受阻 */
    int disp_target = (target >= UCLAMP_BOOST_HIGH) ? UCLAMP_BOOST_HIGH : UCLAMP_DISPLAY_BASELINE;
    snprintf(buf, sizeof(buf), "%d", disp_target);
    write_str_file("/dev/cpuctl/display/cpu.uclamp.min", buf);
    g_applied_uclamp = target;
}

static void enable_latency_sensitive(void) {
    write_str_file("/dev/cpuctl/top-app/cpu.uclamp.latency_sensitive", "1");
    write_str_file("/dev/cpuctl/foreground_window/cpu.uclamp.latency_sensitive", "1");
    write_str_file("/dev/cpuctl/display/cpu.uclamp.latency_sensitive", "1");
    write_str_file("/dev/cpuctl/foreground/cpu.uclamp.latency_sensitive", "0");
    write_str_file("/dev/cpuctl/foreground/cpu.shares", "1024");
}

static int compute_target_uclamp_locked(int64_t now_ns) {
    if (g_display_off || !g_interactive) return UCLAMP_DISPLAY_OFF;
    if (g_fixed_perf || g_launch_active || g_game_active || g_expensive_rend) {
        return UCLAMP_BOOST_HIGH;
    }
    if (g_boost_until_ns > now_ns) {
        return UCLAMP_BOOST_HIGH;
    }
    if (g_low_power) return UCLAMP_LOW_POWER;
    return UCLAMP_BASELINE_INTERACTIVE;
}

static void* decay_worker(void* arg) {
    (void)arg;
    pthread_mutex_lock(&g_mtx);
    for (;;) {
        int64_t now = mono_ns();
        int target = compute_target_uclamp_locked(now);
        apply_uclamp_locked(target);

        if (g_boost_until_ns > now) {
            struct timespec ts;
            ts.tv_sec  = (time_t)(g_boost_until_ns / NS_PER_SEC);
            ts.tv_nsec = (long)(g_boost_until_ns % NS_PER_SEC);
            pthread_cond_timedwait(&g_cv, &g_mtx, &ts);
        } else {
            pthread_cond_wait(&g_cv, &g_mtx);
        }
    }
    pthread_mutex_unlock(&g_mtx);
    return NULL;
}

static void set_dt2w(bool enabled) {
    write_str_file("/sys/bus/spi/devices/spi4.0/power/wakeup", enabled ? "enabled" : "disabled");
}

static void handle_set_mode(int32_t mode, bool enabled) {
    if (mode == MODE_DOUBLE_TAP_TO_WAKE) {
        set_dt2w(enabled);
        return;
    }

    pthread_mutex_lock(&g_mtx);
    int64_t now = mono_ns();
    switch (mode) {
    case MODE_INTERACTIVE:
        g_interactive = enabled;
        if (enabled) g_display_off = false;
        break;
    case MODE_DISPLAY_INACTIVE:
        g_display_off = enabled;
        break;
    case MODE_LOW_POWER:
        g_low_power = enabled;
        break;
    case MODE_LAUNCH:
    case MODE_GAME_LOADING:
        g_launch_active = enabled;
        if (enabled) {
            int64_t until = now + (int64_t)BOOST_LAUNCH_FALLBACK_MS * NS_PER_MS;
            if (until > g_boost_until_ns) g_boost_until_ns = until;
        }
        break;
    case MODE_GAME:
    case MODE_SUSTAINED_PERFORMANCE:
        g_game_active = enabled;
        break;
    case MODE_FIXED_PERFORMANCE:
        g_fixed_perf = enabled;
        break;
    case MODE_EXPENSIVE_RENDERING:
        g_expensive_rend = enabled;
        break;
    default:
        break;
    }
    apply_uclamp_locked(compute_target_uclamp_locked(now));
    pthread_cond_signal(&g_cv);
    pthread_mutex_unlock(&g_mtx);
}

static void handle_set_boost(int32_t boost, int32_t duration_ms) {
    int32_t dur = duration_ms;
    switch (boost) {
    case BOOST_INTERACTION:
        if (dur <= 0) dur = BOOST_INTERACT_DEFAULT_MS;
        else if (dur < BOOST_INTERACT_MIN_MS) dur = BOOST_INTERACT_MIN_MS;
        if (dur > BOOST_INTERACT_MAX_MS) dur = BOOST_INTERACT_MAX_MS;
        break;
    case BOOST_DISPLAY_UPDATE_IMMINENT:
        if (dur <= 0) dur = BOOST_DISPLAY_DEFAULT_MS;
        if (dur > BOOST_DISPLAY_MAX_MS) dur = BOOST_DISPLAY_MAX_MS;
        break;
    case BOOST_CAMERA_LAUNCH:
    case BOOST_CAMERA_SHOT:
    case BOOST_AUDIO_LAUNCH:
    case BOOST_ML_ACC:
        if (dur <= 0) dur = BOOST_MEDIA_DEFAULT_MS;
        if (dur > BOOST_MEDIA_MAX_MS) dur = BOOST_MEDIA_MAX_MS;
        break;
    default:
        return;
    }

    pthread_mutex_lock(&g_mtx);
    int64_t now = mono_ns();
    int64_t until = now + (int64_t)dur * NS_PER_MS;
    if (until > g_boost_until_ns) {
        g_boost_until_ns = until;
    }
    apply_uclamp_locked(compute_target_uclamp_locked(now));
    pthread_cond_signal(&g_cv);
    pthread_mutex_unlock(&g_mtx);
}

static bool is_mode_supported(int32_t mode) {
    switch (mode) {
    case MODE_DOUBLE_TAP_TO_WAKE:
    case MODE_LOW_POWER:
    case MODE_SUSTAINED_PERFORMANCE:
    case MODE_FIXED_PERFORMANCE:
    case MODE_LAUNCH:
    case MODE_EXPENSIVE_RENDERING:
    case MODE_INTERACTIVE:
    case MODE_DISPLAY_INACTIVE:
    case MODE_GAME:
    case MODE_GAME_LOADING:
        return true;
    default:
        return false;
    }
}

static bool is_boost_supported(int32_t boost) {
    switch (boost) {
    case BOOST_INTERACTION:
    case BOOST_DISPLAY_UPDATE_IMMINENT:
    case BOOST_ML_ACC:
    case BOOST_AUDIO_LAUNCH:
    case BOOST_CAMERA_LAUNCH:
    case BOOST_CAMERA_SHOT:
        return true;
    default:
        return false;
    }
}

static void* noop_create(void* args) { return args; }
static void  noop_destroy(void* userData) { (void)userData; }

static binder_status_t power_on_transact(AIBinder* binder, transaction_code_t code,
                                         const AParcel* in, AParcel* out) {
    (void)binder;
    switch (code) {
    case TX_SET_MODE: {
        int32_t mode = 0;
        bool enabled = false;
        if (AParcel_readInt32(in, &mode) == STATUS_OK &&
            AParcel_readBool(in, &enabled) == STATUS_OK) {
            handle_set_mode(mode, enabled);
        }
        return STATUS_OK;
    }
    case TX_IS_MODE_SUPPORTED: {
        int32_t mode = 0;
        if (AParcel_readInt32(in, &mode) != STATUS_OK) return STATUS_BAD_VALUE;
        binder_status_t st = AParcel_writeInt32(out, AIDL_STATUS_OK);
        if (st != STATUS_OK) return st;
        return AParcel_writeBool(out, is_mode_supported(mode));
    }
    case TX_SET_BOOST: {
        int32_t boost = 0, duration_ms = 0;
        if (AParcel_readInt32(in, &boost) == STATUS_OK &&
            AParcel_readInt32(in, &duration_ms) == STATUS_OK) {
            handle_set_boost(boost, duration_ms);
        }
        return STATUS_OK;
    }
    case TX_IS_BOOST_SUPPORTED: {
        int32_t boost = 0;
        if (AParcel_readInt32(in, &boost) != STATUS_OK) return STATUS_BAD_VALUE;
        binder_status_t st = AParcel_writeInt32(out, AIDL_STATUS_OK);
        if (st != STATUS_OK) return st;
        return AParcel_writeBool(out, is_boost_supported(boost));
    }
    case TX_GET_INTERFACE_VERSION: {
        binder_status_t st = AParcel_writeInt32(out, AIDL_STATUS_OK);
        if (st != STATUS_OK) return st;
        return AParcel_writeInt32(out, kPowerVersion);
    }
    case TX_GET_INTERFACE_HASH: {
        binder_status_t st = AParcel_writeInt32(out, AIDL_STATUS_OK);
        if (st != STATUS_OK) return st;
        return AParcel_writeString(out, kPowerHash, (int32_t)strlen(kPowerHash));
    }
    default:
        return STATUS_UNKNOWN_TRANSACTION;
    }
}

int main(void) {
    ALOGI("starting elish618 native 6.18 AIDL IPower V1 service");
    /* 赋予电源服务低级实时调度优先级，避免高负载下触摸/滑动提频 Binder 请求被普通线程抢占延迟 */
    struct sched_param sp = { .sched_priority = 1 };
    if (sched_setscheduler(0, SCHED_FIFO, &sp) != 0) {
        setpriority(PRIO_PROCESS, 0, -10);
    }
    enable_latency_sensitive();

    pthread_condattr_t attr;
    pthread_condattr_init(&attr);
    pthread_condattr_setclock(&attr, CLOCK_MONOTONIC);
    pthread_cond_init(&g_cv, &attr);
    pthread_condattr_destroy(&attr);

    pthread_t tid;
    if (pthread_create(&tid, NULL, decay_worker, NULL) != 0) {
        ALOGE("failed to start uclamp decay thread: %s", strerror(errno));
        return 1;
    }
    pthread_detach(tid);

    ABinderProcess_setThreadPoolMaxThreadCount(POWER_BINDER_THREADS);
    ABinderProcess_startThreadPool();

    AIBinder_Class* cls = AIBinder_Class_define(kPowerDesc, noop_create, noop_destroy, power_on_transact);
    if (!cls) {
        ALOGE("failed to define IPower binder class");
        return 1;
    }
    AIBinder* binder = AIBinder_new(cls, (void*)0x1);
    if (!binder) {
        ALOGE("failed to allocate IPower binder");
        return 1;
    }
    AIBinder_markVintfStability(binder);

    binder_status_t st = AServiceManager_addService(binder, kPowerInst);
    if (st != STATUS_OK) {
        ALOGE("AServiceManager_addService(%s) failed: %d", kPowerInst, st);
        return 1;
    }

    ALOGI("registered %s (uclamp baseline=%d boost=%d)", kPowerInst,
          UCLAMP_BASELINE_INTERACTIVE, UCLAMP_BOOST_HIGH);
    ABinderProcess_joinThreadPool();
    return 0;
}
