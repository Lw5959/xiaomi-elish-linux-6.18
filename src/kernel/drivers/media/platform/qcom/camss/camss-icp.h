/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Qualcomm CAMSS ICP (Image Control Processor) Public Interface
 *
 * 为 BPS 与 IPE V4L2 M2M 驱动提供统一的固件会话管理、UBWC 配置下发、
 * 异步帧提交与共享 SMMU IOVA 映射接口。
 */

#ifndef __CAMSS_ICP_H__
#define __CAMSS_ICP_H__

#include <linux/completion.h>
#include <linux/device.h>
#include <linux/scatterlist.h>
#include <linux/types.h>

#include "camss-icp-hfi.h"

struct camss_icp;
struct icp_device;

/* UBWC 读写配置字 */
struct icp_ubwc_cfg {
	u32 fetch_cfg;
	u32 write_cfg;
};

/*
 * ICP 固件处理会话上下文（每路 BPS/IPE V4L2 流对应一个）
 */
struct icp_context {
	struct camss_icp *icp;
	int id;			/* IDR 句柄 ID，用于与固件 user_data0 关联 */
	u32 dev_type;		/* HFI_DEV_TYPE_BPS / HFI_DEV_TYPE_IPE */
	u32 fw_handle;		/* 固件返回的会话句柄 */
	struct completion done;
	atomic_t job_active;	/* 标记是否有在途异步帧作业，保证正常 ACK 与看门狗故障仅回调一次 */
	int result;
	u32 scratch_mem_size;	/* IPE CONFIG_IO 返回的 scratch 需求 */
	void *priv;
	void (*callback)(struct icp_context *ctx, int status);
};

/* 帧处理提交描述符 */
struct icp_frame_request {
	dma_addr_t cmdbufs_iova;
	u32 cmdbufs_size;
	u64 user_cookie;
};

/* 共享 SMMU IOVA 缓冲区（供 BPS/IPE 命令与图像缓冲映射到 ICP 域） */
struct icp_dma_buf {
	void *vaddr;
	dma_addr_t iova;
	dma_addr_t phys;
	size_t size;
	bool iommu_mapped;
};

/* 获取 / 释放 ICP 实例（解析调用方 DT 的 qcom,icp phandle） */
struct camss_icp *icp_get(struct device *client_dev);
void icp_put(struct camss_icp *icp);

struct icp_hfi *icp_hfi_get(struct device *icp_dev);
void icp_hfi_put(struct icp_hfi *hfi);

/* 记录 BPS/IPE 的 UBWC 参数，固件启动后自动通过 HFI 下发 */
int icp_set_ubwc_config(struct camss_icp *icp, u32 dev_type,
			const struct icp_ubwc_cfg *cfg);

/* 固件会话生命周期（首次创建时自动拉起 ICP 固件，最后销毁时自动休眠） */
struct icp_context *icp_ctx_create(struct camss_icp *icp, u32 dev_type,
				   void (*callback)(struct icp_context *ctx, int status),
				   void *priv);
void icp_ctx_destroy(struct icp_context *ctx);
int icp_ctx_config_io(struct icp_context *ctx, dma_addr_t cfg_iova, u32 cfg_size);
int icp_ctx_submit_frame(struct icp_context *ctx, const struct icp_frame_request *req);
int icp_ctx_abort(struct icp_context *ctx);
int icp_ctx_mem_map(struct icp_context *ctx, dma_addr_t iova, u32 len);
int icp_ctx_mem_unmap(struct icp_context *ctx, dma_addr_t iova, u32 len);

/* 在 ICP 共享 SMMU IO1 区间内分配/映射非缓存缓冲 */
int icp_dma_alloc(struct camss_icp *icp, struct icp_dma_buf *buf, size_t size);
void icp_dma_free(struct camss_icp *icp, struct icp_dma_buf *buf);
int icp_dma_map_sgt(struct camss_icp *icp, struct sg_table *sgt,
		    dma_addr_t *iova_out, size_t *mapped_size);
void icp_dma_unmap_iova(struct camss_icp *icp, dma_addr_t iova, size_t size);

#endif /* __CAMSS_ICP_H__ */
