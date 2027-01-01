/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Qualcomm CAMSS ICP HFI Protocol Definitions
 *
 * 包结构按 SM8250 真机 CAMERA_ICP.elf (CICP.FW.1.0-00082-TITAN_FW-2_engg)
 * 的 DWARF 调试信息与下游 hfi_sys_defs.h / hfi_session_defs.h 逐字节对齐，
 * 同时兼容 SM8250 Cortex-A5 (a5_sierra CSR 偏移 0x44..0x80) 与 X1E80100 PAS。
 */

#ifndef __CAMSS_ICP_HFI_H__
#define __CAMSS_ICP_HFI_H__

#include <linux/bits.h>
#include <linux/build_bug.h>
#include <linux/completion.h>
#include <linux/idr.h>
#include <linux/mutex.h>
#include <linux/sizes.h>
#include <linux/spinlock.h>
#include <linux/types.h>

struct device;
struct icp_context;

#define HFI_QTBL_VERSION			0xFFFFFFFFU

/* 固件启动握手寄存器值 */
#define ICP_INIT_REQUEST_RESET			0x0U
#define ICP_INIT_REQUEST_SET			0x1U

#define ICP_INIT_RESP_RESET			0x0U
#define ICP_INIT_RESP_SUCCESS			0x1U
#define ICP_INIT_RESP_FAILED			0x2U

/* 命令与消息域偏移 */
#define HFI_CMD_GRP_ICP				0x0U
#define HFI_CMD_GRP_IPE_BPS			BIT(24)
#define HFI_CMD_GRP_CDM				BIT(25)
#define HFI_CMD_GRP_DBG				(BIT(24) | BIT(25))

/* 系统级命令 */
#define HFI_CMD_SYS_INIT			0x10001U
#define HFI_CMD_SYS_PC_PREP			0x10002U
#define HFI_CMD_SYS_SET_PROPERTY		0x10003U
#define HFI_CMD_SYS_GET_PROPERTY		0x10004U
#define HFI_CMD_SYS_PING			0x10005U
#define HFI_CMD_SYS_RESET			0x10006U

/* 固件返回码 */
#define CAMERAICP_OK				0x00U
#define CAMERAICP_EFAILED			0x01U
#define CAMERAICP_ENOMEMORY			0x02U
#define CAMERAICP_EBADSTATE			0x03U
#define CAMERAICP_EBADPARM			0x04U
#define CAMERAICP_EBADITEM			0x05U
#define CAMERAICP_EINVALIDFORMAT		0x06U
#define CAMERAICP_EUNSUPPORTED			0x07U
#define CAMERAICP_EOUTOFBOUND			0x08U
#define CAMERAICP_ETIMEDOUT			0x09U
#define CAMERAICP_EABORTED			0x0aU
#define CAMERAICP_EHWVIOLATION			0x0bU
#define CAMERAICP_ECDMERROR			0x0cU

/* 系统级消息 */
#define HFI_MSG_ICP_COMMON_START		0x20000U
#define HFI_MSG_SYS_INIT_DONE			0x20001U
#define HFI_MSG_SYS_PC_PREP_DONE		0x20002U
#define HFI_MSG_SYS_DEBUG			0x20003U
#define HFI_MSG_SYS_IDLE			0x20004U
#define HFI_MSG_SYS_PROPERTY_INFO		0x20005U
#define HFI_MSG_SYS_PING_ACK			0x20006U
#define HFI_MSG_SYS_RESET_ACK			0x20007U
#define HFI_MSG_EVENT_NOTIFY			0x20008U

/* IPE/BPS 域命令 */
#define HFI_CMD_IPEBPS_CREATE_HANDLE		0x1010008U
#define HFI_CMD_IPEBPS_ASYNC_COMMAND_DIRECT	0x101000aU
#define HFI_CMD_IPEBPS_ASYNC_COMMAND_INDIRECT	0x101000eU

/* IPE/BPS 域消息 */
#define HFI_MSG_IPEBPS_CREATE_HANDLE_ACK	0x1020008U
#define HFI_MSG_IPEBPS_ASYNC_DIRECT_ACK		0x102000aU
#define HFI_MSG_IPEBPS_ASYNC_INDIRECT_ACK	0x102000eU

/* IPE/BPS 异步命令操作码 */
#define HFI_IPEBPS_CMD_OPCODE_BPS_CONFIG_IO	0x1U
#define HFI_IPEBPS_CMD_OPCODE_BPS_FRAME_PROCESS	0x2U
#define HFI_IPEBPS_CMD_OPCODE_BPS_ABORT		0x3U
#define HFI_IPEBPS_CMD_OPCODE_BPS_DESTROY	0x4U

#define HFI_IPEBPS_CMD_OPCODE_IPE_CONFIG_IO	0x5U
#define HFI_IPEBPS_CMD_OPCODE_IPE_FRAME_PROCESS	0x6U
#define HFI_IPEBPS_CMD_OPCODE_IPE_ABORT		0x7U
#define HFI_IPEBPS_CMD_OPCODE_IPE_DESTROY	0x8U

#define HFI_IPEBPS_CMD_OPCODE_BPS_WAIT_FOR_IPE	0x9U
#define HFI_IPEBPS_CMD_OPCODE_BPS_WAIT_FOR_BPS	0xaU
#define HFI_IPEBPS_CMD_OPCODE_IPE_WAIT_FOR_BPS	0xbU
#define HFI_IPEBPS_CMD_OPCODE_IPE_WAIT_FOR_IPE	0xcU

#define HFI_IPEBPS_CMD_OPCODE_MEM_MAP		0xeU
#define HFI_IPEBPS_CMD_OPCODE_MEM_UNMAP		0xfU

/* 设备句柄类型（传给 CREATE_HANDLE） */
#define HFI_DEV_TYPE_BPS			1U
#define HFI_DEV_TYPE_IPE_RT			2U
#define HFI_DEV_TYPE_IPE			3U
#define HFI_DEV_TYPE_IPE_SEMI_RT		4U
#define HFI_DEV_TYPE_BPS_RT			5U
#define HFI_DEV_TYPE_BPS_SEMI_RT		6U

/* 事件通知类型 */
#define HFI_EVENT_SYS_ERROR			0x01U
#define HFI_EVENT_ICP_ERROR			0x02U
#define HFI_EVENT_IPE_BPS_ERROR			0x03U
#define HFI_EVENT_CDM_ERROR			0x04U
#define HFI_EVENT_DBG_ERROR			0x05U

/* 系统属性 ID */
#define HFI_PROP_SYS_DEBUG_CFG			0x01U
#define HFI_PROP_SYS_UBWC_CFG			0x02U
#define HFI_PROP_SYS_IMAGE_VER			0x03U
#define HFI_PROP_SYS_SUPPORTED			0x04U
#define HFI_PROP_SYS_IPEBPS_PC			0x05U
#define HFI_PROP_SYS_FW_DUMP_CFG		0x08U
#define HFI_PROP_SYS_UBWC_CFG_EX		0x09U

/* 调试级别掩码 */
#define HFI_DEBUG_MSG_LOW			BIT(0)
#define HFI_DEBUG_MSG_MEDIUM			BIT(1)
#define HFI_DEBUG_MSG_HIGH			BIT(2)
#define HFI_DEBUG_MSG_ERROR			BIT(3)
#define HFI_DEBUG_MSG_FATAL			BIT(4)
#define HFI_DEBUG_MSG_PERF			BIT(5)
#define HFI_DEBUG_CFG_WFI			BIT(24)
#define HFI_DEBUG_CFG_ARM9WD			BIT(28)

/* 调试输出模式 */
#define HFI_DEBUG_MODE_QUEUE			0x00000001U
#define HFI_DEBUG_MODE_QDSS			0x00000002U

/* 队列索引 */
enum icp_hfi_queue_id {
	HFI_Q_CMD_TYPE = 0,
	HFI_Q_MSG_TYPE = 1,
	HFI_Q_DBG_TYPE = 2,
	HFI_Q_MAX      = 3,
};

#define HFI_MAX_QUEUES				4U
#define HFI_QHDR_STATUS_INACTIVE		0U
#define HFI_QHDR_STATUS_ACTIVE			1U

#define HFI_CMD_Q_DATA_SIZE			SZ_4K
#define HFI_MSG_Q_DATA_SIZE			SZ_4K
#define HFI_DBG_Q_DATA_SIZE			102400U
#define HFI_SFR_LOG_SIZE			SZ_4K
#define HFI_SFR_ALLOC_SIZE			SZ_8K

#define HFI_BYTE_WORD_SHIFT			2U
#define HFI_MAX_PROPS				16U
#define HFI_MAX_MSG_WORDS			1024U
#define HFI_MAX_DBG_WORDS			25600U

/*
 * SM8250 Cortex-A5 (a5_sierra 0x0ac10000) 寄存器偏移
 * 参考原厂 elish-r-oss techpack/camera/drivers/cam_icp/icp_hw/a5_hw/hfi_reg.h
 */
#define A5_CSR_HW_VERSION			0x000U
#define A5_CSR_NSEC_RESET			0x004U
#define A5_CSR_A5_CONTROL			0x008U
#define A5_CSR_A2HOSTINTEN			0x010U
#define A5_CSR_A2HOSTINT			0x014U
#define A5_CSR_A2HOSTINTCLR			0x018U
#define A5_CSR_A2HOSTINTSTATUS			0x01cU
#define A5_CSR_A2HOSTINTSET			0x020U
#define A5_CSR_HOST2ICPINT			0x030U
#define A5_CSR_A5_STATUS			0x200U

#define A5_REG_FW_VERSION			0x044U
#define A5_REG_HOST_ICP_INIT_REQ		0x048U
#define A5_REG_ICP_HOST_INIT_RESP		0x04cU
#define A5_REG_SHARED_MEM_PTR			0x050U
#define A5_REG_SHARED_MEM_SIZE			0x054U
#define A5_REG_QTBL_PTR				0x058U
#define A5_REG_UNCACHED_HEAP_PTR		0x05cU
#define A5_REG_UNCACHED_HEAP_SIZE		0x060U
#define A5_REG_SFR_PTR				0x068U
#define A5_REG_QDSS_IOVA			0x06cU
#define A5_REG_QDSS_SIZE			0x070U
#define A5_REG_IO_REGION_1_IOVA			0x074U
#define A5_REG_IO_REGION_1_SIZE			0x078U
#define A5_REG_IO_REGION_2_IOVA			0x07cU
#define A5_REG_IO_REGION_2_SIZE			0x080U

#define A5_CTRL_WAKE_UP_EN			BIT(4)
#define A5_CTRL_A5_EN				BIT(9)
#define A5_CTRL_EN_CLKGATE_WFI			BIT(12)
#define A5_CTRL_RUN_MASK			(A5_CTRL_WAKE_UP_EN | \
						 A5_CTRL_A5_EN | \
						 A5_CTRL_EN_CLKGATE_WFI)
#define A5_STATUS_WFI				BIT(7)

#define A5_IRQ_HOST_INT				BIT(0)
#define A5_IRQ_WDT_0				BIT(1)
#define A5_IRQ_WDT_1				BIT(2)

/*
 * X1E80100 PAS 模式 CSR / GP 偏移 (相对 csr_base)
 */
#define PAS_REG_FW_VERSION			0x024U
#define PAS_REG_HOST_ICP_INIT_REQ		0x028U
#define PAS_REG_ICP_HOST_INIT_RESP		0x02cU
#define PAS_REG_SHARED_MEM_PTR			0x030U
#define PAS_REG_SHARED_MEM_SIZE			0x034U
#define PAS_REG_QTBL_PTR			0x038U
#define PAS_REG_SECONDARY_HEAP_PTR		0x03cU
#define PAS_REG_SECONDARY_HEAP_SIZE		0x040U
#define PAS_REG_SFR_PTR				0x048U
#define PAS_REG_QDSS_IOVA			0x04cU
#define PAS_REG_QDSS_SIZE			0x050U
#define PAS_REG_IO_REGION_1_IOVA		0x054U
#define PAS_REG_IO_REGION_1_SIZE		0x058U
#define PAS_REG_IO_REGION_2_IOVA		0x05cU
#define PAS_REG_IO_REGION_2_SIZE		0x060U
#define PAS_REG_FWUNCACHED_IOVA			0x064U
#define PAS_REG_FWUNCACHED_SIZE			0x068U

/*
 * HFI 队列头：每项前填 15 个 u32（每状态字对齐 64B cacheline）
 * DWARF HFI_QUEUE_HEADER_TYPE: DW_AT_byte_size = 0x3bc
 */
struct hfi_q_hdr {
	u32 dummy0[15];
	u32 status;
	u32 dummy1[15];
	u32 start_addr;
	u32 dummy2[15];
	u32 type;
	u32 dummy3[15];
	u32 q_size;
	u32 dummy4[15];
	u32 pkt_size;
	u32 dummy5[15];
	u32 pkt_drop_cnt;
	u32 dummy6[15];
	u32 rx_wm;
	u32 dummy7[15];
	u32 tx_wm;
	u32 dummy8[15];
	u32 rx_req;
	u32 dummy9[15];
	u32 tx_req;
	u32 dummy10[15];
	u32 rx_irq_status;
	u32 dummy11[15];
	u32 tx_irq_status;
	u32 dummy12[15];
	u32 read_idx;
	u32 dummy13[15];
	u32 write_idx;
	u32 dummy14[15];
} __packed;
static_assert(sizeof(struct hfi_q_hdr) == 0x3bc);

/* DWARF HFI_QUEUE_TABLE_HEADER_TYPE: DW_AT_byte_size = 0x18 */
struct hfi_q_tbl_hdr {
	u32 version;
	u32 size;
	u32 q_hdr0_offset;
	u32 q_hdr_size;
	u32 num_queues;
	u32 num_active_queues;
} __packed;
static_assert(sizeof(struct hfi_q_tbl_hdr) == 0x18);

struct hfi_q_tbl {
	struct hfi_q_tbl_hdr hdr;
	struct hfi_q_hdr q_hdr[HFI_MAX_QUEUES];
} __packed;

struct hfi_pkt_hdr {
	u32 size;
	u32 type;
} __packed;
static_assert(sizeof(struct hfi_pkt_hdr) == 0x8);

struct hfi_cmd_sys_init {
	struct hfi_pkt_hdr hdr;
} __packed;
static_assert(sizeof(struct hfi_cmd_sys_init) == 0x8);

struct hfi_cmd_pc_prep {
	struct hfi_pkt_hdr hdr;
} __packed;
static_assert(sizeof(struct hfi_cmd_pc_prep) == 0x8);

struct hfi_msg_init_done {
	struct hfi_pkt_hdr hdr;
	u32 error;
	u32 prop_num;
	u32 prop_data[];
} __packed;

struct hfi_msg_pc_prep_done {
	struct hfi_pkt_hdr hdr;
	u32 error;
} __packed;

struct hfi_cmd_ping {
	struct hfi_pkt_hdr hdr;
	u64 user_data;
} __packed;
static_assert(sizeof(struct hfi_cmd_ping) == 0x10);

struct hfi_msg_ping_ack {
	struct hfi_pkt_hdr hdr;
	u64 user_data;
} __packed;
static_assert(sizeof(struct hfi_msg_ping_ack) == 0x10);

struct hfi_msg_event {
	struct hfi_pkt_hdr hdr;
	u32 session_id;
	u32 event_id;
	u32 data1;
	u32 data2;
	u32 ext_data[];
} __packed;

struct hfi_cmd_set_property {
	struct hfi_pkt_hdr hdr;
	u32 num_prop;
	u32 prop_data[];
} __packed;

/*
 * 扩展 UBWC 配置属性包（HFI_PROP_SYS_UBWC_CFG_EX = 0x9）
 * 严格按 SM8250 hfi.c 顺序：先 BPS(fetch, write)，后 IPE(fetch, write)
 */
struct hfi_cmd_ubwc_cfg_ex {
	struct hfi_pkt_hdr hdr;
	u32 num_prop;
	u32 prop_id;
	u32 bps_fetch;
	u32 bps_write;
	u32 ipe_fetch;
	u32 ipe_write;
} __packed;

struct hfi_cmd_debug_cfg {
	struct hfi_pkt_hdr hdr;
	u32 num_prop;
	u32 prop_id;
	u32 debug_config;
	u32 debug_mode;
} __packed;

/* DWARF HFI_CMD_IPEBPS_CREATE_HANDLE_TYPE: DW_AT_byte_size = 0x1c */
struct hfi_cmd_create_handle {
	struct hfi_pkt_hdr hdr;
	u32 handle_type;
	u64 user_data0;
	u64 user_data1;
} __packed;
static_assert(sizeof(struct hfi_cmd_create_handle) == 0x1c);

struct hfi_msg_create_handle_ack {
	struct hfi_pkt_hdr hdr;
	u32 error;
	u32 fw_handle;
	u64 user_data0;
	u64 user_data1;
} __packed;
static_assert(sizeof(struct hfi_msg_create_handle_ack) == 0x20);

/*
 * DWARF HFI_CMD_IPEBPS_ASYNC_COMMAND_TYPE: DW_AT_byte_size = 0x28
 * 注意：opcode 后直接跟 user_data0/1，无多余 fw_handle 字段
 */
struct hfi_cmd_async {
	struct hfi_pkt_hdr hdr;
	u32 opcode;
	u64 user_data0;
	u64 user_data1;
	u32 num_handles;
	u32 handle[1];
	union {
		u32 direct[1];
		u32 indirect;
	} payload;
} __packed;
static_assert(sizeof(struct hfi_cmd_async) == 0x28);

/* DWARF HFI_MSG_IPEBPS_ASYNC_COMMAND_ACK_TYPE: header 0x20 + cmdPayload[] */
struct hfi_msg_async_ack {
	struct hfi_pkt_hdr hdr;
	u32 opcode;
	u64 user_data0;
	u64 user_data1;
	u32 error;
	u32 msg[];
} __packed;
static_assert(sizeof(struct hfi_msg_async_ack) == 0x20);

struct hfi_cmd_destroy_payload {
	u64 user_data;
} __packed;

struct hfi_cmd_abort_payload {
	u32 num_req_ids;
	u32 req_id;
	u64 user_data;
} __packed;

/* DWARF _MemMapRegionSet: 0x08, _IpeBpsMemMap: 0x14 */
struct hfi_mem_map_region {
	u32 start_addr;
	u32 len;
} __packed;
static_assert(sizeof(struct hfi_mem_map_region) == 0x08);

struct hfi_cmd_mem_map_payload {
	u64 user_data;
	u32 num_regions;
	struct hfi_mem_map_region regions[1];
} __packed;
static_assert(sizeof(struct hfi_cmd_mem_map_payload) == 0x14);

struct hfi_msg_debug {
	struct hfi_pkt_hdr hdr;
	u32 msg_type;
	u32 msg_size;
	u32 timestamp_hi;
	u32 timestamp_lo;
	u8 msg_data[];
} __packed;

struct hfi_sfr {
	u32 size;
	char msg[HFI_SFR_LOG_SIZE];
} __packed;

struct hfi_resources {
	u32 shmem_iova;
	u32 shmem_size;
	u32 secheap_iova;
	u32 secheap_size;
	u32 qdss_iova;
	u32 qdss_size;
	u32 io1_iova;
	u32 io1_size;
	u32 io2_iova;
	u32 io2_size;
	u32 q_tbl_size;
	u32 qdata_size[HFI_Q_MAX];
	u32 sfr_size;
};

struct icp_hfi_mem_region {
	void *vaddr;
	dma_addr_t dma_addr;	/* 固件可见 IOVA */
	dma_addr_t phys_addr;	/* 物理地址（非托管 IOMMU 映射释放用） */
	size_t size;
	bool iommu_mapped;
};

struct icp_hfi_mem {
	struct icp_hfi_mem_region q_tbl;
	struct icp_hfi_mem_region q_data[HFI_Q_MAX];
	struct icp_hfi_mem_region sfr;
	struct icp_hfi_mem_region secheap;
	struct icp_hfi_mem_region qdss;
	/* X1E80100 PAS 兼容保留 */
	struct icp_hfi_mem_region shmem;
	struct icp_hfi_mem_region fwuncached;
};

struct icp_hfi_ops {
	void (*raise_irq)(void *priv);
	int (*alloc_region)(void *priv, struct icp_hfi_mem_region *reg,
			    u32 target_iova, size_t size);
	void (*free_region)(void *priv, struct icp_hfi_mem_region *reg);
};

struct icp_hfi {
	struct device *dev;
	struct icp_hfi_mem hfi_mem;
	const struct hfi_resources *res;

	const struct icp_hfi_ops *ops;
	void *priv;

	struct hfi_q_tbl *q_tbl;
	struct hfi_sfr *sfr;

	struct mutex cmd_lock;
	struct mutex msg_lock;

	/* 系统级同步原语 */
	struct completion init_complete;
	struct completion ping_complete;
	struct completion pc_prep_complete;
	u64 ping_cookie;
	int init_result;
	int pc_prep_result;

	/* 上下文句柄表：仅用 IDR ID 作为 user_data0，杜绝直接解引用固件返回指针 */
	struct idr ctx_idr;
	spinlock_t ctx_lock;

	/* 运行态 */
	bool queues_ready;
	bool ready;
	u32 fw_version;
	u32 api_version;
	u32 prop_num;
	u32 properties[HFI_MAX_PROPS];

	/* 接收临时缓冲（受 msg_lock 保护，避免栈上大数组） */
	u32 *msg_buf;
	u32 *dbg_buf;
};

/* 队列管理 */
int icp_hfi_init_queues(struct icp_hfi *hfi);
void icp_hfi_deinit_queues(struct icp_hfi *hfi);
void icp_hfi_reset_queues(struct icp_hfi *hfi);

/* 中断线程回调 */
bool icp_hfi_process_msg_queue(struct icp_hfi *hfi);
void icp_hfi_flush_debug_queue(struct icp_hfi *hfi);
void icp_hfi_dump_sfr(struct icp_hfi *hfi);
void icp_hfi_abort_all_contexts(struct icp_hfi *hfi, int err);

/* 系统与会话命令 */
int icp_hfi_core_init(struct icp_hfi *hfi, u32 timeout_ms);
int icp_hfi_ping(struct icp_hfi *hfi, u64 cookie, u32 timeout_ms);
int icp_hfi_pc_prep(struct icp_hfi *hfi, u32 timeout_ms);
int icp_hfi_set_debug_level(struct icp_hfi *hfi, u32 level, u32 mode);
int icp_hfi_set_ubwc_config_ex(struct icp_hfi *hfi,
			       u32 bps_fetch, u32 bps_write,
			       u32 ipe_fetch, u32 ipe_write);

int icp_hfi_register_ctx(struct icp_hfi *hfi, struct icp_context *ctx);
void icp_hfi_unregister_ctx(struct icp_hfi *hfi, struct icp_context *ctx);

int icp_hfi_create_handle(struct icp_hfi *hfi, struct icp_context *ctx,
			  u32 handle_type, u32 timeout_ms);
int icp_hfi_destroy_handle(struct icp_hfi *hfi, struct icp_context *ctx,
			   u32 timeout_ms);
int icp_hfi_send_async_indirect(struct icp_hfi *hfi, struct icp_context *ctx,
				u32 opcode, u32 payload_iova, u64 user_data1);
int icp_hfi_send_abort(struct icp_hfi *hfi, struct icp_context *ctx,
		       u32 timeout_ms);
int icp_hfi_send_mem_map(struct icp_hfi *hfi, struct icp_context *ctx,
			 u32 start_addr, u32 len, bool map, u32 timeout_ms);

#endif /* __CAMSS_ICP_HFI_H__ */
