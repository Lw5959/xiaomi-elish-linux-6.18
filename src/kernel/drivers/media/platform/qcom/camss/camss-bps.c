// SPDX-License-Identifier: GPL-2.0-only
/*
 * Qualcomm CAMSS BPS (Bayer Processing Segment) V4L2 M2M Driver
 *
 * 兼容 SM8250 Spectra 480 与 X1E80100：管理 BPS 独立时钟/电源域/带宽，
 * 通过 ICP HFI 下发 CONFIG_IO 与 FRAME_PROCESS 完成 Raw Bayer -> NV12 离线处理。
 */

#include <linux/clk.h>
#include <linux/interconnect.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/pm_runtime.h>
#include <linux/slab.h>

#include <media/v4l2-device.h>
#include <media/v4l2-ioctl.h>
#include <media/v4l2-mem2mem.h>
#include <media/videobuf2-dma-sg.h>

#include "camss-bps.h"
#include "camss-bps-cmd.h"
#include "camss-bps-iq.h"
#include "camss-icp.h"
#include "camss-icp-hfi-frame.h"

#define BPS_CLK_MAX			4U

struct bps_hw_res {
	const char *const *clk_names;
	int num_clks;
	int core_clk_idx;
	unsigned long core_rate;
};

struct bps_buffer {
	struct v4l2_m2m_buffer m2m;
	dma_addr_t icp_iova[2];
	size_t icp_size[2];
	unsigned int num_mapped;
};

struct bps_device {
	struct device *dev;
	const struct bps_hw_res *res;
	void __iomem *base;

	struct clk_bulk_data clocks[BPS_CLK_MAX];
	struct icc_path *icc_mem;
	unsigned int power_ref;

	struct icp_ubwc_cfg ubwc;
	struct camss_icp *icp;

	struct v4l2_device v4l2_dev;
	struct video_device vdev;
	struct v4l2_m2m_dev *m2m_dev;
	struct mutex lock;
};

struct bps_ctx {
	struct v4l2_fh fh;
	struct bps_device *bps;
	struct icp_context *icp_ctx;

	u32 width;
	u32 height;
	u32 src_fmt;
	u32 bayer_pattern;

	struct bps_cmd_bufs *cmd_bufs;
	struct bps_iq_config iq;
	u32 frame_id;
	bool io_configured;
};

static inline struct bps_buffer *to_bps_buffer(struct vb2_v4l2_buffer *vbuf)
{
	return container_of(vbuf, struct bps_buffer, m2m.vb);
}

static u32 bps_v4l2_to_bayer_pattern(u32 pixfmt)
{
	switch (pixfmt) {
	case V4L2_PIX_FMT_SGRBG10:
		return HFI_BAYER_GRBG;
	case V4L2_PIX_FMT_SBGGR10:
		return HFI_BAYER_BGGR;
	case V4L2_PIX_FMT_SGBRG10:
		return HFI_BAYER_GBRG;
	case V4L2_PIX_FMT_SRGGB10:
	default:
		return HFI_BAYER_RGGB;
	}
}

static int bps_power_on(struct bps_device *bps)
{
	int ret;

	if (bps->power_ref > 0) {
		bps->power_ref++;
		return 0;
	}

	ret = pm_runtime_resume_and_get(bps->dev);
	if (ret < 0)
		return ret;

	if (bps->icc_mem) {
		ret = icc_set_bw(bps->icc_mem, 100000, MBps_to_icc(2000));
		if (ret)
			goto err_rpm;
	}

	if (bps->res->core_clk_idx >= 0 && bps->res->core_rate)
		clk_set_rate(bps->clocks[bps->res->core_clk_idx].clk,
			     bps->res->core_rate);

	ret = clk_bulk_prepare_enable(bps->res->num_clks, bps->clocks);
	if (ret)
		goto err_icc;

	bps->power_ref = 1;
	return 0;

err_icc:
	if (bps->icc_mem)
		icc_set_bw(bps->icc_mem, 0, 0);
err_rpm:
	pm_runtime_put_sync(bps->dev);
	return ret;
}

static void bps_power_off(struct bps_device *bps)
{
	if (!bps->power_ref)
		return;

	bps->power_ref--;
	if (bps->power_ref > 0)
		return;

	clk_bulk_disable_unprepare(bps->res->num_clks, bps->clocks);
	if (bps->icc_mem)
		icc_set_bw(bps->icc_mem, 0, 0);
	pm_runtime_put_sync(bps->dev);
}

/* ============================================================
 * V4L2 IOCTL
 * ============================================================ */

static int bps_querycap(struct file *file, void *priv,
			struct v4l2_capability *cap)
{
	strscpy(cap->driver, CAMSS_BPS_NAME, sizeof(cap->driver));
	strscpy(cap->card, "Qualcomm Spectra BPS", sizeof(cap->card));
	return 0;
}

static int bps_enum_fmt_src(struct file *file, void *priv,
			    struct v4l2_fmtdesc *f)
{
	static const u32 fmts[] = {
		V4L2_PIX_FMT_SRGGB10,
		V4L2_PIX_FMT_SGRBG10,
		V4L2_PIX_FMT_SGBRG10,
		V4L2_PIX_FMT_SBGGR10,
	};

	if (f->index >= ARRAY_SIZE(fmts))
		return -EINVAL;

	f->pixelformat = fmts[f->index];
	return 0;
}

static int bps_enum_fmt_dst(struct file *file, void *priv,
			    struct v4l2_fmtdesc *f)
{
	if (f->index > 0)
		return -EINVAL;

	f->pixelformat = V4L2_PIX_FMT_NV12M;
	return 0;
}

static void bps_fill_src_fmt(const struct bps_ctx *ctx, struct v4l2_pix_format_mplane *pix)
{
	pix->width = clamp_t(u32, ctx->width, 64, 8192) & ~1U;
	pix->height = clamp_t(u32, ctx->height, 64, 8192) & ~1U;
	pix->pixelformat = ctx->src_fmt ?: V4L2_PIX_FMT_SRGGB10;
	pix->field = V4L2_FIELD_NONE;
	pix->colorspace = V4L2_COLORSPACE_RAW;
	pix->num_planes = 1;
	pix->plane_fmt[0].bytesperline = ALIGN(pix->width * 2, 16);
	pix->plane_fmt[0].sizeimage = pix->plane_fmt[0].bytesperline * pix->height;
}

static void bps_fill_dst_fmt(const struct bps_ctx *ctx, struct v4l2_pix_format_mplane *pix)
{
	pix->width = clamp_t(u32, ctx->width, 64, 8192) & ~1U;
	pix->height = clamp_t(u32, ctx->height, 64, 8192) & ~1U;
	pix->pixelformat = V4L2_PIX_FMT_NV12M;
	pix->field = V4L2_FIELD_NONE;
	pix->colorspace = V4L2_COLORSPACE_SRGB;
	pix->num_planes = 2;
	pix->plane_fmt[0].bytesperline = ALIGN(pix->width, 64);
	pix->plane_fmt[0].sizeimage = pix->plane_fmt[0].bytesperline * pix->height;
	pix->plane_fmt[1].bytesperline = ALIGN(pix->width, 64);
	pix->plane_fmt[1].sizeimage = pix->plane_fmt[1].bytesperline * (pix->height / 2);
}

static int bps_g_fmt_src(struct file *file, void *priv, struct v4l2_format *f)
{
	struct bps_ctx *ctx = container_of(file_to_v4l2_fh(file), struct bps_ctx, fh);

	bps_fill_src_fmt(ctx, &f->fmt.pix_mp);
	return 0;
}

static int bps_g_fmt_dst(struct file *file, void *priv, struct v4l2_format *f)
{
	struct bps_ctx *ctx = container_of(file_to_v4l2_fh(file), struct bps_ctx, fh);

	bps_fill_dst_fmt(ctx, &f->fmt.pix_mp);
	return 0;
}

static int bps_s_fmt_src(struct file *file, void *priv, struct v4l2_format *f)
{
	struct bps_ctx *ctx = container_of(file_to_v4l2_fh(file), struct bps_ctx, fh);

	ctx->width = clamp_t(u32, f->fmt.pix_mp.width, 64, 8192) & ~1U;
	ctx->height = clamp_t(u32, f->fmt.pix_mp.height, 64, 8192) & ~1U;
	ctx->src_fmt = f->fmt.pix_mp.pixelformat;
	ctx->bayer_pattern = bps_v4l2_to_bayer_pattern(ctx->src_fmt);
	bps_fill_src_fmt(ctx, &f->fmt.pix_mp);
	return 0;
}

static int bps_s_fmt_dst(struct file *file, void *priv, struct v4l2_format *f)
{
	struct bps_ctx *ctx = container_of(file_to_v4l2_fh(file), struct bps_ctx, fh);

	ctx->width = clamp_t(u32, f->fmt.pix_mp.width, 64, 8192) & ~1U;
	ctx->height = clamp_t(u32, f->fmt.pix_mp.height, 64, 8192) & ~1U;
	bps_fill_dst_fmt(ctx, &f->fmt.pix_mp);
	return 0;
}

static const struct v4l2_ioctl_ops bps_ioctl_ops = {
	.vidioc_querycap		= bps_querycap,
	.vidioc_enum_fmt_vid_out	= bps_enum_fmt_src,
	.vidioc_enum_fmt_vid_cap	= bps_enum_fmt_dst,
	.vidioc_g_fmt_vid_out_mplane	= bps_g_fmt_src,
	.vidioc_g_fmt_vid_cap_mplane	= bps_g_fmt_dst,
	.vidioc_s_fmt_vid_out_mplane	= bps_s_fmt_src,
	.vidioc_s_fmt_vid_cap_mplane	= bps_s_fmt_dst,
	.vidioc_try_fmt_vid_out_mplane	= bps_g_fmt_src,
	.vidioc_try_fmt_vid_cap_mplane	= bps_g_fmt_dst,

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
 * V4L2 M2M 与共享 SMMU 帧映射
 * ============================================================ */

static void bps_unmap_buf(struct bps_device *bps, struct bps_buffer *b)
{
	unsigned int i;

	for (i = 0; i < b->num_mapped; i++) {
		icp_dma_unmap_iova(bps->icp, b->icp_iova[i], b->icp_size[i]);
		b->icp_iova[i] = 0;
		b->icp_size[i] = 0;
	}
	b->num_mapped = 0;
}

static int bps_map_buf(struct bps_device *bps, struct vb2_v4l2_buffer *vbuf)
{
	struct bps_buffer *b = to_bps_buffer(vbuf);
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
		ret = icp_dma_map_sgt(bps->icp, sgt, &b->icp_iova[i], &b->icp_size[i]);
		if (ret)
			goto err_unmap;
		b->num_mapped = i + 1;
	}
	return 0;

err_unmap:
	bps_unmap_buf(bps, b);
	return ret;
}

static void bps_frame_done(struct icp_context *icp_ctx, int status)
{
	struct bps_ctx *ctx = icp_ctx->priv;
	struct vb2_v4l2_buffer *src, *dst;

	src = v4l2_m2m_src_buf_remove(ctx->fh.m2m_ctx);
	dst = v4l2_m2m_dst_buf_remove(ctx->fh.m2m_ctx);

	if (src) {
		bps_unmap_buf(ctx->bps, to_bps_buffer(src));
		v4l2_m2m_buf_done(src, status ? VB2_BUF_STATE_ERROR : VB2_BUF_STATE_DONE);
	}
	if (dst) {
		bps_unmap_buf(ctx->bps, to_bps_buffer(dst));
		if (!status && src)
			dst->vb2_buf.timestamp = src->vb2_buf.timestamp;
		v4l2_m2m_buf_done(dst, status ? VB2_BUF_STATE_ERROR : VB2_BUF_STATE_DONE);
	}

	v4l2_m2m_job_finish(ctx->bps->m2m_dev, ctx->fh.m2m_ctx);
}

static void bps_job_abort(void *priv)
{
	struct bps_ctx *ctx = priv;

	if (ctx->icp_ctx)
		icp_ctx_abort(ctx->icp_ctx);
}

static void bps_device_run(void *priv)
{
	struct bps_ctx *ctx = priv;
	struct vb2_v4l2_buffer *src, *dst;
	struct bps_buffer *src_b, *dst_b;
	struct icp_frame_request req;
	u32 in_stride = ALIGN(ctx->width * 2, 16);
	u32 out_stride = ALIGN(ctx->width, 64);
	int ret;

	src = v4l2_m2m_next_src_buf(ctx->fh.m2m_ctx);
	dst = v4l2_m2m_next_dst_buf(ctx->fh.m2m_ctx);
	if (!src || !dst || !ctx->icp_ctx || !ctx->cmd_bufs) {
		v4l2_m2m_job_finish(ctx->bps->m2m_dev, ctx->fh.m2m_ctx);
		return;
	}

	ret = bps_map_buf(ctx->bps, src);
	if (ret) {
		bps_frame_done(ctx->icp_ctx, ret);
		return;
	}
	ret = bps_map_buf(ctx->bps, dst);
	if (ret) {
		bps_frame_done(ctx->icp_ctx, ret);
		return;
	}

	src_b = to_bps_buffer(src);
	dst_b = to_bps_buffer(dst);

	ret = bps_build_frame_cmd(ctx->cmd_bufs,
				  ctx->frame_id++,
				  ctx->width, ctx->height,
				  ctx->bayer_pattern,
				  src_b->icp_iova[0], in_stride,
				  vb2_plane_size(&src->vb2_buf, 0),
				  dst_b->icp_iova[0], dst_b->icp_iova[1],
				  out_stride,
				  vb2_plane_size(&dst->vb2_buf, 0),
				  &ctx->iq, (u64)ctx->icp_ctx->id);
	if (ret) {
		bps_frame_done(ctx->icp_ctx, ret);
		return;
	}

	req.cmdbufs_iova = bps_get_cmd_iova(ctx->cmd_bufs);
	req.cmdbufs_size = bps_get_cmd_size(ctx->cmd_bufs);
	req.user_cookie = ctx->frame_id;

	ret = icp_ctx_submit_frame(ctx->icp_ctx, &req);
	if (ret)
		bps_frame_done(ctx->icp_ctx, ret);
}

static const struct v4l2_m2m_ops bps_m2m_ops = {
	.device_run = bps_device_run,
	.job_abort = bps_job_abort,
};

/* ============================================================
 * VB2 队列回调
 * ============================================================ */

static int bps_queue_setup(struct vb2_queue *vq, unsigned int *nbuffers,
			   unsigned int *nplanes, unsigned int sizes[],
			   struct device *alloc_devs[])
{
	struct bps_ctx *ctx = vb2_get_drv_priv(vq);
	u32 in_stride = ALIGN(ctx->width * 2, 16);
	u32 out_stride = ALIGN(ctx->width, 64);

	if (V4L2_TYPE_IS_OUTPUT(vq->type)) {
		if (*nplanes)
			return *nplanes == 1 ? 0 : -EINVAL;
		*nplanes = 1;
		sizes[0] = in_stride * ctx->height;
	} else {
		if (*nplanes)
			return *nplanes == 2 ? 0 : -EINVAL;
		*nplanes = 2;
		sizes[0] = out_stride * ctx->height;
		sizes[1] = out_stride * (ctx->height / 2);
	}
	return 0;
}

static int bps_buf_prepare(struct vb2_buffer *vb)
{
	return 0;
}

static void bps_buf_queue(struct vb2_buffer *vb)
{
	struct vb2_v4l2_buffer *vbuf = to_vb2_v4l2_buffer(vb);
	struct bps_ctx *ctx = vb2_get_drv_priv(vb->vb2_queue);

	v4l2_m2m_buf_queue(ctx->fh.m2m_ctx, vbuf);
}

static int bps_start_streaming(struct vb2_queue *vq, unsigned int count)
{
	struct bps_ctx *ctx = vb2_get_drv_priv(vq);
	struct bps_device *bps = ctx->bps;
	u32 in_stride = ALIGN(ctx->width * 2, 16);
	u32 out_stride = ALIGN(ctx->width, 64);
	int ret;

	if (ctx->icp_ctx)
		return 0;

	/*
	 * 必须先通过 icp_ctx_create() 拉起 MMCX(SVS) / TITAN_TOP_GDSC / GCC_CAMERA
	 * 时钟，再使能 BPS 自身时钟与带宽，避免在 TITAN_TOP 下电时误触 BPS_GDSC。
	 */
	ctx->cmd_bufs = bps_cmd_bufs_alloc(bps->icp);
	if (!ctx->cmd_bufs)
		return -ENOMEM;

	bps_iq_init_passthrough(&ctx->iq);
	ctx->frame_id = 0;

	ctx->icp_ctx = icp_ctx_create(bps->icp, HFI_DEV_TYPE_BPS,
				      bps_frame_done, ctx);
	if (IS_ERR(ctx->icp_ctx)) {
		ret = PTR_ERR(ctx->icp_ctx);
		ctx->icp_ctx = NULL;
		goto err_bufs;
	}

	ret = bps_power_on(bps);
	if (ret)
		goto err_ctx;

	ret = icp_ctx_mem_map(ctx->icp_ctx,
			      bps_get_slab_iova(ctx->cmd_bufs),
			      bps_get_slab_size(ctx->cmd_bufs));
	if (ret) {
		dev_err(bps->dev, "BPS MEM_MAP failed: %d\n", ret);
		goto err_power;
	}

	ret = bps_build_config_io_cmd(ctx->cmd_bufs, ctx->width, ctx->height,
				      ctx->bayer_pattern, in_stride, out_stride,
				      (u64)ctx->icp_ctx->id);
	if (ret)
		goto err_unmap;

	ret = icp_ctx_config_io(ctx->icp_ctx,
				bps_get_config_io_iova(ctx->cmd_bufs),
				bps_get_config_io_size(ctx->cmd_bufs));
	if (ret) {
		dev_err(bps->dev, "BPS CONFIG_IO failed: %d\n", ret);
		goto err_unmap;
	}

	ctx->io_configured = true;
	return 0;

err_unmap:
	icp_ctx_mem_unmap(ctx->icp_ctx,
			  bps_get_slab_iova(ctx->cmd_bufs),
			  bps_get_slab_size(ctx->cmd_bufs));
err_power:
	bps_power_off(bps);
err_ctx:
	icp_ctx_destroy(ctx->icp_ctx);
	ctx->icp_ctx = NULL;
err_bufs:
	bps_cmd_bufs_free(bps->icp, ctx->cmd_bufs);
	ctx->cmd_bufs = NULL;
	return ret;
}

static void bps_stop_streaming(struct vb2_queue *vq)
{
	struct bps_ctx *ctx = vb2_get_drv_priv(vq);
	struct bps_device *bps = ctx->bps;
	struct vb2_v4l2_buffer *vbuf;

	while ((vbuf = v4l2_m2m_src_buf_remove(ctx->fh.m2m_ctx))) {
		bps_unmap_buf(bps, to_bps_buffer(vbuf));
		v4l2_m2m_buf_done(vbuf, VB2_BUF_STATE_ERROR);
	}
	while ((vbuf = v4l2_m2m_dst_buf_remove(ctx->fh.m2m_ctx))) {
		bps_unmap_buf(bps, to_bps_buffer(vbuf));
		v4l2_m2m_buf_done(vbuf, VB2_BUF_STATE_ERROR);
	}

	if (ctx->icp_ctx) {
		if (ctx->cmd_bufs)
			icp_ctx_mem_unmap(ctx->icp_ctx,
					  bps_get_slab_iova(ctx->cmd_bufs),
					  bps_get_slab_size(ctx->cmd_bufs));
		bps_power_off(bps);
		icp_ctx_destroy(ctx->icp_ctx);
		ctx->icp_ctx = NULL;
		ctx->io_configured = false;
		if (ctx->cmd_bufs) {
			bps_cmd_bufs_free(bps->icp, ctx->cmd_bufs);
			ctx->cmd_bufs = NULL;
		}
	}
}

static const struct vb2_ops bps_vb2_ops = {
	.queue_setup = bps_queue_setup,
	.buf_prepare = bps_buf_prepare,
	.buf_queue = bps_buf_queue,
	.start_streaming = bps_start_streaming,
	.stop_streaming = bps_stop_streaming,
	.wait_prepare = vb2_ops_wait_prepare,
	.wait_finish = vb2_ops_wait_finish,
};

static int bps_queue_init(void *priv, struct vb2_queue *src_vq,
			  struct vb2_queue *dst_vq)
{
	struct bps_ctx *ctx = priv;
	int ret;

	src_vq->type = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE;
	src_vq->io_modes = VB2_MMAP | VB2_DMABUF;
	src_vq->drv_priv = ctx;
	src_vq->buf_struct_size = sizeof(struct bps_buffer);
	src_vq->ops = &bps_vb2_ops;
	src_vq->mem_ops = &vb2_dma_sg_memops;
	src_vq->timestamp_flags = V4L2_BUF_FLAG_TIMESTAMP_COPY;
	src_vq->lock = &ctx->bps->lock;
	src_vq->dev = ctx->bps->dev;

	ret = vb2_queue_init(src_vq);
	if (ret)
		return ret;

	dst_vq->type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
	dst_vq->io_modes = VB2_MMAP | VB2_DMABUF;
	dst_vq->drv_priv = ctx;
	dst_vq->buf_struct_size = sizeof(struct bps_buffer);
	dst_vq->ops = &bps_vb2_ops;
	dst_vq->mem_ops = &vb2_dma_sg_memops;
	dst_vq->timestamp_flags = V4L2_BUF_FLAG_TIMESTAMP_COPY;
	dst_vq->lock = &ctx->bps->lock;
	dst_vq->dev = ctx->bps->dev;

	return vb2_queue_init(dst_vq);
}

static int bps_open(struct file *file)
{
	struct bps_device *bps = video_drvdata(file);
	struct bps_ctx *ctx;
	int ret;

	ctx = kzalloc(sizeof(*ctx), GFP_KERNEL);
	if (!ctx)
		return -ENOMEM;

	ctx->bps = bps;
	ctx->width = CAMSS_BPS_DEFAULT_WIDTH;
	ctx->height = CAMSS_BPS_DEFAULT_HEIGHT;
	ctx->src_fmt = V4L2_PIX_FMT_SRGGB10;
	ctx->bayer_pattern = HFI_BAYER_RGGB;

	v4l2_fh_init(&ctx->fh, &bps->vdev);
	ctx->fh.m2m_ctx = v4l2_m2m_ctx_init(bps->m2m_dev, ctx, bps_queue_init);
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

static int bps_release(struct file *file)
{
	struct bps_ctx *ctx = container_of(file->private_data, struct bps_ctx, fh);

	v4l2_fh_del(&ctx->fh, file);
	v4l2_m2m_ctx_release(ctx->fh.m2m_ctx);
	v4l2_fh_exit(&ctx->fh);
	kfree(ctx);
	return 0;
}

static const struct v4l2_file_operations bps_fops = {
	.owner = THIS_MODULE,
	.open = bps_open,
	.release = bps_release,
	.poll = v4l2_m2m_fop_poll,
	.unlocked_ioctl = video_ioctl2,
	.mmap = v4l2_m2m_fop_mmap,
};

/* ============================================================
 * Platform Probe / Remove
 * ============================================================ */

static int camss_bps_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	const struct bps_hw_res *res;
	struct bps_device *bps;
	int i, ret;

	res = of_device_get_match_data(dev);
	if (!res)
		return -EINVAL;

	bps = devm_kzalloc(dev, sizeof(*bps), GFP_KERNEL);
	if (!bps)
		return -ENOMEM;

	bps->dev = dev;
	bps->res = res;
	platform_set_drvdata(pdev, bps);
	mutex_init(&bps->lock);

	ret = dma_set_mask_and_coherent(dev, DMA_BIT_MASK(64));
	if (ret)
		return ret;

	bps->base = devm_platform_ioremap_resource(pdev, 0);
	if (IS_ERR(bps->base))
		return PTR_ERR(bps->base);

	for (i = 0; i < res->num_clks; i++)
		bps->clocks[i].id = res->clk_names[i];

	ret = devm_clk_bulk_get(dev, res->num_clks, bps->clocks);
	if (ret)
		return ret;

	bps->icc_mem = devm_of_icc_get(dev, "mem");
	if (IS_ERR(bps->icc_mem)) {
		if (PTR_ERR(bps->icc_mem) != -ENODATA)
			return PTR_ERR(bps->icc_mem);
		bps->icc_mem = NULL;
	}

	of_property_read_u32(dev->of_node, "ubwc-fetch-cfg", &bps->ubwc.fetch_cfg);
	of_property_read_u32(dev->of_node, "ubwc-write-cfg", &bps->ubwc.write_cfg);

	bps->icp = icp_get(dev);
	if (IS_ERR(bps->icp))
		return PTR_ERR(bps->icp);

	if (bps->ubwc.fetch_cfg || bps->ubwc.write_cfg)
		icp_set_ubwc_config(bps->icp, HFI_DEV_TYPE_BPS, &bps->ubwc);

	ret = v4l2_device_register(dev, &bps->v4l2_dev);
	if (ret)
		goto err_icp;

	bps->m2m_dev = v4l2_m2m_init(&bps_m2m_ops);
	if (IS_ERR(bps->m2m_dev)) {
		ret = PTR_ERR(bps->m2m_dev);
		goto err_v4l2;
	}

	bps->vdev.fops = &bps_fops;
	bps->vdev.ioctl_ops = &bps_ioctl_ops;
	bps->vdev.release = video_device_release_empty;
	bps->vdev.v4l2_dev = &bps->v4l2_dev;
	bps->vdev.vfl_dir = VFL_DIR_M2M;
	bps->vdev.lock = &bps->lock;
	bps->vdev.device_caps = V4L2_CAP_VIDEO_M2M_MPLANE | V4L2_CAP_STREAMING;
	strscpy(bps->vdev.name, "qcom-bps", sizeof(bps->vdev.name));
	video_set_drvdata(&bps->vdev, bps);

	ret = video_register_device(&bps->vdev, VFL_TYPE_VIDEO, -1);
	if (ret)
		goto err_m2m;

	pm_runtime_enable(dev);
	dev_info(dev, "Qualcomm Spectra BPS registered as /dev/video%d\n", bps->vdev.num);
	return 0;

err_m2m:
	v4l2_m2m_release(bps->m2m_dev);
err_v4l2:
	v4l2_device_unregister(&bps->v4l2_dev);
err_icp:
	icp_put(bps->icp);
	return ret;
}

static void camss_bps_remove(struct platform_device *pdev)
{
	struct bps_device *bps = platform_get_drvdata(pdev);

	pm_runtime_disable(bps->dev);
	video_unregister_device(&bps->vdev);
	v4l2_m2m_release(bps->m2m_dev);
	v4l2_device_unregister(&bps->v4l2_dev);
	icp_put(bps->icp);
}

static const char *const sm8250_bps_clks[] = { "ahb", "areg", "axi", "core" };
static const struct bps_hw_res sm8250_bps_res = {
	.clk_names = sm8250_bps_clks,
	.num_clks = ARRAY_SIZE(sm8250_bps_clks),
	.core_clk_idx = 3,
	.core_rate = 400000000,
};

static const char *const x1e80100_bps_clks[] = { "ahb", "fast_ahb", "core", "cpas" };
static const struct bps_hw_res x1e80100_bps_res = {
	.clk_names = x1e80100_bps_clks,
	.num_clks = ARRAY_SIZE(x1e80100_bps_clks),
	.core_clk_idx = 2,
	.core_rate = 600000000,
};

static const struct of_device_id camss_bps_dt_match[] = {
	{ .compatible = "qcom,sm8250-camss-bps", .data = &sm8250_bps_res },
	{ .compatible = "qcom,x1e80100-camss-bps", .data = &x1e80100_bps_res },
	{ }
};
MODULE_DEVICE_TABLE(of, camss_bps_dt_match);

static struct platform_driver camss_bps_driver = {
	.probe = camss_bps_probe,
	.remove = camss_bps_remove,
	.driver = {
		.name = "camss-bps",
		.of_match_table = camss_bps_dt_match,
	},
};
module_platform_driver(camss_bps_driver);

MODULE_DESCRIPTION("Qualcomm CAMSS BPS V4L2 M2M driver");
MODULE_LICENSE("GPL");
