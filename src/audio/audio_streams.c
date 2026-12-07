/*
 * audio_streams.c — Audio HAL 输出流 (`out_*`) 与输入流 (`in_*`) 状态机、软件音量与重采样实现
 */

#include "audio_hal_internal.h"

/* ---- Output Stream 方法 ---- */

uint32_t out_get_sample_rate(const audio_stream_t *s) {
    const elish_stream_out_t *out = (const elish_stream_out_t *)s;
    return out->sample_rate;
}

int out_set_sample_rate(audio_stream_t *s, uint32_t rate) {
    (void)s;
    return (rate == HW_RATE) ? 0 : -ENOSYS;
}

size_t out_get_buffer_size(const audio_stream_t *s) {
    const elish_stream_out_t *out = (const elish_stream_out_t *)s;
    return HW_PERIOD_FRAMES * out_frame_size(out);
}

audio_channel_mask_t out_get_channels(const audio_stream_t *s) {
    const elish_stream_out_t *out = (const elish_stream_out_t *)s;
    return out->channel_mask;
}

audio_format_t out_get_format(const audio_stream_t *s) {
    const elish_stream_out_t *out = (const elish_stream_out_t *)s;
    return out->format;
}

int out_set_format(audio_stream_t *s, audio_format_t format) {
    (void)s; (void)format;
    return -ENOSYS;
}

int out_standby(audio_stream_t *s) {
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

int out_dump(const audio_stream_t *s, int fd) {
    (void)s; (void)fd;
    return 0;
}

audio_devices_t out_get_device(const audio_stream_t *s) {
    return ((const elish_stream_out_t *)s)->devices;
}

int out_set_device(audio_stream_t *s, audio_devices_t device) {
    elish_stream_out_t *out = (elish_stream_out_t *)s;
    out->devices = device;
    configure_playback_route((device & AUDIO_DEVICE_OUT_WIRED_MASK) != 0);
    return 0;
}

int out_set_parameters(audio_stream_t *s, const char *kv_pairs) {
    elish_stream_out_t *out = (elish_stream_out_t *)s;
    if (kv_pairs) {
        const char *p = strstr(kv_pairs, "routing=");
        if (p) {
            unsigned long dev = strtoul(p + 8, NULL, 0);
            if (dev != 0) {
                out->devices = (audio_devices_t)dev;
                configure_playback_route((out->devices & AUDIO_DEVICE_OUT_WIRED_MASK) != 0);
            }
        }
    }
    return 0;
}

char *out_get_parameters(const audio_stream_t *s, const char *keys) {
    (void)s; (void)keys;
    return strdup("");
}

int out_add_remove_effect(const audio_stream_t *s, void *effect) {
    (void)s; (void)effect;
    return 0;
}

uint32_t out_get_latency(const audio_stream_out_t *s) {
    (void)s;
    return (HW_BUFFER_FRAMES * 1000U) / HW_RATE; /* 80ms */
}

int out_set_volume(audio_stream_out_t *s, float left, float right) {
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

ssize_t out_write(audio_stream_out_t *s, const void *buffer, size_t bytes) {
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
        configure_playback_route((out->devices & AUDIO_DEVICE_OUT_WIRED_MASK) != 0);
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

int out_get_render_position(const audio_stream_out_t *s, uint32_t *dsp_frames) {
    if (!dsp_frames) return -EINVAL;
    const elish_stream_out_t *out = (const elish_stream_out_t *)s;
    *dsp_frames = (uint32_t)(out->rendered_frames & 0xffffffffULL);
    return 0;
}

int out_get_next_write_timestamp(const audio_stream_out_t *s, int64_t *timestamp) {
    (void)s; (void)timestamp;
    return -ENOSYS;
}

int out_get_presentation_position(const audio_stream_out_t *s,
                                 uint64_t *frames, struct timespec *timestamp) {
    if (!frames || !timestamp) return -EINVAL;
    const elish_stream_out_t *out = (const elish_stream_out_t *)s;
    *frames = out->rendered_frames;
    clock_gettime(CLOCK_MONOTONIC, timestamp);
    return 0;
}

/* ---- Input Stream 方法 ---- */

uint32_t in_get_sample_rate(const audio_stream_t *s) {
    return ((const elish_stream_in_t *)s)->sample_rate;
}

int in_set_sample_rate(audio_stream_t *s, uint32_t rate) {
    (void)s; (void)rate;
    return -ENOSYS;
}

size_t in_get_buffer_size(const audio_stream_t *s) {
    const elish_stream_in_t *in = (const elish_stream_in_t *)s;
    size_t frames = ((size_t)in->sample_rate * 20U) / 1000U; /* 20ms */
    if (frames < 160) frames = 160;
    return frames * in_frame_size(in);
}

audio_channel_mask_t in_get_channels(const audio_stream_t *s) {
    return ((const elish_stream_in_t *)s)->channel_mask;
}

audio_format_t in_get_format(const audio_stream_t *s) {
    return ((const elish_stream_in_t *)s)->format;
}

int in_set_format(audio_stream_t *s, audio_format_t format) {
    (void)s; (void)format;
    return -ENOSYS;
}

int in_standby(audio_stream_t *s) {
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

int in_dump(const audio_stream_t *s, int fd) {
    (void)s; (void)fd;
    return 0;
}

audio_devices_t in_get_device(const audio_stream_t *s) {
    return ((const elish_stream_in_t *)s)->devices;
}

int in_set_device(audio_stream_t *s, audio_devices_t device) {
    ((elish_stream_in_t *)s)->devices = device;
    return 0;
}

int in_set_parameters(audio_stream_t *s, const char *kv_pairs) {
    (void)s; (void)kv_pairs;
    return 0;
}

char *in_get_parameters(const audio_stream_t *s, const char *keys) {
    (void)s; (void)keys;
    return strdup("");
}

int in_set_gain(audio_stream_in_t *s, float gain) {
    (void)s; (void)gain;
    return 0;
}

uint32_t in_get_input_frames_lost(audio_stream_in_t *s) {
    (void)s;
    return 0;
}

int in_get_capture_position(const audio_stream_in_t *s, int64_t *frames, int64_t *time) {
    if (!frames || !time) return -EINVAL;
    const elish_stream_in_t *in = (const elish_stream_in_t *)s;
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    *frames = (int64_t)in->captured_frames;
    *time = (int64_t)ts.tv_sec * 1000000000LL + (int64_t)ts.tv_nsec;
    return 0;
}

ssize_t in_read(audio_stream_in_t *s, void *buffer, size_t bytes) {
    elish_stream_in_t *in = (elish_stream_in_t *)s;
    size_t fsz = in_frame_size(in);
    if (fsz == 0 || bytes == 0) return 0;
    size_t req_frames = bytes / fsz;
    uint32_t out_ch = (in->channel_mask == AUDIO_CHANNEL_IN_MONO) ? 1U : 2U;

    pthread_mutex_lock(&in->lock);
    if (in->standby || in->pcm_fd < 0) {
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
            /* 与播放通路一致：主线 q6asm-dai 遇到 XRUN/挂起必须 close 后完整重开，避免直接 PREPARE 泄漏 ADSP 会话 */
            ioctl(in->pcm_fd, SNDRV_PCM_IOCTL_DROP, 0);
            close(in->pcm_fd);
            in->pcm_fd = open_alsa_pcm("/dev/snd/pcmC0D1c", true);
            if (in->pcm_fd >= 0) {
                rc = ioctl(in->pcm_fd, SNDRV_PCM_IOCTL_READI_FRAMES, &xfer);
                if (rc < 0 && errno == EAGAIN) {
                    pfd.fd = in->pcm_fd;
                    pfd.revents = 0;
                    if (poll(&pfd, 1, 60) > 0 && (pfd.revents & POLLIN)) {
                        rc = ioctl(in->pcm_fd, SNDRV_PCM_IOCTL_READI_FRAMES, &xfer);
                    }
                }
            }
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
            ALOGW("ALSA capture read failed (%s), resetting pcmC0D1c", strerror(errno));
            if (in->pcm_fd >= 0) {
                ioctl(in->pcm_fd, SNDRV_PCM_IOCTL_DROP, 0);
                close(in->pcm_fd);
                in->pcm_fd = -1;
            }
            in->standby = true;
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
