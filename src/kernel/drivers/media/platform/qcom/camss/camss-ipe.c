// SPDX-License-Identifier: GPL-2.0-only
/*
 * Qualcomm CAMSS IPE (Image Processing Engine) V4L2 M2M Driver
 *
 * 兼容 SM8250 Spectra 480 与 X1E80100：管理 IPE 时钟/电源域/带宽，
 * 通过 ICP HFI 下发 DWARF 对齐的 _IpeConfigIo (0x640) 与 _IpeFrameProcess (0x37f8)。
 */

#include <linux/clk.h>
#include <linux/interconnect.h>
#include <linux/io.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/pm_runtime.h>
#include <linux/slab.h>

#include <media/v4l2-device.h>
#include <media/v4l2-ioctl.h>
#include <media/v4l2-mem2mem.h>
#include <media/videobuf2-dma-sg.h>

#include "camss-icp.h"
#include "camss-icp-hfi-frame.h"
#include "camss-ipe.h"

#define IPE_CLK_MAX			6U
#define IPE_CDM_SCRATCH_SIZE		SZ_16K
#define IPE_SLAB_CFG_OFF		0x0000U
#define IPE_SLAB_IQ_OFF			0x1000U
#define IPE_SLAB_FP_OFF			0x2000U
#define IPE_SLAB_CDM_OFF		0x6000U
#define IPE_SLAB_TOTAL_SIZE		SZ_64K

struct ipe_hw_res {
	const char *const *clk_names;
	int num_clks;
	int core_clk_idx;
	unsigned long core_rate;
};

struct ipe_buffer {
	struct v4l2_m2m_buffer m2m;
	dma_addr_t icp_iova[2];
	size_t icp_size[2];
	unsigned int num_mapped;
};

struct ipe_device {
	struct device *dev;
	const struct ipe_hw_res *res;
	void __iomem *base;

	struct clk_bulk_data clocks[IPE_CLK_MAX];
	struct icc_path *icc_mem;
	unsigned int power_ref;

	struct icp_ubwc_cfg ubwc;
	struct camss_icp *icp;

	struct v4l2_device v4l2_dev;
	struct video_device vdev;
	struct v4l2_m2m_dev *m2m_dev;
	struct mutex lock;
};

struct ipe_ctx {
	struct v4l2_fh fh;
	struct ipe_device *ipe;
	struct icp_context *icp_ctx;

	u32 width;
	u32 height;
	u32 frame_id;

	struct icp_dma_buf cmd_slab;
};

static inline struct ipe_buffer *to_ipe_buffer(struct vb2_v4l2_buffer *vbuf)
{
	return container_of(vbuf, struct ipe_buffer, m2m.vb);
}

static int ipe_power_on(struct ipe_device *ipe)
{
	int ret;

	if (ipe->power_ref > 0) {
		ipe->power_ref++;
		return 0;
	}

	ret = pm_runtime_resume_and_get(ipe->dev);
	if (ret < 0)
		return ret;

	if (ipe->icc_mem) {
		ret = icc_set_bw(ipe->icc_mem, 100000, MBps_to_icc(2000));
		if (ret)
			goto err_rpm;
	}

	if (ipe->res->core_clk_idx >= 0 && ipe->res->core_rate)
		clk_set_rate(ipe->clocks[ipe->res->core_clk_idx].clk,
			     ipe->res->core_rate);

	ret = clk_bulk_prepare_enable(ipe->res->num_clks, ipe->clocks);
	if (ret)
		goto err_icc;

	ipe->power_ref = 1;
	return 0;

err_icc:
	if (ipe->icc_mem)
		icc_set_bw(ipe->icc_mem, 0, 0);
err_rpm:
	pm_runtime_put_sync(ipe->dev);
	return ret;
}

static void ipe_power_off(struct ipe_device *ipe)
{
	if (!ipe->power_ref)
		return;

	ipe->power_ref--;
	if (ipe->power_ref > 0)
		return;

	clk_bulk_disable_unprepare(ipe->res->num_clks, ipe->clocks);
	if (ipe->icc_mem)
		icc_set_bw(ipe->icc_mem, 0, 0);
	pm_runtime_put_sync(ipe->dev);
}

static int ipe_alloc_cmd_bufs(struct ipe_ctx *ctx)
{
	return icp_dma_alloc(ctx->ipe->icp, &ctx->cmd_slab, IPE_SLAB_TOTAL_SIZE);
}

static void ipe_free_cmd_bufs(struct ipe_ctx *ctx)
{
	icp_dma_free(ctx->ipe->icp, &ctx->cmd_slab);
}

static void ipe_build_config_io(struct ipe_ctx *ctx)
{
	struct hfi_ipe_config_io *cfg =
		(struct hfi_ipe_config_io *)((u8 *)ctx->cmd_slab.vaddr + IPE_SLAB_CFG_OFF);
	struct hfi_image_descriptor *in_img, *out_img;
	u32 stride = ALIGN(ctx->width, 64);

	memset(cfg, 0, sizeof(*cfg));

	in_img = &cfg->cmd_data.images[HFI_IPE_INPUT_IMAGE_FULL];
	in_img->info.format = HFI_IMAGE_FORMAT_LINEAR_NV12;
	in_img->info.dimensions.width_pixels = ctx->width;
	in_img->info.dimensions.height_lines = ctx->height;
	in_img->buffer_layout[0].buffer_stride = stride;
	in_img->buffer_layout[0].buffer_height = ctx->height;
	in_img->buffer_layout[1].buffer_stride = stride;
	in_img->buffer_layout[1].buffer_height = ctx->height / 2;

	out_img = &cfg->cmd_data.images[HFI_IPE_OUTPUT_IMAGE_DISPLAY];
	*out_img = *in_img;

	cfg->cmd_data.max_batch_size = 1;
	cfg->cmd_data.topology_type = HFI_IPE_TOPOLOGY_NRT_NO_NPS_LTM;
	cfg->user_arg = (u64)ctx->icp_ctx->id;
	wmb();
}

/* ============================================================
 * V4L2 IOCTL
 * ============================================================ */

static int ipe_querycap(struct file *file, void *priv,
			struct v4l2_capability *cap)
{
	strscpy(cap->driver, CAMSS_IPE_NAME, sizeof(cap->driver));
	strscpy(cap->card, "Qualcomm Spectra IPE", sizeof(cap->card));
	return 0;
}

static int ipe_enum_fmt(struct file *file, void *priv, struct v4l2_fmtdesc *f)
{
	if (f->index > 0)
		return -EINVAL;

	f->pixelformat = V4L2_PIX_FMT_NV12M;
	return 0;
}

static void ipe_fill_fmt(const struct ipe_ctx *ctx, struct v4l2_pix_format_mplane *pix)
{
	u32 stride = ALIGN(ctx->width, 64);

	pix->width = ctx->width;
	pix->height = ctx->height;
	pix->pixelformat = V4L2_PIX_FMT_NV12M;
	pix->field = V4L2_FIELD_NONE;
	pix->colorspace = V4L2_COLORSPACE_SRGB;
	pix->num_planes = 2;
	pix->plane_fmt[0].bytesperline = stride;
	pix->plane_fmt[0].sizeimage = stride * ctx->height;
	pix->plane_fmt[1].bytesperline = stride;
	pix->plane_fmt[1].sizeimage = stride * (ctx->height / 2);
}

static int ipe_g_fmt(struct file *file, void *priv, struct v4l2_format *f)
{
	struct ipe_ctx *ctx = container_of(file_to_v4l2_fh(file), struct ipe_ctx, fh);

	ipe_fill_fmt(ctx, &f->fmt.pix_mp);
	return 0;
}

static int ipe_s_fmt(struct file *file, void *priv, struct v4l2_format *f)
{
	struct ipe_ctx *ctx = container_of(file_to_v4l2_fh(file), struct ipe_ctx, fh);

	ctx->width = clamp_t(u32, f->fmt.pix_mp.width, 64, 8192) & ~1U;
	ctx->height = clamp_t(u32, f->fmt.pix_mp.height, 64, 8192) & ~1U;
	ipe_fill_fmt(ctx, &f->fmt.pix_mp);
	return 0;
}

static const struct v4l2_ioctl_ops ipe_ioctl_ops = {
	.vidioc_querycap		= ipe_querycap,
	.vidioc_enum_fmt_vid_cap	= ipe_enum_fmt,
	.vidioc_enum_fmt_vid_out	= ipe_enum_fmt,
	.vidioc_g_fmt_vid_cap_mplane	= ipe_g_fmt,
	.vidioc_g_fmt_vid_out_mplane	= ipe_g_fmt,
	.vidioc_s_fmt_vid_cap_mplane	= ipe_s_fmt,
	.vidioc_s_fmt_vid_out_mplane	= ipe_s_fmt,
	.vidioc_try_fmt_vid_cap_mplane	= ipe_g_fmt,
	.vidioc_try_fmt_vid_out_mplane	= ipe_g_fmt,

	.vidioc_reqbufs			= v4l2_m2m_ioctl_reqbufs,
	.vidioc_querybuf		= v4l2_m2m_ioctl_querybuf,
	.vidioc_qbuf			= v4l2_m2m_ioctl_qbuf,
	.vidioc_dqbuf			= v4l2_m2m_ioctl_dqbuf,
	.vidioc_prepare_buf		= v4l2_m2m_ioctl_prepare_buf,
	.vidioc_create_bufs		= v4l2_m2m_ioctl_create_bufs,
	.vidioc_expbuf			= v4l2_m2m_ioctl_expbuf,

	.vidioc_streamon		= v4l2_m2m_ioctl_streamon,
	.vidioc_streamoff		= v4l2_m2m_ioctl_streamoff,
};

/* ============================================================
 * V4L2 M2M
 * ============================================================ */

static void ipe_unmap_buf(struct ipe_device *ipe, struct ipe_buffer *b)
{
	unsigned int i;

	for (i = 0; i < b->num_mapped; i++) {
		icp_dma_unmap_iova(ipe->icp, b->icp_iova[i], b->icp_size[i]);
		b->icp_iova[i] = 0;
		b->icp_size[i] = 0;
	}
	b->num_mapped = 0;
}

static int ipe_map_buf(struct ipe_device *ipe, struct vb2_v4l2_buffer *vbuf)
{
	struct ipe_buffer *b = to_ipe_buffer(vbuf);
	unsigned int i;
	int ret;

	if (b->num_mapped)
		return 0;

	for (i = 0; i < vbuf->vb2_buf.num_planes && i < ARRAY_SIZE(b->icp_iova); i++) {
		struct sg_table *sgt = vb2_dma_sg_plane_desc(&vbuf->vb2_buf, i);

		if (!sgt) {
			ret = -EINVAL;
			goto err_unmap;
		}
		ret = icp_dma_map_sgt(ipe->icp, sgt, &b->icp_iova[i], &b->icp_size[i]);
		if (ret)
			goto err_unmap;
		b->num_mapped = i + 1;
	}
	return 0;

err_unmap:
	ipe_unmap_buf(ipe, b);
	return ret;
}

static void ipe_frame_done(struct icp_context *icp_ctx, int status)
{
	struct ipe_ctx *ctx = icp_ctx->priv;
	struct vb2_v4l2_buffer *src, *dst;

	src = v4l2_m2m_src_buf_remove(ctx->fh.m2m_ctx);
	dst = v4l2_m2m_dst_buf_remove(ctx->fh.m2m_ctx);

	if (src) {
		ipe_unmap_buf(ctx->ipe, to_ipe_buffer(src));
		v4l2_m2m_buf_done(src, status ? VB2_BUF_STATE_ERROR : VB2_BUF_STATE_DONE);
	}
	if (dst) {
		ipe_unmap_buf(ctx->ipe, to_ipe_buffer(dst));
		if (!status && src)
			dst->vb2_buf.timestamp = src->vb2_buf.timestamp;
		v4l2_m2m_buf_done(dst, status ? VB2_BUF_STATE_ERROR : VB2_BUF_STATE_DONE);
	}

	v4l2_m2m_job_finish(ctx->ipe->m2m_dev, ctx->fh.m2m_ctx);
}

static void ipe_job_abort(void *priv)
{
	struct ipe_ctx *ctx = priv;

	if (ctx->icp_ctx)
		icp_ctx_abort(ctx->icp_ctx);
}

static void ipe_device_run(void *priv)
{
	struct ipe_ctx *ctx = priv;
	struct vb2_v4l2_buffer *src, *dst;
	struct ipe_buffer *src_b, *dst_b;
	struct hfi_ipe_frame_process *fp;
	struct hfi_ipe_frame_set *fs;
	struct icp_frame_request req;
	int ret;

	src = v4l2_m2m_next_src_buf(ctx->fh.m2m_ctx);
	dst = v4l2_m2m_next_dst_buf(ctx->fh.m2m_ctx);
	if (!src || !dst || !ctx->icp_ctx || !ctx->cmd_slab.vaddr) {
		v4l2_m2m_job_finish(ctx->ipe->m2m_dev, ctx->fh.m2m_ctx);
		return;
	}

	ret = ipe_map_buf(ctx->ipe, src);
	if (ret) {
		ipe_frame_done(ctx->icp_ctx, ret);
		return;
	}
	ret = ipe_map_buf(ctx->ipe, dst);
	if (ret) {
		ipe_frame_done(ctx->icp_ctx, ret);
		return;
	}

	src_b = to_ipe_buffer(src);
	dst_b = to_ipe_buffer(dst);

	memset((u8 *)ctx->cmd_slab.vaddr + IPE_SLAB_IQ_OFF, 0, IPE_IQ_SETTINGS_SIZE);
	fp = (struct hfi_ipe_frame_process *)((u8 *)ctx->cmd_slab.vaddr + IPE_SLAB_FP_OFF);
	memset(fp, 0, sizeof(*fp));
	fp->cmd_data.iq_settings_addr = lower_32_bits(ctx->cmd_slab.iova + IPE_SLAB_IQ_OFF);
	fp->cmd_data.cdm_buffer_addr = lower_32_bits(ctx->cmd_slab.iova + IPE_SLAB_CDM_OFF);
	fp->cmd_data.cdm_buffer_size = IPE_CDM_SCRATCH_SIZE;
	fp->cmd_data.max_num_cores = 1;
	fp->cmd_data.target_completion_time_ns = 33000000U;
	fp->cmd_data.request_id = ctx->frame_id++;
	fp->cmd_data.frame_op_mode = 1; /* NON_REAL_TIME_STREAM */
	fp->cmd_data.num_frame_sets_in_batch = 1;

	fs = &fp->cmd_data.frame_sets[0];
	fs->buffers[HFI_IPE_INPUT_IMAGE_FULL].buffer_ptr[0] = lower_32_bits(src_b->icp_iova[0]);
	fs->buffers[HFI_IPE_INPUT_IMAGE_FULL].buffer_ptr[1] = lower_32_bits(src_b->icp_iova[1]);
	fs->buffers[HFI_IPE_OUTPUT_IMAGE_DISPLAY].buffer_ptr[0] = lower_32_bits(dst_b->icp_iova[0]);
	fs->buffers[HFI_IPE_OUTPUT_IMAGE_DISPLAY].buffer_ptr[1] = lower_32_bits(dst_b->icp_iova[1]);
	fp->user_arg = (u64)ctx->icp_ctx->id;
	wmb();

	req.cmdbufs_iova = ctx->cmd_slab.iova + IPE_SLAB_FP_OFF;
	req.cmdbufs_size = sizeof(*fp);
	req.user_cookie = ctx->frame_id;

	ret = icp_ctx_submit_frame(ctx->icp_ctx, &req);
	if (ret)
		ipe_frame_done(ctx->icp_ctx, ret);
}

static const struct v4l2_m2m_ops ipe_m2m_ops = {
	.device_run = ipe_device_run,
	.job_abort = ipe_job_abort,
};

/* ============================================================
 * VB2 队列回调
 * ============================================================ */

static int ipe_queue_setup(struct vb2_queue *vq, unsigned int *nbuffers,
			   unsigned int *nplanes, unsigned int sizes[],
			   struct device *alloc_devs[])
{
	struct ipe_ctx *ctx = vb2_get_drv_priv(vq);
	u32 stride = ALIGN(ctx->width, 64);

	if (*nplanes)
		return *nplanes == 2 ? 0 : -EINVAL;

	*nplanes = 2;
	sizes[0] = stride * ctx->height;
	sizes[1] = stride * (ctx->height / 2);
	return 0;
}

static int ipe_buf_prepare(struct vb2_buffer *vb)
{
	return 0;
}

static void ipe_buf_queue(struct vb2_buffer *vb)
{
	struct vb2_v4l2_buffer *vbuf = to_vb2_v4l2_buffer(vb);
	struct ipe_ctx *ctx = vb2_get_drv_priv(vb->vb2_queue);

	v4l2_m2m_buf_queue(ctx->fh.m2m_ctx, vbuf);
}

static int ipe_start_streaming(struct vb2_queue *vq, unsigned int count)
{
	struct ipe_ctx *ctx = vb2_get_drv_priv(vq);
	struct ipe_device *ipe = ctx->ipe;
	int ret;

	if (ctx->icp_ctx)
		return 0;

	/*
	 * 先由 icp_ctx_create() 拉起 MMCX(SVS) / TITAN_TOP_GDSC / GCC_CAMERA，
	 * 再使能 IPE 自身时钟与带宽，并在关闭时严格逆序释放。
	 */
	ret = ipe_alloc_cmd_bufs(ctx);
	if (ret)
		return ret;

	ctx->frame_id = 0;
	ctx->icp_ctx = icp_ctx_create(ipe->icp, HFI_DEV_TYPE_IPE,
				      ipe_frame_done, ctx);
	if (IS_ERR(ctx->icp_ctx)) {
		ret = PTR_ERR(ctx->icp_ctx);
		ctx->icp_ctx = NULL;
		goto err_bufs;
	}

	ret = ipe_power_on(ipe);
	if (ret)
		goto err_ctx;

	ret = icp_ctx_mem_map(ctx->icp_ctx, ctx->cmd_slab.iova, ctx->cmd_slab.size);
	if (ret) {
		dev_err(ipe->dev, "IPE MEM_MAP failed: %d\n", ret);
		goto err_power;
	}

	ipe_build_config_io(ctx);
	ret = icp_ctx_config_io(ctx->icp_ctx, ctx->cmd_slab.iova + IPE_SLAB_CFG_OFF,
				sizeof(struct hfi_ipe_config_io));
	if (ret) {
		dev_err(ipe->dev, "IPE CONFIG_IO failed: %d\n", ret);
		goto err_unmap;
	}

	return 0;

err_unmap:
	icp_ctx_mem_unmap(ctx->icp_ctx, ctx->cmd_slab.iova, ctx->cmd_slab.size);
err_power:
	ipe_power_off(ipe);
err_ctx:
	icp_ctx_destroy(ctx->icp_ctx);
	ctx->icp_ctx = NULL;
err_bufs:
	ipe_free_cmd_bufs(ctx);
	return ret;
}

static void ipe_stop_streaming(struct vb2_queue *vq)
{
	struct ipe_ctx *ctx = vb2_get_drv_priv(vq);
	struct ipe_device *ipe = ctx->ipe;
	struct vb2_v4l2_buffer *vbuf;

	while ((vbuf = v4l2_m2m_src_buf_remove(ctx->fh.m2m_ctx))) {
		ipe_unmap_buf(ipe, to_ipe_buffer(vbuf));
		v4l2_m2m_buf_done(vbuf, VB2_BUF_STATE_ERROR);
	}
	while ((vbuf = v4l2_m2m_dst_buf_remove(ctx->fh.m2m_ctx))) {
		ipe_unmap_buf(ipe, to_ipe_buffer(vbuf));
		v4l2_m2m_buf_done(vbuf, VB2_BUF_STATE_ERROR);
	}

	if (ctx->icp_ctx) {
		icp_ctx_mem_unmap(ctx->icp_ctx, ctx->cmd_slab.iova, ctx->cmd_slab.size);
		ipe_power_off(ipe);
		icp_ctx_destroy(ctx->icp_ctx);
		ctx->icp_ctx = NULL;
		ipe_free_cmd_bufs(ctx);
	}
}

static const struct vb2_ops ipe_vb2_ops = {
	.queue_setup = ipe_queue_setup,
	.buf_prepare = ipe_buf_prepare,
	.buf_queue = ipe_buf_queue,
	.start_streaming = ipe_start_streaming,
	.stop_streaming = ipe_stop_streaming,
	.wait_prepare = vb2_ops_wait_prepare,
	.wait_finish = vb2_ops_wait_finish,
};

static int ipe_queue_init(void *priv, struct vb2_queue *src_vq,
			  struct vb2_queue *dst_vq)
{
	struct ipe_ctx *ctx = priv;
	int ret;

	src_vq->type = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE;
	src_vq->io_modes = VB2_MMAP | VB2_DMABUF;
	src_vq->drv_priv = ctx;
	src_vq->buf_struct_size = sizeof(struct ipe_buffer);
	src_vq->ops = &ipe_vb2_ops;
	src_vq->mem_ops = &vb2_dma_sg_memops;
	src_vq->timestamp_flags = V4L2_BUF_FLAG_TIMESTAMP_COPY;
	src_vq->lock = &ctx->ipe->lock;
	src_vq->dev = ctx->ipe->dev;

	ret = vb2_queue_init(src_vq);
	if (ret)
		return ret;

	dst_vq->type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
	dst_vq->io_modes = VB2_MMAP | VB2_DMABUF;
	dst_vq->drv_priv = ctx;
	dst_vq->buf_struct_size = sizeof(struct ipe_buffer);
	dst_vq->ops = &ipe_vb2_ops;
	dst_vq->mem_ops = &vb2_dma_sg_memops;
	dst_vq->timestamp_flags = V4L2_BUF_FLAG_TIMESTAMP_COPY;
	dst_vq->lock = &ctx->ipe->lock;
	dst_vq->dev = ctx->ipe->dev;

	return vb2_queue_init(dst_vq);
}

static int ipe_open(struct file *file)
{
	struct ipe_device *ipe = video_drvdata(file);
	struct ipe_ctx *ctx;
	int ret;

	ctx = kzalloc(sizeof(*ctx), GFP_KERNEL);
	if (!ctx)
		return -ENOMEM;

	ctx->ipe = ipe;
	ctx->width = CAMSS_IPE_DEFAULT_WIDTH;
	ctx->height = CAMSS_IPE_DEFAULT_HEIGHT;

	v4l2_fh_init(&ctx->fh, &ipe->vdev);
	ctx->fh.m2m_ctx = v4l2_m2m_ctx_init(ipe->m2m_dev, ctx, ipe_queue_init);
	if (IS_ERR(ctx->fh.m2m_ctx)) {
		ret = PTR_ERR(ctx->fh.m2m_ctx);
		v4l2_fh_exit(&ctx->fh);
		kfree(ctx);
		return ret;
	}

	file->private_data = &ctx->fh;
	v4l2_fh_add(&ctx->fh, file);
	return 0;
}

static int ipe_release(struct file *file)
{
	struct ipe_ctx *ctx = container_of(file->private_data, struct ipe_ctx, fh);

	v4l2_fh_del(&ctx->fh, file);
	v4l2_m2m_ctx_release(ctx->fh.m2m_ctx);
	v4l2_fh_exit(&ctx->fh);
	kfree(ctx);
	return 0;
}

static const struct v4l2_file_operations ipe_fops = {
	.owner = THIS_MODULE,
	.open = ipe_open,
	.release = ipe_release,
	.poll = v4l2_m2m_fop_poll,
	.unlocked_ioctl = video_ioctl2,
	.mmap = v4l2_m2m_fop_mmap,
};

/* ============================================================
 * Platform Probe / Remove
 * ============================================================ */

static int camss_ipe_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	const struct ipe_hw_res *res;
	struct ipe_device *ipe;
	int i, ret;

	res = of_device_get_match_data(dev);
	if (!res)
		return -EINVAL;

	ipe = devm_kzalloc(dev, sizeof(*ipe), GFP_KERNEL);
	if (!ipe)
		return -ENOMEM;

	ipe->dev = dev;
	ipe->res = res;
	platform_set_drvdata(pdev, ipe);
	mutex_init(&ipe->lock);

	ret = dma_set_mask_and_coherent(dev, DMA_BIT_MASK(64));
	if (ret)
		return ret;

	ipe->base = devm_platform_ioremap_resource(pdev, 0);
	if (IS_ERR(ipe->base))
		return PTR_ERR(ipe->base);

	for (i = 0; i < res->num_clks; i++)
		ipe->clocks[i].id = res->clk_names[i];

	ret = devm_clk_bulk_get(dev, res->num_clks, ipe->clocks);
	if (ret)
		return ret;

	ipe->icc_mem = devm_of_icc_get(dev, "mem");
	if (IS_ERR(ipe->icc_mem)) {
		if (PTR_ERR(ipe->icc_mem) != -ENODATA)
			return PTR_ERR(ipe->icc_mem);
		ipe->icc_mem = NULL;
	}

	of_property_read_u32(dev->of_node, "ubwc-fetch-cfg", &ipe->ubwc.fetch_cfg);
	of_property_read_u32(dev->of_node, "ubwc-write-cfg", &ipe->ubwc.write_cfg);

	ipe->icp = icp_get(dev);
	if (IS_ERR(ipe->icp))
		return PTR_ERR(ipe->icp);

	if (ipe->ubwc.fetch_cfg || ipe->ubwc.write_cfg)
		icp_set_ubwc_config(ipe->icp, HFI_DEV_TYPE_IPE, &ipe->ubwc);

	ret = v4l2_device_register(dev, &ipe->v4l2_dev);
	if (ret)
		goto err_icp;

	ipe->m2m_dev = v4l2_m2m_init(&ipe_m2m_ops);
	if (IS_ERR(ipe->m2m_dev)) {
		ret = PTR_ERR(ipe->m2m_dev);
		goto err_v4l2;
	}

	ipe->vdev.fops = &ipe_fops;
	ipe->vdev.ioctl_ops = &ipe_ioctl_ops;
	ipe->vdev.release = video_device_release_empty;
	ipe->vdev.v4l2_dev = &ipe->v4l2_dev;
	ipe->vdev.vfl_dir = VFL_DIR_M2M;
	ipe->vdev.lock = &ipe->lock;
	ipe->vdev.device_caps = V4L2_CAP_VIDEO_M2M_MPLANE | V4L2_CAP_STREAMING;
	strscpy(ipe->vdev.name, "qcom-ipe", sizeof(ipe->vdev.name));
	video_set_drvdata(&ipe->vdev, ipe);

	ret = video_register_device(&ipe->vdev, VFL_TYPE_VIDEO, -1);
	if (ret)
		goto err_m2m;

	pm_runtime_enable(dev);
	dev_info(dev, "Qualcomm Spectra IPE registered as /dev/video%d\n", ipe->vdev.num);
	return 0;

err_m2m:
	v4l2_m2m_release(ipe->m2m_dev);
err_v4l2:
	v4l2_device_unregister(&ipe->v4l2_dev);
err_icp:
	icp_put(ipe->icp);
	return ret;
}

static void camss_ipe_remove(struct platform_device *pdev)
{
	struct ipe_device *ipe = platform_get_drvdata(pdev);

	pm_runtime_disable(ipe->dev);
	video_unregister_device(&ipe->vdev);
	v4l2_m2m_release(ipe->m2m_dev);
	v4l2_device_unregister(&ipe->v4l2_dev);
	icp_put(ipe->icp);
}

static const char *const sm8250_ipe_clks[] = { "ahb", "areg", "axi", "core" };
static const struct ipe_hw_res sm8250_ipe_res = {
	.clk_names = sm8250_ipe_clks,
	.num_clks = ARRAY_SIZE(sm8250_ipe_clks),
	.core_clk_idx = 3,
	.core_rate = 475000000,
};

static const char *const x1e80100_ipe_clks[] = {
	"ahb", "nps_fast_ahb", "pps_fast_ahb", "nps", "pps", "cpas",
};
static const struct ipe_hw_res x1e80100_ipe_res = {
	.clk_names = x1e80100_ipe_clks,
	.num_clks = ARRAY_SIZE(x1e80100_ipe_clks),
	.core_clk_idx = 3,
	.core_rate = 700000000,
};

static const struct of_device_id camss_ipe_dt_match[] = {
	{ .compatible = "qcom,sm8250-camss-ipe", .data = &sm8250_ipe_res },
	{ .compatible = "qcom,x1e80100-camss-ipe", .data = &x1e80100_ipe_res },
	{ }
};
MODULE_DEVICE_TABLE(of, camss_ipe_dt_match);

static struct platform_driver camss_ipe_driver = {
	.probe = camss_ipe_probe,
	.remove = camss_ipe_remove,
	.driver = {
		.name = "camss-ipe",
		.of_match_table = camss_ipe_dt_match,
	},
};
module_platform_driver(camss_ipe_driver);

MODULE_DESCRIPTION("Qualcomm CAMSS IPE V4L2 M2M driver");
MODULE_LICENSE("GPL");
