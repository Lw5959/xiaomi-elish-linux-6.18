// SPDX-License-Identifier: GPL-2.0-only
/*
 * Qualcomm CAMSS BPS HFI Command Buffer Builder
 *
 * 在 ICP 共享 SMMU 域中分配并组装 DWARF 对齐的 _BpsConfigIo (0x348)
 * 与 _BpsFrameProcess (0x938) / _BpsIQSettings (0x40c) 命令缓冲。
 */

#include <linux/io.h>
#include <linux/slab.h>
#include <linux/string.h>

#include "camss-bps-cmd.h"
#include "camss-icp-hfi-frame.h"

#define BPS_CDM_SCRATCH_SIZE		SZ_16K
#define BPS_SLAB_CFG_OFF		0x0000U
#define BPS_SLAB_FP_OFF			0x1000U
#define BPS_SLAB_IQ_OFF			0x2000U
#define BPS_SLAB_CDM_OFF		0x3000U
#define BPS_SLAB_TOTAL_SIZE		SZ_64K

struct bps_cmd_bufs {
	struct icp_dma_buf slab;
};

struct bps_cmd_bufs *bps_cmd_bufs_alloc(struct camss_icp *icp)
{
	struct bps_cmd_bufs *bufs;
	int ret;

	bufs = kzalloc(sizeof(*bufs), GFP_KERNEL);
	if (!bufs)
		return NULL;

	/* 整块 64KB 连续缓冲，便于通过单次 HFI MEM_MAP 注册到 A5 页表 */
	ret = icp_dma_alloc(icp, &bufs->slab, BPS_SLAB_TOTAL_SIZE);
	if (ret) {
		kfree(bufs);
		return NULL;
	}

	return bufs;
}

void bps_cmd_bufs_free(struct camss_icp *icp, struct bps_cmd_bufs *bufs)
{
	if (!bufs)
		return;

	icp_dma_free(icp, &bufs->slab);
	kfree(bufs);
}

int bps_build_config_io_cmd(struct bps_cmd_bufs *bufs,
			    u32 width, u32 height,
			    u32 bayer_pattern,
			    u32 input_stride, u32 output_stride,
			    u64 user_arg)
{
	struct hfi_bps_config_io *cfg;
	struct hfi_image_descriptor *in_img, *out_img;

	if (!bufs || !width || !height)
		return -EINVAL;

	cfg = (struct hfi_bps_config_io *)((u8 *)bufs->slab.vaddr + BPS_SLAB_CFG_OFF);
	memset(cfg, 0, sizeof(*cfg));

	/* Raw Bayer 10-bit 输入 */
	in_img = &cfg->cmd_data.images[HFI_BPS_INPUT_IMAGE];
	in_img->info.format = HFI_IMAGE_FORMAT_BAYER_10;
	in_img->info.dimensions.width_pixels = width;
	in_img->info.dimensions.height_lines = height;
	in_img->info.bayer_order = bayer_pattern;
	in_img->info.pixel_packing_alignment = HFI_PIXEL_LSB_ALIGNED;
	in_img->buffer_layout[0].buffer_stride = input_stride;
	in_img->buffer_layout[0].buffer_height = height;

	/* Linear NV12 全分辨率输出 */
	out_img = &cfg->cmd_data.images[HFI_BPS_OUTPUT_IMAGE_FULL];
	out_img->info.format = HFI_IMAGE_FORMAT_LINEAR_NV12;
	out_img->info.dimensions.width_pixels = width;
	out_img->info.dimensions.height_lines = height;
	out_img->buffer_layout[0].buffer_stride = output_stride;
	out_img->buffer_layout[0].buffer_height = height;
	out_img->buffer_layout[1].buffer_stride = output_stride;
	out_img->buffer_layout[1].buffer_height = height / 2;

	cfg->cmd_data.secure_mode = 0;
	cfg->user_arg = user_arg;
	wmb();
	return 0;
}

int bps_build_frame_cmd(struct bps_cmd_bufs *bufs,
			u32 frame_id,
			u32 width, u32 height,
			u32 bayer_pattern,
			dma_addr_t input_iova, u32 input_stride, u32 input_size,
			dma_addr_t output_y_iova, dma_addr_t output_uv_iova,
			u32 output_stride, u32 output_size,
			const struct bps_iq_config *iq,
			u64 user_arg)
{
	struct hfi_bps_frame_process *fp;
	struct hfi_bps_frame_set *fs;

	if (!bufs || !input_iova || !output_y_iova)
		return -EINVAL;

	(void)width;
	(void)height;
	(void)bayer_pattern;
	(void)input_stride;
	(void)input_size;
	(void)output_stride;
	(void)output_size;
	(void)iq;

	/* 写入全零直通 IQ 结构（固件对零参数段自动走默认旁路） */
	memset((u8 *)bufs->slab.vaddr + BPS_SLAB_IQ_OFF, 0, BPS_IQ_SETTINGS_SIZE);

	fp = (struct hfi_bps_frame_process *)((u8 *)bufs->slab.vaddr + BPS_SLAB_FP_OFF);
	memset(fp, 0, sizeof(*fp));

	fp->cmd_data.max_num_cores = 1;
	fp->cmd_data.target_completion_time_ns = 33000000U;
	fp->cmd_data.cdm_buffer_addr = lower_32_bits(bufs->slab.iova + BPS_SLAB_CDM_OFF);
	fp->cmd_data.cdm_buffer_size = BPS_CDM_SCRATCH_SIZE;
	fp->cmd_data.iq_settings_addr = lower_32_bits(bufs->slab.iova + BPS_SLAB_IQ_OFF);
	fp->cmd_data.request_id = frame_id;
	fp->cmd_data.num_frame_sets_in_batch = 1;

	fs = &fp->cmd_data.frame_sets[0];
	fs->frame_buffers[HFI_BPS_INPUT_IMAGE].buffer_ptr[0] = lower_32_bits(input_iova);
	fs->frame_buffers[HFI_BPS_OUTPUT_IMAGE_FULL].buffer_ptr[0] = lower_32_bits(output_y_iova);
	fs->frame_buffers[HFI_BPS_OUTPUT_IMAGE_FULL].buffer_ptr[1] =
		lower_32_bits(output_uv_iova ?: (output_y_iova + (dma_addr_t)output_stride * height));

	fp->user_arg = user_arg;
	wmb();
	return 0;
}

dma_addr_t bps_get_slab_iova(const struct bps_cmd_bufs *bufs)
{
	return bufs->slab.iova;
}

u32 bps_get_slab_size(const struct bps_cmd_bufs *bufs)
{
	return bufs->slab.size;
}

dma_addr_t bps_get_config_io_iova(const struct bps_cmd_bufs *bufs)
{
	return bufs->slab.iova + BPS_SLAB_CFG_OFF;
}

u32 bps_get_config_io_size(const struct bps_cmd_bufs *bufs)
{
	return sizeof(struct hfi_bps_config_io);
}

dma_addr_t bps_get_cmd_iova(const struct bps_cmd_bufs *bufs)
{
	return bufs->slab.iova + BPS_SLAB_FP_OFF;
}

u32 bps_get_cmd_size(const struct bps_cmd_bufs *bufs)
{
	return sizeof(struct hfi_bps_frame_process);
}
