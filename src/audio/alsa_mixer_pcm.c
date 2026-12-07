/*
 * alsa_mixer_pcm.c — 主线 ALSA 控制面 (`/dev/snd/controlC0`) 路由与 PCM (`/dev/snd/pcmC0D*`) 底层辅助函数
 */

#include "audio_hal_internal.h"

static pthread_mutex_t g_mixer_lock = PTHREAD_MUTEX_INITIALIZER;
static bool g_mixer_playback_ready = false;
static bool g_mixer_headphone_ready = false;
static bool g_mixer_capture_ready = false;
static bool g_playback_use_headphone = false;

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

void configure_playback_route(bool use_headphone) {
    pthread_mutex_lock(&g_mixer_lock);
    int cfd = open("/dev/snd/controlC0", O_RDWR | O_CLOEXEC);
    if (cfd < 0) {
        pthread_mutex_unlock(&g_mixer_lock);
        return;
    }

    if (use_headphone) {
        ctl_set_int(cfd, "TERT_MI2S_RX Audio Mixer MultiMedia1", 0);
        int r_fe = ctl_set_int(cfd, "RX_CODEC_DMA_RX_0 Audio Mixer MultiMedia1", 1);
        if (!g_mixer_headphone_ready) {
            int r_rx0 = ctl_set_enum_str(cfd, "RX_MACRO RX0 MUX", "AIF1_PB");
            int r_rx1 = ctl_set_enum_str(cfd, "RX_MACRO RX1 MUX", "AIF1_PB");
            int r_m0  = ctl_set_enum_str(cfd, "RX INT0_1 MIX1 INP0", "RX0");
            int r_m1  = ctl_set_enum_str(cfd, "RX INT1_1 MIX1 INP0", "RX1");
            ctl_set_enum_str(cfd, "RX INT0 DEM MUX", "CLSH_DSM_OUT");
            ctl_set_enum_str(cfd, "RX INT1 DEM MUX", "CLSH_DSM_OUT");
            ctl_set_int(cfd, "RX_RX0 Digital Volume", 84); /* 0 dB */
            ctl_set_int(cfd, "RX_RX1 Digital Volume", 84);
            int r_hl = ctl_set_int(cfd, "HPHL_RDAC Switch", 1);
            int r_hr = ctl_set_int(cfd, "HPHR_RDAC Switch", 1);
            ctl_set_int(cfd, "HPHL Switch", 1);
            ctl_set_int(cfd, "HPHR Switch", 1);
            ctl_set_int(cfd, "HPHL Volume", 20);
            ctl_set_int(cfd, "HPHR Volume", 20);
            if (r_fe == 0 && r_rx0 == 0 && r_rx1 == 0 && r_m0 == 0 && r_m1 == 0 &&
                r_hl == 0 && r_hr == 0) {
                g_mixer_headphone_ready = true;
                ALOGI("Configured mainline RX-Macro + WCD938x HPHL/HPHR headphone route on MultiMedia1");
            }
        }
    } else {
        ctl_set_int(cfd, "RX_CODEC_DMA_RX_0 Audio Mixer MultiMedia1", 0);
        ctl_set_int(cfd, "TERT_MI2S_RX Audio Mixer MultiMedia1", 1);
    }

    g_playback_use_headphone = use_headphone;
    close(cfd);
    pthread_mutex_unlock(&g_mixer_lock);
}

void configure_alsa_mixer(bool want_playback, bool want_capture) {
    pthread_mutex_lock(&g_mixer_lock);
    if ((!want_playback || g_mixer_playback_ready) &&
        (!want_capture || g_mixer_capture_ready)) {
        if (want_playback || want_capture) {
            int rfd = open("/dev/snd/controlC0", O_RDWR | O_CLOEXEC);
            if (rfd >= 0) {
                if (want_playback) {
                    if (g_playback_use_headphone) {
                        ctl_set_int(rfd, "TERT_MI2S_RX Audio Mixer MultiMedia1", 0);
                        ctl_set_int(rfd, "RX_CODEC_DMA_RX_0 Audio Mixer MultiMedia1", 1);
                    } else {
                        ctl_set_int(rfd, "RX_CODEC_DMA_RX_0 Audio Mixer MultiMedia1", 0);
                        ctl_set_int(rfd, "TERT_MI2S_RX Audio Mixer MultiMedia1", 1);
                    }
                }
                if (want_capture) {
                    ctl_set_int(rfd, "MultiMedia2 Mixer TX_CODEC_DMA_TX_3", 1);
                }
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
        /*
         * 小米平板 5 Pro (elish) 物理麦克风接在 WCD938x 模拟通道 (AMIC1/ADC1 + AMIC5/ADC4)
         * 经 SoundWire swr2 -> LPASS TX-Macro -> TX_CODEC_DMA_TX_3 -> MultiMedia2。
         */
        int r_fe   = ctl_set_int(cfd, "MultiMedia2 Mixer TX_CODEC_DMA_TX_3", 1);
        int r_cap0 = ctl_set_int(cfd, "TX_AIF1_CAP Mixer DEC0", 1);
        int r_cap1 = ctl_set_int(cfd, "TX_AIF1_CAP Mixer DEC1", 1);
        int r_dec0 = ctl_set_enum_str(cfd, "TX DEC0 MUX", "SWR_MIC");
        int r_dec1 = ctl_set_enum_str(cfd, "TX DEC1 MUX", "SWR_MIC");
        int r_sm0  = ctl_set_enum_str(cfd, "TX SMIC MUX0", "ADC0");
        int r_sm1  = ctl_set_enum_str(cfd, "TX SMIC MUX1", "ADC3");
        ctl_set_int(cfd, "TX_DEC0 Volume", 84); /* 0 dB (-84..+40 dB) */
        ctl_set_int(cfd, "TX_DEC1 Volume", 84);

        int r_mux4 = ctl_set_enum_str(cfd, "ADC4 MUX", "INP5");
        int r_mix1 = ctl_set_int(cfd, "ADC1_MIXER Switch", 1);
        int r_mix4 = ctl_set_int(cfd, "ADC4_MIXER Switch", 1);
        ctl_set_int(cfd, "ADC1 Switch", 1);
        ctl_set_int(cfd, "ADC4 Switch", 1);
        ctl_set_int(cfd, "ADC1 Volume", 12); /* 0..20 */
        ctl_set_int(cfd, "ADC4 Volume", 12);

        if (r_fe == 0 && r_cap0 == 0 && r_cap1 == 0 &&
            r_dec0 == 0 && r_dec1 == 0 && r_sm0 == 0 && r_sm1 == 0 &&
            r_mux4 == 0 && r_mix1 == 0 && r_mix4 == 0) {
            g_mixer_capture_ready = true;
            ALOGI("Configured mainline TX-Macro + WCD938x AMIC1/AMIC5 capture route on MultiMedia2");
        } else {
            ALOGW("Capture mixer incomplete: fe=%d tx=(%d,%d,%d,%d,%d,%d) wcd=(%d,%d,%d)",
                  r_fe, r_cap0, r_cap1, r_dec0, r_dec1, r_sm0, r_sm1,
                  r_mux4, r_mix1, r_mix4);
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

int open_alsa_pcm(const char *devnode, bool is_capture) {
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
