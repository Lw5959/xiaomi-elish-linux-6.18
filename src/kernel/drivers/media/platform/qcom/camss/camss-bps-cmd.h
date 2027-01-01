/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Qualcomm CAMSS BPS HFI Command Buffer Builder
 */

#ifndef __CAMSS_BPS_CMD_H__
#define __CAMSS_BPS_CMD_H__

#include <linux/types.h>

#include "camss-bps-iq.h"
#include "camss-icp.h"

struct bps_cmd_bufs;

struct bps_cmd_bufs *bps_cmd_bufs_alloc(struct camss_icp *icp);
void bps_cmd_bufs_free(struct camss_icp *icp, struct bps_cmd_bufs *bufs);

int bps_build_config_io_cmd(struct bps_cmd_bufs *bufs,
			    u32 width, u32 height,
			    u32 bayer_pattern,
			    u32 input_stride, u32 output_stride,
			    u64 user_arg);

int bps_build_frame_cmd(struct bps_cmd_bufs *bufs,
			u32 frame_id,
			u32 width, u32 height,
			u32 bayer_pattern,
			dma_addr_t input_iova, u32 input_stride, u32 input_size,
			dma_addr_t output_y_iova, dma_addr_t output_uv_iova,
			u32 output_stride, u32 output_size,
			const struct bps_iq_config *iq,
			u64 user_arg);

dma_addr_t bps_get_slab_iova(const struct bps_cmd_bufs *bufs);
u32 bps_get_slab_size(const struct bps_cmd_bufs *bufs);
dma_addr_t bps_get_config_io_iova(const struct bps_cmd_bufs *bufs);
u32 bps_get_config_io_size(const struct bps_cmd_bufs *bufs);
dma_addr_t bps_get_cmd_iova(const struct bps_cmd_bufs *bufs);
u32 bps_get_cmd_size(const struct bps_cmd_bufs *bufs);

#endif /* __CAMSS_BPS_CMD_H__ */
