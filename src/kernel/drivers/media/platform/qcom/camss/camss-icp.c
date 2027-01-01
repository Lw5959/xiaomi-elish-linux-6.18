// SPDX-License-Identifier: GPL-2.0-only
/*
 * Qualcomm CAMSS ICP (Image Control Processor) Driver
 *
 * 支持 SM8250 Spectra 480 (ARM Cortex-A5 非 TZ 架构，直接加载 CAMERA_ICP.elf，
 * 通过非托管 SMMU 域将固件映射到 IOVA 0x0) 与 X1E80100 (PAS 架构)。
 * 默认按需懒启动：probe 仅获取资源与 IOMMU 域，不影响现有 GPU ISP 相机；
 * 仅在 BPS/IPE 打开会话或 debugfs selftest 触发时启动固件并在空闲后 WFI 休眠。
 */

#include <linux/clk.h>
#include <linux/debugfs.h>
#include <linux/delay.h>
#include <linux/dma-mapping.h>
#include <linux/elf.h>
#include <linux/firmware.h>
#include <linux/firmware/qcom/qcom_scm.h>
#include <linux/genalloc.h>
#include <linux/interconnect.h>
#include <linux/interrupt.h>
#include <linux/io.h>
#include <linux/iommu.h>
#include <linux/iopoll.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/of_address.h>
#include <linux/of_platform.h>
#include <linux/of_reserved_mem.h>
#include <linux/platform_device.h>
#include <linux/pm_domain.h>
#include <linux/pm_runtime.h>
#include <linux/reset.h>
#include <linux/slab.h>
#include <linux/soc/qcom/mdt_loader.h>

#include "camss-icp.h"
#include "camss-icp-hfi.h"

/* X1E80100 PAS CIRQ 寄存器偏移 */
#define CIRQ_OB_MASK			0x000U
#define CIRQ_OB_STATUS			0x004U
#define CIRQ_OB_CLEAR			0x008U
#define CIRQ_HOST2ICPINT		0x124U
#define CIRQ_ICP2HOSTINT		BIT(0)
#define CIRQ_WDT_BITE_WS0		BIT(6)

#define ICP_CLK_MAX			24U
#define ICP_ICC_MAX			4U
#define ICP_FW_SIZE_SM8250		(5U * SZ_1M)
#define ICP_FW_CHUNK_SIZE		SZ_1M
#define ICP_FW_MAX_CHUNKS		(ICP_FW_SIZE_SM8250 / ICP_FW_CHUNK_SIZE)

#define ICP_HFI_POLL_DELAY_US		100U
#define ICP_HFI_POLL_TIMEOUT_US		2000000U
#define ICP_WFI_POLL_TIMEOUT_US		150000U
#define ICP_MMCX_SVS_LEVEL		128U

enum icp_hw_mode {
	ICP_HW_A5 = 0,		/* SM8250 Cortex-A5 直接 ELF 加载 */
	ICP_HW_PAS = 1,		/* X1E80100 TrustZone PAS */
};

struct camss_icp_clk_init {
	const char *name;
	unsigned long rate;	/* 0 表示不主动设频 */
};

struct camss_icp_resources {
	enum icp_hw_mode hw_mode;
	int pas_id;
	const struct camss_icp_clk_init *clks;
	int clk_num;
	const char *const *noc_names;
	int noc_num;
	const char *default_fw;
	struct hfi_resources hfi_res;
};

struct camss_icp_selftest_info {
	u32 hw_version;
	u32 fw_version;
	u32 api_version;
	u32 bps_handle;
	u32 ipe_handle;
	bool ping_ok;
	int last_rc;
};

struct camss_icp {
	struct device *dev;
	const struct camss_icp_resources *res;

	/* 寄存器基址：SM8250 使用 sierra(A5 CSR+GP)，X1E 使用 csr+cirq */
	void __iomem *csr_base;
	void __iomem *cirq_base;
	int irq;

	struct dev_pm_domain_list *pd_list;
	struct device *mmcx_pd;
	struct device *top_pd;
	struct device *bps_pd;
	struct device *ipe_pd;
	struct clk_bulk_data clks[ICP_CLK_MAX];
	struct icc_path *icc_paths[ICP_ICC_MAX];

	/* SM8250 非托管 SMMU 域 + 无 IOMMU 辅助分配设备（保证 DMA 非缓存且返回物理地址） */
	struct iommu_domain *iommu_domain;
	struct platform_device *mem_pdev;
	struct gen_pool *iova_pool;	/* IO1 (0x17600000..): 命令缓冲(需 MEM_MAP)与图像帧缓冲 */
	atomic_t wdt_pending;

	/* 固件内存（IOVA 0x0..5MB） */
	void *fw_vaddr;
	phys_addr_t fw_phys;
	size_t fw_size;
	bool fw_from_rmem;
	void *fw_chunks_va[ICP_FW_MAX_CHUNKS];
	dma_addr_t fw_chunks_pa[ICP_FW_MAX_CHUNKS];
	u32 fw_chunk_count;

	/* HFI 传输实例 */
	struct icp_hfi hfi;

	/* UBWC 配置（默认 LPDDR5 参数，可被 BPS/IPE DT 覆盖） */
	struct icp_ubwc_cfg bps_ubwc;
	struct icp_ubwc_cfg ipe_ubwc;

	/* 按需电源与固件启动引用计数 */
	struct mutex power_lock;
	unsigned int power_ref;
	bool booted;
	u32 hw_version;

	/* 调试与真机自检 */
	struct dentry *debugfs_dir;
	struct camss_icp_selftest_info st;
};

/* ============================================================
 * SMMU 与非缓存内存管理（SM8250 固定 32 位 IOVA 布局）
 * ============================================================ */

static int icp_alloc_region(void *priv, struct icp_hfi_mem_region *reg,
			    u32 target_iova, size_t size)
{
	struct camss_icp *icp = priv;
	size_t aligned = PAGE_ALIGN(size);
	dma_addr_t phys = 0;
	void *va;
	int ret;

	memset(reg, 0, sizeof(*reg));

	if (icp->res->hw_mode == ICP_HW_A5) {
		va = dma_alloc_coherent(&icp->mem_pdev->dev, aligned, &phys, GFP_KERNEL);
		if (!va)
			return -ENOMEM;

		ret = iommu_map(icp->iommu_domain, target_iova, phys, aligned,
				IOMMU_READ | IOMMU_WRITE | IOMMU_PRIV, GFP_KERNEL);
		if (ret) {
			dma_free_coherent(&icp->mem_pdev->dev, aligned, va, phys);
			return ret;
		}

		reg->vaddr = va;
		reg->dma_addr = target_iova;
		reg->phys_addr = phys;
		reg->size = aligned;
		reg->iommu_mapped = true;
		return 0;
	}

	/* PAS 模式走标准 DMA-API */
	va = dma_alloc_coherent(icp->dev, aligned, &phys, GFP_KERNEL);
	if (!va)
		return -ENOMEM;

	reg->vaddr = va;
	reg->dma_addr = phys;
	reg->phys_addr = phys;
	reg->size = aligned;
	return 0;
}

static void icp_free_region(void *priv, struct icp_hfi_mem_region *reg)
{
	struct camss_icp *icp = priv;

	if (!reg->vaddr)
		return;

	if (icp->res->hw_mode == ICP_HW_A5) {
		if (reg->iommu_mapped)
			iommu_unmap(icp->iommu_domain, reg->dma_addr, reg->size);
		dma_free_coherent(&icp->mem_pdev->dev, reg->size,
				  reg->vaddr, reg->phys_addr);
	} else {
		dma_free_coherent(icp->dev, reg->size, reg->vaddr, reg->dma_addr);
	}

	memset(reg, 0, sizeof(*reg));
}

int icp_dma_alloc(struct camss_icp *icp, struct icp_dma_buf *buf, size_t size)
{
	size_t aligned = PAGE_ALIGN(size);
	unsigned long iova;
	int ret;

	memset(buf, 0, sizeof(*buf));

	if (icp->res->hw_mode != ICP_HW_A5) {
		buf->vaddr = dma_alloc_coherent(icp->dev, aligned, &buf->iova, GFP_KERNEL);
		if (!buf->vaddr)
			return -ENOMEM;
		buf->phys = buf->iova;
		buf->size = aligned;
		return 0;
	}

	iova = gen_pool_alloc(icp->iova_pool, aligned);
	if (!iova)
		return -ENOMEM;

	buf->vaddr = dma_alloc_coherent(&icp->mem_pdev->dev, aligned, &buf->phys, GFP_KERNEL);
	if (!buf->vaddr) {
		gen_pool_free(icp->iova_pool, iova, aligned);
		return -ENOMEM;
	}

	ret = iommu_map(icp->iommu_domain, iova, buf->phys, aligned,
			IOMMU_READ | IOMMU_WRITE | IOMMU_PRIV, GFP_KERNEL);
	if (ret) {
		dma_free_coherent(&icp->mem_pdev->dev, aligned, buf->vaddr, buf->phys);
		gen_pool_free(icp->iova_pool, iova, aligned);
		memset(buf, 0, sizeof(*buf));
		return ret;
	}

	buf->iova = iova;
	buf->size = aligned;
	buf->iommu_mapped = true;
	return 0;
}
EXPORT_SYMBOL_GPL(icp_dma_alloc);

void icp_dma_free(struct camss_icp *icp, struct icp_dma_buf *buf)
{
	if (!buf->vaddr)
		return;

	if (icp->res->hw_mode == ICP_HW_A5) {
		if (buf->iommu_mapped)
			iommu_unmap(icp->iommu_domain, buf->iova, buf->size);
		dma_free_coherent(&icp->mem_pdev->dev, buf->size, buf->vaddr, buf->phys);
		if (buf->iova)
			gen_pool_free(icp->iova_pool, buf->iova, buf->size);
	} else {
		dma_free_coherent(icp->dev, buf->size, buf->vaddr, buf->iova);
	}

	memset(buf, 0, sizeof(*buf));
}
EXPORT_SYMBOL_GPL(icp_dma_free);

int icp_dma_map_sgt(struct camss_icp *icp, struct sg_table *sgt,
		    dma_addr_t *iova_out, size_t *mapped_size)
{
	struct scatterlist *sg;
	unsigned long base_iova, cur_iova;
	size_t total = 0;
	unsigned int i;
	int ret;

	if (!icp || !sgt || !iova_out || !mapped_size)
		return -EINVAL;

	if (icp->res->hw_mode != ICP_HW_A5)
		return -EOPNOTSUPP;

	for_each_sgtable_sg(sgt, sg, i)
		total += PAGE_ALIGN(sg->length);
	if (!total)
		return -EINVAL;

	base_iova = gen_pool_alloc(icp->iova_pool, total);
	if (!base_iova)
		return -ENOMEM;

	cur_iova = base_iova;
	for_each_sgtable_sg(sgt, sg, i) {
		size_t len = PAGE_ALIGN(sg->length);

		ret = iommu_map(icp->iommu_domain, cur_iova, sg_phys(sg), len,
				IOMMU_READ | IOMMU_WRITE | IOMMU_PRIV, GFP_KERNEL);
		if (ret)
			goto err_unmap;
		cur_iova += len;
	}

	*iova_out = base_iova;
	*mapped_size = total;
	return 0;

err_unmap:
	if (cur_iova > base_iova)
		iommu_unmap(icp->iommu_domain, base_iova, cur_iova - base_iova);
	gen_pool_free(icp->iova_pool, base_iova, total);
	return ret;
}
EXPORT_SYMBOL_GPL(icp_dma_map_sgt);

void icp_dma_unmap_iova(struct camss_icp *icp, dma_addr_t iova, size_t size)
{
	if (!icp || !iova || !size || icp->res->hw_mode != ICP_HW_A5)
		return;

	iommu_unmap(icp->iommu_domain, iova, size);
	gen_pool_free(icp->iova_pool, iova, size);
}
EXPORT_SYMBOL_GPL(icp_dma_unmap_iova);

/* ============================================================
 * 中断与硬件寄存器操作
 * ============================================================ */

static void icp_raise_irq(void *priv)
{
	struct camss_icp *icp = priv;

	if (icp->res->hw_mode == ICP_HW_A5)
		writel(A5_IRQ_HOST_INT, icp->csr_base + A5_CSR_HOST2ICPINT);
	else
		writel(1, icp->cirq_base + CIRQ_HOST2ICPINT);
}

static const struct icp_hfi_ops camss_icp_hfi_ops = {
	.raise_irq = icp_raise_irq,
	.alloc_region = icp_alloc_region,
	.free_region = icp_free_region,
};

static irqreturn_t camss_icp_isr(int irq, void *data)
{
	struct camss_icp *icp = data;
	u32 status;

	if (icp->res->hw_mode == ICP_HW_A5) {
		status = readl(icp->csr_base + A5_CSR_A2HOSTINTSTATUS);
		if (!status)
			return IRQ_NONE;
		writel(status, icp->csr_base + A5_CSR_A2HOSTINTCLR);
		if (status & (A5_IRQ_WDT_0 | A5_IRQ_WDT_1)) {
			dev_err_ratelimited(icp->dev, "ICP A5 watchdog IRQ (0x%x)\n", status);
			atomic_set(&icp->wdt_pending, 1);
		}
	} else {
		status = readl(icp->cirq_base + CIRQ_OB_STATUS);
		if (!status)
			return IRQ_NONE;
		writel(status, icp->cirq_base + CIRQ_OB_CLEAR);
	}

	return IRQ_WAKE_THREAD;
}

static irqreturn_t camss_icp_isr_thread(int irq, void *data)
{
	struct camss_icp *icp = data;

	if (atomic_xchg(&icp->wdt_pending, 0)) {
		icp_hfi_dump_sfr(&icp->hfi);
		icp_hfi_abort_all_contexts(&icp->hfi, -EIO);
	}

	icp_hfi_process_msg_queue(&icp->hfi);
	icp_hfi_flush_debug_queue(&icp->hfi);
	return IRQ_HANDLED;
}

/* ============================================================
 * SM8250 Cortex-A5 ELF32-ARM 固件装载与启停
 * ============================================================ */

static int icp_a5_alloc_fw_mem(struct camss_icp *icp)
{
	struct device_node *rmem_np;
	struct reserved_mem *rmem;
	u32 i;
	int ret;

	if (icp->fw_size)
		return 0;

	/* 优先复用 sm8250.dtsi 已预留的 5MB camera_mem，免额外占用系统连续内存 */
	rmem_np = of_parse_phandle(icp->dev->of_node, "memory-region", 0);
	if (rmem_np) {
		rmem = of_reserved_mem_lookup(rmem_np);
		of_node_put(rmem_np);
		if (rmem && rmem->size >= ICP_FW_SIZE_SM8250) {
			void *va = memremap(rmem->base, ICP_FW_SIZE_SM8250, MEMREMAP_WC);

			if (va) {
				ret = iommu_map(icp->iommu_domain, 0x0, rmem->base,
						ICP_FW_SIZE_SM8250,
						IOMMU_READ | IOMMU_WRITE | IOMMU_PRIV,
						GFP_KERNEL);
				if (!ret) {
					icp->fw_vaddr = va;
					icp->fw_phys = rmem->base;
					icp->fw_size = ICP_FW_SIZE_SM8250;
					icp->fw_from_rmem = true;
					return 0;
				}
				memunmap(va);
			}
		}
	}

	/* 兜底：分 5x1MB 分配并连续映射到 IOVA 0x0..0x500000 */
	for (i = 0; i < ICP_FW_MAX_CHUNKS; i++) {
		dma_addr_t pa = 0;
		void *va;

		va = dma_alloc_coherent(&icp->mem_pdev->dev, ICP_FW_CHUNK_SIZE,
					&pa, GFP_KERNEL);
		if (!va) {
			ret = -ENOMEM;
			goto err_chunks;
		}
		ret = iommu_map(icp->iommu_domain, (unsigned long)i * ICP_FW_CHUNK_SIZE,
				pa, ICP_FW_CHUNK_SIZE,
				IOMMU_READ | IOMMU_WRITE | IOMMU_PRIV, GFP_KERNEL);
		if (ret) {
			dma_free_coherent(&icp->mem_pdev->dev, ICP_FW_CHUNK_SIZE, va, pa);
			goto err_chunks;
		}
		icp->fw_chunks_va[i] = va;
		icp->fw_chunks_pa[i] = pa;
		icp->fw_chunk_count = i + 1;
	}

	icp->fw_size = ICP_FW_SIZE_SM8250;
	icp->fw_from_rmem = false;
	return 0;

err_chunks:
	while (icp->fw_chunk_count > 0) {
		u32 idx = --icp->fw_chunk_count;

		iommu_unmap(icp->iommu_domain, (unsigned long)idx * ICP_FW_CHUNK_SIZE,
			    ICP_FW_CHUNK_SIZE);
		dma_free_coherent(&icp->mem_pdev->dev, ICP_FW_CHUNK_SIZE,
				  icp->fw_chunks_va[idx], icp->fw_chunks_pa[idx]);
		icp->fw_chunks_va[idx] = NULL;
		icp->fw_chunks_pa[idx] = 0;
	}
	return ret;
}

static void icp_a5_free_fw_mem(struct camss_icp *icp)
{
	if (!icp->fw_size)
		return;

	if (icp->fw_from_rmem) {
		iommu_unmap(icp->iommu_domain, 0x0, icp->fw_size);
		memunmap(icp->fw_vaddr);
		icp->fw_vaddr = NULL;
		icp->fw_phys = 0;
		icp->fw_from_rmem = false;
	} else {
		while (icp->fw_chunk_count > 0) {
			u32 idx = --icp->fw_chunk_count;

			iommu_unmap(icp->iommu_domain,
				    (unsigned long)idx * ICP_FW_CHUNK_SIZE,
				    ICP_FW_CHUNK_SIZE);
			dma_free_coherent(&icp->mem_pdev->dev, ICP_FW_CHUNK_SIZE,
					  icp->fw_chunks_va[idx], icp->fw_chunks_pa[idx]);
			icp->fw_chunks_va[idx] = NULL;
			icp->fw_chunks_pa[idx] = 0;
		}
	}
	icp->fw_size = 0;
}

static void icp_a5_fw_zero(struct camss_icp *icp)
{
	u32 i;

	if (icp->fw_from_rmem) {
		memset(icp->fw_vaddr, 0, icp->fw_size);
		return;
	}

	for (i = 0; i < icp->fw_chunk_count; i++)
		memset(icp->fw_chunks_va[i], 0, ICP_FW_CHUNK_SIZE);
}

static void icp_a5_fw_write(struct camss_icp *icp, u32 dst_off,
			    const u8 *src, u32 len)
{
	if (icp->fw_from_rmem) {
		memcpy((u8 *)icp->fw_vaddr + dst_off, src, len);
		return;
	}

	while (len) {
		u32 idx = dst_off / ICP_FW_CHUNK_SIZE;
		u32 off = dst_off % ICP_FW_CHUNK_SIZE;
		u32 chunk = min_t(u32, len, ICP_FW_CHUNK_SIZE - off);

		memcpy((u8 *)icp->fw_chunks_va[idx] + off, src, chunk);
		dst_off += chunk;
		src += chunk;
		len -= chunk;
	}
}

static int icp_a5_load_elf(struct camss_icp *icp)
{
	const struct firmware *fw;
	const struct elf32_hdr *ehdr;
	const struct elf32_phdr *phdrs;
	const char *fw_name = icp->res->default_fw;
	u32 i;
	int ret;

	of_property_read_string(icp->dev->of_node, "firmware-name", &fw_name);

	ret = request_firmware(&fw, fw_name, icp->dev);
	if (ret) {
		dev_err(icp->dev, "Failed to load firmware %s: %d\n", fw_name, ret);
		return ret;
	}

	if (fw->size < sizeof(*ehdr)) {
		ret = -EINVAL;
		goto out_release;
	}

	ehdr = (const struct elf32_hdr *)fw->data;
	if (memcmp(ehdr->e_ident, ELFMAG, SELFMAG) != 0 ||
	    ehdr->e_ident[EI_CLASS] != ELFCLASS32 ||
	    ehdr->e_machine != EM_ARM) {
		dev_err(icp->dev, "Invalid ICP ELF header (class=%u mach=%u)\n",
			ehdr->e_ident[EI_CLASS], ehdr->e_machine);
		ret = -EINVAL;
		goto out_release;
	}

	if (ehdr->e_phoff + (size_t)ehdr->e_phnum * sizeof(*phdrs) > fw->size) {
		ret = -EINVAL;
		goto out_release;
	}

	phdrs = (const struct elf32_phdr *)(fw->data + ehdr->e_phoff);
	icp_a5_fw_zero(icp);

	for (i = 0; i < ehdr->e_phnum; i++) {
		const struct elf32_phdr *p = &phdrs[i];

		if (!p->p_flags || !p->p_memsz)
			continue;

		if ((u64)p->p_vaddr + p->p_memsz > icp->fw_size ||
		    (u64)p->p_offset + p->p_filesz > fw->size) {
			dev_err(icp->dev,
				"ICP ELF phdr[%u] out of bounds (va=0x%x mem=0x%x file=0x%x)\n",
				i, p->p_vaddr, p->p_memsz, p->p_filesz);
			ret = -EINVAL;
			goto out_release;
		}

		if (p->p_filesz)
			icp_a5_fw_write(icp, p->p_vaddr, fw->data + p->p_offset, p->p_filesz);
	}

	wmb();
	dev_info(icp->dev, "Loaded ICP firmware %s (%zu bytes, %u phdrs)\n",
		 fw_name, fw->size, ehdr->e_phnum);
	ret = 0;

out_release:
	release_firmware(fw);
	return ret;
}

static void icp_a5_latch_gp_regs(struct camss_icp *icp)
{
	const struct hfi_resources *res = &icp->res->hfi_res;
	struct icp_hfi_mem *m = &icp->hfi.hfi_mem;

	writel(lower_32_bits(m->q_tbl.dma_addr), icp->csr_base + A5_REG_QTBL_PTR);
	writel(lower_32_bits(m->sfr.dma_addr), icp->csr_base + A5_REG_SFR_PTR);
	writel(res->shmem_iova, icp->csr_base + A5_REG_SHARED_MEM_PTR);
	writel(res->shmem_size, icp->csr_base + A5_REG_SHARED_MEM_SIZE);
	writel(lower_32_bits(m->secheap.dma_addr), icp->csr_base + A5_REG_UNCACHED_HEAP_PTR);
	writel(res->secheap_size, icp->csr_base + A5_REG_UNCACHED_HEAP_SIZE);
	writel(lower_32_bits(m->qdss.dma_addr), icp->csr_base + A5_REG_QDSS_IOVA);
	writel(res->qdss_size, icp->csr_base + A5_REG_QDSS_SIZE);
	writel(res->io1_iova, icp->csr_base + A5_REG_IO_REGION_1_IOVA);
	writel(res->io1_size, icp->csr_base + A5_REG_IO_REGION_1_SIZE);
	writel(res->io2_iova, icp->csr_base + A5_REG_IO_REGION_2_IOVA);
	writel(res->io2_size, icp->csr_base + A5_REG_IO_REGION_2_SIZE);
	wmb();
}

static void icp_a5_disable_cpu(struct camss_icp *icp)
{
	u32 status = 0, val;
	int ret;

	ret = readl_poll_timeout(icp->csr_base + A5_CSR_A5_STATUS,
				 status, status & A5_STATUS_WFI,
				 1000, ICP_WFI_POLL_TIMEOUT_US);
	if (ret)
		dev_warn(icp->dev, "ICP A5 WFI timeout (status=0x%x)\n", status);

	val = readl(icp->csr_base + A5_CSR_A5_CONTROL);
	val &= ~(A5_CTRL_A5_EN | A5_CTRL_WAKE_UP_EN);
	writel(val, icp->csr_base + A5_CSR_A5_CONTROL);

	val = readl(icp->csr_base + A5_CSR_NSEC_RESET);
	writel(val, icp->csr_base + A5_CSR_NSEC_RESET);

	writel(ICP_INIT_REQUEST_RESET, icp->csr_base + A5_REG_HOST_ICP_INIT_REQ);
	writel(0, icp->csr_base + A5_CSR_A2HOSTINTEN);
	wmb();
}

/*
 * SM8250 主线 camcc-sm8250.c 未将 bps_gdsc/ipe_0_gdsc 挂在 titan_top_gdsc 子域下，
 * 若按 dev_link 异步下电，titan_top_gdsc 会早于 bps/ipe 关闭而报 stuck at 'on'。
 * 此处显式按 mmcx -> top -> bps -> ipe 同步上电，并严格逆序同步下电。
 */
static int icp_pds_power_on(struct camss_icp *icp)
{
	struct device *ordered[4];
	int count = 0, i, ret;

	if (!icp->pd_list)
		return pm_runtime_resume_and_get(icp->dev);

	if (icp->top_pd || icp->bps_pd || icp->ipe_pd || icp->mmcx_pd) {
		if (icp->mmcx_pd)
			ordered[count++] = icp->mmcx_pd;
		if (icp->top_pd)
			ordered[count++] = icp->top_pd;
		if (icp->bps_pd)
			ordered[count++] = icp->bps_pd;
		if (icp->ipe_pd)
			ordered[count++] = icp->ipe_pd;
	} else {
		for (i = 0; i < icp->pd_list->num_pds && count < 4; i++)
			ordered[count++] = icp->pd_list->pd_devs[i];
	}

	for (i = 0; i < count; i++) {
		ret = pm_runtime_resume_and_get(ordered[i]);
		if (ret < 0)
			goto err_put;
		if (ordered[i] == icp->mmcx_pd) {
			ret = dev_pm_genpd_set_performance_state(icp->mmcx_pd,
								 ICP_MMCX_SVS_LEVEL);
			if (ret)
				dev_warn(icp->dev, "MMCX SVS vote failed: %d\n", ret);
		}
	}

	return 0;

err_put:
	while (--i >= 0) {
		if (ordered[i] == icp->mmcx_pd)
			dev_pm_genpd_set_performance_state(icp->mmcx_pd, 0);
		pm_runtime_put_sync(ordered[i]);
	}
	return ret;
}

static void icp_pds_power_off(struct camss_icp *icp)
{
	struct device *ordered[4];
	int count = 0, i;

	if (!icp->pd_list) {
		pm_runtime_put_sync(icp->dev);
		return;
	}

	if (icp->top_pd || icp->bps_pd || icp->ipe_pd || icp->mmcx_pd) {
		if (icp->ipe_pd)
			ordered[count++] = icp->ipe_pd;
		if (icp->bps_pd)
			ordered[count++] = icp->bps_pd;
		if (icp->top_pd)
			ordered[count++] = icp->top_pd;
		if (icp->mmcx_pd)
			ordered[count++] = icp->mmcx_pd;
	} else {
		for (i = icp->pd_list->num_pds - 1; i >= 0 && count < 4; i--)
			ordered[count++] = icp->pd_list->pd_devs[i];
	}

	for (i = 0; i < count; i++) {
		if (ordered[i] == icp->mmcx_pd)
			dev_pm_genpd_set_performance_state(icp->mmcx_pd, 0);
		pm_runtime_put_sync(ordered[i]);
	}
}

static int icp_enable_hw_resources(struct camss_icp *icp)
{
	int i, ret;

	ret = icp_pds_power_on(icp);
	if (ret < 0) {
		dev_err(icp->dev, "icp_pds_power_on failed: %d\n", ret);
		return ret;
	}

	for (i = 0; i < icp->res->clk_num; i++) {
		if (icp->res->clks[i].rate)
			clk_set_rate(icp->clks[i].clk, icp->res->clks[i].rate);
	}

	ret = clk_bulk_prepare_enable(icp->res->clk_num, icp->clks);
	if (ret) {
		dev_err(icp->dev, "clk_bulk_prepare_enable failed: %d\n", ret);
		goto err_pd;
	}

	for (i = 0; i < icp->res->noc_num; i++) {
		if (!icp->icc_paths[i])
			continue;
		ret = icc_set_bw(icp->icc_paths[i], 100000, 1000000);
		if (ret) {
			dev_err(icp->dev, "icc_set_bw(%s) failed: %d\n",
				icp->res->noc_names[i], ret);
			goto err_icc;
		}
	}

	return 0;

err_icc:
	while (--i >= 0) {
		if (icp->icc_paths[i])
			icc_set_bw(icp->icc_paths[i], 0, 0);
	}
	clk_bulk_disable_unprepare(icp->res->clk_num, icp->clks);
err_pd:
	icp_pds_power_off(icp);
	return ret;
}

static void icp_disable_hw_resources(struct camss_icp *icp)
{
	int i;

	for (i = 0; i < icp->res->noc_num; i++) {
		if (icp->icc_paths[i])
			icc_set_bw(icp->icc_paths[i], 0, 0);
	}

	clk_bulk_disable_unprepare(icp->res->clk_num, icp->clks);
	icp_pds_power_off(icp);
}

static int icp_boot_a5(struct camss_icp *icp)
{
	u32 hw_ver, status = 0;
	int ret;

	ret = icp_enable_hw_resources(icp);
	if (ret)
		return ret;

	hw_ver = readl(icp->csr_base + A5_CSR_HW_VERSION);
	icp->hw_version = hw_ver;
	dev_info(icp->dev, "SM8250 ICP A5 HW version: 0x%08x\n", hw_ver);
	if (!hw_ver || hw_ver == 0xffffffffU) {
		dev_err(icp->dev, "Invalid A5 HW version: 0x%08x\n", hw_ver);
		ret = -EIO;
		goto err_hw;
	}

	ret = icp_a5_alloc_fw_mem(icp);
	if (ret)
		goto err_hw;

	ret = icp_hfi_init_queues(&icp->hfi);
	if (ret)
		goto err_hw;

	icp_hfi_reset_queues(&icp->hfi);

	/* 严格按原厂 cam_icp_hw_mgr.c 时序：先使能 A5 并脉冲复位，再装载 ELF */
	writel(0, icp->csr_base + A5_CSR_A2HOSTINTEN);
	writel(0x7, icp->csr_base + A5_CSR_A2HOSTINTCLR);
	writel(ICP_INIT_REQUEST_RESET, icp->csr_base + A5_REG_HOST_ICP_INIT_REQ);
	writel(ICP_INIT_RESP_RESET, icp->csr_base + A5_REG_ICP_HOST_INIT_RESP);
	writel(A5_CTRL_A5_EN, icp->csr_base + A5_CSR_A5_CONTROL);
	writel(0x10, icp->csr_base + A5_CSR_NSEC_RESET);
	wmb();

	ret = icp_a5_load_elf(icp);
	if (ret)
		goto err_cpu;

	/* 先写齐所有 GP 地址寄存器，再置位 INIT_REQ 并唤醒 Cortex-A5 */
	icp_a5_latch_gp_regs(icp);
	writel(ICP_INIT_REQUEST_SET, icp->csr_base + A5_REG_HOST_ICP_INIT_REQ);
	wmb();
	writel(A5_CTRL_RUN_MASK, icp->csr_base + A5_CSR_A5_CONTROL);
	wmb();

	ret = readl_poll_timeout(icp->csr_base + A5_REG_ICP_HOST_INIT_RESP,
				 status,
				 status == ICP_INIT_RESP_SUCCESS ||
				 status == ICP_INIT_RESP_FAILED,
				 ICP_HFI_POLL_DELAY_US, ICP_HFI_POLL_TIMEOUT_US);
	if (ret || status != ICP_INIT_RESP_SUCCESS) {
		dev_err(icp->dev,
			"ICP A5 init handshake failed: ret=%d resp=0x%x fw_ver=0x%x a5_status=0x%x\n",
			ret, status,
			readl(icp->csr_base + A5_REG_FW_VERSION),
			readl(icp->csr_base + A5_CSR_A5_STATUS));
		icp_hfi_dump_sfr(&icp->hfi);
		ret = ret ?: -EIO;
		goto err_cpu;
	}

	icp->hfi.fw_version = readl(icp->csr_base + A5_REG_FW_VERSION);
	dev_info(icp->dev, "ICP A5 firmware booted: fw_version=0x%08x\n",
		 icp->hfi.fw_version);

	/* 开启 A5 -> Host 消息与看门狗中断 */
	writel(A5_IRQ_HOST_INT | A5_IRQ_WDT_0, icp->csr_base + A5_CSR_A2HOSTINTEN);
	wmb();

	ret = icp_hfi_core_init(&icp->hfi, 3000);
	if (ret)
		goto err_cpu;

	/* 下发 BPS/IPE UBWC 读写配置字 */
	if (icp->bps_ubwc.fetch_cfg || icp->ipe_ubwc.fetch_cfg) {
		ret = icp_hfi_set_ubwc_config_ex(&icp->hfi,
						 icp->bps_ubwc.fetch_cfg,
						 icp->bps_ubwc.write_cfg,
						 icp->ipe_ubwc.fetch_cfg,
						 icp->ipe_ubwc.write_cfg);
		if (ret)
			dev_warn(icp->dev, "UBWC_CONFIG_EX send failed: %d\n", ret);
	}

	icp->booted = true;
	return 0;

err_cpu:
	icp_a5_disable_cpu(icp);
err_hw:
	icp_disable_hw_resources(icp);
	return ret;
}

static int icp_boot_pas(struct camss_icp *icp)
{
	const struct firmware *fw;
	struct device_node *node;
	struct resource r;
	const char *fw_name = icp->res->default_fw;
	void *vaddr;
	ssize_t fw_size;
	u32 status = 0;
	int ret;

	ret = icp_enable_hw_resources(icp);
	if (ret)
		return ret;

	icp->hw_version = readl(icp->csr_base + A5_CSR_HW_VERSION);
	writel(0x7f, icp->cirq_base + CIRQ_OB_CLEAR);
	writel(CIRQ_ICP2HOSTINT | CIRQ_WDT_BITE_WS0, icp->cirq_base + CIRQ_OB_MASK);

	of_property_read_string(icp->dev->of_node, "firmware-name", &fw_name);
	node = of_parse_phandle(icp->dev->of_node, "memory-region", 0);
	if (!node) {
		ret = -ENODEV;
		goto err_hw;
	}
	ret = of_address_to_resource(node, 0, &r);
	of_node_put(node);
	if (ret)
		goto err_hw;

	ret = request_firmware(&fw, fw_name, icp->dev);
	if (ret)
		goto err_hw;

	fw_size = qcom_mdt_get_size(fw);
	if (fw_size < 0 || (size_t)fw_size > resource_size(&r)) {
		release_firmware(fw);
		ret = -EINVAL;
		goto err_hw;
	}

	vaddr = ioremap_wc(r.start, resource_size(&r));
	if (!vaddr) {
		release_firmware(fw);
		ret = -ENOMEM;
		goto err_hw;
	}

	ret = qcom_mdt_load(icp->dev, fw, fw_name, icp->res->pas_id,
			    vaddr, r.start, resource_size(&r), NULL);
	iounmap(vaddr);
	release_firmware(fw);
	if (ret)
		goto err_hw;

	ret = icp_hfi_init_queues(&icp->hfi);
	if (ret)
		goto err_hw;

	ret = qcom_scm_pas_auth_and_reset(icp->res->pas_id);
	if (ret)
		goto err_hw;

	writel(lower_32_bits(icp->hfi.hfi_mem.q_tbl.dma_addr),
	       icp->csr_base + PAS_REG_QTBL_PTR);
	writel(lower_32_bits(icp->hfi.hfi_mem.sfr.dma_addr),
	       icp->csr_base + PAS_REG_SFR_PTR);
	writel(ICP_INIT_REQUEST_SET, icp->csr_base + PAS_REG_HOST_ICP_INIT_REQ);
	wmb();

	ret = readl_poll_timeout(icp->csr_base + PAS_REG_ICP_HOST_INIT_RESP,
				 status, status == ICP_INIT_RESP_SUCCESS,
				 ICP_HFI_POLL_DELAY_US, ICP_HFI_POLL_TIMEOUT_US);
	if (ret) {
		qcom_scm_pas_shutdown(icp->res->pas_id);
		goto err_hw;
	}

	icp->hfi.fw_version = readl(icp->csr_base + PAS_REG_FW_VERSION);
	ret = icp_hfi_core_init(&icp->hfi, 3000);
	if (ret) {
		qcom_scm_pas_shutdown(icp->res->pas_id);
		goto err_hw;
	}

	icp->booted = true;
	return 0;

err_hw:
	icp_disable_hw_resources(icp);
	return ret;
}

static int icp_power_get_locked(struct camss_icp *icp)
{
	int ret = 0;

	if (icp->power_ref == 0) {
		if (icp->res->hw_mode == ICP_HW_A5)
			ret = icp_boot_a5(icp);
		else
			ret = icp_boot_pas(icp);
		if (ret)
			return ret;
	}

	icp->power_ref++;
	return 0;
}

static void icp_power_put_locked(struct camss_icp *icp)
{
	if (!icp->power_ref)
		return;

	icp->power_ref--;
	if (icp->power_ref > 0)
		return;

	if (icp->booted) {
		if (icp->hfi.ready)
			icp_hfi_pc_prep(&icp->hfi, 1000);
		icp->hfi.ready = false;

		if (icp->res->hw_mode == ICP_HW_A5)
			icp_a5_disable_cpu(icp);
		else
			qcom_scm_pas_shutdown(icp->res->pas_id);

		icp->booted = false;
		icp_disable_hw_resources(icp);
	}
}

/* ============================================================
 * 对 BPS / IPE 导出的公共会话 API
 * ============================================================ */

struct camss_icp *icp_get(struct device *client_dev)
{
	struct device_node *icp_np;
	struct platform_device *icp_pdev;
	struct camss_icp *icp;

	icp_np = of_parse_phandle(client_dev->of_node, "qcom,icp", 0);
	if (!icp_np)
		return ERR_PTR(-ENODEV);

	icp_pdev = of_find_device_by_node(icp_np);
	of_node_put(icp_np);
	if (!icp_pdev)
		return ERR_PTR(-EPROBE_DEFER);

	icp = platform_get_drvdata(icp_pdev);
	if (!icp) {
		put_device(&icp_pdev->dev);
		return ERR_PTR(-EPROBE_DEFER);
	}

	return icp;
}
EXPORT_SYMBOL_GPL(icp_get);

void icp_put(struct camss_icp *icp)
{
	if (icp)
		put_device(icp->dev);
}
EXPORT_SYMBOL_GPL(icp_put);

struct icp_hfi *icp_hfi_get(struct device *icp_dev)
{
	struct camss_icp *icp = dev_get_drvdata(icp_dev);

	if (!icp)
		return ERR_PTR(-ENODEV);

	get_device(icp->dev);
	return &icp->hfi;
}
EXPORT_SYMBOL_GPL(icp_hfi_get);

void icp_hfi_put(struct icp_hfi *hfi)
{
	struct camss_icp *icp = container_of(hfi, struct camss_icp, hfi);

	put_device(icp->dev);
}
EXPORT_SYMBOL_GPL(icp_hfi_put);

int icp_set_ubwc_config(struct camss_icp *icp, u32 dev_type,
			const struct icp_ubwc_cfg *cfg)
{
	if (!icp || !cfg)
		return -EINVAL;

	mutex_lock(&icp->power_lock);
	if (dev_type == HFI_DEV_TYPE_BPS ||
	    dev_type == HFI_DEV_TYPE_BPS_RT ||
	    dev_type == HFI_DEV_TYPE_BPS_SEMI_RT)
		icp->bps_ubwc = *cfg;
	else
		icp->ipe_ubwc = *cfg;

	if (icp->booted && icp->hfi.ready)
		icp_hfi_set_ubwc_config_ex(&icp->hfi,
					   icp->bps_ubwc.fetch_cfg,
					   icp->bps_ubwc.write_cfg,
					   icp->ipe_ubwc.fetch_cfg,
					   icp->ipe_ubwc.write_cfg);
	mutex_unlock(&icp->power_lock);
	return 0;
}
EXPORT_SYMBOL_GPL(icp_set_ubwc_config);

struct icp_context *icp_ctx_create(struct camss_icp *icp, u32 dev_type,
				   void (*callback)(struct icp_context *ctx, int status),
				   void *priv)
{
	struct icp_context *ctx;
	int ret;

	if (!icp)
		return ERR_PTR(-EINVAL);

	ctx = kzalloc(sizeof(*ctx), GFP_KERNEL);
	if (!ctx)
		return ERR_PTR(-ENOMEM);

	ctx->icp = icp;
	ctx->dev_type = dev_type;
	ctx->callback = callback;
	ctx->priv = priv;
	init_completion(&ctx->done);

	mutex_lock(&icp->power_lock);
	ret = icp_power_get_locked(icp);
	mutex_unlock(&icp->power_lock);
	if (ret)
		goto err_free;

	ret = icp_hfi_register_ctx(&icp->hfi, ctx);
	if (ret)
		goto err_power;

	ret = icp_hfi_create_handle(&icp->hfi, ctx, dev_type, 2000);
	if (ret)
		goto err_unreg;

	return ctx;

err_unreg:
	icp_hfi_unregister_ctx(&icp->hfi, ctx);
err_power:
	mutex_lock(&icp->power_lock);
	icp_power_put_locked(icp);
	mutex_unlock(&icp->power_lock);
err_free:
	kfree(ctx);
	return ERR_PTR(ret);
}
EXPORT_SYMBOL_GPL(icp_ctx_create);

void icp_ctx_destroy(struct icp_context *ctx)
{
	struct camss_icp *icp;

	if (!ctx)
		return;

	icp = ctx->icp;
	if (ctx->fw_handle)
		icp_hfi_destroy_handle(&icp->hfi, ctx, 2000);

	icp_hfi_unregister_ctx(&icp->hfi, ctx);

	mutex_lock(&icp->power_lock);
	icp_power_put_locked(icp);
	mutex_unlock(&icp->power_lock);

	kfree(ctx);
}
EXPORT_SYMBOL_GPL(icp_ctx_destroy);

int icp_ctx_config_io(struct icp_context *ctx, dma_addr_t cfg_iova, u32 cfg_size)
{
	struct camss_icp *icp;
	u32 opcode;
	unsigned long rem;
	int ret;

	if (!ctx || !cfg_iova || !cfg_size)
		return -EINVAL;

	icp = ctx->icp;
	opcode = (ctx->dev_type == HFI_DEV_TYPE_BPS ||
		  ctx->dev_type == HFI_DEV_TYPE_BPS_RT ||
		  ctx->dev_type == HFI_DEV_TYPE_BPS_SEMI_RT) ?
		 HFI_IPEBPS_CMD_OPCODE_BPS_CONFIG_IO :
		 HFI_IPEBPS_CMD_OPCODE_IPE_CONFIG_IO;

	reinit_completion(&ctx->done);
	ctx->result = -ETIMEDOUT;

	ret = icp_hfi_send_async_indirect(&icp->hfi, ctx, opcode,
					  lower_32_bits(cfg_iova), 0);
	if (ret)
		return ret;

	rem = wait_for_completion_timeout(&ctx->done, msecs_to_jiffies(2000));
	if (!rem)
		return -ETIMEDOUT;

	return ctx->result;
}
EXPORT_SYMBOL_GPL(icp_ctx_config_io);

int icp_ctx_submit_frame(struct icp_context *ctx, const struct icp_frame_request *req)
{
	struct camss_icp *icp;
	u32 opcode;

	int ret;

	if (!ctx || !req || !req->cmdbufs_iova)
		return -EINVAL;

	icp = ctx->icp;
	opcode = (ctx->dev_type == HFI_DEV_TYPE_BPS ||
		  ctx->dev_type == HFI_DEV_TYPE_BPS_RT ||
		  ctx->dev_type == HFI_DEV_TYPE_BPS_SEMI_RT) ?
		 HFI_IPEBPS_CMD_OPCODE_BPS_FRAME_PROCESS :
		 HFI_IPEBPS_CMD_OPCODE_IPE_FRAME_PROCESS;

	atomic_set(&ctx->job_active, 1);
	ret = icp_hfi_send_async_indirect(&icp->hfi, ctx, opcode,
					  lower_32_bits(req->cmdbufs_iova),
					  req->user_cookie);
	if (ret)
		atomic_set(&ctx->job_active, 0);
	return ret;
}
EXPORT_SYMBOL_GPL(icp_ctx_submit_frame);

int icp_ctx_abort(struct icp_context *ctx)
{
	int ret;

	if (!ctx)
		return -EINVAL;

	ret = icp_hfi_send_abort(&ctx->icp->hfi, ctx, 1000);
	if (atomic_xchg(&ctx->job_active, 0) && ctx->callback)
		ctx->callback(ctx, ret ? ret : -ECANCELED);
	return ret;
}
EXPORT_SYMBOL_GPL(icp_ctx_abort);

int icp_ctx_mem_map(struct icp_context *ctx, dma_addr_t iova, u32 len)
{
	if (!ctx || !iova || !len)
		return -EINVAL;

	return icp_hfi_send_mem_map(&ctx->icp->hfi, ctx,
				    lower_32_bits(iova), len, true, 2000);
}
EXPORT_SYMBOL_GPL(icp_ctx_mem_map);

int icp_ctx_mem_unmap(struct icp_context *ctx, dma_addr_t iova, u32 len)
{
	if (!ctx || !iova || !len)
		return -EINVAL;

	return icp_hfi_send_mem_map(&ctx->icp->hfi, ctx,
				    lower_32_bits(iova), len, false, 2000);
}
EXPORT_SYMBOL_GPL(icp_ctx_mem_unmap);

/* ============================================================
 * DebugFS 真机自检接口：冷启 -> SYS_INIT -> PING -> BPS/IPE 建拆句柄 -> WFI 休眠
 * ============================================================ */

static int icp_run_selftest(struct camss_icp *icp)
{
	struct icp_context *bps_ctx = NULL;
	struct icp_context *ipe_ctx = NULL;
	int ret;

	memset(&icp->st, 0, sizeof(icp->st));
	icp->st.last_rc = -EAGAIN;

	mutex_lock(&icp->power_lock);
	ret = icp_power_get_locked(icp);
	mutex_unlock(&icp->power_lock);
	if (ret) {
		icp->st.last_rc = ret;
		return ret;
	}

	icp->st.hw_version = icp->hw_version;
	icp->st.fw_version = icp->hfi.fw_version;
	icp->st.api_version = icp->hfi.api_version;

	ret = icp_hfi_ping(&icp->hfi, 0x454c495348383250ULL, 2000);
	if (ret) {
		dev_err(icp->dev, "ICP selftest PING failed: %d\n", ret);
		goto out_put;
	}
	icp->st.ping_ok = true;

	bps_ctx = icp_ctx_create(icp, HFI_DEV_TYPE_BPS, NULL, NULL);
	if (IS_ERR(bps_ctx)) {
		ret = PTR_ERR(bps_ctx);
		bps_ctx = NULL;
		dev_err(icp->dev, "ICP selftest CREATE_HANDLE(BPS) failed: %d\n", ret);
		goto out_put;
	}
	icp->st.bps_handle = bps_ctx->fw_handle;

	ipe_ctx = icp_ctx_create(icp, HFI_DEV_TYPE_IPE, NULL, NULL);
	if (IS_ERR(ipe_ctx)) {
		ret = PTR_ERR(ipe_ctx);
		ipe_ctx = NULL;
		dev_err(icp->dev, "ICP selftest CREATE_HANDLE(IPE) failed: %d\n", ret);
		goto out_destroy_bps;
	}
	icp->st.ipe_handle = ipe_ctx->fw_handle;

	dev_info(icp->dev,
		 "ICP selftest PASS: hw=0x%08x fw=0x%08x api=0x%08x ping=OK bps_hdl=0x%x ipe_hdl=0x%x\n",
		 icp->st.hw_version, icp->st.fw_version, icp->st.api_version,
		 icp->st.bps_handle, icp->st.ipe_handle);

	icp_ctx_destroy(ipe_ctx);
out_destroy_bps:
	if (bps_ctx)
		icp_ctx_destroy(bps_ctx);
out_put:
	mutex_lock(&icp->power_lock);
	icp_power_put_locked(icp);
	mutex_unlock(&icp->power_lock);

	icp->st.last_rc = ret;
	return ret;
}

static ssize_t icp_debugfs_selftest_write(struct file *file,
					  const char __user *ubuf,
					  size_t count, loff_t *ppos)
{
	struct camss_icp *icp = file->private_data;
	int ret = icp_run_selftest(icp);

	return ret ? ret : count;
}

static const struct file_operations icp_debugfs_selftest_fops = {
	.owner = THIS_MODULE,
	.open = simple_open,
	.write = icp_debugfs_selftest_write,
};

static int icp_debugfs_status_show(struct seq_file *s, void *unused)
{
	struct camss_icp *icp = s->private;

	seq_printf(s, "hw_mode: %s\n", icp->res->hw_mode == ICP_HW_A5 ? "sm8250-a5" : "pas");
	seq_printf(s, "booted: %u\n", icp->booted);
	seq_printf(s, "power_ref: %u\n", icp->power_ref);
	seq_printf(s, "hw_version: 0x%08x\n", icp->st.hw_version);
	seq_printf(s, "fw_version: 0x%08x\n", icp->st.fw_version);
	seq_printf(s, "api_version: 0x%08x\n", icp->st.api_version);
	seq_printf(s, "ping_ok: %u\n", icp->st.ping_ok);
	seq_printf(s, "bps_handle: 0x%x\n", icp->st.bps_handle);
	seq_printf(s, "ipe_handle: 0x%x\n", icp->st.ipe_handle);
	seq_printf(s, "last_rc: %d\n", icp->st.last_rc);
	return 0;
}
DEFINE_SHOW_ATTRIBUTE(icp_debugfs_status);

/* ============================================================
 * Platform Probe / Remove 与 SM8250 / X1E80100 资源表
 * ============================================================ */

static int icp_setup_a5_iommu(struct camss_icp *icp)
{
	struct platform_device_info pinfo = {
		.parent = icp->dev,
		.name = "camss-icp-mem",
		.id = PLATFORM_DEVID_AUTO,
		.dma_mask = DMA_BIT_MASK(64),
	};
	int ret;

	icp->mem_pdev = platform_device_register_full(&pinfo);
	if (IS_ERR(icp->mem_pdev)) {
		ret = PTR_ERR(icp->mem_pdev);
		icp->mem_pdev = NULL;
		return ret;
	}
	/* 显式保持非一致 DMA，确保分配出的缓冲为非缓存写合并页 */
	icp->mem_pdev->dev.dma_coherent = false;

	icp->iommu_domain = iommu_paging_domain_alloc(icp->dev);
	if (IS_ERR(icp->iommu_domain)) {
		ret = PTR_ERR(icp->iommu_domain);
		icp->iommu_domain = NULL;
		dev_err(icp->dev, "iommu_paging_domain_alloc failed: %d\n", ret);
		goto err_mem_pdev;
	}

	ret = iommu_attach_device(icp->iommu_domain, icp->dev);
	if (ret) {
		dev_err(icp->dev, "iommu_attach_device failed: %d\n", ret);
		goto err_domain;
	}

	icp->iova_pool = gen_pool_create(PAGE_SHIFT, -1);
	if (!icp->iova_pool) {
		ret = -ENOMEM;
		goto err_detach;
	}

	/* 在 IO1 区域 (0x17600000..0xdff00000) 内预留 512MB 池供命令(MEM_MAP)与图像帧映射 */
	ret = gen_pool_add(icp->iova_pool, icp->res->hfi_res.io1_iova,
			   SZ_512M, -1);
	if (ret)
		goto err_pool;

	return 0;

err_pool:
	gen_pool_destroy(icp->iova_pool);
	icp->iova_pool = NULL;
err_detach:
	iommu_detach_device(icp->iommu_domain, icp->dev);
err_domain:
	iommu_domain_free(icp->iommu_domain);
	icp->iommu_domain = NULL;
err_mem_pdev:
	platform_device_unregister(icp->mem_pdev);
	icp->mem_pdev = NULL;
	return ret;
}

static void icp_teardown_a5_iommu(struct camss_icp *icp)
{
	icp_hfi_deinit_queues(&icp->hfi);
	icp_a5_free_fw_mem(icp);

	if (icp->iova_pool) {
		gen_pool_destroy(icp->iova_pool);
		icp->iova_pool = NULL;
	}
	if (icp->iommu_domain) {
		iommu_detach_device(icp->iommu_domain, icp->dev);
		iommu_domain_free(icp->iommu_domain);
		icp->iommu_domain = NULL;
	}
	if (icp->mem_pdev) {
		platform_device_unregister(icp->mem_pdev);
		icp->mem_pdev = NULL;
	}
}

static int camss_icp_probe(struct platform_device *pdev)
{
	struct dev_pm_domain_attach_data pd_data = {
		.pd_flags = 0,
	};
	const struct camss_icp_resources *res;
	struct camss_icp *icp;
	int i, idx, ret;

	res = of_device_get_match_data(&pdev->dev);
	if (!res)
		return -EINVAL;

	icp = devm_kzalloc(&pdev->dev, sizeof(*icp), GFP_KERNEL);
	if (!icp)
		return -ENOMEM;

	icp->dev = &pdev->dev;
	icp->res = res;
	mutex_init(&icp->power_lock);

	icp->hfi.dev = icp->dev;
	icp->hfi.res = &res->hfi_res;
	icp->hfi.ops = &camss_icp_hfi_ops;
	icp->hfi.priv = icp;
	mutex_init(&icp->hfi.cmd_lock);
	mutex_init(&icp->hfi.msg_lock);
	init_completion(&icp->hfi.init_complete);
	init_completion(&icp->hfi.ping_complete);
	init_completion(&icp->hfi.pc_prep_complete);
	idr_init(&icp->hfi.ctx_idr);
	spin_lock_init(&icp->hfi.ctx_lock);

	/* 默认 SM8250 LPDDR5 UBWC 配置，可被 DT 属性覆盖 */
	icp->bps_ubwc.fetch_cfg = 0x7083;
	icp->bps_ubwc.write_cfg = 0x1620f;
	icp->ipe_ubwc.fetch_cfg = 0x7083;
	icp->ipe_ubwc.write_cfg = 0x1620f;
	of_property_read_u32(pdev->dev.of_node, "ubwc-bps-fetch-cfg", &icp->bps_ubwc.fetch_cfg);
	of_property_read_u32(pdev->dev.of_node, "ubwc-bps-write-cfg", &icp->bps_ubwc.write_cfg);
	of_property_read_u32(pdev->dev.of_node, "ubwc-ipe-fetch-cfg", &icp->ipe_ubwc.fetch_cfg);
	of_property_read_u32(pdev->dev.of_node, "ubwc-ipe-write-cfg", &icp->ipe_ubwc.write_cfg);

	if (res->hw_mode == ICP_HW_A5) {
		icp->csr_base = devm_platform_ioremap_resource_byname(pdev, "sierra");
		if (IS_ERR(icp->csr_base))
			return PTR_ERR(icp->csr_base);
	} else {
		icp->csr_base = devm_platform_ioremap_resource_byname(pdev, "csr");
		if (IS_ERR(icp->csr_base))
			return PTR_ERR(icp->csr_base);
		icp->cirq_base = devm_platform_ioremap_resource_byname(pdev, "cirq");
		if (IS_ERR(icp->cirq_base))
			return PTR_ERR(icp->cirq_base);
	}

	icp->irq = platform_get_irq(pdev, 0);
	if (icp->irq < 0)
		return icp->irq;

	ret = dev_pm_domain_attach_list(&pdev->dev, &pd_data, &icp->pd_list);
	if (ret < 0 && ret != -EEXIST) {
		dev_err(&pdev->dev, "Failed to attach power domains: %d\n", ret);
		return ret;
	}

	if (icp->pd_list) {
		idx = of_property_match_string(pdev->dev.of_node, "power-domain-names", "mmcx");
		if (idx >= 0 && idx < icp->pd_list->num_pds)
			icp->mmcx_pd = icp->pd_list->pd_devs[idx];
		idx = of_property_match_string(pdev->dev.of_node, "power-domain-names", "top");
		if (idx >= 0 && idx < icp->pd_list->num_pds)
			icp->top_pd = icp->pd_list->pd_devs[idx];
		idx = of_property_match_string(pdev->dev.of_node, "power-domain-names", "bps");
		if (idx >= 0 && idx < icp->pd_list->num_pds)
			icp->bps_pd = icp->pd_list->pd_devs[idx];
		idx = of_property_match_string(pdev->dev.of_node, "power-domain-names", "ipe");
		if (idx >= 0 && idx < icp->pd_list->num_pds)
			icp->ipe_pd = icp->pd_list->pd_devs[idx];
	}

	for (i = 0; i < res->clk_num; i++)
		icp->clks[i].id = res->clks[i].name;

	ret = devm_clk_bulk_get(&pdev->dev, res->clk_num, icp->clks);
	if (ret) {
		dev_err(&pdev->dev, "Failed to get clocks: %d\n", ret);
		goto err_pd;
	}

	for (i = 0; i < res->noc_num; i++) {
		icp->icc_paths[i] = devm_of_icc_get(&pdev->dev, res->noc_names[i]);
		if (IS_ERR(icp->icc_paths[i])) {
			if (PTR_ERR(icp->icc_paths[i]) != -ENODATA) {
				ret = PTR_ERR(icp->icc_paths[i]);
				goto err_pd;
			}
			icp->icc_paths[i] = NULL;
		}
	}

	if (res->hw_mode == ICP_HW_A5) {
		ret = icp_setup_a5_iommu(icp);
		if (ret)
			goto err_pd;
	}

	platform_set_drvdata(pdev, icp);

	ret = devm_request_threaded_irq(&pdev->dev, icp->irq,
					camss_icp_isr, camss_icp_isr_thread,
					IRQF_TRIGGER_RISING | IRQF_ONESHOT,
					"camss-icp", icp);
	if (ret) {
		dev_err(&pdev->dev, "Failed to request IRQ %d: %d\n", icp->irq, ret);
		goto err_iommu;
	}

	pm_runtime_enable(&pdev->dev);

	icp->debugfs_dir = debugfs_create_dir("camss-icp", NULL);
	if (!IS_ERR_OR_NULL(icp->debugfs_dir)) {
		debugfs_create_file("selftest", 0200, icp->debugfs_dir, icp,
				    &icp_debugfs_selftest_fops);
		debugfs_create_file("status", 0444, icp->debugfs_dir, icp,
				    &icp_debugfs_status_fops);
	}

	dev_info(&pdev->dev, "Qualcomm CAMSS ICP (%s) probed (lazy boot ready)\n",
		 res->hw_mode == ICP_HW_A5 ? "SM8250 Cortex-A5" : "PAS");
	return 0;

err_iommu:
	if (res->hw_mode == ICP_HW_A5)
		icp_teardown_a5_iommu(icp);
err_pd:
	if (icp->pd_list)
		dev_pm_domain_detach_list(icp->pd_list);
	return ret;
}

static void camss_icp_remove(struct platform_device *pdev)
{
	struct camss_icp *icp = platform_get_drvdata(pdev);

	debugfs_remove_recursive(icp->debugfs_dir);

	mutex_lock(&icp->power_lock);
	while (icp->power_ref > 0)
		icp_power_put_locked(icp);
	mutex_unlock(&icp->power_lock);

	pm_runtime_disable(&pdev->dev);

	if (icp->res->hw_mode == ICP_HW_A5)
		icp_teardown_a5_iommu(icp);
	else
		icp_hfi_deinit_queues(&icp->hfi);

	idr_destroy(&icp->hfi.ctx_idr);

	if (icp->pd_list)
		dev_pm_domain_detach_list(icp->pd_list);
}

/* SM8250 Spectra 480 时钟（全部对应 LOW_SVS/SVS 安全档位） */
static const struct camss_icp_clk_init sm8250_icp_clks[] = {
	{ "gcc_ahb",      0 },
	{ "gcc_hf_axi",   0 },
	{ "gcc_sf_axi",   0 },
	{ "cpas_ahb",     0 },
	{ "core_ahb",     0 },
	{ "camnoc_axi",   300000000 },
	{ "fast_ahb",     200000000 },
	{ "ahb",          0 },
	{ "core",         400000000 },
	{ "bps_ahb",      0 },
	{ "bps_areg",     0 },
	{ "bps_axi",      0 },
	{ "bps",          200000000 },
	{ "ipe_ahb",      0 },
	{ "ipe_areg",     0 },
	{ "ipe_axi",      0 },
	{ "ipe",          300000000 },
};

static const char *const sm8250_icp_nocs[] = {
	"ahb",
	"hf_0",
	"sf_0",
	"sf_icp",
};

/* 严格对齐 kona-camera.dtsi msm_cam_smmu_icp IOVA 分区表 */
static const struct camss_icp_resources sm8250_icp_res = {
	.hw_mode = ICP_HW_A5,
	.pas_id = -1,
	.clks = sm8250_icp_clks,
	.clk_num = ARRAY_SIZE(sm8250_icp_clks),
	.noc_names = sm8250_icp_nocs,
	.noc_num = ARRAY_SIZE(sm8250_icp_nocs),
	.default_fw = "CAMERA_ICP.elf",
	.hfi_res = {
		.shmem_iova = 0x07400000U,
		.shmem_size = 0x10000000U,
		.secheap_iova = 0x17400000U,
		.secheap_size = SZ_1M,
		.qdss_iova = 0x17500000U,
		.qdss_size = SZ_1M,
		.io1_iova = 0x17600000U,
		.io1_size = 0xc8900000U,
		.io2_iova = 0xe0200000U,
		.io2_size = 0x1ed00000U,
		.q_tbl_size = SZ_16K,
		.qdata_size = {
			[HFI_Q_CMD_TYPE] = SZ_16K,
			[HFI_Q_MSG_TYPE] = SZ_16K,
			[HFI_Q_DBG_TYPE] = SZ_128K,
		},
		.sfr_size = HFI_SFR_ALLOC_SIZE,
	},
};

static const struct camss_icp_clk_init x1e80100_icp_clks[] = {
	{ "ahb", 0 }, { "core", 480000000 }, { "debug_xo", 0 },
	{ "gcc_hf_axi", 0 }, { "gcc_sf_axi", 0 },
	{ "cpas_ahb", 0 }, { "core_ahb", 0 }, { "cpas_fast_ahb", 0 },
	{ "camnoc_axi_rt", 0 }, { "camnoc_axi_nrt", 0 },
	{ "bps_ahb", 0 }, { "bps_fast_ahb", 0 }, { "bps", 480000000 }, { "cpas_bps", 0 },
	{ "ipe_ahb", 0 }, { "ipe_nps_fast_ahb", 0 }, { "ipe_pps_fast_ahb", 0 },
	{ "ipe_nps", 480000000 }, { "ipe_pps", 0 }, { "cpas_ipe", 0 },
};

static const struct camss_icp_resources x1e80100_icp_res = {
	.hw_mode = ICP_HW_PAS,
	.pas_id = 33,
	.clks = x1e80100_icp_clks,
	.clk_num = ARRAY_SIZE(x1e80100_icp_clks),
	.noc_names = sm8250_icp_nocs,
	.noc_num = ARRAY_SIZE(sm8250_icp_nocs),
	.default_fw = "qcom/x1e80100/CAMERA_ICP.mdt",
	.hfi_res = {
		.shmem_iova = 0x0,
		.shmem_size = SZ_1M,
		.secheap_size = SZ_1M,
		.qdss_size = SZ_1M,
		.q_tbl_size = SZ_16K,
		.qdata_size = {
			[HFI_Q_CMD_TYPE] = SZ_16K,
			[HFI_Q_MSG_TYPE] = SZ_16K,
			[HFI_Q_DBG_TYPE] = SZ_128K,
		},
		.sfr_size = HFI_SFR_ALLOC_SIZE,
	},
};

static const struct of_device_id camss_icp_of_match[] = {
	{ .compatible = "qcom,sm8250-camss-icp", .data = &sm8250_icp_res },
	{ .compatible = "qcom,x1e80100-camss-icp", .data = &x1e80100_icp_res },
	{ }
};
MODULE_DEVICE_TABLE(of, camss_icp_of_match);

static struct platform_driver camss_icp_driver = {
	.probe = camss_icp_probe,
	.remove = camss_icp_remove,
	.driver = {
		.name = "camss-icp",
		.of_match_table = camss_icp_of_match,
	},
};
module_platform_driver(camss_icp_driver);

MODULE_DESCRIPTION("Qualcomm CAMSS ICP driver (SM8250 Spectra 480 / X1E80100)");
MODULE_LICENSE("GPL");
