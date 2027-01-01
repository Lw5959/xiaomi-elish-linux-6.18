// SPDX-License-Identifier: GPL-2.0-only
/*
 * Qualcomm CAMSS ICP HFI (Host-Firmware Interface) Transport Layer
 *
 * 实现 HFI 共享内存队列初始化、环形队列安全读写、中断线程消息分发、
 * IDR 上下文句柄映射以及系统/会话级命令收发。
 */

#include <linux/delay.h>
#include <linux/device.h>
#include <linux/err.h>
#include <linux/io.h>
#include <linux/slab.h>
#include <linux/string.h>

#include "camss-icp.h"
#include "camss-icp-hfi.h"

#define HFI_CMD_TIMEOUT_DEFAULT_MS	2000U
#define HFI_DBG_TX_WATERMARK		1024U

static int icp_hfi_err_to_errno(u32 fw_err)
{
	switch (fw_err) {
	case CAMERAICP_OK:
		return 0;
	case CAMERAICP_ENOMEMORY:
		return -ENOMEM;
	case CAMERAICP_EBADPARM:
	case CAMERAICP_EINVALIDFORMAT:
	case CAMERAICP_EOUTOFBOUND:
		return -EINVAL;
	case CAMERAICP_EUNSUPPORTED:
		return -EOPNOTSUPP;
	case CAMERAICP_ETIMEDOUT:
		return -ETIMEDOUT;
	case CAMERAICP_EABORTED:
		return -ECANCELED;
	default:
		return -EIO;
	}
}

/*
 * 将队列头重置为初始空状态（INTR_MODE），在冷启动或重启固件前调用。
 * 队列项大小与偏移严格遵循 CAMERA_ICP.elf DWARF HFI_QUEUE_HEADER_TYPE。
 */
void icp_hfi_reset_queues(struct icp_hfi *hfi)
{
	struct hfi_q_tbl *qtbl = hfi->q_tbl;
	struct hfi_q_hdr *cmd_q, *msg_q, *dbg_q;

	if (!qtbl)
		return;

	memset(qtbl, 0, sizeof(*qtbl));
	qtbl->hdr.version = HFI_QTBL_VERSION;
	qtbl->hdr.size = sizeof(struct hfi_q_tbl);
	qtbl->hdr.q_hdr0_offset = sizeof(struct hfi_q_tbl_hdr);
	qtbl->hdr.q_hdr_size = sizeof(struct hfi_q_hdr);
	qtbl->hdr.num_queues = HFI_Q_MAX;
	qtbl->hdr.num_active_queues = HFI_Q_MAX;

	/* Host -> FW 命令队列 */
	cmd_q = &qtbl->q_hdr[HFI_Q_CMD_TYPE];
	cmd_q->status = HFI_QHDR_STATUS_ACTIVE;
	cmd_q->start_addr = lower_32_bits(hfi->hfi_mem.q_data[HFI_Q_CMD_TYPE].dma_addr);
	cmd_q->type = HFI_Q_CMD_TYPE;
	cmd_q->q_size = HFI_CMD_Q_DATA_SIZE >> HFI_BYTE_WORD_SHIFT;
	cmd_q->pkt_size = 0; /* 可变长包 */
	cmd_q->rx_wm = 1;
	cmd_q->tx_wm = 1;
	cmd_q->rx_req = 1;
	cmd_q->tx_req = 0;

	/* FW -> Host 消息队列 */
	msg_q = &qtbl->q_hdr[HFI_Q_MSG_TYPE];
	msg_q->status = HFI_QHDR_STATUS_ACTIVE;
	msg_q->start_addr = lower_32_bits(hfi->hfi_mem.q_data[HFI_Q_MSG_TYPE].dma_addr);
	msg_q->type = HFI_Q_MSG_TYPE;
	msg_q->q_size = HFI_MSG_Q_DATA_SIZE >> HFI_BYTE_WORD_SHIFT;
	msg_q->pkt_size = 0;
	msg_q->rx_wm = 1;
	msg_q->tx_wm = 1;
	msg_q->rx_req = 1;
	msg_q->tx_req = 0;

	/* FW -> Host 调试日志队列 */
	dbg_q = &qtbl->q_hdr[HFI_Q_DBG_TYPE];
	dbg_q->status = HFI_QHDR_STATUS_ACTIVE;
	dbg_q->start_addr = lower_32_bits(hfi->hfi_mem.q_data[HFI_Q_DBG_TYPE].dma_addr);
	dbg_q->type = HFI_Q_DBG_TYPE;
	dbg_q->q_size = HFI_DBG_Q_DATA_SIZE >> HFI_BYTE_WORD_SHIFT;
	dbg_q->pkt_size = 0;
	dbg_q->rx_wm = 1;
	dbg_q->tx_wm = HFI_DBG_TX_WATERMARK;
	dbg_q->rx_req = 0;
	dbg_q->tx_req = 0;

	if (hfi->sfr) {
		memset(hfi->sfr, 0, sizeof(*hfi->sfr));
		hfi->sfr->size = HFI_SFR_LOG_SIZE;
	}

	/* 确保队列头全部落盘到非缓存内存，再通知固件读取 */
	wmb();
}

int icp_hfi_init_queues(struct icp_hfi *hfi)
{
	const struct hfi_resources *res = hfi->res;
	u32 base_iova = res->shmem_iova;
	int ret;

	if (hfi->queues_ready)
		return 0;

	if (!hfi->ops || !hfi->ops->alloc_region || !hfi->ops->free_region)
		return -EINVAL;

	hfi->msg_buf = kvzalloc(HFI_MAX_MSG_WORDS * sizeof(u32), GFP_KERNEL);
	if (!hfi->msg_buf)
		return -ENOMEM;

	hfi->dbg_buf = kvzalloc(HFI_MAX_DBG_WORDS * sizeof(u32), GFP_KERNEL);
	if (!hfi->dbg_buf) {
		ret = -ENOMEM;
		goto err_msg_buf;
	}

	/*
	 * 按 1MB 步进在 shmem 区域 (SM8250: 0x07400000..) 内排布各控制队列，
	 * 物理仅按实际需求页分配并映射到固定 IOVA，避免无谓消耗连续内存。
	 */
	ret = hfi->ops->alloc_region(hfi->priv, &hfi->hfi_mem.q_tbl,
				     base_iova + 0x000000, res->q_tbl_size);
	if (ret)
		goto err_dbg_buf;

	ret = hfi->ops->alloc_region(hfi->priv, &hfi->hfi_mem.q_data[HFI_Q_CMD_TYPE],
				     base_iova + 0x100000, res->qdata_size[HFI_Q_CMD_TYPE]);
	if (ret)
		goto err_qtbl;

	ret = hfi->ops->alloc_region(hfi->priv, &hfi->hfi_mem.q_data[HFI_Q_MSG_TYPE],
				     base_iova + 0x200000, res->qdata_size[HFI_Q_MSG_TYPE]);
	if (ret)
		goto err_cmd_q;

	ret = hfi->ops->alloc_region(hfi->priv, &hfi->hfi_mem.q_data[HFI_Q_DBG_TYPE],
				     base_iova + 0x300000, res->qdata_size[HFI_Q_DBG_TYPE]);
	if (ret)
		goto err_msg_q;

	ret = hfi->ops->alloc_region(hfi->priv, &hfi->hfi_mem.sfr,
				     base_iova + 0x400000, res->sfr_size);
	if (ret)
		goto err_dbg_q;

	ret = hfi->ops->alloc_region(hfi->priv, &hfi->hfi_mem.secheap,
				     res->secheap_iova, res->secheap_size);
	if (ret)
		goto err_sfr;

	ret = hfi->ops->alloc_region(hfi->priv, &hfi->hfi_mem.qdss,
				     res->qdss_iova, res->qdss_size);
	if (ret)
		goto err_secheap;

	hfi->q_tbl = hfi->hfi_mem.q_tbl.vaddr;
	hfi->sfr = hfi->hfi_mem.sfr.vaddr;

	icp_hfi_reset_queues(hfi);
	hfi->queues_ready = true;
	return 0;

err_secheap:
	hfi->ops->free_region(hfi->priv, &hfi->hfi_mem.secheap);
err_sfr:
	hfi->ops->free_region(hfi->priv, &hfi->hfi_mem.sfr);
err_dbg_q:
	hfi->ops->free_region(hfi->priv, &hfi->hfi_mem.q_data[HFI_Q_DBG_TYPE]);
err_msg_q:
	hfi->ops->free_region(hfi->priv, &hfi->hfi_mem.q_data[HFI_Q_MSG_TYPE]);
err_cmd_q:
	hfi->ops->free_region(hfi->priv, &hfi->hfi_mem.q_data[HFI_Q_CMD_TYPE]);
err_qtbl:
	hfi->ops->free_region(hfi->priv, &hfi->hfi_mem.q_tbl);
err_dbg_buf:
	kvfree(hfi->dbg_buf);
	hfi->dbg_buf = NULL;
err_msg_buf:
	kvfree(hfi->msg_buf);
	hfi->msg_buf = NULL;
	return ret;
}

void icp_hfi_deinit_queues(struct icp_hfi *hfi)
{
	if (!hfi->queues_ready)
		return;

	hfi->ready = false;
	hfi->queues_ready = false;
	hfi->q_tbl = NULL;
	hfi->sfr = NULL;

	hfi->ops->free_region(hfi->priv, &hfi->hfi_mem.qdss);
	hfi->ops->free_region(hfi->priv, &hfi->hfi_mem.secheap);
	hfi->ops->free_region(hfi->priv, &hfi->hfi_mem.sfr);
	hfi->ops->free_region(hfi->priv, &hfi->hfi_mem.q_data[HFI_Q_DBG_TYPE]);
	hfi->ops->free_region(hfi->priv, &hfi->hfi_mem.q_data[HFI_Q_MSG_TYPE]);
	hfi->ops->free_region(hfi->priv, &hfi->hfi_mem.q_data[HFI_Q_CMD_TYPE]);
	hfi->ops->free_region(hfi->priv, &hfi->hfi_mem.q_tbl);

	kvfree(hfi->dbg_buf);
	hfi->dbg_buf = NULL;
	kvfree(hfi->msg_buf);
	hfi->msg_buf = NULL;
}

static int icp_hfi_write_cmd(struct icp_hfi *hfi, const void *cmd_ptr)
{
	const struct hfi_pkt_hdr *hdr = cmd_ptr;
	struct hfi_q_hdr *q;
	u32 *write_q, *write_ptr;
	u32 size_in_words, read_idx, write_idx, q_size;
	u32 empty_space, new_write_idx, first_bytes;
	int ret = 0;

	if (!cmd_ptr)
		return -EINVAL;

	mutex_lock(&hfi->cmd_lock);
	if (!hfi->queues_ready || !hfi->q_tbl) {
		ret = -ENODEV;
		goto unlock;
	}

	if (!hdr->size || (hdr->size & 0x3)) {
		ret = -EINVAL;
		goto unlock;
	}

	q = &hfi->q_tbl->q_hdr[HFI_Q_CMD_TYPE];
	write_q = hfi->hfi_mem.q_data[HFI_Q_CMD_TYPE].vaddr;
	size_in_words = hdr->size >> HFI_BYTE_WORD_SHIFT;

	rmb();
	q_size = READ_ONCE(q->q_size);
	read_idx = READ_ONCE(q->read_idx);
	write_idx = READ_ONCE(q->write_idx);

	if (!q_size || read_idx >= q_size || write_idx >= q_size) {
		dev_err(hfi->dev, "HFI CMD queue corrupted: size=%u r=%u w=%u\n",
			q_size, read_idx, write_idx);
		ret = -EIO;
		goto unlock;
	}

	empty_space = (write_idx >= read_idx) ?
		      (q_size - (write_idx - read_idx)) :
		      (read_idx - write_idx);
	if (empty_space <= size_in_words) {
		dev_err(hfi->dev, "HFI CMD queue full: free=%u need=%u\n",
			empty_space, size_in_words);
		ret = -ENOSPC;
		goto unlock;
	}

	new_write_idx = write_idx + size_in_words;
	write_ptr = write_q + write_idx;

	if (new_write_idx < q_size) {
		memcpy(write_ptr, cmd_ptr, hdr->size);
	} else {
		new_write_idx -= q_size;
		first_bytes = (size_in_words - new_write_idx) << HFI_BYTE_WORD_SHIFT;
		memcpy(write_ptr, cmd_ptr, first_bytes);
		if (new_write_idx)
			memcpy(write_q, (const u8 *)cmd_ptr + first_bytes,
			       new_write_idx << HFI_BYTE_WORD_SHIFT);
	}

	/* 保证命令包内容先于 write_idx 对固件可见 */
	wmb();
	WRITE_ONCE(q->write_idx, new_write_idx);
	wmb();

	if (hfi->ops && hfi->ops->raise_irq)
		hfi->ops->raise_irq(hfi->priv);

unlock:
	mutex_unlock(&hfi->cmd_lock);
	return ret;
}

static int icp_hfi_read_queue(struct icp_hfi *hfi, enum icp_hfi_queue_id q_id,
			      u32 *out_buf, u32 max_words, u32 *words_read)
{
	struct hfi_q_hdr *q;
	u32 *read_q, *read_ptr;
	u32 q_size, read_idx, write_idx, avail_words, new_read_idx, first_bytes;

	*words_read = 0;

	if (!hfi->queues_ready || !hfi->q_tbl)
		return -ENODEV;

	q = &hfi->q_tbl->q_hdr[q_id];
	read_q = hfi->hfi_mem.q_data[q_id].vaddr;

	rmb();
	q_size = READ_ONCE(q->q_size);
	read_idx = READ_ONCE(q->read_idx);
	write_idx = READ_ONCE(q->write_idx);

	if (read_idx == write_idx)
		return -EAGAIN;

	if (!q_size || read_idx >= q_size || write_idx >= q_size) {
		dev_err(hfi->dev, "HFI queue %d corrupted: size=%u r=%u w=%u\n",
			q_id, q_size, read_idx, write_idx);
		return -EIO;
	}

	avail_words = (write_idx > read_idx) ?
		      (write_idx - read_idx) :
		      (q_size - read_idx + write_idx);
	if (avail_words == 0 || avail_words > max_words) {
		dev_err(hfi->dev, "HFI queue %d invalid words=%u (max=%u), dropping\n",
			q_id, avail_words, max_words);
		WRITE_ONCE(q->read_idx, write_idx);
		wmb();
		return -EIO;
	}

	read_ptr = read_q + read_idx;
	new_read_idx = read_idx + avail_words;

	if (new_read_idx < q_size) {
		memcpy(out_buf, read_ptr, avail_words << HFI_BYTE_WORD_SHIFT);
	} else {
		new_read_idx -= q_size;
		first_bytes = (avail_words - new_read_idx) << HFI_BYTE_WORD_SHIFT;
		memcpy(out_buf, read_ptr, first_bytes);
		if (new_read_idx)
			memcpy((u8 *)out_buf + first_bytes, read_q,
			       new_read_idx << HFI_BYTE_WORD_SHIFT);
	}

	wmb();
	WRITE_ONCE(q->read_idx, new_read_idx);
	wmb();

	*words_read = avail_words;
	return 0;
}

static struct icp_context *icp_hfi_lookup_ctx(struct icp_hfi *hfi, u64 user_data0)
{
	struct icp_context *ctx;
	unsigned long flags;

	if (user_data0 > INT_MAX)
		return NULL;

	spin_lock_irqsave(&hfi->ctx_lock, flags);
	ctx = idr_find(&hfi->ctx_idr, (int)user_data0);
	spin_unlock_irqrestore(&hfi->ctx_lock, flags);
	return ctx;
}

static void icp_hfi_handle_pkt(struct icp_hfi *hfi, const u8 *pkt, u32 pkt_size)
{
	const struct hfi_pkt_hdr *hdr = (const struct hfi_pkt_hdr *)pkt;
	struct icp_context *ctx;

	switch (hdr->type) {
	case HFI_MSG_SYS_INIT_DONE: {
		const struct hfi_msg_init_done *msg = (const struct hfi_msg_init_done *)pkt;
		u32 max_props;

		if (pkt_size < sizeof(*msg))
			break;

		hfi->init_result = icp_hfi_err_to_errno(msg->error);
		max_props = (pkt_size - sizeof(*msg)) / sizeof(u32);
		hfi->prop_num = min3(msg->prop_num, max_props, (u32)HFI_MAX_PROPS);
		if (hfi->prop_num) {
			memcpy(hfi->properties, msg->prop_data,
			       hfi->prop_num * sizeof(u32));
			hfi->api_version = hfi->properties[0];
		}
		dev_info(hfi->dev, "HFI SYS_INIT_DONE: err=%u props=%u api=0x%08x\n",
			 msg->error, hfi->prop_num, hfi->api_version);
		complete(&hfi->init_complete);
		break;
	}

	case HFI_MSG_SYS_PC_PREP_DONE: {
		const struct hfi_msg_pc_prep_done *msg = (const struct hfi_msg_pc_prep_done *)pkt;

		if (pkt_size < sizeof(*msg))
			break;

		hfi->pc_prep_result = icp_hfi_err_to_errno(msg->error);
		complete(&hfi->pc_prep_complete);
		break;
	}

	case HFI_MSG_SYS_PING_ACK: {
		const struct hfi_msg_ping_ack *msg = (const struct hfi_msg_ping_ack *)pkt;

		if (pkt_size < sizeof(*msg))
			break;

		hfi->ping_cookie = msg->user_data;
		complete(&hfi->ping_complete);
		break;
	}

	case HFI_MSG_IPEBPS_CREATE_HANDLE_ACK: {
		const struct hfi_msg_create_handle_ack *msg =
			(const struct hfi_msg_create_handle_ack *)pkt;

		if (pkt_size < sizeof(*msg))
			break;

		ctx = icp_hfi_lookup_ctx(hfi, msg->user_data0);
		if (!ctx) {
			dev_warn(hfi->dev, "CREATE_HANDLE_ACK for unknown ctx %llu\n",
				 msg->user_data0);
			break;
		}
		ctx->fw_handle = msg->fw_handle;
		ctx->result = icp_hfi_err_to_errno(msg->error);
		complete(&ctx->done);
		break;
	}

	case HFI_MSG_IPEBPS_ASYNC_DIRECT_ACK:
	case HFI_MSG_IPEBPS_ASYNC_INDIRECT_ACK: {
		const struct hfi_msg_async_ack *msg =
			(const struct hfi_msg_async_ack *)pkt;
		int status;

		if (pkt_size < sizeof(*msg))
			break;

		ctx = icp_hfi_lookup_ctx(hfi, msg->user_data0);
		if (!ctx) {
			dev_warn(hfi->dev, "ASYNC_ACK opcode=0x%x for unknown ctx %llu\n",
				 msg->opcode, msg->user_data0);
			break;
		}

		status = icp_hfi_err_to_errno(msg->error);
		switch (msg->opcode) {
		case HFI_IPEBPS_CMD_OPCODE_BPS_FRAME_PROCESS:
		case HFI_IPEBPS_CMD_OPCODE_IPE_FRAME_PROCESS: {
			u32 mod_rc = pkt_size >= sizeof(*msg) + sizeof(u32) ? msg->msg[0] : 0;

			if (!status && mod_rc)
				status = icp_hfi_err_to_errno(mod_rc);
			dev_info_ratelimited(hfi->dev,
					     "HFI %s_FRAME_PROCESS_ACK: err=%u mod_rc=0x%x\n",
					     msg->opcode == HFI_IPEBPS_CMD_OPCODE_BPS_FRAME_PROCESS ?
					     "BPS" : "IPE",
					     msg->error, mod_rc);
			if (atomic_xchg(&ctx->job_active, 0) && ctx->callback)
				ctx->callback(ctx, status);
			break;
		}
		case HFI_IPEBPS_CMD_OPCODE_BPS_CONFIG_IO:
			if (!status && pkt_size >= sizeof(*msg) + sizeof(u32) && msg->msg[0])
				status = icp_hfi_err_to_errno(msg->msg[0]);
			dev_info(hfi->dev, "HFI BPS_CONFIG_IO_ACK: err=%u mod_rc=%u\n",
				 msg->error,
				 pkt_size >= sizeof(*msg) + sizeof(u32) ? msg->msg[0] : 0);
			ctx->result = status;
			complete(&ctx->done);
			break;
		case HFI_IPEBPS_CMD_OPCODE_IPE_CONFIG_IO:
			if (!status && pkt_size >= sizeof(*msg) + sizeof(u32) && msg->msg[0])
				status = icp_hfi_err_to_errno(msg->msg[0]);
			if (pkt_size >= sizeof(*msg) + 2 * sizeof(u32))
				ctx->scratch_mem_size = msg->msg[1];
			dev_info(hfi->dev, "HFI IPE_CONFIG_IO_ACK: err=%u mod_rc=%u scratch=%u\n",
				 msg->error,
				 pkt_size >= sizeof(*msg) + sizeof(u32) ? msg->msg[0] : 0,
				 ctx->scratch_mem_size);
			ctx->result = status;
			complete(&ctx->done);
			break;
		case HFI_IPEBPS_CMD_OPCODE_MEM_MAP:
		case HFI_IPEBPS_CMD_OPCODE_MEM_UNMAP:
			if (!status && pkt_size >= sizeof(*msg) + sizeof(u32) && msg->msg[0])
				status = icp_hfi_err_to_errno(msg->msg[0]);
			dev_info(hfi->dev, "HFI %s_ACK: err=%u mod_rc=%u\n",
				 msg->opcode == HFI_IPEBPS_CMD_OPCODE_MEM_MAP ?
				 "MEM_MAP" : "MEM_UNMAP",
				 msg->error,
				 pkt_size >= sizeof(*msg) + sizeof(u32) ? msg->msg[0] : 0);
			ctx->result = status;
			complete(&ctx->done);
			break;
		default:
			ctx->result = status;
			complete(&ctx->done);
			break;
		}
		break;
	}

	case HFI_MSG_EVENT_NOTIFY: {
		const struct hfi_msg_event *ev = (const struct hfi_msg_event *)pkt;

		if (pkt_size < sizeof(*ev))
			break;

		dev_warn(hfi->dev,
			 "HFI EVENT_NOTIFY: session=0x%x event=0x%x data1=0x%x data2=0x%x\n",
			 ev->session_id, ev->event_id, ev->data1, ev->data2);
		if (ev->event_id == HFI_EVENT_SYS_ERROR ||
		    ev->event_id == HFI_EVENT_ICP_ERROR) {
			icp_hfi_dump_sfr(hfi);
			/* 已持有 msg_lock，直接在回调结束后的看门狗/错误路径兜底唤醒 */
			hfi->ready = false;
		}
		break;
	}

	case HFI_MSG_SYS_IDLE:
		dev_dbg(hfi->dev, "HFI SYS_IDLE received\n");
		break;

	default:
		dev_dbg(hfi->dev, "HFI unhandled msg type=0x%x size=%u\n",
			hdr->type, pkt_size);
		break;
	}
}

bool icp_hfi_process_msg_queue(struct icp_hfi *hfi)
{
	u32 words_read = 0, total_bytes, offset = 0;
	const u8 *buf;
	int ret;

	mutex_lock(&hfi->msg_lock);
	ret = icp_hfi_read_queue(hfi, HFI_Q_MSG_TYPE, hfi->msg_buf,
				 HFI_MAX_MSG_WORDS, &words_read);
	if (ret || !words_read) {
		mutex_unlock(&hfi->msg_lock);
		return false;
	}

	total_bytes = words_read << HFI_BYTE_WORD_SHIFT;
	buf = (const u8 *)hfi->msg_buf;

	while (offset + sizeof(struct hfi_pkt_hdr) <= total_bytes) {
		const struct hfi_pkt_hdr *hdr = (const struct hfi_pkt_hdr *)(buf + offset);
		u32 pkt_size = hdr->size;

		if (pkt_size < sizeof(struct hfi_pkt_hdr) ||
		    (pkt_size & 0x3) ||
		    offset + pkt_size > total_bytes) {
			dev_warn(hfi->dev,
				 "HFI MSG framing anomaly at off=%u pkt_size=%u total=%u\n",
				 offset, pkt_size, total_bytes);
			break;
		}

		icp_hfi_handle_pkt(hfi, buf + offset, pkt_size);
		offset += pkt_size;
	}

	mutex_unlock(&hfi->msg_lock);
	return true;
}

void icp_hfi_flush_debug_queue(struct icp_hfi *hfi)
{
	u32 words_read = 0, total_bytes, offset = 0;
	const u8 *buf;
	int ret;

	mutex_lock(&hfi->msg_lock);
	ret = icp_hfi_read_queue(hfi, HFI_Q_DBG_TYPE, hfi->dbg_buf,
				 HFI_MAX_DBG_WORDS, &words_read);
	if (ret || !words_read) {
		mutex_unlock(&hfi->msg_lock);
		return;
	}

	total_bytes = words_read << HFI_BYTE_WORD_SHIFT;
	buf = (const u8 *)hfi->dbg_buf;

	while (offset + sizeof(struct hfi_msg_debug) <= total_bytes) {
		const struct hfi_msg_debug *dbg = (const struct hfi_msg_debug *)(buf + offset);
		u32 pkt_size = dbg->hdr.size;
		u32 str_len;

		if (pkt_size < sizeof(*dbg) || (pkt_size & 0x3) ||
		    offset + pkt_size > total_bytes)
			break;

		str_len = min_t(u32, dbg->msg_size, pkt_size - sizeof(*dbg));
		if (str_len)
			dev_dbg(hfi->dev, "ICP FW: %.*s\n", str_len, dbg->msg_data);

		offset += pkt_size;
	}

	mutex_unlock(&hfi->msg_lock);
}

void icp_hfi_dump_sfr(struct icp_hfi *hfi)
{
	char copy[256];
	u32 len;

	if (!hfi->sfr)
		return;

	rmb();
	len = min_t(u32, READ_ONCE(hfi->sfr->size), sizeof(copy) - 1);
	if (!len)
		return;

	memcpy(copy, hfi->sfr->msg, len);
	copy[len] = '\0';
	if (copy[0] != '\0')
		dev_err(hfi->dev, "ICP SFR: %s\n", copy);
}

void icp_hfi_abort_all_contexts(struct icp_hfi *hfi, int err)
{
	struct icp_context *pending[32];
	struct icp_context *ctx;
	unsigned long flags;
	int id, count = 0, i;

	mutex_lock(&hfi->msg_lock);
	hfi->ready = false;
	hfi->init_result = err;
	hfi->pc_prep_result = err;
	complete_all(&hfi->init_complete);
	complete_all(&hfi->ping_complete);
	complete_all(&hfi->pc_prep_complete);

	/* 先在自旋锁内抓取活动上下文快照，解锁后再调用 V4L2 M2M 完成回调 */
	spin_lock_irqsave(&hfi->ctx_lock, flags);
	idr_for_each_entry(&hfi->ctx_idr, ctx, id) {
		if (count < ARRAY_SIZE(pending))
			pending[count++] = ctx;
	}
	spin_unlock_irqrestore(&hfi->ctx_lock, flags);

	for (i = 0; i < count; i++) {
		ctx = pending[i];
		ctx->result = err;
		complete(&ctx->done);
		if (atomic_xchg(&ctx->job_active, 0) && ctx->callback)
			ctx->callback(ctx, err);
	}
	mutex_unlock(&hfi->msg_lock);
}

int icp_hfi_core_init(struct icp_hfi *hfi, u32 timeout_ms)
{
	struct hfi_cmd_sys_init cmd = {
		.hdr.size = sizeof(cmd),
		.hdr.type = HFI_CMD_SYS_INIT,
	};
	unsigned long rem;
	int ret;

	reinit_completion(&hfi->init_complete);
	hfi->init_result = -ETIMEDOUT;

	ret = icp_hfi_write_cmd(hfi, &cmd);
	if (ret)
		return ret;

	rem = wait_for_completion_timeout(&hfi->init_complete,
					  msecs_to_jiffies(timeout_ms ?: HFI_CMD_TIMEOUT_DEFAULT_MS));
	if (!rem) {
		dev_err(hfi->dev, "HFI SYS_INIT timed out\n");
		icp_hfi_dump_sfr(hfi);
		return -ETIMEDOUT;
	}

	if (!hfi->init_result)
		hfi->ready = true;

	return hfi->init_result;
}

int icp_hfi_ping(struct icp_hfi *hfi, u64 cookie, u32 timeout_ms)
{
	struct hfi_cmd_ping cmd = {
		.hdr.size = sizeof(cmd),
		.hdr.type = HFI_CMD_SYS_PING,
		.user_data = cookie,
	};
	unsigned long rem;
	int ret;

	reinit_completion(&hfi->ping_complete);
	hfi->ping_cookie = ~cookie;

	ret = icp_hfi_write_cmd(hfi, &cmd);
	if (ret)
		return ret;

	rem = wait_for_completion_timeout(&hfi->ping_complete,
					  msecs_to_jiffies(timeout_ms ?: HFI_CMD_TIMEOUT_DEFAULT_MS));
	if (!rem)
		return -ETIMEDOUT;

	if (hfi->ping_cookie != cookie) {
		dev_err(hfi->dev, "HFI PING cookie mismatch: got 0x%llx exp 0x%llx\n",
			hfi->ping_cookie, cookie);
		return -EPROTO;
	}

	return 0;
}

int icp_hfi_pc_prep(struct icp_hfi *hfi, u32 timeout_ms)
{
	struct hfi_cmd_pc_prep cmd = {
		.hdr.size = sizeof(cmd),
		.hdr.type = HFI_CMD_SYS_PC_PREP,
	};
	unsigned long rem;
	int ret;

	reinit_completion(&hfi->pc_prep_complete);
	hfi->pc_prep_result = -ETIMEDOUT;

	ret = icp_hfi_write_cmd(hfi, &cmd);
	if (ret)
		return ret;

	rem = wait_for_completion_timeout(&hfi->pc_prep_complete,
					  msecs_to_jiffies(timeout_ms ?: HFI_CMD_TIMEOUT_DEFAULT_MS));
	if (!rem)
		return -ETIMEDOUT;

	return hfi->pc_prep_result;
}

int icp_hfi_set_debug_level(struct icp_hfi *hfi, u32 level, u32 mode)
{
	struct hfi_cmd_debug_cfg cmd = {
		.hdr.size = sizeof(cmd),
		.hdr.type = HFI_CMD_SYS_SET_PROPERTY,
		.num_prop = 1,
		.prop_id = HFI_PROP_SYS_DEBUG_CFG,
		.debug_config = level,
		.debug_mode = mode,
	};

	return icp_hfi_write_cmd(hfi, &cmd);
}

int icp_hfi_set_ubwc_config_ex(struct icp_hfi *hfi,
			       u32 bps_fetch, u32 bps_write,
			       u32 ipe_fetch, u32 ipe_write)
{
	struct hfi_cmd_ubwc_cfg_ex cmd = {
		.hdr.size = sizeof(cmd),
		.hdr.type = HFI_CMD_SYS_SET_PROPERTY,
		.num_prop = 1,
		.prop_id = HFI_PROP_SYS_UBWC_CFG_EX,
		.bps_fetch = bps_fetch,
		.bps_write = bps_write,
		.ipe_fetch = ipe_fetch,
		.ipe_write = ipe_write,
	};

	return icp_hfi_write_cmd(hfi, &cmd);
}

int icp_hfi_register_ctx(struct icp_hfi *hfi, struct icp_context *ctx)
{
	unsigned long flags;
	int id;

	idr_preload(GFP_KERNEL);
	spin_lock_irqsave(&hfi->ctx_lock, flags);
	id = idr_alloc(&hfi->ctx_idr, ctx, 1, 1024, GFP_NOWAIT);
	spin_unlock_irqrestore(&hfi->ctx_lock, flags);
	idr_preload_end();

	if (id < 0)
		return id;

	ctx->id = id;
	return 0;
}

void icp_hfi_unregister_ctx(struct icp_hfi *hfi, struct icp_context *ctx)
{
	unsigned long flags;

	if (ctx->id <= 0)
		return;

	spin_lock_irqsave(&hfi->ctx_lock, flags);
	idr_remove(&hfi->ctx_idr, ctx->id);
	spin_unlock_irqrestore(&hfi->ctx_lock, flags);
	ctx->id = 0;
}

int icp_hfi_create_handle(struct icp_hfi *hfi, struct icp_context *ctx,
			  u32 handle_type, u32 timeout_ms)
{
	struct hfi_cmd_create_handle cmd = {
		.hdr.size = sizeof(cmd),
		.hdr.type = HFI_CMD_IPEBPS_CREATE_HANDLE,
		.handle_type = handle_type,
		.user_data0 = (u64)ctx->id,
		.user_data1 = 0,
	};
	unsigned long rem;
	int ret;

	reinit_completion(&ctx->done);
	ctx->result = -ETIMEDOUT;
	ctx->fw_handle = 0;

	ret = icp_hfi_write_cmd(hfi, &cmd);
	if (ret)
		return ret;

	rem = wait_for_completion_timeout(&ctx->done,
					  msecs_to_jiffies(timeout_ms ?: HFI_CMD_TIMEOUT_DEFAULT_MS));
	if (!rem) {
		dev_err(hfi->dev, "HFI CREATE_HANDLE(type=%u) timed out\n", handle_type);
		return -ETIMEDOUT;
	}

	return ctx->result;
}

int icp_hfi_destroy_handle(struct icp_hfi *hfi, struct icp_context *ctx,
			   u32 timeout_ms)
{
	struct {
		struct hfi_pkt_hdr hdr;
		u32 opcode;
		u64 user_data0;
		u64 user_data1;
		u32 num_handles;
		u32 handle[1];
		struct hfi_cmd_destroy_payload payload;
	} __packed cmd;
	unsigned long rem;
	int ret;

	memset(&cmd, 0, sizeof(cmd));
	cmd.hdr.size = sizeof(cmd);
	cmd.hdr.type = HFI_CMD_IPEBPS_ASYNC_COMMAND_DIRECT;
	cmd.opcode = (ctx->dev_type == HFI_DEV_TYPE_BPS ||
		      ctx->dev_type == HFI_DEV_TYPE_BPS_RT ||
		      ctx->dev_type == HFI_DEV_TYPE_BPS_SEMI_RT) ?
		     HFI_IPEBPS_CMD_OPCODE_BPS_DESTROY :
		     HFI_IPEBPS_CMD_OPCODE_IPE_DESTROY;
	cmd.user_data0 = (u64)ctx->id;
	cmd.user_data1 = 0;
	cmd.num_handles = 1;
	cmd.handle[0] = ctx->fw_handle;
	cmd.payload.user_data = (u64)ctx->id;

	reinit_completion(&ctx->done);
	ctx->result = -ETIMEDOUT;

	ret = icp_hfi_write_cmd(hfi, &cmd);
	if (ret)
		return ret;

	rem = wait_for_completion_timeout(&ctx->done,
					  msecs_to_jiffies(timeout_ms ?: HFI_CMD_TIMEOUT_DEFAULT_MS));
	if (!rem) {
		dev_err(hfi->dev, "HFI DESTROY(handle=0x%x) timed out\n", ctx->fw_handle);
		return -ETIMEDOUT;
	}

	return ctx->result;
}

int icp_hfi_send_async_indirect(struct icp_hfi *hfi, struct icp_context *ctx,
				u32 opcode, u32 payload_iova, u64 user_data1)
{
	struct hfi_cmd_async cmd = {
		.hdr.size = sizeof(cmd),
		.hdr.type = HFI_CMD_IPEBPS_ASYNC_COMMAND_INDIRECT,
		.opcode = opcode,
		.user_data0 = (u64)ctx->id,
		.user_data1 = user_data1,
		.num_handles = 1,
		.handle = { ctx->fw_handle },
		.payload.indirect = payload_iova,
	};

	return icp_hfi_write_cmd(hfi, &cmd);
}

int icp_hfi_send_abort(struct icp_hfi *hfi, struct icp_context *ctx,
		       u32 timeout_ms)
{
	struct {
		struct hfi_pkt_hdr hdr;
		u32 opcode;
		u64 user_data0;
		u64 user_data1;
		u32 num_handles;
		u32 handle[1];
		struct hfi_cmd_abort_payload payload;
	} __packed cmd;
	unsigned long rem;
	int ret;

	memset(&cmd, 0, sizeof(cmd));
	cmd.hdr.size = sizeof(cmd);
	cmd.hdr.type = HFI_CMD_IPEBPS_ASYNC_COMMAND_DIRECT;
	cmd.opcode = (ctx->dev_type == HFI_DEV_TYPE_BPS ||
		      ctx->dev_type == HFI_DEV_TYPE_BPS_RT ||
		      ctx->dev_type == HFI_DEV_TYPE_BPS_SEMI_RT) ?
		     HFI_IPEBPS_CMD_OPCODE_BPS_ABORT :
		     HFI_IPEBPS_CMD_OPCODE_IPE_ABORT;
	cmd.user_data0 = (u64)ctx->id;
	cmd.num_handles = 1;
	cmd.handle[0] = ctx->fw_handle;
	cmd.payload.num_req_ids = 0;
	cmd.payload.user_data = (u64)ctx->id;

	reinit_completion(&ctx->done);
	ctx->result = -ETIMEDOUT;

	ret = icp_hfi_write_cmd(hfi, &cmd);
	if (ret)
		return ret;

	rem = wait_for_completion_timeout(&ctx->done,
					  msecs_to_jiffies(timeout_ms ?: HFI_CMD_TIMEOUT_DEFAULT_MS));
	if (!rem)
		return -ETIMEDOUT;

	return ctx->result;
}

int icp_hfi_send_mem_map(struct icp_hfi *hfi, struct icp_context *ctx,
			 u32 start_addr, u32 len, bool map, u32 timeout_ms)
{
	struct {
		struct hfi_pkt_hdr hdr;
		u32 opcode;
		u64 user_data0;
		u64 user_data1;
		u32 num_handles;
		u32 handle[1];
		struct hfi_cmd_mem_map_payload payload;
	} __packed cmd;
	unsigned long rem;
	int ret;

	memset(&cmd, 0, sizeof(cmd));
	cmd.hdr.size = sizeof(cmd);
	cmd.hdr.type = HFI_CMD_IPEBPS_ASYNC_COMMAND_DIRECT;
	cmd.opcode = map ? HFI_IPEBPS_CMD_OPCODE_MEM_MAP :
			   HFI_IPEBPS_CMD_OPCODE_MEM_UNMAP;
	cmd.user_data0 = (u64)ctx->id;
	cmd.num_handles = 1;
	cmd.handle[0] = ctx->fw_handle;
	cmd.payload.user_data = (u64)ctx->id;
	cmd.payload.num_regions = 1;
	cmd.payload.regions[0].start_addr = start_addr;
	cmd.payload.regions[0].len = len;

	reinit_completion(&ctx->done);
	ctx->result = -ETIMEDOUT;

	ret = icp_hfi_write_cmd(hfi, &cmd);
	if (ret)
		return ret;

	rem = wait_for_completion_timeout(&ctx->done,
					  msecs_to_jiffies(timeout_ms ?: HFI_CMD_TIMEOUT_DEFAULT_MS));
	if (!rem) {
		dev_err(hfi->dev, "HFI %s(0x%x+%u) timed out\n",
			map ? "MEM_MAP" : "MEM_UNMAP", start_addr, len);
		return -ETIMEDOUT;
	}

	return ctx->result;
}
