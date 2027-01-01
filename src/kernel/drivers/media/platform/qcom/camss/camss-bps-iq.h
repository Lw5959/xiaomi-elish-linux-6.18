/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Qualcomm CAMSS BPS IQ Default & Passthrough Parameters
 *
 * 对应 CAMERA_ICP.elf DWARF _BpsIQSettings (0x40c 字节)，供最小直通 demosaic 管线使用。
 */

#ifndef __CAMSS_BPS_IQ_H__
#define __CAMSS_BPS_IQ_H__

#include <linux/string.h>
#include <linux/types.h>

#define BPS_IQ_SETTINGS_SIZE		0x40cU

struct bps_iq_config {
	u32 width;
	u32 height;
	u32 bayer_pattern;
	u16 bls_offset;
	u16 gain_r;	/* Q10 (1024 = 1.0x) */
	u16 gain_gr;
	u16 gain_gb;
	u16 gain_b;
	bool passthrough;
};

static inline void bps_iq_init_passthrough(struct bps_iq_config *iq)
{
	memset(iq, 0, sizeof(*iq));
	iq->gain_r = 1024;
	iq->gain_gr = 1024;
	iq->gain_gb = 1024;
	iq->gain_b = 1024;
	iq->passthrough = true;
}

#endif /* __CAMSS_BPS_IQ_H__ */
