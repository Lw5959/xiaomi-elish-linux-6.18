/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Qualcomm Spectra 480 ICP HFI Frame & IO Configuration Structures
 *
 * 与 CAMERA_ICP.elf (CICP.FW.1.0-00082-TITAN_FW-2_engg) DWARF 布局逐字节一致，
 * 并通过 static_assert 在编译期验证每个关键结构体大小。
 */

#ifndef __CAMSS_ICP_HFI_FRAME_H__
#define __CAMSS_ICP_HFI_FRAME_H__

#include <linux/build_bug.h>
#include <linux/types.h>

#define HFI_MAX_IMAGE_PLANES		2U
#define HFI_MAX_HFR_BATCH		16U
#define HFI_BPS_IO_IMAGES_MAX		9U
#define HFI_IPE_IO_IMAGES_MAX		17U

/* 图像格式枚举（对齐 hfi_session_defs.h） */
enum hfi_image_format {
	HFI_IMAGE_FORMAT_INVALID = 0,
	HFI_IMAGE_FORMAT_MIPI_8,
	HFI_IMAGE_FORMAT_MIPI_10,
	HFI_IMAGE_FORMAT_MIPI_12,
	HFI_IMAGE_FORMAT_MIPI_14,
	HFI_IMAGE_FORMAT_BAYER_8,
	HFI_IMAGE_FORMAT_BAYER_10,
	HFI_IMAGE_FORMAT_BAYER_12,
	HFI_IMAGE_FORMAT_BAYER_14,
	HFI_IMAGE_FORMAT_PDI_10,
	HFI_IMAGE_FORMAT_PD_10,
	HFI_IMAGE_FORMAT_PD_8,
	HFI_IMAGE_FORMAT_INDICATIONS,
	HFI_IMAGE_FORMAT_REFINEMENT,
	HFI_IMAGE_FORMAT_UBWC_TP_10,
	HFI_IMAGE_FORMAT_UBWC_NV_12,
	HFI_IMAGE_FORMAT_UBWC_NV12_4R,
	HFI_IMAGE_FORMAT_UBWC_P010,
	HFI_IMAGE_FORMAT_LINEAR_TP_10,
	HFI_IMAGE_FORMAT_LINEAR_P010,
	HFI_IMAGE_FORMAT_LINEAR_NV12,
	HFI_IMAGE_FORMAT_LINEAR_PLAIN_16,
	HFI_IMAGE_FORMAT_YUV422_8,
	HFI_IMAGE_FORMAT_YUV422_10,
	HFI_IMAGE_FORMAT_STATS_BG,
	HFI_IMAGE_FORMAT_STATS_BHIST,
};

/* Bayer 首像素排列（对齐 hfi_session_defs.h FIRST_PIXEL_*） */
enum hfi_bayer_pattern {
	HFI_BAYER_RGGB = 0,
	HFI_BAYER_GRBG = 1,
	HFI_BAYER_BGGR = 2,
	HFI_BAYER_GBRG = 3,
};

enum hfi_pixel_pack_align {
	HFI_PIXEL_LSB_ALIGNED = 0,
	HFI_PIXEL_MSB_ALIGNED = 1,
};

enum hfi_bps_io_image {
	HFI_BPS_INPUT_IMAGE = 0,
	HFI_BPS_OUTPUT_IMAGE_FULL = 1,
	HFI_BPS_OUTPUT_IMAGE_DS4 = 2,
	HFI_BPS_OUTPUT_IMAGE_DS16 = 3,
	HFI_BPS_OUTPUT_IMAGE_DS64 = 4,
	HFI_BPS_OUTPUT_IMAGE_STATS_BG = 5,
	HFI_BPS_OUTPUT_IMAGE_STATS_BHIST = 6,
	HFI_BPS_OUTPUT_IMAGE_REG1 = 7,
	HFI_BPS_OUTPUT_IMAGE_REG2 = 8,
};

enum hfi_ipe_io_image {
	HFI_IPE_INPUT_IMAGE_FULL = 0,
	HFI_IPE_INPUT_IMAGE_DS4 = 1,
	HFI_IPE_INPUT_IMAGE_DS16 = 2,
	HFI_IPE_INPUT_IMAGE_DS64 = 3,
	HFI_IPE_INPUT_IMAGE_FULL_REF = 4,
	HFI_IPE_INPUT_IMAGE_DS4_REF = 5,
	HFI_IPE_INPUT_IMAGE_DS16_REF = 6,
	HFI_IPE_INPUT_IMAGE_DS64_REF = 7,
	HFI_IPE_OUTPUT_IMAGE_DISPLAY = 8,
	HFI_IPE_OUTPUT_IMAGE_VIDEO = 9,
	HFI_IPE_OUTPUT_IMAGE_FULL_REF = 10,
	HFI_IPE_OUTPUT_IMAGE_DS4_REF = 11,
	HFI_IPE_OUTPUT_IMAGE_DS16_REF = 12,
	HFI_IPE_OUTPUT_IMAGE_DS64_REF = 13,
	HFI_IPE_INPUT2_IMAGE_FULL = 14,
	HFI_IPE_INPUT2_IMAGE_DSX = 15,
	HFI_IPE_SCRATCH_BUFFER = 16,
};

enum hfi_ipe_topology {
	HFI_IPE_TOPOLOGY_RT_VIDEO = 0,
	HFI_IPE_TOPOLOGY_RT_NO_NPS_LTM = 1,
	HFI_IPE_TOPOLOGY_NRT_SNAPSHOT = 2,
	HFI_IPE_TOPOLOGY_NRT_NO_NPS_LTM = 5,
};

/* DWARF _ImageDimensions: 0x08 */
struct hfi_image_dimensions {
	u32 width_pixels;
	u32 height_lines;
} __packed;
static_assert(sizeof(struct hfi_image_dimensions) == 0x08);

/* DWARF _ImageInfo: 0x3c */
struct hfi_image_info {
	u32 format;
	struct hfi_image_dimensions dimensions;
	u32 bayer_order;
	u32 pixel_packing_alignment;
	u32 yuv422_order;
	u32 enable_byte_swap;
	u32 ubwc_version;
	u32 ubwc_lossy_mode;
	u32 ubwc_bw_limit;
	u32 ubwc_thresh_lossy0;
	u32 ubwc_thresh_lossy1;
	u32 argb_alpha;
	u32 ubwc_offsets_var_lossy;
	u32 from_downscale;
} __packed;
static_assert(sizeof(struct hfi_image_info) == 0x3c);

/* DWARF _BufferLayout: 0x08 */
struct hfi_buffer_layout {
	u32 buffer_stride;
	u32 buffer_height;
} __packed;
static_assert(sizeof(struct hfi_buffer_layout) == 0x08);

/* DWARF _ImageDescriptor: 0x5c */
struct hfi_image_descriptor {
	struct hfi_image_info info;
	struct hfi_buffer_layout buffer_layout[HFI_MAX_IMAGE_PLANES];
	struct hfi_buffer_layout metadata_buffer_layout[HFI_MAX_IMAGE_PLANES];
} __packed;
static_assert(sizeof(struct hfi_image_descriptor) == 0x5c);

/* DWARF _FrameBuffers: 0x10 */
struct hfi_frame_buffers {
	u32 buffer_ptr[HFI_MAX_IMAGE_PLANES];
	u32 metadata_buffer_ptr[HFI_MAX_IMAGE_PLANES];
} __packed;
static_assert(sizeof(struct hfi_frame_buffers) == 0x10);

/* DWARF _BpsConfigIoData: 0x340, _BpsConfigIo: 0x348 */
struct hfi_bps_config_io_data {
	struct hfi_image_descriptor images[HFI_BPS_IO_IMAGES_MAX];
	u32 secure_mode;
} __packed;
static_assert(sizeof(struct hfi_bps_config_io_data) == 0x340);

struct hfi_bps_config_io {
	struct hfi_bps_config_io_data cmd_data;
	u64 user_arg;
} __packed;
static_assert(sizeof(struct hfi_bps_config_io) == 0x348);

/* DWARF _FrameSetBps: 0x90 */
struct hfi_bps_frame_set {
	struct hfi_frame_buffers frame_buffers[HFI_BPS_IO_IMAGES_MAX];
} __packed;
static_assert(sizeof(struct hfi_bps_frame_set) == 0x90);

/* DWARF _BpsFrameProcessData: 0x92c, _BpsFrameProcess: 0x938 (4B pad before u64 user_arg) */
struct hfi_bps_frame_process_data {
	u32 max_num_cores;
	u32 target_completion_time_ns;
	u32 ubwc_stats_buffer_addr;
	u32 ubwc_stats_buffer_size;
	u32 cdm_buffer_addr;
	u32 cdm_buffer_size;
	u32 iq_settings_addr;
	u32 striping_lib_out_addr;
	u32 cdm_program_array_addr;
	u32 request_id;
	u32 num_frame_sets_in_batch;
	struct hfi_bps_frame_set frame_sets[HFI_MAX_HFR_BATCH];
} __packed;
static_assert(sizeof(struct hfi_bps_frame_process_data) == 0x92c);

struct hfi_bps_frame_process {
	struct hfi_bps_frame_process_data cmd_data;
	u32 _pad;	/* ARM32 对齐 u64 userArg 至 8 字节边界 (offset 0x930) */
	u64 user_arg;
} __packed;
static_assert(sizeof(struct hfi_bps_frame_process) == 0x938);

/* DWARF _IpeConfigIoData: 0x638, _IpeConfigIo: 0x640 */
struct hfi_ipe_config_io_data {
	struct hfi_image_descriptor images[HFI_IPE_IO_IMAGES_MAX];
	struct hfi_image_dimensions stabilization_margins;
	u32 secure_mode;
	u32 ica_max_upscaling_q16;
	u32 max_batch_size;
	u32 mux_mode;
	u32 topology_type;
} __packed;
static_assert(sizeof(struct hfi_ipe_config_io_data) == 0x638);

struct hfi_ipe_config_io {
	struct hfi_ipe_config_io_data cmd_data;
	u64 user_arg;
} __packed;
static_assert(sizeof(struct hfi_ipe_config_io) == 0x640);

/* DWARF _IcaPassParameters: 0x4c, _GeoIcaParameters: 0x260, _FrameSet: 0x378 */
struct hfi_ica_pass_params {
	u32 words[19];
} __packed;
static_assert(sizeof(struct hfi_ica_pass_params) == 0x4c);

struct hfi_geo_ica_params {
	struct hfi_ica_pass_params ica1[4];
	struct hfi_ica_pass_params ica2[4];
} __packed;
static_assert(sizeof(struct hfi_geo_ica_params) == 0x260);

struct hfi_ipe_frame_set {
	struct hfi_frame_buffers buffers[HFI_IPE_IO_IMAGES_MAX];
	u32 cdm_program_array_ica1_addr;
	u32 cdm_program_array_ica2_addr;
	struct hfi_geo_ica_params ica_geo_params;
} __packed;
static_assert(sizeof(struct hfi_ipe_frame_set) == 0x378);

/* DWARF _IpeFrameProcessData: 0x37ec, _IpeFrameProcess: 0x37f8 (4B pad before u64 user_arg) */
struct hfi_ipe_frame_process_data {
	u32 striping_lib_out_addr;
	u32 iq_settings_addr;
	u32 ubwc_stats_buffer_addr;
	u32 ubwc_stats_buffer_size;
	u32 cdm_buffer_addr;
	u32 cdm_buffer_size;
	u32 max_num_cores;
	u32 target_completion_time_ns;
	u32 cdm_program_array_base;
	u32 cdm_program_array_pre_ltm;
	u32 cdm_program_array_post_ltm;
	u32 cdm_program_array_anr_full;
	u32 cdm_program_array_anr_dc4;
	u32 cdm_program_array_anr_dc16;
	u32 cdm_program_array_anr_dc64;
	u32 cdm_program_array_tf_full;
	u32 cdm_program_array_tf_dc4;
	u32 cdm_program_array_tf_dc16;
	u32 cdm_program_array_tf_dc64;
	u32 cdm_program_array_dsx_dc4;
	u32 cdm_program_array_dsx_dc16;
	u32 cdm_program_array_dsx_dc64;
	u32 cdm_program_array_mfhdr_pre_ltm;
	u32 cdm_program_array_mfhdr_post_ltm;
	u32 request_id;
	u32 frame_op_mode;
	u32 num_frame_sets_in_batch;
	struct hfi_ipe_frame_set frame_sets[HFI_MAX_HFR_BATCH];
} __packed;
static_assert(sizeof(struct hfi_ipe_frame_process_data) == 0x37ec);

struct hfi_ipe_frame_process {
	struct hfi_ipe_frame_process_data cmd_data;
	u32 _pad;	/* ARM32 对齐 u64 userArg 至 8 字节边界 (offset 0x37f0) */
	u64 user_arg;
} __packed;
static_assert(sizeof(struct hfi_ipe_frame_process) == 0x37f8);

#endif /* __CAMSS_ICP_HFI_FRAME_H__ */
