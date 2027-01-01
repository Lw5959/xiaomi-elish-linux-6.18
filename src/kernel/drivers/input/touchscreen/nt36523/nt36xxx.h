/*
 * Copyright (C) 2010 - 2018 Novatek, Inc.
 * Copyright (C) 2021 XiaoMi, Inc.
 *
 * $Revision: 69262 $
 * $Date: 2020-09-23 15:07:14 +0800 (週三, 23 九月 2020) $
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful, but WITHOUT
 * ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or
 * FITNESS FOR A PARTICULAR PURPOSE.  See the GNU General Public License for
 * more details.
 *
 */
#ifndef _LINUX_NVT_TOUCH_H
#define _LINUX_NVT_TOUCH_H

#include <linux/completion.h>
#include <linux/delay.h>
#include <linux/input.h>
#include <linux/ioctl.h>
#include <linux/miscdevice.h>
#include <linux/notifier.h>
#include <linux/spi/spi.h>
#include <drm/drm_panel.h>
#include "nt36xxx_mem_map.h"

#define NVT_SPI_NAME "NVT-ts-spi"
#define NVT_TS_NAME "NVTCapacitiveTouchScreen"
#define NVT_PEN_NAME "NVTCapacitivePen"
#define NVT_LOG(fmt, ...) pr_debug("nt36523: " fmt, ##__VA_ARGS__)
#define NVT_ERR(fmt, ...) pr_err("nt36523: " fmt, ##__VA_ARGS__)
#define TOUCH_DEFAULT_MAX_WIDTH 1600
#define TOUCH_DEFAULT_MAX_HEIGHT 2560
#define TOUCH_MAX_FINGER_NUM 10
#define TOUCH_FORCE_NUM 1000
#define TOUCH_KEY_NUM 0

enum nvt_mode {
	NVT_OFF,
	NVT_ACTIVE,
	NVT_GESTURE,
};

/* 小米 /dev/xiaomi-touch 原厂 UAPI 定义（核对自 elish-r-oss xiaomi_touch.h） */
#define XIAOMI_TOUCH_DEVICE_NAME	"xiaomi-touch"
#define XIAOMI_TOUCH_VALUE_TYPES	6
#define XIAOMI_TOUCH_MAX_BUF		256

enum xiaomi_touch_cmd {
	XIAOMI_TOUCH_SET_CUR_VALUE = 0,
	XIAOMI_TOUCH_GET_CUR_VALUE = 1,
	XIAOMI_TOUCH_GET_DEF_VALUE = 2,
	XIAOMI_TOUCH_GET_MIN_VALUE = 3,
	XIAOMI_TOUCH_GET_MAX_VALUE = 4,
	XIAOMI_TOUCH_GET_MODE_VALUE = 5,
	XIAOMI_TOUCH_RESET_MODE = 6,
	XIAOMI_TOUCH_SET_LONG_VALUE = 7,
};

enum xiaomi_touch_mode {
	TOUCH_GAME_MODE = 0,
	TOUCH_ACTIVE_MODE = 1,
	TOUCH_UP_THRESHOLD = 2,
	TOUCH_TOLERANCE = 3,
	TOUCH_AIM_SENSITIVITY = 4,
	TOUCH_TAP_STABILITY = 5,
	TOUCH_EXPERT_MODE = 6,
	TOUCH_EDGE_FILTER = 7,
	TOUCH_PANEL_ORIENTATION = 8,
	TOUCH_REPORT_RATE = 9,
	TOUCH_FOD_ENABLE = 10,
	TOUCH_AOD_ENABLE = 11,
	TOUCH_RESIST_RF = 12,
	TOUCH_IDLE_TIME = 13,
	TOUCH_DOUBLETAP_MODE = 14,
	TOUCH_GRIP_MODE = 15,
	TOUCH_FODICON_ENABLE = 16,
	TOUCH_NONUI_MODE = 17,
	TOUCH_DEBUG_LEVEL = 18,
	TOUCH_POWER_STATUS = 19,
	TOUCH_PEN_ENABLE = 20,
	TOUCH_MODE_NUM = 21,
};

/* NT36523 原厂主机特征命令码（核对自 elish-r-oss nt36xxx.c） */
#define NVT_HOST_CMD_ENTER_GESTURE	0x13
#define NVT_HOST_CMD_CHARGER_OFF	0x51
#define NVT_HOST_CMD_CHARGER_ON		0x53
#define NVT_HOST_CMD_TAP_STABILITY	0x70
#define NVT_HOST_CMD_UP_THRESHOLD	0x71
#define NVT_HOST_CMD_EDGE_FILTER	0x72
#define NVT_HOST_CMD_RESIST_RF_ON	0x75
#define NVT_HOST_CMD_RESIST_RF_OFF	0x76
#define NVT_HOST_CMD_TOLERANCE		0x78
#define NVT_HOST_CMD_AIM_SENSITIVITY	0x79
#define NVT_HOST_CMD_GAME_MODE		0x7a
#define NVT_HOST_CMD_PEN_DISABLE	0x7b
#define NVT_HOST_CMD_ORIENT_0_180	0xba
#define NVT_HOST_CMD_ORIENT_270		0xbb
#define NVT_HOST_CMD_ORIENT_90		0xbc

#define NVT_ORIENT_DEGREE_0		0
#define NVT_ORIENT_DEGREE_90		1
#define NVT_ORIENT_DEGREE_180		2
#define NVT_ORIENT_DEGREE_270		3

struct nvt_ts_data {
	struct spi_device *client;
	struct input_dev *input_dev;
	struct input_dev *pen_input_dev;
	struct notifier_block pen_notifier;
	bool pen_docked;
	bool pen_user_disabled;
	bool usb_charging;
	struct work_struct charger_work;
	struct work_struct touchfeature_work;
	struct drm_panel_follower display;
	struct work_struct resume_work;
	struct mutex lock;
	struct mutex mi_lock;
	struct miscdevice mi_misc;
	bool mi_misc_registered;
	int touch_mode[TOUCH_MODE_NUM][XIAOMI_TOUCH_VALUE_TYPES];
	struct completion pm_resume_done;
	enum nvt_mode mode;
	bool removing;
	bool pm_suspended;
	bool pen_support;
	u8 watchdog_frames;
	u8 checksum_errors;

	/* Novatek 级联固件下载协议和控制器报告的几何参数。 */
	const struct nvt_ts_mem_map *mmap;
	const char *fw_name;
	u8 *rbuf, *xbuf;
	u8 fw_ver, hw_crc, cascade;
	u8 x_num, y_num, x_gang_num, y_gang_num, max_button_num;
	u16 abs_x_max, abs_y_max, nvt_pid;
};

typedef enum {
	RESET_STATE_INIT = 0xa0,
	RESET_STATE_REK = 0xa1,
	RESET_STATE_MAX = 0xaf
} RST_COMPLETE_STATE;

#define EVENT_MAP_HOST_CMD 0x50
#define EVENT_MAP_RESET_COMPLETE 0x60
#define EVENT_MAP_FWINFO 0x78
#define EVENT_MAP_PROJECTID 0x9a
#define DUMMY_BYTES 1
#define NVT_TRANSFER_LEN (63 * 1024)
#define NVT_READ_LEN 2048

extern struct nvt_ts_data *ts;
int CTP_SPI_READ(struct spi_device *client, u8 *buf, u16 len);
int CTP_SPI_WRITE(struct spi_device *client, u8 *buf, u16 len);
void nvt_bootloader_reset(void);
void nvt_boot_ready(void);
void nvt_bld_crc_enable(void);
void nvt_fw_crc_enable(void);
void nvt_tx_auto_copy_mode(void);
int nvt_update_firmware(const char *name);
void nvt_apply_pen_mode(void);
void nvt_apply_charger_mode(void);
int nvt_check_fw_reset_state(RST_COMPLETE_STATE state);
int nvt_get_fw_info(void);
int nvt_check_spi_dma_tx_info(void);
int nvt_set_page(u32 addr);
int nvt_write_addr(u32 addr, u8 data);
#endif
