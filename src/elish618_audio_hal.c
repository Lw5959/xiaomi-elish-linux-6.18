/*
 * elish618_audio_hal.c — 小米平板 5 Pro (elish) Linux 6.18.32 主线 ALSA Audio Primary HAL
 *
 * 职责与硬件拓扑：
 * 1. 对接原厂 32 位 /vendor/bin/hw/android.hardware.audio.service (Audio HAL 2.0, audio.primary.kona.so)，
 *    同时兼容 64 位加载器。
 * 2. 播放通路 (MultiMedia1 -> /dev/snd/pcmC0D0p -> TERTIARY_MI2S_RX sd-lines=<1>):
 *    驱动上下共 8 颗 Cirrus Logic CS35L41 功放 (TRH/TLH/TRL/TLL + BRH/BLH/BRL/BLL) 走纯硬件 ASP I2S
 *    模式，默认采用保守硬件模拟增益 (Analog PCM Volume = 6/20)，保护扬声器并避免破音。
 *    完整支持原厂 audio_policy_configuration.xml 请求的 PCM_24_BIT_PACKED / PCM_16_BIT /
 *    PCM_8_24_BIT / PCM_32_BIT / PCM_FLOAT 48kHz 立体声流。
 * 3. 录音通路 (VA_CODEC_DMA_TX_0 -> /dev/snd/pcmC0D1c <- VA-Macro DMIC0/DMIC1):
 *    支持 8kHz / 16kHz / 44.1kHz / 48kHz 单声道或立体声 PCM_16_BIT 采集；若底层声卡尚未就绪或采集超时，
 *    自动按真实时钟节拍回填静音帧，确保相机录像与录音应用绝不阻塞或崩溃。
 */

#define _GNU_SOURCE
#include <android/log.h>
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <limits.h>
#include <math.h>
#include <poll.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sound/asound.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>

#define LOG_TAG "elish618_audio"
#define ALOGI(...) __android_log_print(ANDROID_LOG_INFO,  LOG_TAG, __VA_ARGS__)
#define ALOGW(...) __android_log_print(ANDROID_LOG_WARN,  LOG_TAG, __VA_ARGS__)
#define ALOGE(...) __android_log_print(ANDROID_LOG_ERROR, LOG_TAG, __VA_ARGS__)

/* ============================================================================
 * 1. Android libhardware / audio.h 标准 ABI 定义 (严格对齐 32/64 位偏移)
 * ============================================================================ */

#define MAKE_TAG_CONSTANT(A, B, C, D) (((A) << 24) | ((B) << 16) | ((C) << 8) | (D))
#define HARDWARE_MODULE_TAG MAKE_TAG_CONSTANT('H', 'W', 'M', 'T')
#define HARDWARE_DEVICE_TAG MAKE_TAG_CONSTANT('H', 'W', 'D', 'T')

#define HARDWARE_MAKE_API_VERSION(maj, min) ((((maj) & 0xff) << 8) | ((min) & 0xff))
#define HARDWARE_HAL_API_VERSION      HARDWARE_MAKE_API_VERSION(1, 0)
#define AUDIO_MODULE_API_VERSION_0_1  HARDWARE_MAKE_API_VERSION(0, 1)
#define AUDIO_DEVICE_API_VERSION_2_0  HARDWARE_MAKE_API_VERSION(2, 0)

#define AUDIO_HARDWARE_MODULE_ID      "audio"
#define AUDIO_HARDWARE_INTERFACE      "audio_hw_if"

typedef int audio_io_handle_t;
typedef uint32_t audio_devices_t;
typedef uint32_t audio_channel_mask_t;
typedef uint32_t audio_output_flags_t;
typedef uint32_t audio_input_flags_t;
typedef int audio_mode_t;
typedef int audio_source_t;

typedef enum {
    AUDIO_FORMAT_DEFAULT             = 0,
    AUDIO_FORMAT_PCM_16_BIT          = 0x1u,
    AUDIO_FORMAT_PCM_8_BIT           = 0x2u,
    AUDIO_FORMAT_PCM_32_BIT          = 0x3u,
    AUDIO_FORMAT_PCM_8_24_BIT        = 0x4u,
    AUDIO_FORMAT_PCM_FLOAT           = 0x5u,
    AUDIO_FORMAT_PCM_24_BIT_PACKED   = 0x6u,
} audio_format_t;

#define AUDIO_CHANNEL_OUT_MONO        0x1u
#define AUDIO_CHANNEL_OUT_STEREO      0x3u
#define AUDIO_CHANNEL_IN_MONO         0x10u
#define AUDIO_CHANNEL_IN_STEREO       0x0cu

struct hw_module_t;
struct hw_device_t;

typedef struct hw_module_methods_t {
    int (*open)(const struct hw_module_t *module, const char *id, struct hw_device_t **device);
} hw_module_methods_t;

typedef struct hw_module_t {
    uint32_t tag;
    uint16_t module_api_version;
    uint16_t hal_api_version;
    const char *id;
    const char *name;
    const char *author;
    hw_module_methods_t *methods;
    void *dso;
#ifdef __LP64__
    uint64_t reserved[32 - 7];
#else
    uint32_t reserved[32 - 7];
#endif
} hw_module_t;

typedef struct hw_device_t {
    uint32_t tag;
    uint32_t version;
    struct hw_module_t *module;
    uintptr_t reserved[12];
    int (*close)(struct hw_device_t *device);
} hw_device_t;

typedef struct audio_config {
    uint32_t sample_rate;
    audio_channel_mask_t channel_mask;
    audio_format_t format;
    void *offload_info_unused;
    size_t frame_count;
} audio_config_t;

struct audio_stream;
struct audio_stream_out;
struct audio_stream_in;
struct audio_hw_device;

typedef struct audio_stream {
    uint32_t (*get_sample_rate)(const struct audio_stream *stream);
    int (*set_sample_rate)(struct audio_stream *stream, uint32_t rate);
    size_t (*get_buffer_size)(const struct audio_stream *stream);
    audio_channel_mask_t (*get_channels)(const struct audio_stream *stream);
    audio_format_t (*get_format)(const struct audio_stream *stream);
    int (*set_format)(struct audio_stream *stream, audio_format_t format);
    int (*standby)(struct audio_stream *stream);
    int (*dump)(const struct audio_stream *stream, int fd);
    audio_devices_t (*get_device)(const struct audio_stream *stream);
    int (*set_device)(struct audio_stream *stream, audio_devices_t device);
    int (*set_parameters)(struct audio_stream *stream, const char *kv_pairs);
    char *(*get_parameters)(const struct audio_stream *stream, const char *keys);
    int (*add_audio_effect)(const struct audio_stream *stream, void *effect);
    int (*remove_audio_effect)(const struct audio_stream *stream, void *effect);
} audio_stream_t;

typedef struct audio_stream_out {
    audio_stream_t common;
    uint32_t (*get_latency)(const struct audio_stream_out *stream);
    int (*set_volume)(struct audio_stream_out *stream, float left, float right);
    ssize_t (*write)(struct audio_stream_out *stream, const void *buffer, size_t bytes);
    int (*get_render_position)(const struct audio_stream_out *stream, uint32_t *dsp_frames);
    int (*get_next_write_timestamp)(const struct audio_stream_out *stream, int64_t *timestamp);
    int (*set_callback)(struct audio_stream_out *stream, void *callback, void *cookie);
    int (*pause)(struct audio_stream_out *stream);
    int (*resume)(struct audio_stream_out *stream);
    int (*drain)(struct audio_stream_out *stream, int type);
    int (*flush)(struct audio_stream_out *stream);
    int (*get_presentation_position)(const struct audio_stream_out *stream,
                                     uint64_t *frames, struct timespec *timestamp);
    int (*start)(const struct audio_stream_out *stream);
    int (*stop)(const struct audio_stream_out *stream);
    int (*create_mmap_buffer)(const struct audio_stream_out *stream, int32_t min_size_frames, void *info);
    int (*get_mmap_position)(const struct audio_stream_out *stream, void *position);
    int (*update_source_metadata)(struct audio_stream_out *stream, const void *source_metadata);
    void *reserved_ext[8];
} audio_stream_out_t;

typedef struct audio_stream_in {
    audio_stream_t common;
    int (*set_gain)(struct audio_stream_in *stream, float gain);
    ssize_t (*read)(struct audio_stream_in *stream, void *buffer, size_t bytes);
    uint32_t (*get_input_frames_lost)(struct audio_stream_in *stream);
    int (*get_capture_position)(const struct audio_stream_in *stream, int64_t *frames, int64_t *time);
    int (*start)(const struct audio_stream_in *stream);
    int (*stop)(const struct audio_stream_in *stream);
    int (*create_mmap_buffer)(const struct audio_stream_in *stream, int32_t min_size_frames, void *info);
    int (*get_mmap_position)(const struct audio_stream_in *stream, void *position);
    int (*get_active_microphones)(const struct audio_stream_in *stream, void *mic_array, size_t *mic_count);
    int (*set_microphone_direction)(const struct audio_stream_in *stream, int direction);
    int (*set_microphone_field_dimension)(const struct audio_stream_in *stream, float zoom);
    void (*update_sink_metadata)(struct audio_stream_in *stream, const void *sink_metadata);
    void *reserved_ext[8];
} audio_stream_in_t;

typedef struct audio_hw_device {
    hw_device_t common;
    uint32_t (*get_supported_devices)(const struct audio_hw_device *dev);
    int (*init_check)(const struct audio_hw_device *dev);
    int (*set_voice_volume)(struct audio_hw_device *dev, float volume);
    int (*set_master_volume)(struct audio_hw_device *dev, float volume);
    int (*get_master_volume)(struct audio_hw_device *dev, float *volume);
    int (*set_mode)(struct audio_hw_device *dev, audio_mode_t mode);
    int (*set_mic_mute)(struct audio_hw_device *dev, bool state);
    int (*get_mic_mute)(const struct audio_hw_device *dev, bool *state);
    int (*set_parameters)(struct audio_hw_device *dev, const char *kv_pairs);
    char *(*get_parameters)(const struct audio_hw_device *dev, const char *keys);
    size_t (*get_input_buffer_size)(const struct audio_hw_device *dev, const audio_config_t *config);
    int (*open_output_stream)(struct audio_hw_device *dev, audio_io_handle_t handle,
                              audio_devices_t devices, audio_output_flags_t flags,
                              audio_config_t *config, audio_stream_out_t **stream_out,
                              const char *address);
    void (*close_output_stream)(struct audio_hw_device *dev, audio_stream_out_t *stream_out);
    int (*open_input_stream)(struct audio_hw_device *dev, audio_io_handle_t handle,
                             audio_devices_t devices, audio_config_t *config,
                             audio_stream_in_t **stream_in, audio_input_flags_t flags,
                             const char *address, audio_source_t source);
    void (*close_input_stream)(struct audio_hw_device *dev, audio_stream_in_t *stream_in);
    int (*dump)(const struct audio_hw_device *dev, int fd);
    int (*set_master_mute)(struct audio_hw_device *dev, bool mute);
    int (*get_master_mute)(struct audio_hw_device *dev, bool *mute);
    int (*create_audio_patch)(struct audio_hw_device *dev, unsigned int num_sources,
                              const void *sources, unsigned int num_sinks,
                              const void *sinks, int *handle);
    int (*release_audio_patch)(struct audio_hw_device *dev, int handle);
    int (*get_audio_port)(struct audio_hw_device *dev, void *port);
    int (*set_audio_port_config)(struct audio_hw_device *dev, const void *config);
    int (*get_microphones)(const struct audio_hw_device *dev, void *mic_array, size_t *mic_count);
} audio_hw_device_t;

typedef struct audio_module {
    hw_module_t common;
} audio_module_t;

/* ============================================================================
 * 2. 主线 ALSA 控制面与 PCM 底层辅助函数 (无外部 tinyalsa 依赖)
 * ============================================================================ */

#define HW_RATE            48000U
#define HW_CHANNELS        2U
#define HW_PERIOD_FRAMES   960U   /* 20ms @ 48kHz */
#define HW_PERIOD_COUNT    8U
#define HW_BUFFER_FRAMES   (HW_PERIOD_FRAMES * HW_PERIOD_COUNT)

/* 默认硬件功放模拟增益 (范围 0..20，原厂 18；此处取 12，清晰响亮且避免破音) */
#define SAFE_CS35L41_ANALOG_GAIN 12

static pthread_mutex_t g_mixer_lock = PTHREAD_MUTEX_INITIALIZER;
static bool g_mixer_playback_ready = false;
static bool g_mixer_capture_ready = false;

static int ctl_set_int(int cfd, const char *name, long val) {
    struct snd_ctl_elem_info info;
    memset(&info, 0, sizeof(info));
    info.id.iface = SNDRV_CTL_ELEM_IFACE_MIXER;
    strncpy((char *)info.id.name, name, sizeof(info.id.name) - 1);
    if (ioctl(cfd, SNDRV_CTL_IOCTL_ELEM_INFO, &info) < 0) {
        return -1;
    }

    struct snd_ctl_elem_value ev;
    memset(&ev, 0, sizeof(ev));
    ev.id = info.id;

    unsigned int cnt = info.count;
    if (cnt > 16) cnt = 16;

    if (info.type == SNDRV_CTL_ELEM_TYPE_BOOLEAN) {
        for (unsigned int i = 0; i < cnt; ++i) {
            ev.value.integer.value[i] = val ? 1 : 0;
        }
    } else if (info.type == SNDRV_CTL_ELEM_TYPE_INTEGER) {
        long clamped = val;
        if (clamped < info.value.integer.min) clamped = info.value.integer.min;
        if (clamped > info.value.integer.max) clamped = info.value.integer.max;
        for (unsigned int i = 0; i < cnt; ++i) {
            ev.value.integer.value[i] = clamped;
        }
    } else {
        return -1;
    }

    return ioctl(cfd, SNDRV_CTL_IOCTL_ELEM_WRITE, &ev);
}

static int ctl_set_enum_str(int cfd, const char *name, const char *item_name) {
    struct snd_ctl_elem_info info;
    memset(&info, 0, sizeof(info));
    info.id.iface = SNDRV_CTL_ELEM_IFACE_MIXER;
    strncpy((char *)info.id.name, name, sizeof(info.id.name) - 1);
    if (ioctl(cfd, SNDRV_CTL_IOCTL_ELEM_INFO, &info) < 0 ||
        info.type != SNDRV_CTL_ELEM_TYPE_ENUMERATED) {
        return -1;
    }

    unsigned int items = info.value.enumerated.items;
    unsigned int matched = UINT_MAX;
    for (unsigned int idx = 0; idx < items; ++idx) {
        struct snd_ctl_elem_info q = info;
        q.value.enumerated.item = idx;
        if (ioctl(cfd, SNDRV_CTL_IOCTL_ELEM_INFO, &q) == 0 &&
            strcmp(q.value.enumerated.name, item_name) == 0) {
            matched = idx;
            break;
        }
    }
    if (matched == UINT_MAX) return -1;

    struct snd_ctl_elem_value ev;
    memset(&ev, 0, sizeof(ev));
    ev.id = info.id;
    unsigned int cnt = info.count > 8 ? 8 : info.count;
    for (unsigned int i = 0; i < cnt; ++i) {
        ev.value.enumerated.item[i] = matched;
    }
    return ioctl(cfd, SNDRV_CTL_IOCTL_ELEM_WRITE, &ev);
}

static void configure_alsa_mixer(bool want_playback, bool want_capture) {
    pthread_mutex_lock(&g_mixer_lock);
    if ((!want_playback || g_mixer_playback_ready) &&
        (!want_capture || g_mixer_capture_ready)) {
        if (want_playback) {
            int rfd = open("/dev/snd/controlC0", O_RDWR | O_CLOEXEC);
            if (rfd >= 0) {
                ctl_set_int(rfd, "TERT_MI2S_RX Audio Mixer MultiMedia1", 1);
                close(rfd);
            }
        }
        pthread_mutex_unlock(&g_mixer_lock);
        return;
    }

    int cfd = open("/dev/snd/controlC0", O_RDWR | O_CLOEXEC);
    if (cfd < 0) {
        pthread_mutex_unlock(&g_mixer_lock);
        return;
    }

    if (want_playback && !g_mixer_playback_ready) {
        static const char *const kAmps[8] = {
            "TRH", "TLH", "TRL", "TLL", "BRH", "BLH", "BRL", "BLL"
        };
        int routed = ctl_set_int(cfd, "TERT_MI2S_RX Audio Mixer MultiMedia1", 1);
        int ok_amps = 0;
        for (int i = 0; i < 8; ++i) {
            char cname[64];
            snprintf(cname, sizeof(cname), "%s PCM Source", kAmps[i]);
            if (ctl_set_enum_str(cfd, cname, "ASP") == 0) {
                ++ok_amps;
            }
            snprintf(cname, sizeof(cname), "%s DRE Switch", kAmps[i]);
            ctl_set_int(cfd, cname, 1);
            snprintf(cname, sizeof(cname), "%s Digital PCM Volume", kAmps[i]);
            ctl_set_int(cfd, cname, 817); /* 0 dB (min=-817, max=913) */
            snprintf(cname, sizeof(cname), "%s Analog PCM Volume", kAmps[i]);
            ctl_set_int(cfd, cname, SAFE_CS35L41_ANALOG_GAIN);
        }
        if (routed == 0 && ok_amps > 0) {
            g_mixer_playback_ready = true;
            ALOGI("Configured mainline Q6 + %d/8 CS35L41 speaker amps (ASP mode, gain=%d)",
                  ok_amps, SAFE_CS35L41_ANALOG_GAIN);
        }
    }

    if (want_capture && !g_mixer_capture_ready) {
        int r1 = ctl_set_int(cfd, "MultiMedia2 Mixer VA_CODEC_DMA_TX_0", 1);
        ctl_set_int(cfd, "VA_AIF1_CAP Mixer DEC0", 1);
        ctl_set_int(cfd, "VA_AIF1_CAP Mixer DEC1", 1);
        ctl_set_enum_str(cfd, "VA DEC0 MUX", "VA_DMIC");
        ctl_set_enum_str(cfd, "VA DEC1 MUX", "VA_DMIC");
        ctl_set_enum_str(cfd, "VA DMIC MUX0", "DMIC0");
        ctl_set_enum_str(cfd, "VA DMIC MUX1", "DMIC1");
        ctl_set_int(cfd, "VA_DEC0 Volume", 84);
        ctl_set_int(cfd, "VA_DEC1 Volume", 84);
        if (r1 == 0) {
            g_mixer_capture_ready = true;
            ALOGI("Configured mainline VA-Macro DMIC0/1 capture route on MultiMedia2");
        }
    }

    close(cfd);
    pthread_mutex_unlock(&g_mixer_lock);
}

static void param_init_any(struct snd_pcm_hw_params *p) {
    memset(p, 0, sizeof(*p));
    for (int i = 0; i <= (SNDRV_PCM_HW_PARAM_LAST_MASK - SNDRV_PCM_HW_PARAM_FIRST_MASK); ++i) {
        p->masks[i].bits[0] = ~0U;
        p->masks[i].bits[1] = ~0U;
    }
    for (int i = 0; i <= (SNDRV_PCM_HW_PARAM_LAST_INTERVAL - SNDRV_PCM_HW_PARAM_FIRST_INTERVAL); ++i) {
        p->intervals[i].min = 0;
        p->intervals[i].max = ~0U;
    }
    p->rmask = ~0U;
    p->cmask = 0;
    p->info = ~0U;
}

static void param_set_mask(struct snd_pcm_hw_params *p, int var, unsigned int bit) {
    struct snd_mask *m = &p->masks[var - SNDRV_PCM_HW_PARAM_FIRST_MASK];
    memset(m, 0, sizeof(*m));
    m->bits[bit >> 5] |= (1U << (bit & 31U));
}

static void param_set_int(struct snd_pcm_hw_params *p, int var, unsigned int val) {
    struct snd_interval *iv = &p->intervals[var - SNDRV_PCM_HW_PARAM_FIRST_INTERVAL];
    memset(iv, 0, sizeof(*iv));
    iv->min = val;
    iv->max = val;
    iv->integer = 1;
}

static int open_alsa_pcm(const char *devnode, bool is_capture) {
    configure_alsa_mixer(!is_capture, is_capture);

    int flags = O_RDWR | O_CLOEXEC | (is_capture ? O_NONBLOCK : 0);
    int fd = open(devnode, flags);
    if (fd < 0) return -1;

    struct snd_pcm_hw_params hwp;
    param_init_any(&hwp);
    param_set_mask(&hwp, SNDRV_PCM_HW_PARAM_ACCESS, SNDRV_PCM_ACCESS_RW_INTERLEAVED);
    param_set_mask(&hwp, SNDRV_PCM_HW_PARAM_FORMAT, SNDRV_PCM_FORMAT_S16_LE);
    param_set_mask(&hwp, SNDRV_PCM_HW_PARAM_SUBFORMAT, SNDRV_PCM_SUBFORMAT_STD);
    param_set_int(&hwp, SNDRV_PCM_HW_PARAM_CHANNELS, HW_CHANNELS);
    param_set_int(&hwp, SNDRV_PCM_HW_PARAM_RATE, HW_RATE);
    param_set_int(&hwp, SNDRV_PCM_HW_PARAM_PERIOD_SIZE, HW_PERIOD_FRAMES);
    param_set_int(&hwp, SNDRV_PCM_HW_PARAM_PERIODS, HW_PERIOD_COUNT);
    param_set_int(&hwp, SNDRV_PCM_HW_PARAM_BUFFER_SIZE, HW_BUFFER_FRAMES);

    if (ioctl(fd, SNDRV_PCM_IOCTL_HW_PARAMS, &hwp) < 0) {
        ALOGW("SNDRV_PCM_IOCTL_HW_PARAMS(%s) failed: %s", devnode, strerror(errno));
        close(fd);
        return -1;
    }

    struct snd_pcm_sw_params swp;
    memset(&swp, 0, sizeof(swp));
    swp.tstamp_mode = SNDRV_PCM_TSTAMP_ENABLE;
    swp.period_step = 1;
    swp.avail_min = HW_PERIOD_FRAMES;
    swp.start_threshold = is_capture ? 1 : (HW_PERIOD_FRAMES * 3U);
    swp.stop_threshold = HW_BUFFER_FRAMES;
    swp.xfer_align = 1;

    if (ioctl(fd, SNDRV_PCM_IOCTL_SW_PARAMS, &swp) == 0 && !is_capture && swp.boundary > 0) {
        /* 启用 ALSA 连续静音回填边界模式，防止 QDSP6 首周期锁存或短音效间隔触发 XRUN 断开 ADSP 会话 */
        swp.stop_threshold = swp.boundary;
        swp.silence_threshold = 0;
        swp.silence_size = swp.boundary;
        ioctl(fd, SNDRV_PCM_IOCTL_SW_PARAMS, &swp);
    }
    if (ioctl(fd, SNDRV_PCM_IOCTL_PREPARE, 0) < 0) {
        ALOGW("SNDRV_PCM_IOCTL_PREPARE(%s) failed: %s", devnode, strerror(errno));
        close(fd);
        return -1;
    }

    if (!is_capture) {
        /* 预填 2 个周期静音帧 (1920 frames < start_threshold 2880)，使首包真实音频触发 START 时拥有充足前导余量 */
        int16_t prefill[HW_PERIOD_FRAMES * 2U * HW_CHANNELS];
        memset(prefill, 0, sizeof(prefill));
        struct snd_xferi xfer;
        memset(&xfer, 0, sizeof(xfer));
        xfer.buf = prefill;
        xfer.frames = HW_PERIOD_FRAMES * 2U;
        ioctl(fd, SNDRV_PCM_IOCTL_WRITEI_FRAMES, &xfer);
    }

    ALOGI("Opened ALSA PCM %s (%uHz %uch S16_LE)", devnode, HW_RATE, HW_CHANNELS);
    return fd;
}

/* ============================================================================
 * 3. HAL 设备与输入/输出流状态机实现
 * ============================================================================ */

typedef struct elish_audio_device {
    audio_hw_device_t hw;
    pthread_mutex_t lock;
    pthread_mutex_t out_pcm_lock;
    int shared_out_fd;
    int active_out_streams;
    float master_vol;
    float voice_vol;
    bool master_mute;
    bool mic_mute;
    audio_mode_t mode;
} elish_audio_device_t;

typedef struct elish_stream_out {
    audio_stream_out_t stream;
    elish_audio_device_t *dev;
    pthread_mutex_t lock;
    uint32_t sample_rate;
    audio_channel_mask_t channel_mask;
    audio_format_t format;
    audio_devices_t devices;
    float vol_l;
    float vol_r;
    int pcm_fd;
    bool standby;
    uint64_t rendered_frames;
    int16_t conv_buf[HW_BUFFER_FRAMES * HW_CHANNELS];
} elish_stream_out_t;

typedef struct elish_stream_in {
    audio_stream_in_t stream;
    elish_audio_device_t *dev;
    pthread_mutex_t lock;
    uint32_t sample_rate;
    audio_channel_mask_t channel_mask;
    audio_format_t format;
    audio_devices_t devices;
    int pcm_fd;
    bool standby;
    uint64_t captured_frames;
    int16_t hw_buf[HW_BUFFER_FRAMES * HW_CHANNELS];
} elish_stream_in_t;

static inline size_t bytes_per_sample(audio_format_t fmt) {
    switch (fmt) {
    case AUDIO_FORMAT_PCM_8_BIT:         return 1;
    case AUDIO_FORMAT_PCM_16_BIT:        return 2;
    case AUDIO_FORMAT_PCM_24_BIT_PACKED: return 3;
    case AUDIO_FORMAT_PCM_32_BIT:
    case AUDIO_FORMAT_PCM_8_24_BIT:
    case AUDIO_FORMAT_PCM_FLOAT:         return 4;
    default:                             return 2;
    }
}

static inline uint32_t popcount32(uint32_t x) {
    return (uint32_t)__builtin_popcount(x);
}

static inline size_t out_frame_size(const elish_stream_out_t *out) {
    uint32_t ch = popcount32(out->channel_mask & 0x3fffffffU);
    if (ch == 0) ch = 2;
    return (size_t)ch * bytes_per_sample(out->format);
}

static inline size_t in_frame_size(const elish_stream_in_t *in) {
    uint32_t ch = (in->channel_mask == AUDIO_CHANNEL_IN_MONO) ? 1U : 2U;
    return (size_t)ch * bytes_per_sample(in->format);
}

/* ---- Output Stream 方法 ---- */

static uint32_t out_get_sample_rate(const audio_stream_t *s) {
    const elish_stream_out_t *out = (const elish_stream_out_t *)s;
    return out->sample_rate;
}

static int out_set_sample_rate(audio_stream_t *s, uint32_t rate) {
    (void)s;
    return (rate == HW_RATE) ? 0 : -ENOSYS;
}

static size_t out_get_buffer_size(const audio_stream_t *s) {
    const elish_stream_out_t *out = (const elish_stream_out_t *)s;
    return HW_PERIOD_FRAMES * out_frame_size(out);
}

static audio_channel_mask_t out_get_channels(const audio_stream_t *s) {
    const elish_stream_out_t *out = (const elish_stream_out_t *)s;
    return out->channel_mask;
}

static audio_format_t out_get_format(const audio_stream_t *s) {
    const elish_stream_out_t *out = (const elish_stream_out_t *)s;
    return out->format;
}

static int out_set_format(audio_stream_t *s, audio_format_t format) {
    (void)s; (void)format;
    return -ENOSYS;
}

static int out_standby(audio_stream_t *s) {
    elish_stream_out_t *out = (elish_stream_out_t *)s;
    elish_audio_device_t *adev = out->dev;
    pthread_mutex_lock(&out->lock);
    if (!out->standby) {
        out->standby = true;
        pthread_mutex_lock(&adev->out_pcm_lock);
        if (adev->active_out_streams > 0) {
            adev->active_out_streams--;
        }
        if (adev->active_out_streams == 0 && adev->shared_out_fd >= 0) {
            ioctl(adev->shared_out_fd, SNDRV_PCM_IOCTL_DROP, 0);
            close(adev->shared_out_fd);
            adev->shared_out_fd = -1;
        }
        pthread_mutex_unlock(&adev->out_pcm_lock);
    }
    pthread_mutex_unlock(&out->lock);
    return 0;
}

static int out_dump(const audio_stream_t *s, int fd) {
    (void)s; (void)fd;
    return 0;
}

static audio_devices_t out_get_device(const audio_stream_t *s) {
    return ((const elish_stream_out_t *)s)->devices;
}

static int out_set_device(audio_stream_t *s, audio_devices_t device) {
    ((elish_stream_out_t *)s)->devices = device;
    return 0;
}

static int out_set_parameters(audio_stream_t *s, const char *kv_pairs) {
    (void)s; (void)kv_pairs;
    return 0;
}

static char *out_get_parameters(const audio_stream_t *s, const char *keys) {
    (void)s; (void)keys;
    return strdup("");
}

static int out_add_remove_effect(const audio_stream_t *s, void *effect) {
    (void)s; (void)effect;
    return 0;
}

static uint32_t out_get_latency(const audio_stream_out_t *s) {
    (void)s;
    return (HW_BUFFER_FRAMES * 1000U) / HW_RATE; /* 80ms */
}

static int out_set_volume(audio_stream_out_t *s, float left, float right) {
    elish_stream_out_t *out = (elish_stream_out_t *)s;
    if (left < 0.0f || left > 1.0f || right < 0.0f || right > 1.0f) return -EINVAL;
    out->vol_l = left;
    out->vol_r = right;
    return 0;
}

static inline int16_t clamp_s16(int32_t v) {
    if (v > 32767) return 32767;
    if (v < -32768) return -32768;
    return (int16_t)v;
}

static void convert_to_s16_stereo(const void *src, audio_format_t fmt, uint32_t ch,
                                  size_t frames, float gain_l, float gain_r, int16_t *dst) {
    const uint8_t *p8 = (const uint8_t *)src;
    const int16_t *p16 = (const int16_t *)src;
    const int32_t *p32 = (const int32_t *)src;
    const float *pf = (const float *)src;

    int32_t gl_q15 = (int32_t)(gain_l * 32767.0f);
    int32_t gr_q15 = (int32_t)(gain_r * 32767.0f);

    for (size_t i = 0; i < frames; ++i) {
        int32_t sl = 0, sr = 0;
        switch (fmt) {
        case AUDIO_FORMAT_PCM_24_BIT_PACKED: {
            const uint8_t *f0 = p8 + i * ch * 3;
            int32_t v0 = ((int32_t)(int8_t)f0[2] << 16) | ((int32_t)f0[1] << 8) | (int32_t)f0[0];
            sl = v0 >> 8;
            if (ch >= 2) {
                const uint8_t *f1 = f0 + 3;
                int32_t v1 = ((int32_t)(int8_t)f1[2] << 16) | ((int32_t)f1[1] << 8) | (int32_t)f1[0];
                sr = v1 >> 8;
            } else {
                sr = sl;
            }
            break;
        }
        case AUDIO_FORMAT_PCM_8_24_BIT: {
            int32_t v0 = p32[i * ch];
            sl = clamp_s16(v0 >> 8);
            sr = (ch >= 2) ? clamp_s16(p32[i * ch + 1] >> 8) : sl;
            break;
        }
        case AUDIO_FORMAT_PCM_32_BIT: {
            sl = p32[i * ch] >> 16;
            sr = (ch >= 2) ? (p32[i * ch + 1] >> 16) : sl;
            break;
        }
        case AUDIO_FORMAT_PCM_FLOAT: {
            float fl = pf[i * ch];
            float fr = (ch >= 2) ? pf[i * ch + 1] : fl;
            if (fl > 1.0f) fl = 1.0f; else if (fl < -1.0f) fl = -1.0f;
            if (fr > 1.0f) fr = 1.0f; else if (fr < -1.0f) fr = -1.0f;
            sl = (int32_t)(fl * 32767.0f);
            sr = (int32_t)(fr * 32767.0f);
            break;
        }
        case AUDIO_FORMAT_PCM_16_BIT:
        default:
            sl = p16[i * ch];
            sr = (ch >= 2) ? p16[i * ch + 1] : sl;
            break;
        }

        dst[i * 2 + 0] = clamp_s16((sl * gl_q15) >> 15);
        dst[i * 2 + 1] = clamp_s16((sr * gr_q15) >> 15);
    }
}

static ssize_t out_write(audio_stream_out_t *s, const void *buffer, size_t bytes) {
    elish_stream_out_t *out = (elish_stream_out_t *)s;
    size_t fsz = out_frame_size(out);
    if (fsz == 0 || bytes == 0) return 0;
    size_t total_frames = bytes / fsz;
    uint32_t ch = popcount32(out->channel_mask & 0x3fffffffU);
    if (ch == 0) ch = 2;

    elish_audio_device_t *adev = out->dev;
    pthread_mutex_lock(&out->lock);
    if (out->standby) {
        out->standby = false;
        pthread_mutex_lock(&adev->out_pcm_lock);
        adev->active_out_streams++;
        pthread_mutex_unlock(&adev->out_pcm_lock);
    }

    float master_gain = adev->master_mute ? 0.0f : adev->master_vol;
    float gl = out->vol_l * master_gain;
    float gr = out->vol_r * master_gain;

    bool wrote_hw = false;
    pthread_mutex_lock(&adev->out_pcm_lock);
    if (adev->shared_out_fd < 0) {
        adev->shared_out_fd = open_alsa_pcm("/dev/snd/pcmC0D0p", false);
    }
    if (adev->shared_out_fd >= 0) {
        size_t rem = total_frames;
        const uint8_t *src_ptr = (const uint8_t *)buffer;
        wrote_hw = true;

        while (rem > 0) {
            size_t chunk = (rem > HW_BUFFER_FRAMES) ? HW_BUFFER_FRAMES : rem;
            convert_to_s16_stereo(src_ptr, out->format, ch, chunk, gl, gr, out->conv_buf);

            struct snd_xferi xfer;
            memset(&xfer, 0, sizeof(xfer));
            xfer.buf = out->conv_buf;
            xfer.frames = (snd_pcm_uframes_t)chunk;

            if (ioctl(adev->shared_out_fd, SNDRV_PCM_IOCTL_WRITEI_FRAMES, &xfer) < 0) {
                /* 注意：主线 q6asm-dai 在 STOPPED 状态直接调用 PREPARE 会泄漏 ADSP 会话返回 0x9，必须 close 后完整重开 */
                int err = errno;
                ioctl(adev->shared_out_fd, SNDRV_PCM_IOCTL_DROP, 0);
                close(adev->shared_out_fd);
                adev->shared_out_fd = open_alsa_pcm("/dev/snd/pcmC0D0p", false);
                if (adev->shared_out_fd >= 0 &&
                    ioctl(adev->shared_out_fd, SNDRV_PCM_IOCTL_WRITEI_FRAMES, &xfer) == 0) {
                    src_ptr += chunk * fsz;
                    rem -= chunk;
                    continue;
                }
                ALOGW("ALSA playback write failed (%s), switching to timed fallback", strerror(err));
                if (adev->shared_out_fd >= 0) {
                    close(adev->shared_out_fd);
                    adev->shared_out_fd = -1;
                }
                wrote_hw = false;
                break;
            }
            src_ptr += chunk * fsz;
            rem -= chunk;
        }
    }
    pthread_mutex_unlock(&adev->out_pcm_lock);

    out->rendered_frames += total_frames;
    pthread_mutex_unlock(&out->lock);

    if (!wrote_hw) {
        useconds_t us = (useconds_t)((total_frames * 1000000ULL) / out->sample_rate);
        if (us > 0) usleep(us);
    }
    return (ssize_t)bytes;
}

static int out_get_render_position(const audio_stream_out_t *s, uint32_t *dsp_frames) {
    if (!dsp_frames) return -EINVAL;
    const elish_stream_out_t *out = (const elish_stream_out_t *)s;
    *dsp_frames = (uint32_t)(out->rendered_frames & 0xffffffffULL);
    return 0;
}

static int out_get_next_write_timestamp(const audio_stream_out_t *s, int64_t *timestamp) {
    (void)s; (void)timestamp;
    return -ENOSYS;
}

static int out_get_presentation_position(const audio_stream_out_t *s,
                                         uint64_t *frames, struct timespec *timestamp) {
    if (!frames || !timestamp) return -EINVAL;
    const elish_stream_out_t *out = (const elish_stream_out_t *)s;
    *frames = out->rendered_frames;
    clock_gettime(CLOCK_MONOTONIC, timestamp);
    return 0;
}

/* ---- Input Stream 方法 ---- */

static uint32_t in_get_sample_rate(const audio_stream_t *s) {
    return ((const elish_stream_in_t *)s)->sample_rate;
}

static int in_set_sample_rate(audio_stream_t *s, uint32_t rate) {
    (void)s; (void)rate;
    return -ENOSYS;
}

static size_t in_get_buffer_size(const audio_stream_t *s) {
    const elish_stream_in_t *in = (const elish_stream_in_t *)s;
    size_t frames = ((size_t)in->sample_rate * 20U) / 1000U; /* 20ms */
    if (frames < 160) frames = 160;
    return frames * in_frame_size(in);
}

static audio_channel_mask_t in_get_channels(const audio_stream_t *s) {
    return ((const elish_stream_in_t *)s)->channel_mask;
}

static audio_format_t in_get_format(const audio_stream_t *s) {
    return ((const elish_stream_in_t *)s)->format;
}

static int in_set_format(audio_stream_t *s, audio_format_t format) {
    (void)s; (void)format;
    return -ENOSYS;
}

static int in_standby(audio_stream_t *s) {
    elish_stream_in_t *in = (elish_stream_in_t *)s;
    pthread_mutex_lock(&in->lock);
    if (!in->standby) {
        if (in->pcm_fd >= 0) {
            ioctl(in->pcm_fd, SNDRV_PCM_IOCTL_DROP, 0);
            close(in->pcm_fd);
            in->pcm_fd = -1;
        }
        in->standby = true;
    }
    pthread_mutex_unlock(&in->lock);
    return 0;
}

static int in_dump(const audio_stream_t *s, int fd) {
    (void)s; (void)fd;
    return 0;
}

static audio_devices_t in_get_device(const audio_stream_t *s) {
    return ((const elish_stream_in_t *)s)->devices;
}

static int in_set_device(audio_stream_t *s, audio_devices_t device) {
    ((elish_stream_in_t *)s)->devices = device;
    return 0;
}

static int in_set_parameters(audio_stream_t *s, const char *kv_pairs) {
    (void)s; (void)kv_pairs;
    return 0;
}

static char *in_get_parameters(const audio_stream_t *s, const char *keys) {
    (void)s; (void)keys;
    return strdup("");
}

static int in_set_gain(audio_stream_in_t *s, float gain) {
    (void)s; (void)gain;
    return 0;
}

static uint32_t in_get_input_frames_lost(audio_stream_in_t *s) {
    (void)s;
    return 0;
}

static int in_get_capture_position(const audio_stream_in_t *s, int64_t *frames, int64_t *time) {
    if (!frames || !time) return -EINVAL;
    const elish_stream_in_t *in = (const elish_stream_in_t *)s;
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    *frames = (int64_t)in->captured_frames;
    *time = (int64_t)ts.tv_sec * 1000000000LL + (int64_t)ts.tv_nsec;
    return 0;
}

static ssize_t in_read(audio_stream_in_t *s, void *buffer, size_t bytes) {
    elish_stream_in_t *in = (elish_stream_in_t *)s;
    size_t fsz = in_frame_size(in);
    if (fsz == 0 || bytes == 0) return 0;
    size_t req_frames = bytes / fsz;
    uint32_t out_ch = (in->channel_mask == AUDIO_CHANNEL_IN_MONO) ? 1U : 2U;

    pthread_mutex_lock(&in->lock);
    if (in->standby) {
        in->standby = false;
        in->pcm_fd = open_alsa_pcm("/dev/snd/pcmC0D1c", true);
    }

    bool got_hw = false;
    if (in->pcm_fd >= 0 && !in->dev->mic_mute) {
        size_t hw_frames = ((uint64_t)req_frames * HW_RATE + in->sample_rate - 1) / in->sample_rate;
        if (hw_frames > HW_BUFFER_FRAMES) hw_frames = HW_BUFFER_FRAMES;

        struct pollfd pfd = { .fd = in->pcm_fd, .events = POLLIN, .revents = 0 };
        /* 若流尚未启动，先发一次非阻塞 READI 触发 start_threshold=1 */
        struct snd_xferi xfer;
        memset(&xfer, 0, sizeof(xfer));
        xfer.buf = in->hw_buf;
        xfer.frames = (snd_pcm_uframes_t)hw_frames;

        int rc = ioctl(in->pcm_fd, SNDRV_PCM_IOCTL_READI_FRAMES, &xfer);
        if (rc < 0 && errno == EAGAIN) {
            if (poll(&pfd, 1, 60) > 0 && (pfd.revents & POLLIN)) {
                rc = ioctl(in->pcm_fd, SNDRV_PCM_IOCTL_READI_FRAMES, &xfer);
            }
        }
        if (rc < 0 && (errno == EPIPE || errno == ESTRPIPE)) {
            ioctl(in->pcm_fd, SNDRV_PCM_IOCTL_PREPARE, 0);
            rc = ioctl(in->pcm_fd, SNDRV_PCM_IOCTL_READI_FRAMES, &xfer);
        }

        if (rc == 0 && xfer.result > 0) {
            int16_t *dst16 = (int16_t *)buffer;
            size_t avail = (size_t)xfer.result;
            for (size_t i = 0; i < req_frames; ++i) {
                size_t si = (i * avail) / req_frames;
                if (si >= avail) si = avail - 1;
                int16_t l = in->hw_buf[si * 2 + 0];
                int16_t r = in->hw_buf[si * 2 + 1];
                if (out_ch == 1) {
                    dst16[i] = (int16_t)(((int32_t)l + (int32_t)r) / 2);
                } else {
                    dst16[i * 2 + 0] = l;
                    dst16[i * 2 + 1] = r;
                }
            }
            got_hw = true;
        } else if (rc < 0 && errno != EAGAIN) {
            close(in->pcm_fd);
            in->pcm_fd = -1;
        }
    }

    in->captured_frames += req_frames;
    pthread_mutex_unlock(&in->lock);

    if (!got_hw) {
        memset(buffer, 0, bytes);
        useconds_t us = (useconds_t)((req_frames * 1000000ULL) / in->sample_rate);
        if (us > 0) usleep(us);
    }
    return (ssize_t)bytes;
}

/* ---- Audio HW Device 方法 ---- */

static int adev_init_check(const audio_hw_device_t *dev) {
    (void)dev;
    return 0;
}

static int adev_set_voice_volume(audio_hw_device_t *dev, float volume) {
    elish_audio_device_t *adev = (elish_audio_device_t *)dev;
    if (volume < 0.0f) volume = 0.0f;
    if (volume > 1.0f) volume = 1.0f;
    adev->voice_vol = volume;
    return 0;
}

static int adev_set_master_volume(audio_hw_device_t *dev, float volume) {
    elish_audio_device_t *adev = (elish_audio_device_t *)dev;
    if (volume < 0.0f) volume = 0.0f;
    if (volume > 1.0f) volume = 1.0f;
    adev->master_vol = volume;
    return 0;
}

static int adev_get_master_volume(audio_hw_device_t *dev, float *volume) {
    if (!volume) return -EINVAL;
    *volume = ((elish_audio_device_t *)dev)->master_vol;
    return 0;
}

static int adev_set_master_mute(audio_hw_device_t *dev, bool mute) {
    ((elish_audio_device_t *)dev)->master_mute = mute;
    return 0;
}

static int adev_get_master_mute(audio_hw_device_t *dev, bool *mute) {
    if (!mute) return -EINVAL;
    *mute = ((elish_audio_device_t *)dev)->master_mute;
    return 0;
}

static int adev_set_mode(audio_hw_device_t *dev, audio_mode_t mode) {
    ((elish_audio_device_t *)dev)->mode = mode;
    return 0;
}

static int adev_set_mic_mute(audio_hw_device_t *dev, bool state) {
    ((elish_audio_device_t *)dev)->mic_mute = state;
    return 0;
}

static int adev_get_mic_mute(const audio_hw_device_t *dev, bool *state) {
    if (!state) return -EINVAL;
    *state = ((const elish_audio_device_t *)dev)->mic_mute;
    return 0;
}

static int adev_set_parameters(audio_hw_device_t *dev, const char *kv_pairs) {
    (void)dev; (void)kv_pairs;
    return 0;
}

static char *adev_get_parameters(const audio_hw_device_t *dev, const char *keys) {
    (void)dev; (void)keys;
    return strdup("");
}

static size_t adev_get_input_buffer_size(const audio_hw_device_t *dev, const audio_config_t *config) {
    (void)dev;
    if (!config) return 0;
    uint32_t sr = config->sample_rate ? config->sample_rate : HW_RATE;
    uint32_t ch = (config->channel_mask == AUDIO_CHANNEL_IN_MONO) ? 1U : 2U;
    size_t frames = (sr * 20U) / 1000U;
    if (frames < 160) frames = 160;
    return frames * ch * sizeof(int16_t);
}

static int adev_open_output_stream(audio_hw_device_t *dev, audio_io_handle_t handle,
                                   audio_devices_t devices, audio_output_flags_t flags,
                                   audio_config_t *config, audio_stream_out_t **stream_out,
                                   const char *address) {
    (void)handle; (void)flags; (void)address;
    if (!stream_out) return -EINVAL;
    *stream_out = NULL;

    /* 拒绝压缩直通流 (AUDIO_OUTPUT_FLAG_COMPRESS_OFFLOAD=0x10 或非 PCM 格式)，强制系统走软件解码到 48kHz PCM */
    if ((flags & 0x10U) != 0 || (config && (config->format & 0xff000000U) != 0)) {
        return -ENOSYS;
    }

    elish_stream_out_t *out = calloc(1, sizeof(*out));
    if (!out) return -ENOMEM;

    pthread_mutex_init(&out->lock, NULL);
    out->dev = (elish_audio_device_t *)dev;
    out->pcm_fd = -1;
    out->standby = true;
    out->vol_l = 1.0f;
    out->vol_r = 1.0f;
    out->devices = devices;
    out->sample_rate = HW_RATE;
    out->channel_mask = (config && config->channel_mask) ? config->channel_mask : AUDIO_CHANNEL_OUT_STEREO;
    out->format = (config && config->format != AUDIO_FORMAT_DEFAULT)
                      ? config->format
                      : AUDIO_FORMAT_PCM_16_BIT;

    if (config) {
        config->sample_rate = out->sample_rate;
        config->channel_mask = out->channel_mask;
        config->format = out->format;
    }

    out->stream.common.get_sample_rate = out_get_sample_rate;
    out->stream.common.set_sample_rate = out_set_sample_rate;
    out->stream.common.get_buffer_size = out_get_buffer_size;
    out->stream.common.get_channels = out_get_channels;
    out->stream.common.get_format = out_get_format;
    out->stream.common.set_format = out_set_format;
    out->stream.common.standby = out_standby;
    out->stream.common.dump = out_dump;
    out->stream.common.get_device = out_get_device;
    out->stream.common.set_device = out_set_device;
    out->stream.common.set_parameters = out_set_parameters;
    out->stream.common.get_parameters = out_get_parameters;
    out->stream.common.add_audio_effect = out_add_remove_effect;
    out->stream.common.remove_audio_effect = out_add_remove_effect;

    out->stream.get_latency = out_get_latency;
    out->stream.set_volume = out_set_volume;
    out->stream.write = out_write;
    out->stream.get_render_position = out_get_render_position;
    out->stream.get_next_write_timestamp = out_get_next_write_timestamp;
    out->stream.get_presentation_position = out_get_presentation_position;

    /* 提前尝试初始化一次 ALSA 混音器路由 */
    configure_alsa_mixer(true, false);

    *stream_out = &out->stream;
    ALOGI("open_output_stream: rate=%u ch_mask=0x%x fmt=0x%x",
          out->sample_rate, out->channel_mask, out->format);
    return 0;
}

static void adev_close_output_stream(audio_hw_device_t *dev, audio_stream_out_t *stream) {
    (void)dev;
    if (!stream) return;
    elish_stream_out_t *out = (elish_stream_out_t *)stream;
    out_standby(&stream->common);
    pthread_mutex_destroy(&out->lock);
    free(out);
}

static int adev_open_input_stream(audio_hw_device_t *dev, audio_io_handle_t handle,
                                  audio_devices_t devices, audio_config_t *config,
                                  audio_stream_in_t **stream_in, audio_input_flags_t flags,
                                  const char *address, audio_source_t source) {
    (void)handle; (void)flags; (void)address; (void)source;
    if (!stream_in) return -EINVAL;
    *stream_in = NULL;

    elish_stream_in_t *in = calloc(1, sizeof(*in));
    if (!in) return -ENOMEM;

    pthread_mutex_init(&in->lock, NULL);
    in->dev = (elish_audio_device_t *)dev;
    in->pcm_fd = -1;
    in->standby = true;
    in->devices = devices;
    in->sample_rate = (config && config->sample_rate >= 8000 && config->sample_rate <= 48000)
                          ? config->sample_rate
                          : HW_RATE;
    in->channel_mask = (config && config->channel_mask == AUDIO_CHANNEL_IN_MONO)
                           ? AUDIO_CHANNEL_IN_MONO
                           : AUDIO_CHANNEL_IN_STEREO;
    in->format = AUDIO_FORMAT_PCM_16_BIT;

    if (config) {
        config->sample_rate = in->sample_rate;
        config->channel_mask = in->channel_mask;
        config->format = in->format;
    }

    in->stream.common.get_sample_rate = in_get_sample_rate;
    in->stream.common.set_sample_rate = in_set_sample_rate;
    in->stream.common.get_buffer_size = in_get_buffer_size;
    in->stream.common.get_channels = in_get_channels;
    in->stream.common.get_format = in_get_format;
    in->stream.common.set_format = in_set_format;
    in->stream.common.standby = in_standby;
    in->stream.common.dump = in_dump;
    in->stream.common.get_device = in_get_device;
    in->stream.common.set_device = in_set_device;
    in->stream.common.set_parameters = in_set_parameters;
    in->stream.common.get_parameters = in_get_parameters;
    in->stream.common.add_audio_effect = out_add_remove_effect;
    in->stream.common.remove_audio_effect = out_add_remove_effect;

    in->stream.set_gain = in_set_gain;
    in->stream.read = in_read;
    in->stream.get_input_frames_lost = in_get_input_frames_lost;
    in->stream.get_capture_position = in_get_capture_position;

    configure_alsa_mixer(false, true);

    *stream_in = &in->stream;
    ALOGI("open_input_stream: rate=%u ch_mask=0x%x fmt=0x%x",
          in->sample_rate, in->channel_mask, in->format);
    return 0;
}

static void adev_close_input_stream(audio_hw_device_t *dev, audio_stream_in_t *stream) {
    (void)dev;
    if (!stream) return;
    elish_stream_in_t *in = (elish_stream_in_t *)stream;
    in_standby(&stream->common);
    pthread_mutex_destroy(&in->lock);
    free(in);
}

static int adev_dump(const audio_hw_device_t *dev, int fd) {
    (void)dev; (void)fd;
    return 0;
}

static int adev_close(hw_device_t *device) {
    if (!device) return 0;
    elish_audio_device_t *adev = (elish_audio_device_t *)device;
    pthread_mutex_lock(&adev->out_pcm_lock);
    if (adev->shared_out_fd >= 0) {
        ioctl(adev->shared_out_fd, SNDRV_PCM_IOCTL_DROP, 0);
        close(adev->shared_out_fd);
        adev->shared_out_fd = -1;
    }
    pthread_mutex_unlock(&adev->out_pcm_lock);
    pthread_mutex_destroy(&adev->out_pcm_lock);
    pthread_mutex_destroy(&adev->lock);
    free(adev);
    return 0;
}

static int adev_open(const hw_module_t *module, const char *name, hw_device_t **device) {
    if (!name || strcmp(name, AUDIO_HARDWARE_INTERFACE) != 0 || !device) {
        return -EINVAL;
    }

    elish_audio_device_t *adev = calloc(1, sizeof(*adev));
    if (!adev) return -ENOMEM;

    pthread_mutex_init(&adev->lock, NULL);
    pthread_mutex_init(&adev->out_pcm_lock, NULL);
    adev->shared_out_fd = -1;
    adev->master_vol = 1.0f;
    adev->voice_vol = 1.0f;

    adev->hw.common.tag = HARDWARE_DEVICE_TAG;
    adev->hw.common.version = AUDIO_DEVICE_API_VERSION_2_0;
    adev->hw.common.module = (hw_module_t *)module;
    adev->hw.common.close = adev_close;

    adev->hw.init_check = adev_init_check;
    adev->hw.set_voice_volume = adev_set_voice_volume;
    adev->hw.set_master_volume = adev_set_master_volume;
    adev->hw.get_master_volume = adev_get_master_volume;
    adev->hw.set_mode = adev_set_mode;
    adev->hw.set_mic_mute = adev_set_mic_mute;
    adev->hw.get_mic_mute = adev_get_mic_mute;
    adev->hw.set_parameters = adev_set_parameters;
    adev->hw.get_parameters = adev_get_parameters;
    adev->hw.get_input_buffer_size = adev_get_input_buffer_size;
    adev->hw.open_output_stream = adev_open_output_stream;
    adev->hw.close_output_stream = adev_close_output_stream;
    adev->hw.open_input_stream = adev_open_input_stream;
    adev->hw.close_input_stream = adev_close_input_stream;
    adev->hw.dump = adev_dump;
    adev->hw.set_master_mute = adev_set_master_mute;
    adev->hw.get_master_mute = adev_get_master_mute;

    *device = &adev->hw.common;
    ALOGI("elish618 mainline ALSA Audio Primary HAL opened");
    return 0;
}

static hw_module_methods_t g_audio_module_methods = {
    .open = adev_open,
};

__attribute__((visibility("default")))
audio_module_t HMI = {
    .common = {
        .tag = HARDWARE_MODULE_TAG,
        .module_api_version = AUDIO_MODULE_API_VERSION_0_1,
        .hal_api_version = HARDWARE_HAL_API_VERSION,
        .id = AUDIO_HARDWARE_MODULE_ID,
        .name = "Xiaomi elish Linux 6.18.32 Mainline ALSA Audio HAL",
        .author = "elish-6.18.32",
        .methods = &g_audio_module_methods,
        .dso = NULL,
        .reserved = {0},
    },
};
